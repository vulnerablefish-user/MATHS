/*
 * Effects chain:
 *   fuzz -> filter (low-pass / band-pass / high-pass, one resonant state-variable filter)
 *   -> [dry | BBD delay send | FDN reverb send] -> drive -> bus compressor -> master
 *   -> DC block -> look-ahead peak limiter (ceiling -0.5 dBFS) -> soft clip for whatever still gets past it
 *
 * The fuzz is after the Big Muff: a 60 Hz high-pass, two cascaded gain stages each into a soft clipper (a little
 * asymmetric, like a diode pair) with a 5.5 kHz low-pass and a 90 Hz high-pass between them, then the tone control:
 * a blend from a 500 Hz low-pass to a 1.4 kHz high-pass, the scoop in the middle. Sustain is the first stage's
 * gain (24 to 52 dB). It acts on the whole mix, so it makes sum and difference tones between the notes: on a just
 * scale those land back on the harmonic series, which is why it suits this instrument. At the sample rate (v8 build F:
 * the 2x oversampling was cut for the device's budget; what the clippers make above 22 kHz folds down, softly).
 *
 * The reverb runs at half the sample rate (build F, for the budget): its input through a [1 3 3 1] low-pass, every
 * other sample, its output joined up by a straight line. Line lengths and pre-delay in half-rate steps.
 *
 * Gain staging: DRIVE puts the mix into the compressor around -18 dBFS RMS, the compressor glues it (a few dB),
 * the limiter takes only the peaks (a roll about -15 to -17 dBFS RMS; Master pushes it further if wanted).
 * The limiter: peaks over 8-sample segments, the loudest of the 8 segments ahead (64 samples) sets the target gain;
 * the gain falls to it with a 16-sample time constant (all there before the peak arrives) and recovers in ~280 ms (slow enough not to ride a bass note's own cycles).
 * Coefficients are refreshed once per control tick in fx_update().
 */
#define MANIFOLD_DSP_UNIT
#include "synth.h"
#include "mstring.h"

#define DLN 16384
#define DRIVE 2.0f            /* +6 dB into the compressor (it was +8: the rhythmic styles sat in the limiter half the
                                 time, up to 9-12 dB, and its fast gain turned into heat at the top: ear fatigue) */
#define LIM_CEIL .944f        /* -0.5 dBFS */
static const float RV_BASE[8] = {1493, 1931, 2213, 2617, 2999, 3413, 3907, 4373};   /* mutually prime, ~34 to 99 ms */
static const int AP_LEN[4] = {71, 54, 190, 139};   /* (half-rate steps: 142, 107, 379, 277 samples) */
static const float DL_DIV[10] = {.25f, 1.f/3, .375f, .5f, 2.f/3, .75f, 1.f, 4.f/3, 1.5f, 2.f};
static const float DL_TAPS[5] = {1.f, .75f, 2.f/3, .5f, .8f};
/* coefficient block, refreshed per tick */
static struct {
    float fz_g1, fz_mix, fz_tone, fz_hp, fz_lp, fz_hp2, fz_tl, fz_th;
    float m_a1, m_a2, m_a3, m_k, m_wl, m_wb, m_wh, m_wd;   /* (m_wd: the dry signal's share, while Dry fades in or out) */
    int fx_on, t_on;                               /* (1.0.6) the filter runs (fxw > 0); the delay and the reverb run */
    float d_send, d_fb, d_tone_a, d_D_tgt, d_rate_tgt, d_tap, d_aa;
    float r_dry, r_send, r_glo[8], r_ghi[8], r_pre, r_mod, r_to, r_out, r_lp;
    int   r_prei;                                   /* the pre-delay in the reverb's steps */
    int   r_freeze;
    float c_att, c_rel, c_thresh, c_ratio, c_mix, c_makeup, c_pump;
    float master;
} C;
static float g_drate = 1.f;
static int32_t g_tq; static uint8_t g_ton;   /* (1.0.6) the delay and the reverb run; ticks their tails ring on with nothing sent */
static int g_rint[8];
static float g_rf0[8], g_rf1[8];   /* a moving line's length at the block's start and end (its reads between samples) */
static uint8_t g_rmov;             /* which lines are moving (a bit each) */
/* Pre-read scratch: one sub-block, shared by fx_pre() and fx_process(). */
static float g_gds[SUB];
static float g_ayl[SUB], g_ayr[SUB], g_afb[SUB], g_arl[SUB], g_arr[SUB];
static float g_av[SUB / 2][8];
static int g_pre_n;

static float g_rm0[4], g_rm1[4];                  /* the four modulated lines' lengths, last tick and this */
static const int RV_MODL[4] = {0, 2, 5, 7};

void fx_init(Fx *f) {
    memset(f, 0, sizeof *f);
    f->lim_g = f->lim_tgt = 1.f;
    for (int i = 0; i < 8; i++) f->rlen[i] = f->rlen_tgt[i] = RV_BASE[i] * .7f;
    f->dD = 4000.f; g_drate = 1.f; g_ton = 0; g_tq = 0;
    f->cgain = 1.f;
    f->fxw = 1.f;
}
/* (1.0.6) the delay and the reverb back after they stopped: what they held is let go, so
   they start from silence, not from a tail minutes old (from the flash: it is rare) */
int fx_tails_on(void) { return g_ton; }   /* (for the tests) */
static void fx_clear(Fx *f) {
    memset(f->dbuf, 0, sizeof f->dbuf); memset(f->rbuf, 0, sizeof f->rbuf); memset(f->ap_buf, 0, sizeof f->ap_buf);
    memset(f->pre, 0, sizeof f->pre);
    memset(f->rv_h, 0, sizeof f->rv_h); f->rv_o[0] = f->rv_o[1] = 0.f;
    f->dlp1 = f->dlp2 = f->dout_lp[0] = f->dout_lp[1] = f->dfb_hp = 0.f;
    for (int i = 0; i < 8; i++) f->rlp[i] = 0.f;
}

/* fx_update's rarer half, from the flash: the compressor's coefficients and Dry's fade (1.0.6) */
#include "ctl_on.h"
DSP_CTL static void fx_update_far(Synth *s) {
    Fx *f = &s->fx;
    /* BBD delay: fixed buffer, write rate sets the time */
    float beat = 60.f / pval(s, P_TEMPO);
    int di = (int)(pnorm(s, P_DL_TIME) * 9.999f);
    float tsec = beat * DL_DIV[di]; if (tsec > 3.f) tsec = 3.f; if (tsec < .02f) tsec = .02f;
    float Dmax = (float)(DLN - 8);
    float rate = Dmax / (tsec * SR); if (rate > 1.f) rate = 1.f; if (rate < .125f) rate = .125f;
    C.d_rate_tgt = rate;
    C.d_D_tgt = tsec * SR * rate; if (C.d_D_tgt > Dmax) C.d_D_tgt = Dmax;
    C.d_tap = DL_TAPS[pint(s, P_DL_TAP)];
    C.d_send = pnorm(s, P_DL_SEND);
    C.d_fb = pval(s, P_DL_FB);
    float tone_fc = 600.f * fexp2(pnorm(s, P_DL_TONE) * 4.3f);
    C.d_tone_a = 1.f - fexp2(-TWO_PI * tone_fc / SR * 1.4427f);

    /* compressor */
    C.c_att = 1.f - fexp2(-1.4427f / (pval(s, P_CMP_ATT) * .001f * SR));
    C.c_rel = 1.f - fexp2(-1.4427f / (pval(s, P_CMP_REL) * .001f * SR));
    C.c_thresh = pval(s, P_CMP_THRESH);
    C.c_ratio = pval(s, P_CMP_RATIO);
    C.c_mix = pnorm(s, P_CMP_MIX);
    C.c_makeup = fexp2(-C.c_thresh * (1.f - 1.f / C.c_ratio) * .5f * 0.1661f);   /* half the static reduction back */
    C.c_pump = pnorm(s, P_CMP_PUMP);
    C.master = pval(s, P_MASTER);

    /* (1.0.6) an effect set where it does nothing is not run (a Dry roll sets them so; turned up, they run as ever):
       the filter wide open, low-pass, no resonance - it glides out and back over ~30 ms (fxw), and starts again from
       silence; the delay and the reverb with nothing sent (nor frozen) - once their tails have died away, then they
       start from silence when something is sent again. (The fuzz at no mix: never was run.) */
    {   float w = f->fxw, tg = pnorm(s, P_FLT_CUT) >= .995f && pnorm(s, P_FLT_RES) <= .005f && pnorm(s, P_FLT_MORPH) <= .005f ? 0.f : 1.f;
        if (tg > w) { if (w <= 0.f) memset(f->morph, 0, sizeof f->morph); w += .05f; if (w > 1.f) w = 1.f; }
        else if (tg < w) { w -= .05f; if (w < 0.f) w = 0.f; }
        f->fxw = w;
        C.fx_on = w > 0.f;
        C.m_wl *= w; C.m_wb *= w; C.m_wh *= w; C.m_wd = 1.f - w;
    }
    if (C.d_send > .001f || C.r_send > .001f || C.r_freeze) {
        if (!g_ton) { DSP_FAR(fx_clear)(f); g_ton = 1; }
        /* how long the tails ring: the delay's repeats down 90 dB (and into the reverb), the reverb's to 90 dB */
        float fb = C.d_fb < .01f ? .01f : C.d_fb, db = -6.0206f * flog2(fb);   /* (dB lost a repeat) */
        float sec = tsec * (1.f + 90.f / (db > 1.f ? db : 1.f)) + 1.5f * pval(s, P_RV_DECAY) + C.r_pre / SR + .2f;
        if (sec > 120.f) sec = 120.f;
        g_tq = (int32_t)(sec * SR / (float)SUB);
    } else if (g_ton && --g_tq <= 0) g_ton = 0;
    C.t_on = g_ton;

}

DSP_CTL static void svf_coef(float fc, float k, float *a1, float *a2, float *a3) {
    if (fc > 0.45f * SR) fc = 0.45f * SR;
    float g = ftan_pi(fc / SR);
    *a1 = 1.f / (1.f + g * (g + k)); *a2 = g * *a1; *a3 = g * *a2;
}

DSP_CTL void fx_update(Synth *s) {
    Fx *f = &s->fx;
    /* fuzz: the stages' gains and their one-pole filters at the rate they run at (2x, or 1x if the profiler says) */
    {   float k = -TWO_PI / SR * 1.4427f;
        C.fz_g1 = 16.f * fexp2(4.65f * pnorm(s, P_FZ_SUSTAIN));          /* x16 .. x400 on a mix that peaks near 0.2 */
        C.fz_mix = pnorm(s, P_FZ_MIX); C.fz_tone = pnorm(s, P_FZ_TONE);
        C.fz_hp = 1.f - fexp2(k * 60.f); C.fz_lp = 1.f - fexp2(k * 5500.f); C.fz_hp2 = 1.f - fexp2(k * 90.f);
        C.fz_tl = 1.f - fexp2(k * 500.f); C.fz_th = 1.f - fexp2(k * 1400.f);
    }

    /* the filter: low-pass at 0, band-pass at 1/2, high-pass at 1, blended between */
    float res = pval(s, P_FLT_RES), m = pnorm(s, P_FLT_MORPH);
    C.m_k = 2.f - 1.9f * res;
    svf_coef(pval(s, P_FLT_CUT), C.m_k, &C.m_a1, &C.m_a2, &C.m_a3);
    C.m_wl = m < .5f ? 1.f - 2.f * m : 0.f;
    C.m_wb = 1.f - fabsf(2.f * m - 1.f);
    C.m_wh = m > .5f ? 2.f * m - 1.f : 0.f;

    /* FDN reverb */
    float size = pval(s, P_RV_SIZE), t60 = pval(s, P_RV_DECAY), damp = pnorm(s, P_RV_DAMP);
    int tuned = pint(s, P_RV_TUNED);
    for (int i = 0; i < 8; i++) {
        float L = RV_BASE[i] * size;
        if (tuned && s->eng.n_nodes) {         /* snap each line to a period of a scale pitch */
            float fq = s->eng.node[(i * 3) % s->eng.n_nodes].freq, per = SR / fq;
            float mlt = floorf(L / per + .5f); if (mlt < 1) mlt = 1;
            L = per * mlt; if (L > 4500.f) L = per * (mlt - 1.f > 1.f ? mlt - 1.f : 1.f);
        }
        if (L > 4500.f) L = 4500.f; if (L < 50.f) L = 50.f;
        f->rlen_tgt[i] = (float)(int)(L * .5f + .5f) * 2.f;   /* (a whole number of the reverb's steps: still, it reads whole ones) */
        float th = t60 * (1.f - .75f * damp);   /* the top's decay: as long as the rest at Damp 0, a quarter of it at full */
        C.r_glo[i] = fexp2(-9.9658f * f->rlen[i] / (t60 * SR));
        C.r_ghi[i] = fexp2(-9.9658f * f->rlen[i] / (th * SR));
    }
    C.r_freeze = pint(s, P_RV_FREEZE);
    if (C.r_freeze) for (int i = 0; i < 8; i++) C.r_glo[i] = C.r_ghi[i] = 1.f;
    /* Reverb and delay are mixes, not additions: as Reverb rises the dry falls (equal power: all wet at full), and
       the delay takes its share of the dry too. Proportions, so the sum stays the same size. */
    {   float m = pnorm(s, P_RV_SEND), q = .25f * m;      /* quarter of a cycle at full */
        C.r_send = fsin(q); C.r_dry = fsin(q + .25f) * (1.f - .35f * pnorm(s, P_DL_SEND)); }
    C.r_out = 1.7f / sqrtf(sqrtf(1.f + t60 / 1.2f));    /* long tails store more energy: keep loudness even (gently) */
    C.r_pre = pval(s, P_RV_PRE) * SR;
    const float rs = .5f;                              /* the reverb's steps are two samples long */
    C.r_prei = (int)(C.r_pre * rs);
    C.r_lp = .325f;                                    /* the lines' damping split: 1.5 kHz (it was 2.7: Damp hardly
                                                          moved the tail, which rang as long at 12 kHz as at 250 Hz) */
    C.r_mod = pnorm(s, P_RV_MOD);
    C.r_to = pnorm(s, P_DL_TO_RV);

    fx_update_far(s);              /* compressor and Dry-fade coefficients are handled above in DSP control RAM */

    /* BBD: rate and anti-alias filter glide at control rate */
    g_drate += 0.016f * (C.d_rate_tgt - g_drate);
    C.d_aa = 1.f - fexp2(-TWO_PI * .21f * g_drate * 1.4427f);
    /* reverb line lengths glide at control rate. An unmodulated line that is still reads whole steps; while its
       length moves (Size turned or modulated, Tuned following the notes) it reads between steps, its length gliding
       across the block: a smooth bend, where a whole-step read jumped a step at a time (a click each). It lands on a
       whole step (rlen_tgt is one), and from there reads whole steps again: the same samples, no seam */
    g_rmov = 0;
    for (int i = 0; i < 8; i++) {
        float d = f->rlen_tgt[i] - f->rlen[i];
        g_rf0[i] = f->rlen[i] * rs;
        if (d > .02f || d < -.02f) {          /* (the glide's tail at least 0.02 a block: it lands, not creeps for seconds) */
            float st = 0.0016f * d;
            if (st > -.02f && st < .02f) st = d > 0.f ? .02f : -.02f;
            f->rlen[i] += st; g_rmov |= (uint8_t)(1u << i);
        } else f->rlen[i] = f->rlen_tgt[i];
        g_rf1[i] = f->rlen[i] * rs;
        if (g_rf0[i] != g_rf1[i]) g_rmov |= (uint8_t)(1u << i);
        g_rint[i] = (int)(f->rlen[i] * rs + .5f);
    }
    float mr = (0.13f + 0.6f * C.r_mod) * (float)SUB / SR;
    f->rmod_ph += mr; if (f->rmod_ph > 1.f) f->rmod_ph -= 1.f;
    float md = 14.f * C.r_mod;
    static const float MR[4] = {1.f, 1.37f, .83f, 1.61f}, MP[4] = {0.f, .3f, .55f, .8f};
    for (int j = 0; j < 4; j++) {
        g_rm0[j] = g_rm1[j];
        float ph = f->rmod_ph * MR[j] + MP[j];
        g_rm1[j] = (f->rlen[RV_MODL[j]] + md * fsin(ph - (float)(int)ph)) * rs;
        g_rf0[RV_MODL[j]] = g_rm0[j]; g_rf1[RV_MODL[j]] = g_rm1[j];   /* (a modulated line: always read between steps) */
        g_rmov |= (uint8_t)(1u << RV_MODL[j]);
    }
}

/* --------------------------------------------------------------- */
#include "ctl_off.h"
DSP_INL float svf_run(Svf *z, float v0, float a1, float a2, float a3, float *lp, float *hp, float k) {
    float v3 = v0 - z->ic2;
    float v1 = a1 * z->ic1 + a2 * v3;
    float v2 = z->ic2 + a2 * z->ic1 + a3 * v3;
    z->ic1 = 2.f * v1 - z->ic1; z->ic2 = 2.f * v2 - z->ic2;
    if (lp) *lp = v2;
    if (hp) *hp = v0 - k * v1 - v2;
    return v1;
}

/* one (oversampled) sample through the fuzz */
DSP_INL float fz_clip(float x) { return x > 0.f ? ftanh(x) : .9f * ftanh(x * 1.1111f); }
DSP_INL float shape(Fx *f, float x, int c) {
    f->fz_hp[c] += C.fz_hp * (x - f->fz_hp[c]); x -= f->fz_hp[c];
    float y = fz_clip(x * C.fz_g1);
    f->fz_l1[c] += C.fz_lp * (y - f->fz_l1[c]); y = f->fz_l1[c];
    f->fz_h1[c] += C.fz_hp2 * (y - f->fz_h1[c]); y -= f->fz_h1[c];
    y = fz_clip(y * 6.f);
    f->fz_l2[c] += C.fz_lp * (y - f->fz_l2[c]); y = f->fz_l2[c];
    f->fz_tl[c] += C.fz_tl * (y - f->fz_tl[c]);
    f->fz_thx[c] += C.fz_th * (y - f->fz_thx[c]);
    return ((1.f - C.fz_tone) * f->fz_tl[c] + C.fz_tone * .8f * (y - f->fz_thx[c])) * .13f;
}
/* (1.0.7) The delay's and the reverb's memories: 16-bit floats in int16s, the FPU doing the work. They were 16-bit
   integers at a fixed scale, where the signal used about 1/30 of the range: a rounding hiss about 71 dB under the
   output for as long as a tail rang. A float's rounding stays about 66 dB under each value it keeps, so it falls with
   the tail, and the tail ends in silence. One multiply by 2^-100 moves the exponent into a 16-bit float's 5 bits (2^-112
   to its bias, and 2^12 so values down to 2^-26 keep their precision); the top 15 bits of the result, rounded, are the
   magnitude and the int16's sign is the value's. Under 2^-26 (-156 dB) is stored as 0, so nothing subnormal is ever
   stored or read back (an FPU may be slow on those); over 15 (+23 dB over the loudest measured) is held at 15. */
DSP_INL int16_t to16(float v) {
    union { float f; uint32_t u; } x = { v }; uint32_t u = x.u;
    x.u = u & 0x7FFFFFFFu;
    if (!(x.f >= 0x1p-26f)) return 0;                  /* (a NaN too) */
    if (x.f > 15.f) x.f = 15.f;
    x.f *= 0x1p-100f;
    int32_t m = (int32_t)((x.u + 0x1000u) >> 13);     /* (rounded: a carry steps the exponent, as it should) */
    return (int16_t)((int32_t)u < 0 ? -m : m);
}
DSP_INL float fr16(int16_t h) {
    int32_t m = h; union { uint32_t u; float f; } x;
    x.u = ((uint32_t)m & 0x80000000u) | ((uint32_t)(m < 0 ? -m : m) << 13);
    return x.f * 0x1p100f;
}
DSP_INL float rd16(const int16_t *b, int len, float pos) {
    if (pos < 0) pos += (float)len;
    if (pos < 0) pos += (float)len;
    int i0 = (int)pos; float fr = pos - (float)i0; if (i0 >= len) i0 -= len;
    int i1 = i0 + 1 == len ? 0 : i0 + 1;
    float a = fr16(b[i0]); return a + (fr16(b[i1]) - a) * fr;
}

/* one step of the FDN reverb, split into input, read and write parts.
   The split lets the read-side work be shared with a later pre-read stage. */
DSP_RAM static __attribute__((noinline)) float rv_in(Fx *f, float rin, float gd, const int *apl) {
    f->pre[f->pre_w] = to16(rin);
    int pi2 = f->pre_w - C.r_prei; if (pi2 < 0) pi2 += RV_PRE;
    float pd = fr16(f->pre[pi2]) + gd;
    if (++f->pre_w >= RV_PRE) f->pre_w = 0;
    for (int a = 0; a < 4; a++) {
        float *b = f->ap_buf[a]; int w = f->ap_w[a];
        float y = -0.6f * pd + b[w];
        b[w] = pd + 0.6f * y; if (++w >= apl[a]) w = 0; f->ap_w[a] = w; pd = y;
    }
    return pd;
}

DSP_RAM static __attribute__((noinline)) void rv_rd(Fx *f, int rw, float fr, float gd, float *v, float *rlo, float *rro) {
    float y8[8], lp = C.r_lp;
    #define RV_LINE(i, y) do { y += gd; y8[i] = y; f->rlp[i] += lp * (y - f->rlp[i]); \
                               v[i] = C.r_ghi[i] * y + (C.r_glo[i] - C.r_ghi[i]) * f->rlp[i]; } while (0)
    #define RV_RD(i) do { float pos = (float)rw - (g_rf0[i] + (g_rf1[i] - g_rf0[i]) * fr); if (pos < 0.f) pos += (float)RV_BUF; \
                          int i0 = (int)pos; float fq = pos - (float)i0; const int16_t *bf = f->rbuf[i]; \
                          float y0 = fr16(bf[i0]), y = y0 + (fr16(bf[i0 + 1 < RV_BUF ? i0 + 1 : 0]) - y0) * fq; \
                          RV_LINE(i, y); } while (0)
    RV_RD(0); RV_RD(1); RV_RD(2); RV_RD(3); RV_RD(4); RV_RD(5); RV_RD(6); RV_RD(7);
    #undef RV_RD
    #undef RV_LINE
    {   /* fast Hadamard, unrolled: 24 add/sub */
        float a0 = v[0] + v[1], a1 = v[0] - v[1], a2 = v[2] + v[3], a3 = v[2] - v[3];
        float a4 = v[4] + v[5], a5 = v[4] - v[5], a6 = v[6] + v[7], a7 = v[6] - v[7];
        float b0 = a0 + a2, b2 = a0 - a2, b1 = a1 + a3, b3 = a1 - a3;
        float b4 = a4 + a6, b6 = a4 - a6, b5 = a5 + a7, b7 = a5 - a7;
        v[0] = b0 + b4; v[4] = b0 - b4; v[1] = b1 + b5; v[5] = b1 - b5;
        v[2] = b2 + b6; v[6] = b2 - b6; v[3] = b3 + b7; v[7] = b3 - b7;
    }
    *rlo = (y8[0] - y8[1] + y8[2] - y8[3] + y8[4] - y8[5] + y8[6] - y8[7]) * .5f * C.r_out;
    *rro = (y8[0] + y8[1] - y8[2] - y8[3] + y8[4] + y8[5] - y8[6] - y8[7]) * .5f * C.r_out;
}

DSP_RAM static __attribute__((noinline)) void rv_wr(Fx *f, const float *v, float pd) {
    int rw = f->rw[0]; float pa = .35f * pd;
    f->rbuf[0][rw] = to16(v[0] * 0.35355339f + pa); f->rbuf[1][rw] = to16(v[1] * 0.35355339f - pa);
    f->rbuf[2][rw] = to16(v[2] * 0.35355339f + pa); f->rbuf[3][rw] = to16(v[3] * 0.35355339f - pa);
    f->rbuf[4][rw] = to16(v[4] * 0.35355339f + pa); f->rbuf[5][rw] = to16(v[5] * 0.35355339f - pa);
    f->rbuf[6][rw] = to16(v[6] * 0.35355339f + pa); f->rbuf[7][rw] = to16(v[7] * 0.35355339f - pa);
    if (++rw >= RV_BUF) rw = 0;
    f->rw[0] = rw;
}

DSP_INL void rv_step(Fx *f, float rin, float fr, float gd, const int *apl, float *rlo, float *rro) {
    float v[8], pd = rv_in(f, rin, gd, apl);
    rv_rd(f, f->rw[0], fr, gd, v, rlo, rro);
    rv_wr(f, v, pd);
}

/* Can the delay and reverb reads be safely done ahead of their writes? */
DSP_CTL int fx_pre_ok(const Synth *s, int n) {
    const Fx *f = &s->fx;
    if (!C.t_on) return 1;
    float D = f->dD < C.d_D_tgt ? f->dD : C.d_D_tgt;
    if (D * (C.d_tap < 1.f ? C.d_tap : 1.f) < (float)(n + 4)) return 0;
    float stp = (float)(n / 2 + 3);
    for (int i = 0; i < 8; i++) if (g_rf0[i] < stp || g_rf1[i] < stp) return 0;
    return 1;
}

/* Read the delay and reverb state before fx_process writes the current sub-block. */
DSP_RAM void fx_pre(Synth *s, int n) {
    Fx *f = &s->fx;
    uint32_t dn = 0x1234567u + (uint32_t)f->ccount;
    for (int t = 0; t < n; t++) g_gds[t] = (float)(int32_t)xs32(&dn) * 4.6e-25f;
    g_pre_n = n;
    if (!C.t_on) return;

    int dw = f->dw, rw = f->rw[0], ph = f->rv_ph, k = 0;
    float dacc = f->dacc;
    for (int t = 0; t < n; t++) {
        float gd = g_gds[t];
        f->dD += 0.0004f * (C.d_D_tgt - f->dD);
        float aa = C.d_aa;
        float wc = (float)dw + dacc;
        float yl = rd16(f->dbuf, DLN, wc - 1.f - f->dD);
        float yr = rd16(f->dbuf, DLN, wc - 1.f - f->dD * C.d_tap);
        f->dout_lp[0] += aa * (yl - f->dout_lp[0]);
        f->dout_lp[1] += aa * (yr - f->dout_lp[1]);
        yl = f->dout_lp[0] + gd;
        yr = f->dout_lp[1] - gd;
        float fbs = .5f * (yl + yr);
        { float c = fbs * .6667f; c = c > 1.f ? 1.f : c < -1.f ? -1.f : c; fbs = c * (1.5f - .5f * c * c); }
        f->dlp1 += C.d_tone_a * (fbs - f->dlp1);
        f->dfb_hp += .011f * (f->dlp1 - f->dfb_hp);
        g_ayl[t] = yl;
        g_ayr[t] = yr;
        g_afb[t] = f->dlp1 - f->dfb_hp;
        dacc += g_drate;
        if (dacc >= 1.f) { dacc -= 1.f; dw = (dw + 1) & (DLN - 1); }

        if ((ph ^= 1) != 0) {
            float nl, nr;
            rv_rd(f, rw, (float)(t + 1) * (1.f / SUB), gd, g_av[k++], &nl, &nr);
            if (++rw >= RV_BUF) rw = 0;
            g_arl[t] = .5f * (f->rv_o[0] + nl);
            g_arr[t] = .5f * (f->rv_o[1] + nr);
            f->rv_o[0] = nl;
            f->rv_o[1] = nr;
        } else {
            g_arl[t] = f->rv_o[0];
            g_arr[t] = f->rv_o[1];
        }
    }
}

DSP_RAM void fx_process(Synth *s, float *L, float *R, int n, float trig_env) {
    Fx *f = &s->fx;
    int pre = g_pre_n == n;
    g_pre_n = 0;
    /* 0. denormal guard: ~-300 dBFS noise keeps every recursive state out of the subnormal range */
    if (!pre) {
        uint32_t dn = 0x1234567u + (uint32_t)f->ccount;
        for (int t = 0; t < n; t++) g_gds[t] = (float)(int32_t)xs32(&dn) * 4.6e-25f;
    }
    for (int t = 0; t < n; t++) { float g = g_gds[t]; L[t] += g; R[t] -= g; }

    /* Stages 1-3 run over the whole block, one stage (and one channel, one band) at a time, so each filter's
       state stays in registers through its loop. Each is causal and independent: the output is the same as
       running them sample by sample. */

    /* 1. fuzz, at the sample rate (the 2x oversampling is gone: it cost more than it was heard) */
    if (C.fz_mix > 0.002f) {
        float mix = C.fz_mix;
        for (int c = 0; c < 2; c++) {
            float *X = c ? R : L, dx = f->dc_x[c], dy = f->dc_y[c];
            for (int t = 0; t < n; t++) {
                float w = shape(f, X[t], c), dc = w - dx + .995f * dy; dx = w; dy = dc;
                X[t] += mix * (dc - X[t]);
            }
            f->dc_x[c] = dx; f->dc_y[c] = dy;
        }
    }

    /* 2. the filter (LP / BP / HP blend), per channel over the block (wide open: not run; gliding: the dry signal's share) */
    if (C.fx_on) for (int c = 0; c < 2; c++) {
        float *X = c ? R : L, i1 = f->morph[c].ic1, i2 = f->morph[c].ic2;
        float a1 = C.m_a1, a2 = C.m_a2, a3 = C.m_a3, k = C.m_k, wl = C.m_wl, wb = C.m_wb * C.m_k, wh = C.m_wh, wd = C.m_wd;
        for (int t = 0; t < n; t++) {
            float v0 = X[t], v3 = v0 - i2;
            float v1 = a1 * i1 + a2 * v3, v2 = i2 + a2 * i1 + a3 * v3;
            i1 = 2.f * v1 - i1; i2 = 2.f * v2 - i2;
            X[t] = wl * v2 + wb * v1 + wh * (v0 - k * v1 - v2) + wd * v0;
        }
        f->morph[c].ic1 = i1; f->morph[c].ic2 = i2;
    }

    /* 4-6: delay, reverb, compressor and output, sample by sample (feedback paths) */
    for (int t = 0; t < n; t++) {
        float gd = g_gds[t];
        float x[2] = {L[t], R[t]};
        float yl = 0.f, yr = 0.f, rl = 0.f, rr = 0.f;
        if (C.t_on && pre) {
            yl = g_ayl[t]; yr = g_ayr[t];
            float din = 0.5f * (x[0] + x[1]) * C.d_send + C.d_fb * g_afb[t];
            f->dlp2 += C.d_aa * (din - f->dlp2);
            f->dacc += g_drate;
            if (f->dacc >= 1.f) {
                f->dacc -= 1.f;
                f->dbuf[f->dw] = to16(f->dlp2);
                f->dw = (f->dw + 1) & (DLN - 1);
            }

            float rin = 0.5f * (x[0] + x[1]) * C.r_send + 0.5f * (yl + yr) * C.r_to;
            if (C.r_freeze) rin = 0.f;
            float u;
            {   float *h = f->rv_h;
                float y1 = .03797304f * rin + h[0];
                h[0] = .07594608f * rin + .4129187f * y1 + h[1];
                h[1] = .03797304f * rin - .07900857f * y1;
                u = y1 + h[2];
                h[2] = 2.f * y1 + .56545007f * u + h[3];
                h[3] = y1 - .47759225f * u;
            }
            if ((f->rv_ph ^= 1) != 0) rv_wr(f, g_av[t >> 1], rv_in(f, u, gd, AP_LEN));
            rl = g_arl[t]; rr = g_arr[t];
            yl += rl; yr += rr;
        } else if (C.t_on) {                                    /* original sequential fallback */

        /* 4a. BBD delay */
        f->dD += 0.0004f * (C.d_D_tgt - f->dD);
        float aa = C.d_aa;
        float wc = (float)f->dw + f->dacc;
        yl = rd16(f->dbuf, DLN, wc - 1.f - f->dD);
        yr = rd16(f->dbuf, DLN, wc - 1.f - f->dD * C.d_tap);
        f->dout_lp[0] += aa * (yl - f->dout_lp[0]); f->dout_lp[1] += aa * (yr - f->dout_lp[1]);
        yl = f->dout_lp[0] + gd; yr = f->dout_lp[1] - gd;   /* int16 reads are exact zeros: guard */
        float fbs = 0.5f * (yl + yr);
        { float c = fbs * .6667f; c = c > 1.f ? 1.f : c < -1.f ? -1.f : c; fbs = c * (1.5f - .5f * c * c); }  /* unity-slope soft clip */
        f->dlp1 += C.d_tone_a * (fbs - f->dlp1);                 /* tone */
        f->dfb_hp += 0.011f * (f->dlp1 - f->dfb_hp);             /* ~80 Hz high-pass */
        float din = 0.5f * (x[0] + x[1]) * C.d_send + C.d_fb * (f->dlp1 - f->dfb_hp);
        f->dlp2 += aa * (din - f->dlp2);                         /* anti-alias before write */
        f->dacc += g_drate;
        if (f->dacc >= 1.f) { f->dacc -= 1.f; f->dbuf[f->dw] = to16(f->dlp2); f->dw = (f->dw + 1) & (DLN - 1); }

        /* 4b. FDN reverb, every other sample: the input through a 4-pole low-pass at 9 kHz (Butterworth: -14 dB at
           12 kHz, -28 at 15: what is above 12 kHz would fold back down into the tail at half the rate; the [1 3 3 1]
           it had let a 15 kHz tone back in at 9 kHz only 7 dB down), the output a straight line between steps */
        float rin = 0.5f * (x[0] + x[1]) * C.r_send + 0.5f * (yl + yr) * C.r_to;
        if (C.r_freeze) rin = 0.f;
        float u;
        {   float *h = f->rv_h;                                   /* (two biquads, transposed direct form II) */
            float y1 = .03797304f * rin + h[0];
            h[0] = .07594608f * rin + .4129187f * y1 + h[1]; h[1] = .03797304f * rin - .07900857f * y1;
            u = y1 + h[2];
            h[2] = 2.f * y1 + .56545007f * u + h[3]; h[3] = y1 - .47759225f * u;
        }
        if ((f->rv_ph ^= 1) != 0) {
            float nl, nr; rv_step(f, u, (float)(t + 1) * (1.f / SUB), gd, AP_LEN, &nl, &nr);
            rl = .5f * (f->rv_o[0] + nl); rr = .5f * (f->rv_o[1] + nr); f->rv_o[0] = nl; f->rv_o[1] = nr;
        } else { rl = f->rv_o[0]; rr = f->rv_o[1]; }
        yl += rl; yr += rr;
        }

        float oL = (x[0] * C.r_dry + yl) * DRIVE, oR = (x[1] * C.r_dry + yr) * DRIVE;

        /* 5. compressor: detector every sample, gain computer every 8 */
        float pk = fabs_(oL) > fabs_(oR) ? fabs_(oL) : fabs_(oR);
        f->cenv += (pk > f->cenv ? C.c_att : C.c_rel) * (pk - f->cenv);
        if ((f->ccount++ & 7) == 0) {
            float lvl = 6.0206f * flog2(f->cenv + 1e-6f), over = lvl - C.c_thresh, gr;
            float sl = 1.f / C.c_ratio - 1.f;
            if (over <= -3.f) gr = 0.f; else if (over < 3.f) gr = sl * (over + 3.f) * (over + 3.f) / 12.f; else gr = sl * over;
            gr -= C.c_pump * trig_env * 10.f;
            f->cgain_db = fexp2(gr * 0.1661f) * C.c_makeup;
        }
        f->cgain += 0.125f * (f->cgain_db - f->cgain);
        float g = (1.f + C.c_mix * (f->cgain - 1.f)) * C.master;
        oL *= g; oR *= g;

        /* 6. DC block, then the look-ahead limiter, then a soft clip for the rare over */
        float o[2] = {oL, oR};
        for (int c = 0; c < 2; c++) {
            float dc = o[c] - f->odc_x[c] + .9995f * f->odc_y[c]; f->odc_x[c] = o[c]; f->odc_y[c] = dc;
            o[c] = dc;
        }
        {
            float a0 = fabs_(o[0]), a1 = fabs_(o[1]), a = a0 > a1 ? a0 : a1;
            if (a > f->lim_pk) f->lim_pk = a;
            if (++f->lim_n == 8) {                           /* a segment done: the window's peak, the target */
                f->lim_seg[f->lim_w >> 3 & (LIM_LA / 8 - 1)] = f->lim_pk; f->lim_pk = 0.f; f->lim_n = 0;
                float m = 0.f; for (int k = 0; k < LIM_LA / 8; k++) if (f->lim_seg[k] > m) m = f->lim_seg[k];
                f->lim_tgt = m > LIM_CEIL * .998f ? LIM_CEIL * .998f / m : 1.f;   /* a hair under: rounding never lands over */
            }
            float d0 = f->lim_d[0][f->lim_w], d1 = f->lim_d[1][f->lim_w];
            f->lim_d[0][f->lim_w] = o[0]; f->lim_d[1][f->lim_w] = o[1];
            f->lim_w = (f->lim_w + 1) & (LIM_LA - 1);
            f->lim_g += (f->lim_tgt < f->lim_g ? .06f : .00008f) * (f->lim_tgt - f->lim_g);   /* (down over ~16 samples: still
                                                                                       there before the peak, 64 ahead, and smoother) */
            o[0] = d0 * f->lim_g; o[1] = d1 * f->lim_g;
        }
        for (int c = 0; c < 2; c++) {
            float a = fabs_(o[c]);
            if (a > LIM_CEIL) { o[c] = (o[c] > 0 ? 1.f : -1.f) * (LIM_CEIL + (1.f - LIM_CEIL) * ftanh((a - LIM_CEIL) / (1.f - LIM_CEIL))); f->clips++; }
        }
        L[t] = o[0]; R[t] = o[1];
    }
    f->lim_gr = 6.0206f * flog2(f->lim_g > 1e-4f ? f->lim_g : 1e-4f);
}
