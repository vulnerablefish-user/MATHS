/*
 * The voice engine: every note is a bank of up to 16 oscillators at its harmonics 1..16 (exact whole-number
 * multiples: one phase a note, oscillator k reads k times it). Nobody sets 16 levels: one continuous function of a
 * few controls sets every oscillator's level and phase, and it is evaluated again every control tick, so any of them
 * can be moved (by a knob, an LFO, a generator) while notes sound and the timbre follows without a seam.
 *
 *   Center, Band   which part of the series sounds: a bell curve over the partials, its centre (1..12) and width
 *   Tilt           the slope across them, k^(2 Tilt - 1)
 *   Stride         a comb over the partials: 1 every one, 2 the odd ones, 3 every third ... (0.5 + 0.5 cos(2 pi
 *                  (k - 1) / stride))^2, continuous between
 *   Wave           each oscillator from a sine to a richer wave (its own 2nd and 3rd harmonics): the oscillators'
 *                  partials then overlap, and their phases decide whether they add or cancel
 *   Phase          the phase law across the bank, phi_k = pi D k^2: aligned (a sharp pulse) through Schroeder phase
 *                  (smooth, glassy) and on
 *   Spin           turns the phase pattern: oscillator k drifts by (k - 1) x a fraction of a hertz, so overlapping
 *                  partials beat slowly against each other (and against the other notes): a shimmer
 *   Cross          each oscillator's phase is modulated by the sounding oscillator below it: FM between neighbours,
 *                  whole-number ratios, so every sideband is a harmonic of the note
 *   Bloom          a note's loudness opens its upper partials: louder is brighter, per note, sample by sample
 *   Width          odd and even partials lean left and right
 *
 * The function is normalised to unit energy, so the controls change the colour and not the level. Nothing is above
 * 0.45 of the sample rate: an oscillator that would be is not played, and Wave's extra harmonics drop out first.
 * Integer oscillators (32-bit phase, int16 tables of 2048, no interpolation: the error is under -70 dB), summed in
 * int32 a note, then one float gain ramp a note.
 */
#define MANIFOLD_DSP_UNIT
#include "synth.h"
#include "mstring.h"

float g_sin_tab[OSC_N + 1] DSP_POOL;     /* sin (synth.h's fsin reads every 4th) */
#define T_SIN g_sin_tab
static float T_D1[OSC_N] DSP_POOL;       /* Wave's addition with room for a 3rd harmonic: 0.5 sin 2x + 0.33 sin 3x */
static float T_D2[OSC_N] DSP_POOL;
#define OSC_SH 20                           /* a 32-bit phase to a 4096-entry table */
#define TAIL_N 4096
static float T_T1[TAIL_N] DSP_POOL;      /* a bass note's partials 14..32, falling as 13/k (1/8 scale) */
static float T_T2[TAIL_N] DSP_POOL;      /* ... and 33..64 */       /* ... with room for a 2nd only: 0.5 sin 2x */

static float LOG2K[MAX_HARM + 1];          /* flog2(k): the bank's tilt, k^-p, without a log each time */
/* the slots of a note's partials: harmonics 1..13 (slots 0..12), then its undertones 1/2, 1/4, 1/8 (13..15). PM: each
   one's multiple of the note's phase, which runs at an eighth of its pitch (so the undertones are whole multiples
   too, and every partial keeps its phase to the note's, block after block); LOG2R: its octave, log2 of its ratio */
static const uint32_t PM[MAX_HARM] = {8, 16, 24, 32, 40, 48, 56, 64, 72, 80, 88, 96, 104, 4, 2, 1};
static float LOG2R[MAX_HARM];
static const float PR[MAX_HARM] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, .5f, .25f, .125f};
/* (1.0.14) Partials: each layer's oscillators on whole-number harmonics from a map (voices_map), not always 1..13: its
   multipliers (PM's), ratios (PR's), their log2, and the 7th's, 11th's and 13th's softening (1 for the rest; 0: a slot
   the map leaves empty) */
static float g_pr[NUM_LAYERS][MAX_HARM] DSP_POOL, g_lr[NUM_LAYERS][MAX_HARM] DSP_POOL;
static uint32_t g_pm[NUM_LAYERS][MAX_HARM] DSP_POOL;
static uint8_t g_st[NUM_LAYERS][NH] DSP_POOL;   /* (the harmonics from each slot to the next: Bloom's and Pluck's steps) */
/* the last inputs each layer's bank was worked out for (its levels, its phases): a tick whose controls did not move
   reuses them */
static float g_lv_key[NUM_LAYERS][6], g_ph_key[NUM_LAYERS], g_ph_t[NUM_LAYERS][MAX_HARM];
/* the oscillator cap's floor: a partial under it (of its note's level) is not played. It rises while a layer has more
   oscillators than the cap and falls back to -44 dB (6e-3, where it always was) when it has fewer: in a dense moment
   the quietest partials go first, faded over a knee (an octave of level above the floor), never whole notes */
#ifndef DR_OUT
#define DR_OUT    .5f         /* a drum hit's level at the layer's output, at full Level: its own, not the layer's
                                 (1.0.13: 1.1 put the drums 7-8 LU over the synth, they set the mix's loudness; .5: about 3) */
#endif
#ifndef FB_DRIVE
#define FB_DRIVE 4.f         /* FBAM drive: hardest hits approach a unit input */
#endif
#define OSC_FLOOR 8e-3f
#define FADE_MIN 1e-3f                   /* (1.0.9) a stopping oscillator under this (-60 dB of its note) just stops */
#define FADE_MAX 8                        /* (1.0.9) and at most this many go out over a block, a layer (the rest stop) */
#define OSC_CAP   64          /* oscillators a layer (detuned copies and tails count) */

/* (1.0.7) The oscillators. Each writes straight into the layer's left and right, its level ramped sample by sample
   (the partial's own level from the last block's to this one's, times the voice's level, duck and hits, times its
   place in the stereo field): no per-voice buffers and no mix pass after them, and no partial's level stepping once a
   block (a buzz at 689 Hz while Bloom, Pluck or a hit moved it). The plain ones (no Wave), the detuned copies, the
   undertones and partials 1-3 with Wave are exact: a recursion (x -= e y; y += e x, the "magic circle") started each
   block from the oscillator's own 32-bit phase, so nothing drifts; a 4096-entry table read at the nearest entry left
   a stepped sine about 60 dB down, the low notes' "bit-reduced" buzz. Partials 4-13 with Wave keep the table (their
   2nd and 3rd from one read): they carry about 1 % of that error. The bass tails read their tables between entries. */
#define TURN (1.f / 4294967296.f)
#ifndef WAVE_EXACT
#define WAVE_EXACT 1                                  /* (Wave on partials 1..this: exact; above it, the table) */
#endif
static float PS[NUM_LAYERS][MAX_NODES][19][3] DSP_POOL;   /* each exact oscillator's state and its e (16 partials, 3 copies) */
static float g_phop[NUM_LAYERS][MAX_HARM]; static uint32_t g_blk[NUM_LAYERS];   /* (Phase's offsets last block; blocks) */
static uint32_t PK[NUM_LAYERS][MAX_NODES][19] DSP_POOL;  /* (1.0.7) the step each one's e was worked out for: a block
                                                          at the same pitch takes e (and e/2) as they are */
/* (1.0.7) a note's Tone weights, kept until its pitch or Tone moves: 1 / (1 + r^4) each partial (and the two tails'),
   Wave's share at its 2nd and 3rd, and the register's level. Worked out again only when they change */
typedef struct { float f, ifc2, reg, ra, rb, tn[MAX_HARM], wr[MAX_HARM], tt[2]; uint8_t pk[MAX_HARM], fz[MAX_HARM]; } ToneC;   /* (1.0.9: fz,
                                                          each partial's fusion weight, x 255: note_keys; ra, rb: its level
                                                          by Weight, log2 of it = ra + Weight rb: reg_ab) */
/* (1.0.8) how much of the stereo each partial takes, by its own frequency (0..255): the bass stays in the middle. Under
   PAN_LO Hz none (the note's place and Width's spread both left out), over PAN_HI all of it as before, a smooth step
   between (on a log scale). With the note's pitch only, kept until it moves; in the flash (a new pitch only) */
#define PAN_LO 110.f
#define PAN_HI 330.f
DSP_INL float sstep(float u) { u = u < 0.f ? 0.f : u > 1.f ? 1.f : u; return u * u * (3.f - 2.f * u); }
/* (1.0.9) Fusion: a partial is heard as the note's colour when it shares a critical band of the ear with its neighbours
   (unresolved: a low note's upper partials, a few to an ERB), and as a tone of its own when it stands alone in one
   (resolved: a high note's partials, an ERB or more apart), most of all where the ear is keenest (2-6 kHz). There a
   partial over the 2nd is eased down, by up to 9 dB, as it is resolved and in that range; the octave by half that, the
   fundamental never. A low or middle note keeps its upper partials (fused: its character); a high note's that would
   pierce step back, its timbre carried by the ones under them. By the pitch alone: worked out with the note's place in
   the stereo, when its pitch moves (in the flash), kept as a byte a partial */
#define FUSE_CUT .645f                        /* (the most it takes: -9 dB) */
/* (1.0.13) fz also carries each partial's level by its frequency, so none of this costs a sample: worked out only when
   a note's pitch moves (or the EQ), kept in the same byte, at FZ_TOP for 255 (to +12 dB):
   - the depths: every partial under about 38 Hz rolled away (4th order): under 40 Hz the ear takes a note's pitch from
     its harmonics, not its fundamental, and on a big system the energy there is boom (room modes) and headroom the
     limiter pays for. What a low note's fundamental loses goes to its 2nd, 3rd and 4th harmonics (the "missing
     fundamental": the pitch is heard as deep, from them);
   - the undertones (Depth) only where they give weight: 45 to 160 Hz (4th order each side), not rumble under it nor,
     from a middle note, mud over it;
   - the master EQ (Setup, EQ: the device's, for the room): Low cut, Bass (a shelf about 100 Hz), Mud (a cut about
     280 Hz), Air (a shelf about 8 kHz). On the voices' partials, so the effects take it from them */
#define FZ_TOP 4.f
static VoiceEq g_eq DSP_POOL;                        /* (voices_eq; zeros: flat) */
static __attribute__((noinline)) void note_keys(float f, uint8_t *pk, uint8_t *fz, const float *PRl) {
    float lv[MAX_HARM];
    for (int j = 0; j < MAX_HARM; j++) {
        float fk = f * PRl[j], q = fk * (1.f / 38.f), q4 = q * q * q * q, g = q4 / (1.f + q4);   /* (the depths) */
        if (j >= NH) { float h = fk * (1.f / 45.f), h4 = h * h * h * h, m = fk * (1.f / 160.f), m4 = m * m * m * m;
                       g *= h4 / (1.f + h4) / (1.f + m4); }  /* (the undertones' window) */
        if (g_eq.fc > 0.f) { float c = fk / g_eq.fc, c4 = c * c * c * c; g *= c4 / (1.f + c4); }
        { float x = fk * (1.f / 100.f), x2 = x * x; g *= 1.f + g_eq.gb / (1.f + x2); }      /* (Bass: under 100 Hz) */
        { float d = fk * (1.f / 280.f) - 280.f / fk; g *= 1.f + g_eq.gm / (1.f + d * d); }  /* (Mud: about 280 Hz) */
        { float x = fk * (1.f / 8000.f), x2 = x * x; g *= 1.f + g_eq.ga * x2 / (1.f + x2); } /* (Air: over 8 kHz) */
        lv[j] = g;
    }
    {   float lost = 1.f - lv[0] * lv[0];             /* (the fundamental's energy lost to the depths: to its 2nd-4th) */
        if (lost > 0.f) { float a = 1.f + 1.5f * lost, b = 1.f + lost, c = 1.f + .5f * lost;
                          lv[1] *= a * frsqrt(a); lv[2] *= b * frsqrt(b); lv[3] *= c * frsqrt(c); } }
    for (int j = 0; j < MAX_HARM; j++) {
        float fk = f * PRl[j];
        float u = flog2(fk * (1.f / PAN_LO)) * (1.f / 1.5849625f);   /* (log2(PAN_HI / PAN_LO)) */
        pk[j] = (uint8_t)(sstep(u) * 255.f + .5f);
        float w = 1.f;
        if (j >= 1 && j < NH) {
            float erb = 24.7f * (4.37f * fk * .001f + 1.f), r = f / erb;             /* (its neighbours' spacing, in ERBs) */
            float res = sstep((r - .6f) * (1.f / .8f));                              /* (0 fused .. 1 resolved) */
            float keen = sstep(flog2(fk * (1.f / 800.f)) * (1.f / 1.3f)) * (1.f - sstep(flog2(fk * (1.f / 8000.f))));
            w = 1.f - FUSE_CUT * res * keen * (j == 1 ? .5f : 1.f);
        }
        { float z = w * lv[j] * (255.f / FZ_TOP); fz[j] = (uint8_t)(z > 255.f ? 255.f : z + .5f); }
    }
}
/* (1.0.9) Weight: a note's level by its pitch; 1.0.8's turn-down at 0 (1.5 dB an octave over 350 Hz), 9 dB an octave at
   1, and the notes under 120 Hz up to 9 dB more at 1 (a shelf over 1.2 octaves) */
static __attribute__((noinline)) void reg_ab(float f, float *ra, float *rb) {
    float o = flog2(f * (1.f / 350.f)), b = flog2(120.f / f) * (1.f / 1.2f);
    *ra = o > 0.f ? -.25f * o : 0.f;                          /* (1.0.8's) */
    *rb = (o > 0.f ? -.625f * o : 0.f) + .75f * (b < 0.f ? 0.f : b > 1.f ? 1.f : b);   /* (Weight's: to -4.5 dB an octave, +4.5 dB under
                                                                    120 Hz: 1.0.13, half 1.0.9's; at a big system's level the
                                                                    ear's equal-loudness curves are flatter: +9 dB was boom) */
}static ToneC TC[NUM_LAYERS][MAX_NODES] DSP_POOL;
static float g_wkey[NUM_LAYERS] = {-1.f, -1.f};          /* (1.0.9) the Weight the notes' levels are for */
/* (1.0.7) a note's weights, when its pitch or Tone moves (1.0.9: in the flash, with its fusion and Weight's terms) */
static __attribute__((noinline)) void tone_refresh(ToneC *tc, float f, float ifc2, float w) {
    int ix = (int)(tc - &TC[0][0]), l = ix / MAX_NODES;   /* (1.0.14: its layer's map, its note's fit) */
    const float *PRl = g_pr[l];
    if (tc->f != f) { reg_ab(f, &tc->ra, &tc->rb); tc->reg = fexp2(tc->ra + w * tc->rb); note_keys(f, tc->pk, tc->fz, PRl); }
    tc->f = f; tc->ifc2 = ifc2;
    for (int j = 0; j < MAX_HARM; j++) {
        float fk = f * PRl[j], r2 = fk * fk * ifc2;
        tc->tn[j] = (float)tc->fz[j] * (FZ_TOP / 255.f) / (1.f + r2); tc->wr[j] = (1.f + r2) / (1.f + 6.25f * r2);   /* (and its fusion;
                                                    1.0.13: Tone falls 12 dB an octave over its corner, not 24: the air
                                                    open, 2-5 kHz (the ear's keenest, where the fusion works) as before) */
    }
    for (int z = 0; z < 2; z++) { float mid = f * (z ? 46.f : 23.f), r2 = mid * mid * ifc2; tc->tt[z] = 1.f / (1.f + r2); }
}
#define PL_NEW -1e9f                          /* (test11) a level not yet set (a note starting: no ramp from it) */
#define PL_NEW_T -1e8f
static float PL[NUM_LAYERS][MAX_NODES][21] DSP_POOL;   /* each oscillator's level last block (slots: 16 partials, 3 copies,
                                                          2 tails): this block ramps from it; -1 a voice starting */
#ifdef OSC_SHADOW
double g_shL[SUB], g_shR[SUB]; long g_shn[4], g_shv, g_shc[4];   /* (and voice-samples; oscillator-blocks of each kind) */ float g_eb[NUM_LAYERS][2][SUB], g_xb[NUM_LAYERS][2][SUB];   /* (each layer: error, exact) */       /* (the host's check: each oscillator again, exactly, in double) */
static double sh_sin(uint32_t ph) { return __builtin_sin(6.283185307179586 * (double)ph * (1.0 / 4294967296.0)); }
static double sh_tail(uint32_t ph, int tl) { double x = (double)ph / 4294967296.0, a = 0; int k0 = tl ? 33 : 14, k1 = tl ? 64 : 32;
    for (int k = k0; k <= k1; k++) a += 13.0 / k * __builtin_sin(6.283185307179586 * k * x); return a; }
#define SH(t, y, a) do { g_shL[off0 + (t)] += (y) * (a) * gl; g_shR[off0 + (t)] += (y) * (a) * gr; } while (0)
#endif
/* sin and cos of r (radians, 0 .. pi/2): series, so a step coefficient is right to the float (a table's linear error
   would make a partial run a little fast or slow across a block) */
DSP_INL void sc_series(float r, float *sn, float *cs) {
    float r2 = r * r;
    *sn = r * (1.f - r2 * (1.f / 6.f) * (1.f - r2 * (1.f / 20.f) * (1.f - r2 * (1.f / 42.f) * (1.f - r2 * (1.f / 72.f)))));
    *cs = 1.f - r2 * .5f * (1.f - r2 * (1.f / 12.f) * (1.f - r2 * (1.f / 30.f) * (1.f - r2 * (1.f / 56.f) * (1.f - r2 * (1.f / 90.f)))));
}
/* an exact oscillator's coefficient e = 2 sin(w/2) for its step ik (and sin, cos of w/2, for Wave), and, when sync,
   its state from its own phase: x = sin(ph - w), y = -cos(ph - w/2), so the first step lands on ph. Else the state goes
   on from the block before (ps): a recursion keeps its phase to the float, and a resync now and then (a voice every 64
   blocks, staggered), at a start, when the partial comes back or when Phase moves it keeps it on the 32-bit phase */
DSP_RAM static __attribute__((noinline)) void mcf_seed(uint32_t ph, uint32_t ik, float *st, float *ps, uint32_t *pk, int sync) {
    float w = (float)ik * TURN, hs, hc;
    if (*pk == ik && ps[2] > 0.f) { st[2] = ps[2]; st[3] = .5f * ps[2]; st[4] = -1.f; }   /* (the same step: e as it was; cos only for Wave) */
    else { sc_series(3.14159265f * w, &hs, &hc); st[2] = 2.f * hs; st[3] = hs; st[4] = hc; *pk = ik; }
    /* (from its phase also when its pitch moved, its orbit another; or the table had it last: 1e9 there) */
    if (sync || st[2] != ps[2] || !(ps[1] < 100.f && ps[1] > -100.f)) {
        float p = (float)ph * TURN; st[0] = fsin(p - w); st[1] = -fsin(p - .5f * w + .25f);
    }
    else { st[0] = ps[0]; st[1] = ps[1]; }
    ps[2] = st[2];
}
DSP_INL float mcf_cos(const float *st, uint32_t ik) {   /* cos(w/2), for Wave: kept, or from the series */
    if (st[4] >= 0.f) return st[4];
    float hs, hc; sc_series(3.14159265f * (float)ik * TURN, &hs, &hc); return hc;
}
/* the loops: an oscillator's samples into L and R, its level a line from A0 by d1 a sample for the first n1, then
   from Am2 by d2 to n (a hit landing inside the block: its slope changes there); gl and gr its gains. One call a
   block, its arguments in one place (OSeg: fewer to pass, and the second line without a second call) */
typedef struct {
    float *L, *R, *DL, *DR; int n1, n;
    float A0, d1, Am2, d2, H0, hd1, Hm2, hd2, gl, gr;
#ifdef OSC_SHADOW
    uint32_t ph, ik; float c2, c3; int tl;
#endif
} OSeg;
#ifdef OSC_SHADOW
/* (the exact copy: the same level lines, each oscillator again in double) */
#define SHLOOP(expr) do { float gl = g->gl, gr = g->gr; const int off0 = 0; float aa = g->A0, dd = g->d1; uint32_t ph = g->ph, ik = g->ik; \
    for (int t = 0; t < g->n; t++) { if (t == g->n1) { aa = g->Am2; dd = g->d2; } aa += dd; SH(t, (expr), aa); ph += ik; } } while (0)
#endif
DSP_RAM static __attribute__((noinline)) void o_mcf(const OSeg *g, float *st) {
    float x = st[0], y = st[1], e = st[2], gl = g->gl, gr = g->gr, *L = g->L, *R = g->R;
    float a = g->A0, da = g->d1, ha = g->H0, hda = g->hd1;
    int t = 0, te = g->n1, n = g->n;
    for (;;) {
        for (; t < te; t++) {
            x -= e * y; y += e * x; a += da;
            float wave = x, v = wave * a; L[t] += v * gl; R[t] += v * gr;
            if (g->DL) {
                ha += hda;
                float h = wave * ha;
                g->DL[t] += h * gl; g->DR[t] += h * gr;
            }
        }
        if (te >= n) break;
        te = n; a = g->Am2; da = g->d2; ha = g->Hm2; hda = g->hd2;
    }
    st[0] = x; st[1] = y;
#ifdef OSC_SHADOW
    g_shc[0]++; g_shn[0] += n; SHLOOP(sh_sin(ph));
#endif
}
/* exact, with Wave: c2 sin 2t + c3 sin 3t = x (K1 x + K2 y + K0 + K3 x^2), x = sin t and y = -cos(t + w/2) the state */
DSP_RAM static __attribute__((noinline)) void o_mcfw1(float *L, float *R, float *DL, float *DR, int n, float *st, const float *K, float a, float da, float ha, float hda, float gl, float gr) {
    float x = st[0], y = st[1], e = st[2], K0 = K[0], K1 = K[1], K2 = K[2], K3 = K[3];
    for (int t = 0; t < n; t++) {
        x -= e * y; y += e * x; a += da;
        float wave = x * ((K3 * x + K1) * x + K2 * y + K0), v = wave * a;
        L[t] += v * gl; R[t] += v * gr;
        if (DL) { ha += hda; float h = wave * ha; DL[t] += h * gl; DR[t] += h * gr; }
    }
    st[0] = x; st[1] = y;
}
/* (its two lines as two calls: one loop over both kept a register spilled, 27 instructions a sample, not 24) */
DSP_INL void o_mcfw(const OSeg *g, float *st, const float *K) {
    o_mcfw1(g->L, g->R, g->DL, g->DR, g->n1, st, K, g->A0, g->d1, g->H0, g->hd1, g->gl, g->gr);
    if (g->n1 < g->n) o_mcfw1(g->L + g->n1, g->R + g->n1,
                              g->DL ? g->DL + g->n1 : 0, g->DR ? g->DR + g->n1 : 0,
                              g->n - g->n1, st, K, g->Am2, g->d2, g->Hm2, g->hd2, g->gl, g->gr);
#ifdef OSC_SHADOW
    g_shn[1] += g->n; g_shc[1]++; SHLOOP(sh_sin(ph) + g->c2 * sh_sin(2u * ph) + g->c3 * sh_sin(3u * ph));
#endif
}
/* the table, with Wave (partials 2-13) */
DSP_RAM static __attribute__((noinline)) void o_tabw(const OSeg *g, uint32_t ph, uint32_t ik, const float *T, const float *D, float w) {
    float gl = g->gl, gr = g->gr, *L = g->L, *R = g->R, *DL = g->DL, *DR = g->DR;
    float a = g->A0, da = g->d1, ha = g->H0, hda = g->hd1; int t = 0, te = g->n1, n = g->n;
#ifdef OSC_SHADOW
    g_shn[2] += n; g_shc[2]++; SHLOOP(sh_sin(ph) + g->c2 * sh_sin(2u * ph) + g->c3 * sh_sin(3u * ph));
#endif
    for (;;) {
        for (; t < te; t++) {
            uint32_t x = ph >> 20; a += da;
            float wave = T[x] + D[x] * w, v = wave * a;
            L[t] += v * gl; R[t] += v * gr;
            if (DL) { ha += hda; float h = wave * ha; DL[t] += h * gl; DR[t] += h * gr; }
            ph += ik;
        }
        if (te >= n) break;
        te = n; a = g->Am2; da = g->d2; ha = g->Hm2; hda = g->hd2;
    }
}
/* a bass tail: its table read between entries */
DSP_RAM static __attribute__((noinline)) void o_tail(const OSeg *g, uint32_t ph, uint32_t ik, const float *T) {
    float gl = g->gl, gr = g->gr, *L = g->L, *R = g->R, *DL = g->DL, *DR = g->DR;
    float a = g->A0, da = g->d1, ha = g->H0, hda = g->hd1; int t = 0, te = g->n1, n = g->n;
#ifdef OSC_SHADOW
    g_shn[3] += n; g_shc[3]++; SHLOOP(sh_tail(ph, g->tl));
#endif
    for (;;) {
        for (; t < te; t++) { uint32_t x = ph >> 20; float fr = (float)(ph & 0xFFFFFu) * (1.f / 1048576.f);
            a += da; float wave = T[x] + fr * (T[(x + 1) & 4095u] - T[x]), v = wave * a;
            L[t] += v * gl; R[t] += v * gr;
            if (DL) { ha += hda; float h = wave * ha; DL[t] += h * gl; DR[t] += h * gr; }
            ph += ik; }
        if (te >= n) break;
        te = n; a = g->Am2; da = g->d2; ha = g->Hm2; hda = g->hd2;
    }
}
static float g_thr[NUM_LAYERS] = {OSC_FLOOR, OSC_FLOOR};

void sin_tab_init(void) {
    for (int i = 0; i <= 1024; i++) T_SIN[4 * i] = sinf(TWO_PI * (float)i / 1024.f);
    for (int i = 0; i < OSC_N; i++) if (i & 3) T_SIN[i] = fsin((float)i / (float)OSC_N);
}

static void map_set(int l, const uint8_t *hk);   /* (1.0.14) */
void voices_init(void) {
    for (int k = 1; k <= MAX_HARM; k++) LOG2K[k] = flog2((float)k);
    for (int j = 0; j < MAX_HARM; j++) LOG2R[j] = flog2(PR[j]);
    {   static const uint8_t NAT[NH] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13};   /* (1.0.14: Natural until a build) */
        for (int l = 0; l < NUM_LAYERS; l++) map_set(l, NAT); }
    for (int l = 0; l < NUM_LAYERS; l++) { g_lv_key[l][0] = -1.f; g_ph_key[l] = -1.f; }
    for (int i = 0; i < OSC_N; i++) {
        float x = (float)i / (float)OSC_N;
        T_D1[i] = .5f * fsin(2.f * x - (float)(int)(2.f * x)) + .33f * fsin(3.f * x - (float)(int)(3.f * x));
        T_D2[i] = .5f * fsin(2.f * x - (float)(int)(2.f * x));
    }
    for (int i = 0; i < TAIL_N; i++) {
        float x = (float)i / (float)TAIL_N, a = 0.f, b = 0.f;
        for (int k = 14; k <= 64; k++) { float kx = (float)k * x, v = 13.f / (float)k * fsin(kx - (float)(int)kx); if (k <= 32) a += v; else b += v; }
        T_T1[i] = a; T_T2[i] = b;
    }
}

/* Odd/even on a bank's partials (a): out, blended toward a square's or the even series by how far o is from the middle.
   The target has the bank's own energy above the fundamental, at least 15 % of the note's; the fundamental is kept.
   (Inline: the render runs from RAM and calls nothing) */
DSP_INL void colour(const float *a, float o, float *am, const float *K) {   /* (1.0.14: K, the slots' harmonics) */
    float x = o < .5f ? 1.f - 2.f * o : 2.f * o - 1.f;
    for (int k = 0; k < MAX_HARM; k++) am[k] = a[k];
    if (x <= .02f) return;
    if (x > 1.f) x = 1.f;
    int sq = o < .5f;
    float ea = 0.f, et = 0.f, e1 = am[0] * am[0];
    for (int k = 2; k <= NH; k++) { float h = K[k - 1]; float t = h > .5f && (((int)h & 1) == sq) ? 1.f / h : 0.f; ea += am[k - 1] * am[k - 1]; et += t * t; }
    float want = ea > .15f * (e1 + ea) ? ea : .15f * (e1 + ea);
    if (want < 1e-12f) return;                            /* (a silent bank: nothing to colour, and no 0 x inf) */
    float sc = want / et; sc *= frsqrt(sc);
    for (int k = 2; k <= NH; k++) {               /* (the harmonics: the undertones keep their own) */
        float h = K[k - 1], t = h > .5f && (((int)h & 1) == sq) ? sc / h : 0.f;
        am[k - 1] += x * (t - am[k - 1]);
    }
}
/* (1.0.11: from RAM, with the rest of a hit, and one copy of colour for them and the layer's tick) */
#include "ctl_on.h"
DSP_CTL static __attribute__((noinline)) void colour_c(const float *a, float o, float *am, const float *K) { colour(a, o, am, K); }
DSP_CTL void hit_colour(const Synth *s, int l, float o, float *out) { colour_c(s->layer[l].amp, o, out, g_pr[l]); }
/* (1.0.6) Fixed drums: each drum's own spectrum on its note while its hit settles, after the 808's (its kick and toms
   round sine-like bodies, its snare two tones and a crack, its hats six square waves high-passed: all sizzle).
     Kick  Body:   the fundamental, its 2nd and 3rd falling away fast, and an undertone (the weight under it)
     Tom   Body:   a little more of the low partials
     Snare Crack:  the middle partials (3rd to 9th) over the fundamental
     Hat   Sizzle: its partials over 4.5 kHz flat (at least the 10th to the 13th), the 7th, 11th and 13th included
                   (the clash is the metal), the rest near gone
   Set as heard: Tone's slope (24 dB an octave over its corner) is undone here partial by partial, to 24 dB at most,
   and the whole is set to the energy the note's own bank has under Tone, so a hit is no louder for its profile.
   Odd/even still colours it. Worked out once a hit (1.0.14: in the flash again, for the RAM window; a hit
   waits for it a few microseconds) */
#include "ctl_off.h"
void hit_profile(const Synth *s, int d, int l, int node, float o, float *out) {
    float p[MAX_HARM], f = s->eng.node[node].freq * fexp2((float)(pint(s, LP(l, P_V1_REG)) - 1));
    float fc = 250.f * fexp2(6.f * pval(s, LP(l, P_V1_TONE))), ifc2 = 1.f / (fc * fc), e = 0.f, ea = 0.f;
    const float *am = s->layer[l].amp;
    for (int j = 0; j < MAX_HARM; j++) {
        float K = g_pr[l][j], v;
        if (j < NH && K < .5f) v = 0.f;                                          /* (1.0.14: a slot the map left empty) */
        else if (j >= NH) v = d == 0 ? (j == NH ? .35f : j == NH + 1 ? .12f : 0.f) : d == 3 ? (j == NH ? .15f : 0.f) : 0.f;
        else if (d == 0) v = fexp2(-1.6f * (K - 1.f));                         /* kick: 1, .33, .11 .. */
        else if (d == 3) v = fexp2(-1.0f * (K - 1.f));                         /* tom: 1, .5, .25 .. */
        else if (d == 1) v = K < 2.5f ? (K < 1.5f ? .5f : .75f) : K <= 9.5f ? 1.f / (1.f + .08f * (K - 3.f)) : .3f;   /* snare */
        else v = f * K >= 4500.f || K > 9.5f ? 1.f : .02f;                     /* hat: what is over 4.5 kHz (at least
                                                                                 the 10th to the 13th, a low note's) */
        p[j] = v;
    }
    DSP_FAR(colour_c)(p, o, out, g_pr[l]);
    for (int j = 0; j < MAX_HARM; j++) {                      /* (as heard: under Tone) */
        float fk = f * g_pr[l][j], r2 = fk * fk * ifc2, tn = 1.f / (1.f + r2);   /* (1.0.13: 12 dB an octave) */
        e += out[j] * out[j]; ea += am[j] * am[j] * tn * tn;
    }
    float sc = e > 1e-12f ? sqrtf(ea / e) : 0.f;
    for (int j = 0; j < MAX_HARM; j++) {
        float fk = f * g_pr[l][j], r2 = fk * fk * ifc2, un = 1.f + r2;
        out[j] *= sc * (un > 251.2f ? 251.2f : un);           /* (Tone undone, to 24 dB at most) */
    }
}
static void clarity_mask(Synth *s, int l, const float *key);   /* (1.0.14: in the flash: it runs when the notes move) */
static float pw(float x, float e) { return x <= 0.f ? 0.f : fexp2(e * flog2(x)); }

/* the bank's function itself: a bell over the partials (centre c, width w), a tilt k^te, a comb of stride st; unit
   energy over partials 1..kmax. The voices use it, and the drums (each drum a bank of its own) */
void bank_fn(float c, float w, float te, float st, int kmax, float *a) {
    float e = 0.f, ist = 1.f / st, iw = 1.f / w;
    for (int k = 1; k <= MAX_HARM; k++) {
        float K = (float)k, d = (K - c) * iw, z = (K - 1.f) * ist;
        float cb = .5f + .5f * fsin(z - (float)(int)z + .25f);
        float v = k > kmax ? 0.f : fexp2(-.72135f * d * d) * pw(K, te) * cb * cb;
        a[k - 1] = v; e += v * v;
    }
    if (e < 1e-8f) { a[0] = 1.f; e = 1.f; }               /* never an empty bank */
    e = frsqrt(e);
    for (int k = 0; k < MAX_HARM; k++) a[k] *= e;
}
/* A voice's spectrum. It falls with the partial number, as every warm source's does (k^-1.6 at Tilt 0; k^-1 in the
   middle, a saw's slope; k^-0.4 at 3/4 and on to k^-0.2 at 1 (1.0.9: further than 1.0.8's top: the notes' fusion,
   below, keeps it from piercing)), the fundamental always the strongest; Stride thins it to every n-th partial.
   The formant (1.0.9: both ways): a bell over the partials on a scale of octaves, centred anywhere from two octaves
   under the note (its undertones) to its 12th partial (Center), a lift of up to 9 dB or a cut of up to 18 dB (Band:
   cut under the middle, lift over it), 0.6 of an octave wide, never narrower: low down it fattens (the
   fundamental and the octaves under it lifted, the rest of the voice stepping back) or thins (the reverse); higher up
   it colours (nasal, brass, a vowel). Partials 7, 11 and 13 (no note of any scale but the series') held back a
   little (1.0.9: lighter; the fusion takes the rest). Under it, Depth: its undertones, an octave, two and three below
   (in tune: octaves of the note), at 1.2 D, 1.2 D^2, 1.2 D^3 of the fundamental. Then the whole at unit energy
   (a lift takes from the rest, a cut gives to it). 1.0.11: from RAM, with the layer's tick */
#include "ctl_on.h"
DSP_CTL static void bank_levels(const Synth *s, int l, float *a) {
    float tl = pval(s, LP(l, P_V1_TILT)), p = 1.6f - 1.2f * tl - (tl > .75f ? .8f * (tl - .75f) : 0.f);
    float ist = 1.f / (1.f + 3.f * pval(s, LP(l, P_V1_STRIDE)));
    int kmax = s->cap_harm < 4 ? 4 : s->cap_harm > MAX_HARM ? MAX_HARM : s->cap_harm;
    float lc = FORMANT_OCT(pval(s, LP(l, P_V1_CENTER))), fdb = FORMANT_DB(pval(s, LP(l, P_V1_BAND)));   /* (log2 of its centre; dB) */
    float fa = fdb * .16610f;                                     /* (dB to log2 of amplitude) */
    const float *PRl = g_pr[l], *LRl = g_lr[l];   /* (1.0.14: the layer's map) */
    for (int k = 1; k <= NH; k++) {
        float K = PRl[k - 1], z = (K - 1.f) * ist;
        float cb = .5f + .5f * fsin(z - (float)(int)z + .25f);
        float at = K < .5f ? 0.f : K == 7.f ? .55f : (K == 11.f || K == 13.f) ? .4f : 1.f;   /* (the 7th .55, the 11th and 13th .4) */
        a[k - 1] = k > kmax ? 0.f : fexp2(-p * LRl[k - 1]) * cb * cb * at;
    }
    {   float D = pval(s, P_V1_DEPTH + l), u = 1.2f * a[0];
        a[13] = u * D; a[14] = u * D * D; a[15] = u * D * D * D; }
    if (fdb != 0.f) for (int j = 0; j < MAX_HARM; j++) {        /* the formant: over every partial, the undertones too */
        float d = (LRl[j] - lc) * (1.f / .6f);
        a[j] *= fexp2(fa * fexp2(-.72135f * d * d));
    }
    float e = 0.f; for (int k = 0; k < MAX_HARM; k++) e += a[k] * a[k];
    e = frsqrt(e > 1e-8f ? e : 1e-8f);
    for (int k = 0; k < MAX_HARM; k++) a[k] *= e;
}
static __attribute__((noinline)) void bank_phases(const Synth *s, int l, float *p) {
    float D = pval(s, LP(l, P_V1_PHASE)) * .125f;            /* Schroeder phase at Phase = 1/2 */
    for (int k = 0; k < MAX_HARM; k++) {
        float K = g_pr[l][k], x = k < NH ? .5f * D * K * K : 0.f;   /* (the undertones: in phase with the note; 1.0.14: the
                                                                     map's harmonic, so Schroeder's law holds) */
        p[k] = x - floorf(x);
    }
}
#include "ctl_off.h"

/* (1.0.13) the master EQ from the Synth's settings (dB), and every note's levels worked out again (note_keys) */
void voices_eq(const Synth *s) {
    static const float CUT[5] = {0.f, 25.f, 30.f, 40.f, 60.f};
    g_eq.fc = CUT[s->eq_cut < 5 ? s->eq_cut : 0];
    g_eq.gb = fexp2((float)s->eq_bass * .16610f) - 1.f;
    g_eq.gm = fexp2(-(float)s->eq_mud * .16610f) - 1.f;
    g_eq.ga = fexp2((float)s->eq_air * .16610f) - 1.f;
    for (int l = 0; l < NUM_LAYERS; l++) for (int i = 0; i < MAX_NODES; i++) TC[l][i].f = -1.f;
}

/* (1.0.14) Partials: which whole-number harmonics a layer's thirteen oscillators play.
     Natural  1 .. 13, the series (and the two tails over it, on low notes)
     Genus    the harmonics that land on the scale seen from its ding: k, brought into the octave, is one of its notes.
              Every note carries the scale's own shape (Major: 1 2 3 4 5 6 8 9 10 12 15 16 18; no 7th, 11th, 13th), up
              to the 24th (Minor pentatonic: 1 2 3 4 6 8 12 16 24, the rest silent)
     Wide     1 2 3 4 5 6 8 10 12 16 18 20 24: up to four and a half octaves over the note, only 5-limit harmonics, the top
              ones close together (a band the ear hears as brightness; spread apart, each would stand out as a whistle)
   Worked out at a rebuild (the scale, its rotation, the notes or Partials changed: Partials is structural, its change
   under the rebuild's duck); the render reads the multipliers, the bank its levels. (test9: In key, each degree its own
   partials, gone: notes of one scale with a timbre each, 5 partials to 13) */
static void map_set(int l, const uint8_t *hk) {
    for (int j = 0; j < NH; j++) {
        int k = hk[j];
        g_pr[l][j] = (float)k; g_lr[l][j] = k ? flog2((float)k) : 0.f; g_pm[l][j] = k ? 8u * (uint32_t)k : 8u;
    }
    for (int j = NH; j < MAX_HARM; j++) { g_pr[l][j] = PR[j]; g_lr[l][j] = LOG2R[j]; g_pm[l][j] = PM[j]; }
    for (int j = 0; j < NH; j++) { int a = hk[j], b = j + 1 < NH ? hk[j + 1] : 0; g_st[l][j] = (uint8_t)(b > a ? b - a : 1); }   /* (the
                                                                     harmonics to the next slot: Bloom and Pluck fall by
                                                                     the harmonic, not by the slot) */
}
static void rat_red(uint32_t *a, uint32_t *b) {             /* a/b into [1, 2), lowest terms */
    uint32_t x = *a, y = *b, t; while (y) { t = x % y; x = y; y = t; } *a /= x; *b /= x;
    while (*a >= 2u * *b) { if (!(*a & 1u)) *a >>= 1; else *b <<= 1; }
    while (*a < *b) { if (!(*b & 1u)) *b >>= 1; else *a <<= 1; }
}
/* k times degree d's ratio, against the scale: 2 a note of it, 0 out */
static uint32_t g_snum[MAX_DEGREES] DSP_POOL, g_sden[MAX_DEGREES] DSP_POOL;   /* (the scale's notes, reduced: voices_map, once) */
static int map_fit(const Scale *sc, uint32_t num, uint32_t den, int k) {
    uint32_t a = num * (uint32_t)k, b = den; rat_red(&a, &b);
    for (int i = 0; i < sc->n && i < MAX_DEGREES; i++) if (g_snum[i] == a && g_sden[i] == b) return 2;
    return 0;
}
static void voices_map(Synth *s, int l) {
    static const uint8_t NAT[NH] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13};
    static const uint8_t WIDE[NH] = {1, 2, 3, 4, 5, 6, 8, 10, 12, 16, 18, 20, 24};   /* (test6: the top in a band, not lone
                                                                     partials far apart: alone, one stands out as a whistle) */
    const Scale *sc = &s->scale;
    int ser = pint(s, P_V1_SERIES + l), n = 0;
    uint8_t hk[NH];
    if (ser == SER_WIDE) memcpy(hk, WIDE, NH);
    else if (ser == 0 || sc->n < 1 || sc->series) memcpy(hk, NAT, NH);   /* (a series scale: all its harmonics are its own) */
    else {
        for (int i = 0; i < sc->n && i < MAX_DEGREES; i++) {
            g_snum[i] = (uint32_t)sc->num[i]; g_sden[i] = (uint32_t)sc->den[i]; rat_red(&g_snum[i], &g_sden[i]);
        }
        for (int k = 1; k <= 24 && n < NH; k++) if (map_fit(sc, 1, 1, k) == 2) hk[n++] = (uint8_t)k;   /* (test9: to the 24th,
                                                                     as Wide: a scale with no third (2s and 3s only) went
                                                                     on to the 32nd, 48th, 64th, lone partials that whistle) */
        for (int j = n; j < NH; j++) hk[j] = 0;              /* (fewer than thirteen: the rest stay silent) */
    }
    map_set(l, hk);
    for (int i = 0; i < MAX_NODES; i++) TC[l][i].f = -1.f;  /* (every note's levels again) */
}

void voices_build(Synth *s) {
    for (int l = 0; l < NUM_LAYERS; l++) {
        voices_map(s, l);                                    /* (1.0.14) its partials */
        g_lv_key[l][0] = -1.f; g_ph_key[l] = -1.f;
        Layer *L = &s->layer[l];
        DSP_FAR(bank_levels)(s, l, L->amp_t);
        memcpy(L->amp, L->amp_t, sizeof L->amp);
        memcpy(L->amc, L->amp, sizeof L->amc);
        {   /* Clarity's mask, now (a rebuild must not leave a block without partials) */
            Engine *e = &s->eng; int N = e->n_nodes < MAX_NODES ? e->n_nodes : MAX_NODES;
            float k[4] = {pval(s, P_V1_CLARITY + l), DSP_FAR(dsp_exp2)((float)(pint(s, LP(l, P_V1_REG)) - 1)), (float)N,
                          N > 0 ? e->node[0].freq + 7.f * e->node[N - 1].freq : 0.f};
            DSP_FAR(clarity_mask)(s, l, k);
        }
        DSP_FAR(bank_phases)(s, l, L->pho);
    }
}

/* Clarity: a hard limit on how many partials, of all the layer's notes, each octave may hold (octaves from 20 Hz:
   20-40, 40-80, ...: 1, 2, 3, 5, 8, 13, ... at full Clarity, 16 times that at none: no limit). Every note's
   fundamental plays; then, from the lowest note up, each note's undertones and harmonics (the nearest first) take what
   room is left. A note's place in it does not depend on whether it sounds (so nothing comes and goes as notes do):
   the low notes have the low octaves, the chord above does not crowd under them. Nothing under 20 Hz is ever played.
   Worked out when the notes, the register or Clarity change; the render reads a bit a partial */
#include "ctl_on.h"
static void clarity_mask(Synth *s, int l, const float *key) {
    static const uint8_t ORD[MAX_HARM - 1] = {13, 1, 14, 2, 3, 15, 4, 5, 6, 7, 8, 9, 10, 11, 12};   /* (slots by nearness) */
    static const float BASE[11] = {1.f, 2.f, 2.f, 3.5f, 6.f, 13.f, 21.f, 34.f, 55.f, 89.f, 144.f};   /* (1.0.13: 80-640 Hz
                                     tighter: there one of the ear's critical bands holds several semitones, so partials
                                     crowding it beat and mask each other: mud) */
    Layer *L = &s->layer[l]; Engine *e = &s->eng;
    int N = e->n_nodes < MAX_NODES ? e->n_nodes : MAX_NODES;
    float cl = key[0], oct = key[1];
    for (int i = 0; i < 4; i++) L->mkey[i] = key[i];
    float m = 1.f + 15.f * (1.f - cl) * (1.f - cl);
    int cnt[11] = {0}, NG = e->n_gen < N ? e->n_gen : N;
    for (int ps = 0; ps < 2; ps++) {   /* (1.0.12) the generators' notes, then the keys' own with the room left (theirs
                                          never take the patch's) */
    int i0 = ps ? NG : 0, i1 = ps ? N : NG;
    for (int i = i0; i < i1; i++) {
        float f = e->node[i].freq * oct; L->pmask[i] = 0;
        if (f >= 20.f && f < .45f * SR) {
            int o = 0; for (float b = 40.f; f >= b && o < 10; b *= 2.f) o++;
            L->pmask[i] = 1; cnt[o]++;
        }
    }
    for (int i = i0; i < i1; i++) {
        float f = e->node[i].freq * oct;
        for (int q = 0; q < MAX_HARM - 1; q++) {
            int j = ORD[q]; float fj = f * g_pr[l][j];
            if (fj < 20.f || fj >= .45f * SR) continue;
            int o = 0; for (float b = 40.f; fj >= b && o < 10; b *= 2.f) o++;   /* (its octave from 20 Hz) */
            if (cl > .001f && (float)cnt[o] >= BASE[o] * m) continue;
            L->pmask[i] |= (uint16_t)(1u << j); cnt[o]++;
        }
    }
    }
    for (int i = N; i < MAX_NODES; i++) L->pmask[i] = 0;
}
/* (1.0.7: in the flash, with the bank's functions: once a tick a layer, and the oscillators needed the RAM; 1.0.11:
   back in RAM, out of the cache the screen shares) */
DSP_CTL void voices_tick(Synth *s, int l) {
    Layer *L = &s->layer[l];
    float key[6] = {pval(s, LP(l, P_V1_CENTER)), pval(s, LP(l, P_V1_BAND)), pval(s, LP(l, P_V1_TILT)), pval(s, LP(l, P_V1_STRIDE)), (float)s->cap_harm, pval(s, P_V1_DEPTH + l)};
    float *lk = g_lv_key[l];
    if (key[0] != lk[0] || key[1] != lk[1] || key[2] != lk[2] || key[3] != lk[3] || key[4] != lk[4] || key[5] != lk[5]) {
        bank_levels(s, l, L->amp_t);
        for (int i = 0; i < 6; i++) lk[i] = key[i];
    }
    {   /* Clarity's mask: again only when what it depends on moved */
        Engine *e = &s->eng; int N = e->n_nodes < MAX_NODES ? e->n_nodes : MAX_NODES;
        float k[4] = {pval(s, P_V1_CLARITY + l), fexp2((float)(pint(s, LP(l, P_V1_REG)) - 1)), (float)N,
                      N > 0 ? e->node[0].freq + 7.f * e->node[N - 1].freq : 0.f};
        if (k[0] != L->mkey[0] || k[1] != L->mkey[1] || k[2] != L->mkey[2] || k[3] != L->mkey[3]) DSP_FAR(clarity_mask)(s, l, k);
    }
    float *tgt = g_ph_t[l];
    if (pval(s, LP(l, P_V1_PHASE)) != g_ph_key[l]) { DSP_FAR(bank_phases)(s, l, tgt); g_ph_key[l] = pval(s, LP(l, P_V1_PHASE)); }
    for (int k = 0; k < MAX_HARM; k++) {
        L->amp[k] += (L->amp_t[k] - L->amp[k]) * .12f;      /* glide: 12 ms */
        float d = tgt[k] - L->pho[k]; d -= floorf(d + .5f);  /* the short way round, a little a tick: no jumps */
        d = fclamp(d, -.012f, .012f);
        L->pho[k] += d; L->pho[k] -= floorf(L->pho[k]);
    }
    colour_c(L->amp, pval(s, P_V1_ODDEVEN + l), L->amc, g_pr[l]);    /* the layer's Odd/even, once a tick (the notes take it) */
    {   float w = pval(s, P_V1_WEIGHT + l);                   /* (1.0.9) Weight moved: the notes' levels again (a pitch's own: */
        if (w != g_wkey[l]) {                                 /*  the render, when it moves) */
            for (int i = 0; i < MAX_NODES; i++) if (TC[l][i].f > 0.f) TC[l][i].reg = fexp2(TC[l][i].ra + w * TC[l][i].rb);
            g_wkey[l] = w;
        }
    }
}
#include "ctl_off.h"

/* (the RAM code has little room: the render's short set-up loops stay loops, the oscillators are what is unrolled) */
#if defined(__clang__)
#define NOUNROLL _Pragma("clang loop unroll(disable) vectorize(disable)")
#else
#define NOUNROLL
#endif
/* Pluck's rate (1/T, per partial step, per second) for an amount: T from 1.5 s down to 25 ms; 0 off */
DSP_INL float pluck_rate(float p) { return p > .01f ? (1.f / 1.5f) * fexp2(6.f * p) : 0.f; }

/* FBAM: sample-by-sample feedback amplitude modulation on the snare/hat hit bus. */
DSP_RAM static __attribute__((noinline, minsize)) void o_fbam(float *fb, float *fy, float G, float b,
                                                               float *Lo, float *Ro, float *HL, float *HR, int n) {
    float iG = 1.f / (G * (1.f + .2f * b * b));
    for (int c = 0; c < 2; c++) {
        float *x = fb + c * SUB, *o = c ? Ro : Lo, *h = c ? HR : HL, y = fy[c];
        for (int t = 0; t < n; t++) {
            float u = G * x[t];
            u = u > 1.f ? 1.f : u < -1.f ? -1.f : u;
            y = u * (1.f + b * y);
            x[t] = 0.f;
            float v = y * iG;
            o[t] += v;
            if (h) h[t] += v;          /* the processed contribution belongs in the Drum stem */
        }
        fy[c] = y;
    }
}

/* Split a shared voice into the FBAM share, the other dry drum share, and the layer remainder.
   hs0/hs1 are the snare/hat share; ht0/ht1 are all drum hits on the voice. */
DSP_RAM static __attribute__((noinline, minsize)) void o_fbsplit(float *V,
        float hs0, float k0, float hs1, float k1, float ht0, float ht1, int a,
        float *Lo, float *Ro, float *bL, float *bR, float *hL, float *hR, int n) {
    float r0 = k0 > 1e-9f ? hs0 / k0 : 0.f, r1 = k1 > 1e-9f ? hs1 / k1 : 0.f;
    float t0 = k0 > 1e-9f ? ht0 / k0 : 0.f, t1 = k1 > 1e-9f ? ht1 / k1 : 0.f;
    r0 = r0 > 1.f ? 1.f : r0 < 0.f ? 0.f : r0;
    r1 = r1 > 1.f ? 1.f : r1 < 0.f ? 0.f : r1;
    t0 = t0 > 1.f ? 1.f : t0 < r0 ? r0 : t0;
    t1 = t1 > 1.f ? 1.f : t1 < r1 ? r1 : t1;
    float dr = n > a ? (r1 - r0) / (float)(n - a) : 0.f;
    float dt = n > a ? (t1 - t0) / (float)(n - a) : 0.f;
    float r = r0, total = t0;
    for (int t = 0; t < n; t++) {
        if (t >= a) { r += dr; total += dt; }
        float xl = V[t], xr = V[SUB + t];
        bL[t] += r * xl; bR[t] += r * xr;
        if (hL) {
            float dry_hit = total - r;
            if (dry_hit < 0.f) dry_hit = 0.f;
            hL[t] += dry_hit * xl; hR[t] += dry_hit * xr;
        }
        Lo[t] += xl - r * xl; Ro[t] += xr - r * xr;
    }
    for (int t = 0; t < 2 * SUB; t++) V[t] = 0.f;
}

DSP_RAM void layer_render(Synth *s, int l, float *Lo, float *Ro, int n) {
#ifdef OSC_SHADOW
    for (int t = 0; t < n; t++) g_shL[t] = g_shR[t] = 0.;
    float L0_[SUB], R0_[SUB]; for (int t = 0; t < n; t++) { L0_[t] = Lo[t]; R0_[t] = Ro[t]; }
#endif
    Layer *L = &s->layer[l]; GenSt *g = &L->g; Engine *e = &s->eng;
    const float *PRl = g_pr[l], *LRl = g_lr[l]; const uint32_t *PMl = g_pm[l]; const uint8_t *STl = g_st[l];   /* (1.0.14: the layer's partials) */
    int N = e->n_nodes < MAX_NODES ? e->n_nodes : MAX_NODES;   /* (1.0.12: the keys' own notes too; g->n is the
                                                                    generators', and gen_harmony keeps every a past N at 0) */
    float oct = fexp2((float)(pint(s, LP(l, P_V1_REG)) - 1));
    float width = pval(s, LP(l, P_V1_WIDTH)), bloom = pval(s, LP(l, P_V1_BLOOM));
    float wave = pval(s, LP(l, P_V1_WAVE)), tone = pval(s, LP(l, P_V1_TONE)), det = pval(s, LP(l, P_V1_SPIN));
    /* the voice's colour (1.0.5). Odd/even: the partials above the fundamental blended toward a square's (odd, 1/k:
       hollow, a clarinet's) under the middle, toward the even ones' (1/k: octaves, nasal, organ-like) over it; at the
       ends, all the way. The blend's target has the bank's own energy above the fundamental, and at least 15 % of the
       note's (a near-sine still takes the colour); the fundamental is left as it is. Pluck: a partial k fades as
       exp(-(k - 1) t / T) after the note's level last rose, T from 1.5 s down to 25 ms: the top goes first, as a
       plucked or struck string's does (and a drum hit on it strikes it again) */
    /* (1.0.9) under 0, Bow: the partials above the fundamental come in after the note starts and leave as it falls,
       following its level against its peak (squared), slowed by a glide of 25 ms to 1.5 s (more Bow: slower); held,
       they stay. A layer's glide worked out once a block; a note's, a few multiplies */
    float plk = pval(s, P_V1_PLUCK + l);
    if ((s->base[P_V1_PLUCK + l] >= .5f) != (plk >= 0.f)) plk = 0.f;   /* (a knob or a route moves it toward off, never across:
                                                                   a Pluck does not turn into a Bow, nor off into one) */
    float bw = plk < 0.f ? -plk : 0.f; if (plk < 0.f) plk = 0.f;
    float kb = bw > 0.f ? 1.f - fexp2(-(float)n * (1.f / SR) / (1.5f * fexp2(-6.f * (1.f - bw))) * 1.4427f) : 0.f;
    /* the drums' hits on this layer (drums.c: a slot each, and one fading out): which voices they ride */
    const DrumHit *hs[2 * NUM_DRUMS]; int nh = 0;
    for (int d = 0; d < NUM_DRUMS; d++) {
        const DrumV *dv = &s->dr.v[d];
        if (dv->cur.layer == l && (dv->cur.h0 > 0.f || dv->cur.h1 > 0.f)) hs[nh++] = &dv->cur;
        if (dv->old.layer == l && (dv->old.h0 > 0.f || dv->old.h1 > 0.f)) hs[nh++] = &dv->old;
    }
    float dk0 = s->dr.dk0, dk1 = s->dr.dk1;                          /* the kick's duck on the voices' own level */
    const float wn0 = frsqrt(1.f + .359f * wave * wave);              /* Wave adds energy: taken back */
    /* the voice cap, as a crossfade: the loudest nodes up to the cap fade in, the rest fade out over 8 ms; a node is
       rendered while its fade is above zero. Nothing is cut */
    int cap = l == 0 ? s->cap_nodes : s->cap_pad_voices;
    if (cap < 3) cap = 3; if (cap > MAX_VOICES) cap = MAX_VOICES;
    uint8_t in[MAX_NODES]; NOUNROLL for (int i = 0; i < MAX_NODES; i++) in[i] = 0;   /* (no memset: this runs from RAM and calls nothing in the flash) */
    int cand = 0;                                                    /* (the usual case: no more are sounding than the cap: all of them) */
    float hl[MAX_NODES]; NOUNROLL for (int i = 0; i < MAX_NODES; i++) hl[i] = 0.f;   /* a voice's hits: it comes first */
    for (int h = 0; h < nh; h++) if (hs[h]->node < N) hl[hs[h]->node] += 4.f * (hs[h]->h0 > hs[h]->h1 ? hs[h]->h0 : hs[h]->h1);
    float lvs[MAX_NODES];
    for (int i = 0; i < N; i++) { float lv = (g->a[i] > L->vs[i].a ? g->a[i] : L->vs[i].a) + hl[i]; lvs[i] = lv; if (lv > 1e-4f) { in[i] = 1; cand++; } }
    if (cand > cap) {   /* (more than the cap: the loudest cap of them, in one pass; a tie to the lower node, as before) */
        int top[MAX_VOICES], nt = 0;
        for (int i = 0; i < N; i++) {
            in[i] = 0; float lv = lvs[i]; if (!(lv > 1e-4f)) continue;
            if (nt == cap && !(lv > lvs[top[nt - 1]])) continue;
            int p = nt < cap ? nt++ : nt - 1;
            while (p > 0 && lv > lvs[top[p - 1]]) { top[p] = top[p - 1]; p--; }
            top[p] = i;
        }
        for (int c = 0; c < nt; c++) in[top[c]] = 1;
    }
    float gstep = (float)n / (SR * .008f), inv_n = 1.f / (float)n, lg = L->level_g;
    /* The oscillators are floating point throughout: 32-bit table reads and FPU multiplies. (They were 16-bit table
       reads beside integer multiplies, the pattern fm1-base's bsp/docs/CPU.md reports as leaving a register a bit off
       on this chip; in an accumulator that is a click.) */
    /* (1.0.9) Phase moving: a partial does not jump to its new phase (a click a block); it gets there across the block,
       a little faster or slower for those 64 samples */
    uint32_t phm = 0; int32_t dph[MAX_HARM];
    NOUNROLL for (int j = 0; j < MAX_HARM; j++) if (L->pho[j] != g_phop[l][j]) {
        phm |= 1u << j; dph[j] = (int32_t)((uint32_t)(L->pho[j] * 4294967296.f) - (uint32_t)(g_phop[l][j] * 4294967296.f));
        g_phop[l][j] = L->pho[j];
    }
    uint32_t blk = g_blk[l]++;
    int nv = 0, nosc = 0, nf = 0;
    const int capo = OSC_CAP, hard = capo + capo / 8;   /* (every oscillator counts against it: copies and tails too) */
    float thr = g_thr[l];
    float kw = thr > 2.f * OSC_FLOOR ? 1.f : (thr - OSC_FLOOR) * (1.f / OSC_FLOOR);   /* (the knee deepens as the floor rises) */
    float fc = 250.f * fexp2(6.f * tone), ifc2 = 1.f / (fc * fc);   /* (Tone's corner: the layer's, worked out once) */
    /* (test12) a struck body (Percussion, gen.c rh_tick): each note's strike restarts its partials together (one
       impulse into the body: they start in phase, the phase law aside on this layer), and each partial is a
       resonance of the body from then: its level times e^(-a t), a its damping (below: test13), t since the strike:
       a band a / pi wide round its tuned frequency, the exact signal of a struck resonance of that width (no copies,
       no noise: one oscillator a partial). Low Q: a few cycles each over 400 Hz, too few for a pitch; high Q: a ring. And the
       drum that struck it excites its own region of the partials: R(f) = .3 + .7 / (1 + (f/fc - fc/f)^2 / w^2), fc
       the kick's 70 Hz, the snare's 1.5 kHz, the hat's 7 kHz, the tom's 180 Hz (5: the stream's, or none: all) */
    static const float RG_FC[5] = {70.f, 1500.f, 7000.f, 180.f, 1.f}, RG_IW[5] = {1.f, .44f, .69f, .69f, 0.f};
    static const float RG_IC[5] = {1.f / 70.f, 1.f / 1500.f, 1.f / 7000.f, 1.f / 180.f, 1.f};
    int sbody = g->func == GEN_PERC; float sbQ = g->rt.q > 1.f ? g->rt.q : 1.f;
    /* FBAM is active only on Percussion layers; the two buses are independent. */
    float fbb[2] = {sbody ? .9f * pval(s, P_SN_FBAM) : 0.f, sbody ? .9f * pval(s, P_HH_FBAM) : 0.f};
#ifdef OSC_SHADOW
    fbb[0] = fbb[1] = 0.f;
#endif
    float *VS = s->fbv[l];
    int fon[2] = {0, 0};
    /* (test13) the damping: sigma0 + pi f^2 / (Q 400 Hz) a second, not pi f / Q: losses grow with the square of the
       frequency (a membrane's, a string's: sigma0 + sigma2 f^2), so at 400 Hz as a constant Q, under it a ring that
       holds (the kick's body: 50 Hz at Q 2.6 rings some 80 ms, not 16), over it a snap (the snare's wires, the hat: under
       a millisecond). sigma0 = 1 / (0.08 Q): the lowest body's longest ring, 0.2 s at a thud, seconds by Q 40 */
    float sbq = sbody ? 3.14159265f * 1.442695f / (sbQ * (g->rt.fb > 50.f ? g->rt.fb : 400.f)) : 0.f, sb0 = sbody ? 1.442695f / (.08f * sbQ) : 0.f;   /* (test14:
                                                                     the crossover is Body, Percussion's Rate) */
    float sipr[MAX_HARM];                                  /* (test12: 1 / each slot's multiple: the regions without a division) */
    if (sbody) { phm = 0; for (int j = 0; j < MAX_HARM; j++) sipr[j] = PRl[j] > .01f ? 1.f / PRl[j] : 0.f; }
    float sbg = sbody ? fclamp(fexp2(.12f * flog2(60.f / (g->rt.q > 1.f ? g->rt.q : 1.f))), 1.f, 1.6f) : 1.f;   /* (a short resonance
                                                                     holds less energy: low Q about as loud, +3.4 dB at Q 2; test13:
                                                                     half test12's, the body ringing longer now) */
    for (int i = 0; i < N; i++) {
        VoiceSt *v = &L->vs[i]; Node *nd = &e->node[i];
        float g0 = v->gv, g1 = in[i] ? fclamp(g0 + gstep, 0.f, 1.f) : fclamp(g0 - gstep, 0.f, 1.f);
        v->gv = g1;
        float a0 = v->a, a1 = g->a[i];
        v->a = a1;
        float f = nd->freq * oct;
        /* the hits on this voice: their level at the tick's start and end (reached from the sample the newest lands
           on), and their character, each in proportion to the hits' share of the voice's level */
        float H0 = 0.f, H1 = 0.f, tilt = 0.f, snap = 0.f, oe = 0.f, hpl = -1.f, om = 0.f;
        float fbm = 0.f, S0 = 0.f, S1 = 0.f; int off = 0, bd = -1;
        if (hl[i] > 0.f) {
            float hw = 0.f;
            for (int h = 0; h < nh; h++) if (hs[h]->node == i) {
                const DrumHit *x = hs[h]; float m = .5f * (x->h0 + x->h1);
                H0 += x->h0; H1 += x->h1; hw += m;
                tilt += m * x->w * x->tilt; snap += m * x->w * x->snap;
                oe += m * x->w * x->oe;
                { float q = m * x->w * (x->oe < 0.f ? -x->oe : x->oe); if (q > om) { om = q; v->hd = (int8_t)x->d; } }   /* (its strongest push) */
                if (x->pl > hpl && x->h1 > 0.f) hpl = x->pl;   /* (a hit still sounding: its Pluck) */
                if (x->off > off) off = x->off;
                if ((x->d == 1 || x->d == 2) && fbb[x->d - 1] > 0.f) {
                    S0 += x->h0; S1 += x->h1;
                    if (m > fbm) { fbm = m; bd = x->d; }
                }
            }
            float sh = hw > 1e-9f ? 1.f / hw : 0.f;           /* the hits' own character (their mean), not their share of */
            tilt *= sh; snap *= sh; oe *= sh;     /* the note's level. Timbre only: the pitch is never touched */
        }
        if (((g0 <= 0.f && g1 <= 0.f) || (a0 < 1e-6f && a1 < 1e-6f)) && H0 < 1e-6f && H1 < 1e-6f) { v->on = 0; g->rt.sfr[i] = 0; continue; }   /* (test12:
                                                                     silent, struck or not: a start starts it anyway) */
        if (f > .45f * SR) { v->on = 0; continue; }
        if (!v->on) { v->ph = 0; v->ph2 = (uint32_t)i * 0x9E3779B9u; v->on = 1; v->age = 0.f; v->pk = 0.f; v->hp = 0.f; v->hq = 0.f; v->pq = 1.f - .999f * bw; v->oe = 0.f; v->hd = -1; for (int z = 0; z < 21; z++) PL[l][i][z] = PL_NEW; }   /* a note starting: its oscillators from the phase law */
        float plv = plk, bt = 1.f;
        {   /* Pluck's clock: back to 0 while the note's level (and its hits) rises past where it was. A drum's Pluck
               holds on the note after its hit: until the note rises by itself, or, 2 s without a plucking hit, let go
               over a second (the partials come back slowly, never in a step) */
            float lv = a1 * g1 + H1, dt = (float)n * (1.f / SR);
            int rise = lv > v->pk * 1.05f + 1e-4f;
            if (rise) v->age = 0.f; else v->age += dt;
            v->pk = lv > v->pk ? lv : v->pk * (1.f - dt * (bw > 0.f ? .25f : 2.f));   /* (let down over ~0.5 s; Bow: 4 s, its
                                                                 measure of how far the note has fallen) */
            if (hpl > 0.f) { if (rise || hpl > v->hp) v->hp = hpl; v->hq = 0.f; }
            else {
                v->hq += dt;
                if (rise && H1 <= 0.f) v->hp = 0.f;
                else if (v->hq > 2.f && v->hp > 0.f) { v->hp -= dt; if (v->hp < 0.f) v->hp = 0.f; }
            }
            if (v->hp > plv) plv = v->hp;
            if (bw > 0.f) { float r = v->pk > 1e-6f ? lv / v->pk : 1.f; if (r > 1.f) r = 1.f; bt = 1.f - bw * (1.f - r * r); }   /* (Bow) */
        }
        /* a hit's Odd/even: this note's own colour, pushed (else the layer's, worked out once) */
        /* (both glide toward where they are going, about 4 ms: a partial's level is set once a block, and a step of
           the whole spectrum at a hit's start would be a click) */
        v->oe += .35f * (oe - v->oe);
        /* (the layer's colour is worked out once a tick, voices_tick; a note a hit pushes, here) */
        float vam[MAX_HARM]; const float *av = L->amc;
        if ((v->oe > .02f || v->oe < -.02f) && v->hd >= 0) {     /* toward its drum's colour (drums.c), by its share */
            const float *ha = s->dr.oa[v->hd]; float of = s->dr.of[v->hd], t = of != 0.f ? fclamp(v->oe / of, 0.f, 1.f) : 0.f;
            NOUNROLL for (int j = 0; j < MAX_HARM; j++) vam[j] = L->amc[j] + t * (ha[j] - L->amc[j]);
            av = vam;
        }
        nv++;
#ifdef OSC_SHADOW
        g_shv += n;
#endif
        uint32_t inc8 = (uint32_t)(f * (4294967296.f / (8.f * SR))), inc = inc8 * 8u, ph8 = v->ph;   /* (an eighth of its pitch) */
        uint16_t pmk = L->pmask[i];
        /* Detune: the note's first three partials are doubled by a copy a few cents away (up to 14, each note its own
           amount and side), so every note beats slowly against itself and across the stereo field: the movement a
           single phase-locked oscillator cannot have. At 0 there is no copy. */
        int dup = det > .02f;
        float cents = 14.f * det * det * (.6f + .8f * (float)((i * 7) % 5) * .25f) * ((i & 1) ? 1.f : -1.f);
        uint32_t inc2 = (uint32_t)(f * (1.f + cents * 5.7779e-4f) * (4294967296.f / SR));
        /* Bloom: quieter is darker, each partial step down by exp(-0.25 Bloom (1 - loudness)) */
        float lb = a0 > a1 ? a0 : a1; if (H1 > lb) lb = H1;
        float br = fclamp(lb * 1.6f, 0.f, 1.f), dm = fexp2(-.36f * bloom * (1.f - br)), bm = 1.f;
        float pl_r = pluck_rate(plv);
        float pq = pl_r > 0.f ? fexp2(-pl_r * v->age * 1.4427f) : bt, pm = 1.f;   /* Pluck: each partial step this much lower */
        if (pq < 1e-3f) pq = 1e-3f;
        if (pl_r <= 0.f && bw > 0.f) pq = v->pq + kb * (pq - v->pq);   /* (Bow: its glide, both ways) */
        else if (pq > v->pq) pq = v->pq + .35f * (pq - v->pq);    /* (opening: a glide; closing is slow already) */
        v->pq = pq;
        float wq = wave, wnorm = wn0;
        if (snap > 0.f) { wq = fclamp(wave + snap, 0.f, 2.5f); wnorm = frsqrt(1.f + .359f * wq * wq); }   /* and its Snap: a push on Wave, past its top */
        /* Tone: where the note's partials stop, in Hz (250 Hz to 16 kHz), falling 24 dB an octave above it. Not a
           filter: each oscillator's level is set by its own frequency, so nothing rings and nothing is smeared; a high
           note under a low Tone is just its fundamental, then nothing. Higher notes are quieter (Weight: 1.5 dB an
           octave over 350 Hz at its least, 6 at its most, and the low notes up then): the ear is keener there. Each
           partial's fusion (note_keys) under it. */
        ToneC *tc = &TC[l][i];
        if (tc->f != f || tc->ifc2 != ifc2) DSP_FAR(tone_refresh)(tc, f, ifc2, pval(s, P_V1_WEIGHT + l));   /* (a new pitch or
                                                                 Tone: its weights again, in the flash) */
        float reg = tc->reg;
        /* (1.0.9) the floor is the note's own, before Weight's lift: Weight moves levels, not how many oscillators play
           (the lift only for the layer's level staging to take back: past it, partials no one hears) */
        const float thn = reg > 1.f ? thr * reg : thr, tfl = reg > 1.f ? 4e-3f * reg : 4e-3f;
        /* Nothing low is cut: a note's partials reach down to its undertones (Depth), and only Clarity's mask and the
           20 Hz floor (in the mask) keep them out */
        /* a hit's Bright (a tilt per octave, settling: drums.c): a weight for each partial, then all of them together at
           the note's energy as it was (brighter, not louder: at most +-12 dB) */
        /* Bright up tilts toward the harmonics; Bright down (Dark) toward the undertones, and brings them in (up to the
           fundamental's level an octave down, half two down, a quarter three) even where Depth has none: a hit that
           starts low and settles up to the note, the kick's and the tom's fall without a pitch sweep. Both at the
           note's energy (the partials that play: Clarity's mask), and the fundamental never more than 6 dB down: the
           crack stays, the note does not turn into its top (or its bottom) */
        float wk[MAX_HARM], ab[MAX_HARM]; int wo = tilt != 0.f; const float *ap = av;
        if (wo) {
            float e0 = 0.f, e1 = 0.f, b = 1.f, dk = tilt < 0.f ? -2.f * tilt * av[0] : 0.f;
            NOUNROLL for (int j = 0; j < MAX_HARM; j++) {
                float tn = (j < NH ? b : 1.f) * tc->tn[j];
                ab[j] = av[j] + (j >= NH ? dk * (float)(8 >> (j - NH)) * .125f : 0.f);   /* (1, 1/2, 1/4 of it) */
                float w = fexp2(tilt * LRl[j]);
                wk[j] = w;
                if (pmk & (1u << j)) { float a = av[j] * tn, a2 = ab[j] * tn; e0 += a * a; e1 += a2 * a2 * w * w; }
                if (j < NH) b *= dm;
            }
            float nr = e1 > 1e-12f ? e0 / e1 : 1.f; if (nr > 16.f) nr = 16.f; if (nr < 1.f / 16.f) nr = 1.f / 16.f;
            nr *= frsqrt(nr);                             /* (its root: no call into the flash) */
            float w0 = wk[0] * nr, cap = w0 < .5f ? .5f / (1.f - w0) : 1.f;   /* (the fundamental: at most -6 dB) */
            NOUNROLL for (int k = 0; k < MAX_HARM; k++) wk[k] = 1.f + cap * (wk[k] * nr - 1.f);
            ap = ab;
        }
        /* the voice's place, level and hits, worked out before its oscillators now (they take them in their own level) */
        float pn = fclamp(.5f + (nd->x - .5f) * width * .9f, 0.f, 1.f);   /* place on the surface, by Width */
        float gl = fsin(.25f + pn * .25f) * lg * wnorm, gr = fsin(pn * .25f) * lg * wnorm;
        const float gc = .70710678f * lg * wnorm, dgl = gl - gc, dgr = gr - gc;   /* (the middle; a low partial's place nearer it) */
        /* the voice's own level, under the kick's duck; the hits' on top (not ducked), from the sample they land. Its
           value before the first sample (K0), at the sample before the newest hit lands (Km) and at the last (K1): a
           straight line between them, so an oscillator's level is too (a hit inside the block: two lines) */
        float amp0 = a0 * g0 * dk0, amp1 = a1 * g1 * dk1, da = (amp1 - amp0) * inv_n;
        float hsc = lg > 1e-6f ? DR_OUT / lg : 0.f;                  /* (the hits' own gain: not the layer's level staging) */
        float hv0 = hl[i] > 0.f ? H0 * hsc : 0.f, hv1 = hl[i] > 0.f && off < n ? H1 * hsc : hv0;
        int n1 = hl[i] > 0.f && off > 0 && off < n ? off : n;     /* (the first line's length) */
        float K0 = amp0 + hv0, K1 = amp1 + hv1;
        float Km = n1 < n ? amp0 + da * (float)n1 + hv0 : K1;   /* (one line: it ends at K1, a hit's rise from the block's start included) */
        float i1 = 1.f / (float)n1, i2 = n1 < n ? 1.f / (float)(n - n1) : 0.f;
        /* A hit in the final 15 samples defers oscillator-level changes to the next block. */
        int late = n1 < n && n - n1 < 16;
        /* the stereo: side = 0.6 Width (odd - even) + 0.8 Width (+-1) on the detuned copies; partials 2 and 3 their own
           (on a detuned note their side is not taken down with their share of the level, so it is 1/0.8125 of their
           mid's). Each oscillator's left gain is gl (1 + side), its right gr (1 - side) */
        float swo = .6f * width, w23 = dup ? swo * (1.f / .8125f) : swo, wd = !dup ? 0.f : (i & 1) ? .8f * width : -.8f * width;
        float *pl = PL[l][i];
        int sdr = 5; float sage = 0.f, sif = 0.f;
        if (sbody) {
            sdr = g->rt.sdr[i]; sage = g->rt.sag[i]; sif = f > 1.f ? 1.f / f : 0.f;
            if (g->rt.sfr[i]) {                               /* (test12) struck: from here its Q's fall (sage) */
                g->rt.sfr[i] = 0;                             /* (test16: a note still ringing, struck again, keeps its
                                                                     phase and its level ramps from where the ring had fallen
                                                                     to: the strike adds to the ring, as on a drum's head. Cut
                                                                     (test14) or restarted out of step with its oscillators
                                                                     (test15), it clicked. A note from silence starts its
                                                                     partials together, as any note does) */
            }
        }
        /* (while a hit sounds on the note, or its own level rises fast, the partials take this block's levels at once,
           as they always did: the drums' bite is partly that step, block to block (ramped, a snare lost about 7 dB above
           1.6 kHz), and an attack's crack comes with it. Elsewhere they ramp: no steps in a note's Bloom, Pluck or
           colour as it moves) */
        int jump = !sbody && hl[i] <= 0.f && amp1 > 1.25f * amp0 + 1e-6f;   /* A drum hit ramps too: no level step on the note it rides. */
        int vsync = ((blk + (uint32_t)i * 7u) & 63u) == 0u;   /* (this voice's resync, a block in 64) */
        /* A Percussion note struck by snare/hat is wholly drum; a shared voice is split by hit share. */
        int whole = sdr < 3 && sdr > 0 && fbb[sdr - 1] > 0.f && sage < 3.f && K0 + K1 > 2e-3f;
        int split = !whole && bd > 0 && S0 + S1 > 2e-3f;
        int hit_split = whole || split;
        /* an oscillator's level line: from its last level pa (times K0) to its new one ai (times K1), through Km at n1 */
        /* (a hit landing inside the block: the old levels up to the sample it lands on, its own from there, so a
           hit's colour comes with it and not before; else the levels move across the block) */
        OSeg sg; sg.L = Lo; sg.R = Ro;
        sg.DL = s->stem_render ? s->hit_l[l] : 0;
        sg.DR = s->stem_render ? s->hit_r[l] : 0;
        sg.n1 = n1; sg.n = n;
        if (whole) { sg.L = s->fbus[l][sdr - 1][0]; sg.R = s->fbus[l][sdr - 1][1]; fon[sdr - 1] = 1; }
        if (split) { sg.L = VS; sg.R = VS + SUB; }
        #define LEVELS(pa_, ai_) do { float A0 = (pa_) * K0, Am = n1 < n ? (pa_) * Km : (ai_) * K1, A1 = (ai_) * K1; \
                                      float H0 = 0.f, Hm = 0.f, H1 = 0.f; \
                                      if (s->stem_render) { H0 = hit_split ? 0.f : (pa_) * hv0; Hm = hit_split ? 0.f : (ai_) * hv0; H1 = hit_split ? 0.f : (ai_) * hv1; } \
                                      sg.A0 = A0; sg.d1 = (Am - A0) * i1; sg.d2 = (A1 - (ai_) * Km) * i2; sg.Am2 = (ai_) * Km; \
                                      sg.H0 = H0; sg.hd1 = ((n1 < n ? H0 : H1) - H0) * i1; sg.Hm2 = Hm; sg.hd2 = (H1 - Hm) * i2; } while (0)
        /* each partial: a harmonic (slots 0..12: Bloom and Pluck step down along them) or an undertone (13..15: they
           keep their level, and are the last to go; no Wave on them, its 3rd would be out of tune) */
        for (int j = 0; j < MAX_HARM; j++) {
            int hm = j < NH;
            float sb = hm ? bm * pm : 1.f;
            if (hm) for (int q = STl[j]; q > 0; q--) { bm *= dm; pm *= pq; }   /* (1.0.14: by the harmonic) */
            int on = (int)((pmk >> j) & 1u), fade = 0;        /* (Clarity's mask, and the 20 Hz floor) */
            float fk = f * PRl[j], ak = 0.f;
            if (on) { ak = ap[j] * sb * reg * tc->tn[j]; if (wo) ak *= wk[j];
                      if (sdr < 5) { float x = (fk * fk * sbq + sb0) * sage;   /* (test12) the body's Q, the drum's region */
                                     if (x >= 20.f) ak = 0.f;           /* (gone: under -120 dB) */
                                     else { float rq = 1.f;
                                            if (sdr < 4) { float c = RG_FC[sdr], d = (fk * RG_IC[sdr] - c * sif * sipr[j]) * RG_IW[sdr]; rq = .3f + .7f / (1.f + d * d); }
                                            ak *= sbg * rq * fexp2(-x); } } }
            if (!on || ak < thn || (nosc >= hard && j > 0)) {   /* (under -42 dB of the note, or the cap's floor; or a burst past the cap) */
                /* (1.0.9) an oscillator that was sounding goes out over this block, not in a step (a click: Tone, Shape,
                   Spin, a note crowding the cap). A few a block, past the cap: one block each */
                if (pl[j] > PL_NEW_T && (pl[j] < 0.f ? -pl[j] : pl[j]) > FADE_MIN && !jump && nf < FADE_MAX) { fade = 1; nf++; ak = 0.f; }
                else { pl[j] = 0.f; if (j < 3) pl[16 + j] = 0.f; continue; }
            } else nosc++;
            float ai = ak;
            if (!fade && kw > 0.f && ak < 2.f * thn) ai *= 1.f - kw * (1.f - (ak - thn) / thn);   /* the cap's knee */
            int k = (int)(PMl[j] >> 3);                    /* (1.0.14: its harmonic, from the map; 0 an undertone) */
            float sd = !hm || k == 1 ? 0.f : k == 2 ? -w23 : k == 3 ? w23 : (k & 1) ? swo : -swo;   /* (undertones: the centre) */
            float kp = (float)tc->pk[j] * (1.f / 255.f);  /* (its share of the stereo, by its frequency) */
            float glp = gc + dgl * kp, grp = gc + dgr * kp; sd *= kp;
            float glk = glp * (1.f + sd), grk = grp * (1.f - sd);
            uint32_t ph = ph8 * PMl[j] + (sbody ? 0u : (uint32_t)(L->pho[j] * 4294967296.f)), ik = inc8 * PMl[j];   /* (a struck
                                                                     body: in phase, the phase law aside) */
            if ((phm >> j) & 1u) { ph -= (uint32_t)dph[j]; ik += (uint32_t)(int32_t)((float)dph[j] * inv_n); }   /* (from where it was) */
            const float *D = !hm ? 0 : 3.f * fk < .45f * SR ? T_D1 : 2.f * fk < .45f * SR ? T_D2 : 0;
            /* Wave's 2nd and 3rd of this partial sit at 2 and 3 times its frequency: under Tone there, not here (taken
               at 2.5 times: their middle). Before, they kept this partial's level and climbed over Tone's slope by an
               octave and a half: the top end hot whatever Tone said */
            float w = D ? wq * tc->wr[j] : 0.f;
            int cp = !fade && dup && j < 3 && nosc < hard;   /* (its detuned copy: under the cap) */
            int cf = !cp && j < 3 && pl[16 + j] > PL_NEW_T && (pl[16 + j] < 0.f ? -pl[16 + j] : pl[16 + j]) > FADE_MIN && !jump && nf < FADE_MAX;   /* (or going out: Spin to 0, the cap) */
            if (cp) ai *= .8125f;                      /* (shared with its detuned copy: the pair at the same power) */
            float pa_ = pl[j], pa = pa_ > PL_NEW_T && !jump ? pa_ : ai;
            if (late) ai = pa;
            pl[j] = ai;   /* (PL_NEW: a note starting: its level at
                                                                     once, its oscillator seeded) */
            LEVELS(pa, ai); sg.gl = glk; sg.gr = grk;
#ifdef OSC_SHADOW
            sg.ph = ph; sg.ik = ik; sg.c2 = .5f * w; sg.c3 = D == T_D1 ? .33f * w : 0.f;
#endif
            if (w == 0.f || k <= WAVE_EXACT) {                /* exact: plain, or Wave on the lowest partials */
                float st[5]; mcf_seed(ph, ik, st, PS[l][i][j], &PK[l][i][j], vsync || pa_ <= 0.f || ((phm >> j) & 1u));
                if (w == 0.f) o_mcf(&sg, st);
                else {
                    float c2 = .5f * w, c3 = D == T_D1 ? .33f * w : 0.f, icw = 1.f / mcf_cos(st, ik);
                    float Kw[4] = {1.f + 3.f * c3, 2.f * c2 * st[3] * icw, -2.f * c2 * icw, -4.f * c3};
                    o_mcfw(&sg, st, Kw);
                }
                PS[l][i][j][0] = st[0]; PS[l][i][j][1] = st[1];
            } else {                                          /* the table, with Wave's 2nd and 3rd (partials 2-13) */
                PS[l][i][j][1] = 1e9f;                        /* (back on the recursion: from its phase) */
                o_tabw(&sg, ph, ik, T_SIN, D, w);
            }
            if (cp || cf) {                                   /* the detuned copy of the first three partials (exact) */
                if (cp) nosc++; else nf++;
                float ad = cp ? ai * .625f : 0.f, pd_ = pl[16 + j], pd = pd_ > PL_NEW_T && !jump ? pd_ : ad;
                if (late) ad = pd;
                pl[16 + j] = ad;
                uint32_t q = v->ph2 * (uint32_t)k, iq = inc2 * (uint32_t)k;
                float st[5]; mcf_seed(q, iq, st, PS[l][i][16 + j], &PK[l][i][16 + j], vsync || pd_ <= 0.f);
                LEVELS(pd, ad); sg.gl = glp * (1.f + wd * kp); sg.gr = grp * (1.f - wd * kp);
#ifdef OSC_SHADOW
                sg.ph = q; sg.ik = iq;
#endif
                o_mcf(&sg, st);
                PS[l][i][16 + j][0] = st[0]; PS[l][i][16 + j][1] = st[1];
            } else if (j < 3) pl[16 + j] = 0.f;
        }
        /* a low note has more than thirteen harmonics in the audible range: the rest (14..32, and 33..64) come from one
           table each, continuing at the 13th's level and a saw's slope, under Tone like the others (at their middle) */
        for (int tl = 0, stop = 0; tl < 2; tl++) {
            float top = f * (tl ? 64.f : 32.f);
            float ak = av[NH - 1] * pm * reg * tc->tt[tl];
            if (sdr < 5) { float ft = f * (tl ? 48.f : 20.f), x = (ft * ft * sbq + sb0) * sage, rq = 1.f;   /* (test12: the tails too) */
                           if (sdr < 4) { float c = RG_FC[sdr], d = (ft * RG_IC[sdr] - c * sif * (tl ? 1.f / 48.f : 1.f / 20.f)) * RG_IW[sdr]; rq = .3f + .7f / (1.f + d * d); }
                           ak *= x < 20.f ? sbg * rq * fexp2(-x) : 0.f; }
            if (stop || top > .45f * SR || ak < tfl || !(pmk & (1u << (NH - 1))) || nosc >= hard || PMl[NH - 1] != 104u) {   /* (1.0.14: Natural's only) */
                stop = 1;                                     /* (and the second with it; a sounding one goes out) */
                if (top <= .45f * SR && pl[19 + tl] > FADE_MIN && !jump && nf < FADE_MAX) { nf++; ak = 0.f; }
                else { pl[19 + tl] = 0.f; continue; }
            } else nosc++;
            float ai = ak, pa = pl[19 + tl] >= 0.f && !jump ? pl[19 + tl] : ai;
            if (late) ai = pa;
            pl[19 + tl] = ai;
            LEVELS(pa, ai); sg.gl = gl; sg.gr = gr;
#ifdef OSC_SHADOW
            sg.ph = ph8 * 8u; sg.ik = inc; sg.tl = tl;
#endif
            o_tail(&sg, ph8 * 8u, inc, tl ? T_T2 : T_T1);
        }
        #undef LEVELS
        v->ph2 += inc2 * (uint32_t)n;
        v->ph = ph8 + inc8 * (uint32_t)n;
        if (split) {
            o_fbsplit(VS, S0 * hsc, K0, (off < n ? S1 : S0) * hsc, K1,
                      H0 * hsc, (off < n ? H1 : H0) * hsc, n1 < n ? n1 : 0,
                      Lo, Ro, s->fbus[l][bd - 1][0], s->fbus[l][bd - 1][1],
                      s->stem_render ? s->hit_l[l] : 0,
                      s->stem_render ? s->hit_r[l] : 0, n);
            fon[bd - 1] = 1;
        }
    }
    for (int b = 0; b < 2; b++) {
        if (fon[b]) o_fbam(&s->fbus[l][b][0][0], s->fby[l][b], FB_DRIVE * (1.f / DR_OUT), fbb[b],
                           Lo, Ro, s->stem_render ? s->hit_l[l] : 0,
                           s->stem_render ? s->hit_r[l] : 0, n);
        else s->fby[l][b][0] = s->fby[l][b][1] = 0.f;
    }
    /* Stage 1: independent snare/hat noise, mixed into the ordinary layer output.
       This is deliberately independent of stem_render and does not allocate voices. */
    for (int k = 0; k < 2; k++) {
        DrumNoise *dn = &s->dr.noise[k];
        if (dn->layer != l) continue;
        /* Amount zero disables the generator entirely, not just its output level. */
        if (!dn->amount) { dn->env = 0.f; dn->pending = 0; continue; }
        if (s->drum_midi) { dn->env = 0.f; dn->pending = 0; continue; }
        int fire = -1;
        if (dn->pending) {
            if ((int)dn->off < n) {
                fire = (int)dn->off;
                dn->pending = 0;
            } else {
                dn->off = (uint8_t)(dn->off - n);
            }
        }
        if (dn->env <= 1e-6f && fire < 0) continue;
        if (!dn->rng) dn->rng = 0x9e3779b9u ^ (uint32_t)(k + 1) * 0x85ebca6bu;
        uint32_t rng = dn->rng;
        float env = dn->env, lp = dn->lp;
        /* The compact controls are mapped once per block, not in the sample loop. */
        float dn_norm = (float)dn->decay * (1.f / 255.f);
        float duration = (k == 0 ? .030f : .015f) * fexp2(4.0589f * dn_norm);
        float decay = fexp2((-5.77f / (duration * SR)) * 1.44269504f);
        float alpha = .10f + (float)dn->tone * .0034901961f;
        /* Follow the existing Snare (P_D2_LEVEL) / Hat (P_D3_LEVEL) level knob. */
        float drum_level = pval(s, DP(k + 1, P_D1_LEVEL));
        float amount = (float)dn->amount * (k == 0 ? .00171875f : .00125f) * drum_level;
        for (int t = 0; t < n; t++) {
            if (t == fire && env < dn->vel) env = dn->vel;
            if (env > 1e-6f) {
                rng ^= rng << 13;
                rng ^= rng >> 17;
                rng ^= rng << 5;
                float white = (float)(rng >> 8) * (1.f / 8388607.5f) - 1.f;
                lp += alpha * (white - lp);
                float sample = lp * env * amount;
                Lo[t] += sample;
                Ro[t] += sample;
                /* The same dry noise is removed from the layer stem and added to Drum L/R. */
                if (s->stem_render) {
                    s->hit_l[l][t] += sample;
                    s->hit_r[l][t] += sample;
                }
                env *= decay;
            }
        }
        dn->rng = rng;
        dn->env = env;
        dn->lp = lp;
    }
#ifdef OSC_SHADOW
    for (int t = 0; t < n; t++) { g_eb[l][0][t] = (float)((Lo[t] - L0_[t]) - g_shL[t]); g_eb[l][1][t] = (float)((Ro[t] - R0_[t]) - g_shR[t]);
                                   g_xb[l][0][t] = (float)g_shL[t]; g_xb[l][1][t] = (float)g_shR[t]; }
#endif
    if (nosc > capo) { thr *= 1.3f; if (thr > .1f) thr = .1f; }
    else if (thr > OSC_FLOOR && nosc < capo - capo / 8) { thr *= .92f; if (thr < OSC_FLOOR) thr = OSC_FLOOR; }
    g_thr[l] = thr;
    L->n_voices = nv; L->n_osc = nosc + nf;           /* (the fades too: they cost the same) */
}

/* (1.0.14) a layer's map: the screen draws it under Partials */
const float *voices_map_pr(int l) { return g_pr[l]; }

/* Preserved branch helper: layer l's waveform (the bank's function as it stands, sines)
   at phase ph, for a pitch f: the drums' Synth kit. */
DSP_RAM float layer_wave(const Synth *s, int l, float ph, float f) {
    const float *a = s->layer[l].amp;
    float c2 = 2.f * fsin(ph + .25f), s0 = 0.f, s1 = fsin(ph), y = a[0] * s1;
    NOUNROLL for (int k = 2; k <= NH && (float)k * f < .45f * SR; k++) { float s2 = c2 * s1 - s0; s0 = s1; s1 = s2; y += a[k - 1] * s2; }
    return y;
}
