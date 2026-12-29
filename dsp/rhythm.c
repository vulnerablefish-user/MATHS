/*
 * The rhythm. There is no meter, no grid and no stored pattern: only functions of time.
 *
 * The stream.   R(x) = sum_k w_k b(k x - p_k),  x in bars,  b(z) = exp(5 (cos 2 pi z - 1))  (period 1, peak 1 at 0)
 *   k:  1 2 4          always (the bar, its half, its beat)
 *       8 16 32        the twos    \  Threes crossfades the two families (both at the middle: 3 against 4);
 *       3 6 12 24 18   the threes  /  Fine opens the faster ones in turn
 *       4, phase p     the off-beat: Swing turns its phase from 1/2 (straight) through 2/3 (triplet swing) to 3/4
 *                      (hard), and as it comes in the straight 8 16 32 give way to 12 and 24 underneath
 *   Turn shifts the threes (and 18) in time against the twos, by up to a third of a bar: any rotation is a rhythm.
 *
 * An event is a peak of R above the threshold: its time (found between control ticks by a parabola through three
 * values, so it lands on the sample) and its strength (how far over, 0..1). Density is the threshold. Motion lets a
 * generator's point move it. The events carry no instrument.
 *
 * Form (long patterns without bars or fills): slower functions, cos 2 pi (x / q - p), move the threshold (q = 4, 16,
 * 64, 3), the sixteenths' weight (8), the three-feel (5), the selector (2, 16) and the tom (7). With all of them the
 * whole only repeats after 6,720 bars, yet neighbouring bars stay alike because the stream under them never changes.
 *
 * Which drum (the second layer):
 *   Select   a selector function, cos 2 pi (r x - p) at r = 1/2 .. 3 a bar, is read at each event. Each drum scores
 *            1 - 1.6 |strength - its own| (Place: the kick wants the strongest events, the hat the weakest), plus the
 *            selector for the kick, minus it for the snare (so they answer each other), plus its Density, minus
 *            Feedback x how lately it played. The best score plays; the hat also plays under the others. The very
 *            strongest events (where every function peaks together) are always the kick's: the anchor.
 *   Count    the hat on every event, the kick every n-th, the snare every 2n-th (between two kicks), the tom on the
 *            strong ones left; the count starts again at each event of full strength, so the kick keeps its anchor.
 * A drum set to follow a layer is outside this: it fires from that layer's point (drums.c).
 *
 * Patterns (1.0.5): a drum may play a line from the trained library (patterns.c) instead of taking part in the
 * choice above. Its steps are the metre's 16ths, bent by Swing (at the 8ths or the 16ths: within each pair the second
 * moves from 1/2 of the pair to 2/3 .. 3/4), so they lie where the stream's own pulses are and move with them. A step
 * sounds if the stream without swing is strong enough there: R0 >= Th / 2 (a ghost step: R0 >= Th), so Density thins
 * a pattern from its weakest steps (16ths first, the downbeat last). Rotate delays the line by steps, Length loops it
 * over its first n steps (against the bar: polymeter), Fills put a busier neighbour (the library is ordered sparse to
 * busy) on the second half of a phrase's last bar, Ghosts let the patterned drums also take the linear layer's events,
 * quietly. Every hit of a tick, the patterns' and the linear layer's, is collected first: a drum that plays mutes its
 * target's hits on the same tick (kick, snare, tom, hat in that order of precedence), or the linear layer's.
 *
 * Lock (the other engine): four phase oscillators, one a drum, each a little off a whole-number rate (kick 2, snare 2
 * half a cycle round, hat 8, tom 3 a bar). Pull couples each to its exact rate, d(theta) = r (1 + detune) + Pull r
 * sin 2 pi (r x - theta): above its detune it locks, below it slips and drifts and catches again; every hit also
 * nudges the others toward their own next hit. Hits are loudest in step.
 */
#define MANIFOLD_DSP_UNIT
#include "synth.h"
#include "hat_open_patterns.h"
#include "mstring.h"
#include "../song_phrase.h"

typedef char song_phrase_count_must_match[(NUM_PHRASES == SONG_PHRASE_COUNT) ? 1 : -1];

static const uint8_t RH_K[RH_NH] = {1, 2, 4, 8, 16, 32, 3, 6, 12, 24, 18, 4};
/* Linear pulse fractions: weighted by their occurrence in the eligible pattern corpus. */
#define NPD 17
static const uint8_t PD_K[NPD] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 12, 14, 16, 18, 20, 24, 32};
static const uint16_t PD_W[NPD] = {111, 91, 8, 194, 4, 6, 6, 308, 6, 4, 7, 1, 241, 1, 2, 0, 10};
/* (1.0.14) the phrases: their length and each bar's kind (0 A, 1 A', 2 B, 3 C) */
static const uint8_t PH_T[NUM_PHRASES][4] = {{0}, {0, 2}, {0, 1, 2}, {0, 1, 0, 2}, {0, 2, 0, 2}, {0, 1, 2, 0}, {0, 2, 0, 3}};
static const char *const PH_N[NUM_PHRASES] = {"1 bar", "2: AB", "3: AAB", "4: AAAB", "4: ABAB", "4: AABA", "4: ABAC"};
const char *phrase_name(int p) { return p >= 0 && p < NUM_PHRASES ? PH_N[p] : "?"; }
static const float SELRATE_V[NUM_SELRATES] = {.5f, 1.f, 1.5f, 2.f, 3.f};
static const char *const SELRATE_N[NUM_SELRATES] = {"1 per 2 bars", "1 a bar", "3 per 2 bars", "2 a bar", "3 a bar"};
const char *selrate_name(int r) { return r >= 0 && r < NUM_SELRATES ? SELRATE_N[r] : "?"; }
const char *rh_engine_name(int e) { return e == RH_LOCK ? "Lock" : "Threshold"; }
const char *rh_assign_name(int a) { return a == RH_COUNT ? "Count" : "Select"; }

void drums_trigger(Synth *s, int d, int node, float vel, int32_t t);
static const char *const PMUTE_N[NUM_PMUTE] = {"Nothing", "The kick", "The snare", "The hat", "The tom", "The linear drums"};
const char *pmute_name(int m) { return m >= 0 && m < NUM_PMUTE ? PMUTE_N[m] : "?"; }
const PatLine *pat_line(const Synth *s, int d) {
    int n = PAT_CNT[d];
    int i = (int)(s->mod[P_D1_PAT + d] * (float)(n + 1)); if (i > n) i = n;
    int ib = (int)(s->base[P_D1_PAT + d] * (float)(n + 1)); if (ib > n) ib = n;
    if (i <= 0 && ib >= 1) i = 1;                 /* (as pat_idx) */
    if (i == n) return &PAT_LIB[PAT_OFF[d] + i - 1]; /* Silent sentinel bypasses meter clamp. */
    i = pat_clamp(d, i, ib);                      /* (1.0.11: stay in the base line's meter) */
    return i > 0 ? &PAT_LIB[PAT_OFF[d] + i - 1] : 0;
}

/* (1.0.14) a bar's kind in the phrase, and whether it is the phrase's last
   (1 bar: every fourth, so existing one-bar fills retain their cadence). */
void rhythm_pulses_of(uint8_t seed, uint8_t *k) {
    for (int i = 0; i < RH_NH; i++) k[i] = RH_K[i];
    if (!seed) return;
    uint32_t h = (uint32_t)seed * 2654435761u + 0x50554C53u;
    int tot = 0;
    for (int q = 0; q < NPD; q++) tot += PD_W[q];
    for (int i = 0; i < RH_NH - 1; i++) {
        int x = (int)(frand(&h) * (float)tot), q = 0;
        while (q < NPD - 1 && (x -= PD_W[q]) >= 0) q++;
        k[i] = PD_K[q];
    }
}
static __attribute__((noinline)) void rh_pulses(Synth *s) {
    uint8_t k[RH_NH];
    rhythm_pulses_of(s->pulse_seed, k);
    for (int i = 0; i < RH_NH; i++) s->rkf[i] = (float)k[i];
    s->rk_for = s->pulse_seed;
}
static __attribute__((noinline)) int rh_bar(const Synth *s, uint32_t bar, int *last) {
    if (s->rkf[0] <= 0.f || s->rk_for != s->pulse_seed) rh_pulses((Synth *)s);
    int p = pint(s, P_RH_PHRASE);
    if (p < 0 || p >= NUM_PHRASES) p = 0;
    uint32_t n = song_phrase_length(p), q = bar % n;
    *last = n == 1 ? (bar & 3u) == 3u : q == n - 1u;
    return PH_T[p][q];
}

/* Seeded pulse weights; the last entry remains the swing off-beat. */
static __attribute__((noinline)) void rh_wdrawn(Synth *s, float g1, float g2, float g3,
                                                   float sw, float turn, float fill) {
    Rhythm *m = &s->meter;
    float top = 0.f, top0 = 0.f;
    for (int i = 0; i < RH_NH - 1; i++) {
        int k = (int)s->rkf[i], two = !(k & (k - 1));
        float w = .4f * (k >= 18 ? g3 : k >= 12 ? g2 : k >= 7 ? g1 : 1.f)
                  * (fill > 0.f && k >= 8 ? 1.f + .5f * fill : 1.f);
        m->w[i] = two && k >= 8 ? w * (1.f - sw) : w;
        m->w0[i] = w;
        m->ph[i] = two ? 0.f : (float)k * turn * (1.f / 3.f);
        top += m->w[i];
        top0 += m->w0[i];
    }
    m->w[RH_NH - 1] = .34f * g1 * sw;
    m->w0[RH_NH - 1] = 0.f;
    m->ph[RH_NH - 1] = .5f + .25f * pval(s, P_RH_SWING);
    m->top = top + m->w[RH_NH - 1];
    m->top0 = top0;
}

/* A B or C bar uses the nearest related pattern line: same meter and length,
   no more than five changed steps. B takes the first relative, C the second. */
static __attribute__((noinline)) int pat_rel(int d, int pi, int bk) {
    const PatLine *P = &PAT_LIB[PAT_OFF[d] + pi - 1];
    int li = pi, got = 0;
    for (int q = 1; q <= 8 && got < bk - 1; q++) {
        int k = pi + (q & 1 ? (q + 1) / 2 : -(q / 2));
        if (k < 1 || k >= PAT_CNT[d]) continue; /* final index is Silent, not a variation */
        const PatLine *Q = &PAT_LIB[PAT_OFF[d] + k - 1];
        uint32_t x = (P->hit ^ Q->hit) & 0xFFFFu;
        int n = 0;
        while (x) { x &= x - 1u; n++; }
        if (pat_meter(Q) == pat_meter(P) && Q->len == P->len && n <= 5) {
            li = k;
            got++;
        }
    }
    return li;
}
#if defined(PLAT_HOST) || !defined(MANIFOLD_FW)
int rh_bar_test(const Synth *s, uint32_t bar, int *last) {
    return rh_bar(s, bar, last);
}
#endif

#include "ctl_on.h"
/* this tick's hits, the patterns' and the linear layer's, before the mutes */
typedef struct { int8_t d, lin; float v; int32_t t; } Cand;
#define NCAND 16
static Cand cand[NCAND];
static int ncand;
DSP_INL void emit(int d, float v, int32_t t, int lin) {
    if (ncand < NCAND) { cand[ncand].d = (int8_t)d; cand[ncand].lin = (int8_t)lin; cand[ncand].v = v; cand[ncand].t = t; ncand++; }
}

/* Add an event in chronological order, merging duplicates by strongest hit. */
DSP_CTL static void rh_event_add(Rhythm *m, int sample, float strength) {
    if (sample < 0) sample = 0;
    if (sample >= SUB) sample = SUB - 1;

    int count = m->seq_event_count;
    int i = 0;

    /* Find the insertion point, or an existing event at this sample. */
    while (i < count && m->seq_events[i].sample < (uint16_t)sample) i++;

    if (i < count && m->seq_events[i].sample == (uint16_t)sample) {
        if (strength > m->seq_events[i].strength)
            m->seq_events[i].strength = strength;
        return;
    }

    /* Preserve the original limit: ignore new unique events when full. */
    if (count >= RH_MAX_EVENTS) return;

    /* Make room and insert in chronological order. */
    for (int j = count; j > i; j--)
        m->seq_events[j] = m->seq_events[j - 1];

    m->seq_events[i].sample = (uint16_t)sample;
    m->seq_events[i].strength = strength;
    m->seq_event_count++;
}

/* a drum's line now: the knob or the matrix may move a set line among its relatives, never to Linear (a line set
   stays a line); a drum set to Linear stays linear */
DSP_INL int pat_idx(const Synth *s, int d) {
    int n = PAT_CNT[d];
    int i = pint(s, P_D1_PAT + d);
    int ib = (int)(s->base[P_D1_PAT + d] * (float)(n + 1)); if (ib > n) ib = n;
    if (i <= 0 && ib >= 1) i = 1;
    if (i == n) return n;                         /* Silent sentinel bypasses meter clamp. */
    i = pat_clamp(d, i, ib);                      /* (1.0.11: in the set line's meter) */
    return i > 0 && i <= n ? i : 0;
}
DSP_INL int bits(uint32_t x) { int n = 0; while (x) { x &= x - 1u; n++; } return n; }   /* (no library call in RAM) */
DSP_INL float sm01(float x) { x = fclamp(x, 0.f, 1.f); return x * x * (3.f - 2.f * x); }
DSP_INL float bump(float z) { return fexp2(7.2135f * (fsin(z + .25f) - 1.f)); }   /* exp(5 (cos 2 pi z - 1)) */

/* cos 2 pi (x / q - ph), x the bars since the start: exact however long it has run */
DSP_CTL float rhythm_slow(const Synth *s, int q, float ph) {
    const Rhythm *m = &s->meter;
    float z = ((float)(m->bar % (uint32_t)q) + m->tau) / (float)q - ph;
    return fsin(z + .25f);
}

DSP_CTL float rhythm_R(const Synth *s, float tau) {
    const Rhythm *m = &s->meter; float r = 0.f;
    for (int i = 0; i < RH_NH; i++) if (m->w[i] > 1e-4f) r += m->w[i] * bump(s->rkf[i] * tau - m->ph[i]);
    return m->top > 1e-6f ? r / m->top : 0.f;
}

DSP_CTL static void weights(Synth *s) {
    Rhythm *m = &s->meter;
    float T = pval(s, P_RH_THREES), F = pval(s, P_RH_FINE), Fm = pval(s, P_RH_FORM), sw = sm01(pval(s, P_RH_SWING) * 3.f);
    if (pint(s, P_RH_PHRASE)) Fm *= .4f;
    float g1 = sm01(F / .3f), g2 = sm01((F - .25f) / .4f), g3 = sm01((F - .6f) / .4f);
    float a = sm01((1.f - T) * 1.6f), b = sm01(T * 1.6f), turn = pval(s, P_RH_TURN);
    int last, bk = DSP_FAR(rh_bar)(s, m->bar, &last);
    m->bk = (uint8_t)bk;
    float fill = last && m->tau >= .5f && pint(s, P_RH_PHRASE) ? pval(s, P_RH_FILL) : 0.f;
    if (bk == 3) turn += .25f;
    if (s->pulse_seed) {
        DSP_FAR(rh_wdrawn)(s, g1, g2, g3, sw, turn, fill);
    } else {
    float *w = m->w;
    w[0] = .5f; w[1] = .45f; w[2] = .4f;
    w[3] = .45f * a * g1 * (1.f - sw);
    w[4] = .24f * a * g2 * (1.f - sw) * (1.f + Fm * .6f * rhythm_slow(s, 8, .9f));
    w[5] = .12f * a * g3 * (1.f - sw);
    w[6] = .32f * b * ((1.f - Fm) + Fm * (.5f + .5f * rhythm_slow(s, 5, 0.f)));
    w[7] = .40f * b * g1;
    w[8] = .28f * b * g2 + .20f * a * sw * g2;
    w[9] = .13f * b * g3 + .12f * a * sw * g3;
    w[10] = .18f * b * g3 * (.5f + .5f * rhythm_slow(s, 4, .8f));
    w[11] = .34f * a * g1 * sw;
    if (fill > 0.f) {
        float fu = 1.f + .5f * fill;
        w[3] *= fu;
        w[4] = w[4] * fu + .06f * fill * a;
        w[8] = w[8] * fu + .06f * fill * b;
    }
    for (int i = 0; i < RH_NH; i++) m->ph[i] = 0.f;
    for (int i = 6; i <= 10; i++) m->ph[i] = (float)RH_K[i] * turn * (1.f / 3.f);
    m->ph[11] = .5f + .25f * pval(s, P_RH_SWING);
    float top = 0.f; for (int i = 0; i < RH_NH; i++) top += w[i];
    m->top = top;
    {   /* the same without swing: a pattern step's place in the metre (its gate and its strength) */
        float *v = m->w0, t0 = 0.f;
        for (int i = 0; i < RH_NH; i++) v[i] = w[i];
        v[3] = .45f * a * g1; v[4] = .24f * a * g2 * (1.f + Fm * .6f * rhythm_slow(s, 8, .9f)); v[5] = .12f * a * g3;
        v[8] = .28f * b * g2; v[9] = .13f * b * g3; v[11] = 0.f;
        for (int i = 0; i < RH_NH; i++) t0 += v[i];
        m->top0 = t0;
    }
    }
    float top = m->top;
    /* the threshold: Density, the long form, a generator's motion */
    float d = 1.f - pval(s, P_RH_DENS), th = .03f + .6f * d * d;
    th += Fm * (-.043f * rhythm_slow(s, 4, .9f) - .026f * rhythm_slow(s, 16, .95f) + .03f * rhythm_slow(s, 64, 0.f) + .017f * rhythm_slow(s, 3, 0.f));
    th -= pval(s, P_RH_MOTION) * .07f * fclamp(2.2f * s->layer[0].g.pxs, -1.f, 1.f);
    th += (bk == 1 ? .02f : 0.f) - .06f * fill;
    m->th = fclamp(th, .01f, .95f) * top;
    /* the selector, and the tom's lean */
    float r = SELRATE_V[pint(s, P_RH_SELRATE)];
    float z = ((float)(m->bar % 2u) + m->tau) * r - Fm * .08f * rhythm_slow(s, 16, .25f);
    m->sel = fsin(z + .25f) + Fm * .35f * rhythm_slow(s, 2, 0.f);
    if (bk >= 2) m->sel = -.7f * m->sel;
    m->tomb = .25f * fsin(m->tau) + Fm * .15f * rhythm_slow(s, 7, 0.f);
}

/* Select: the drum this event plays */
DSP_CTL static void assign_select(Synth *s, float st, int delay) {
    Rhythm *m = &s->meter; float acc = pval(s, P_DR_ACCENT), fb = pval(s, P_RH_FEED), gh = pval(s, P_RH_GHOST);
    static const float POL[NUM_DRUMS] = {.5f, -.6f, 0.f, 0.f};
    float best = -1e9f; int bd = -1, hat_in = 0;
    for (int d = 0; d < NUM_DRUMS; d++) {
        float dens = pval(s, DP(d, P_D1_DENS));
        if (pint(s, DP(d, P_D1_SRC)) != DSRC_STREAM || dens < .01f) continue;
        if (pat_idx(s, d) && gh < .01f) continue;          /* (a patterned drum: only as a ghost) */
        if (d == 2) hat_in = dens >= .35f;
        float c = 1.f - pval(s, DP(d, P_D1_PLACE)), df = st - c; if (df < 0.f) df = -df;
        float sc = 1.f - 1.6f * df + POL[d] * m->sel + (d == 3 ? m->tomb : 0.f) + (dens - .5f) * .8f - fb * m->tired[d];
        if (d == 0) sc += 1.2f * sm01((st - .8f) / .15f);        /* the strongest events are the kick's: its anchor */
        if (sc > best) { best = sc; bd = d; }
    }
    if (bd < 0) return;
    float gb = pat_idx(s, bd) ? gh * .6f : 1.f, gt = pat_idx(s, 2) ? gh * .6f : 1.f;   /* (patterned: quiet) */
    emit(bd, ((1.f - acc) + acc * st) * gb, delay, 1);
    if (bd != 2 && hat_in && st > .25f) emit(2, ((1.f - acc) + acc * st) * .6f * gt, delay, 1);
    for (int d = 0; d < NUM_DRUMS; d++) m->tired[d] *= .55f;
    if (bd != 2) m->tired[bd] += 1.f;
}

/* Count: by the events' order */
DSP_CTL static void assign_count(Synth *s, float st, int delay) {
    Rhythm *m = &s->meter; float acc = pval(s, P_DR_ACCENT), vel = (1.f - acc) + acc * st;
    int n = 2 + pint(s, P_RH_COUNT);
    if (st > .9f) m->count = 0;                              /* the strongest event: the count starts again */
    uint32_t c = m->count++ + (m->bk >= 2 ? (uint32_t)n : 0u);
    float gh = pval(s, P_RH_GHOST);
    #define IN(d) (pint(s, DP(d, P_D1_SRC)) == DSRC_STREAM && pval(s, DP(d, P_D1_DENS)) >= .01f && (!pat_idx(s, d) || gh >= .01f))
    #define GV(d) (pat_idx(s, d) ? gh * .6f : 1.f)
    if (c % (uint32_t)(2 * n) == (uint32_t)n) { if (IN(1)) emit(1, vel * GV(1), delay, 1); }
    else if (c % (uint32_t)n == 0) { if (IN(0)) emit(0, vel * GV(0), delay, 1); }
    else if (st > .3f && c % (uint32_t)n == (uint32_t)(n - 1)) { if (IN(3)) emit(3, vel * GV(3), delay, 1); }
    int hn = n / 4 < 1 ? 1 : n / 4;
    if (IN(2) && c % (uint32_t)hn == 0) emit(2, (.4f + .6f * vel) * GV(2), delay, 1);
    #undef GV
    #undef IN
}

/* Lock: four coupled oscillators, one a drum */
DSP_CTL static void lock_tick(Synth *s, float dx, int run) {
    Rhythm *m = &s->meter;
    static const float DET[NUM_DRUMS] = {0.f, .035f, -.02f, .05f}, PH0[NUM_DRUMS] = {0.f, .5f, 0.f, .1f};
    float dens = pval(s, P_RH_DENS), fine = pval(s, P_RH_FINE), three = pval(s, P_RH_THREES), Fm = pval(s, P_RH_FORM);
    float hat = (three > .5f ? 6.f : 8.f) * (fine > .66f ? 2.f : fine < .33f ? .5f : 1.f) * (dens < .25f ? .5f : 1.f);
    float rate[NUM_DRUMS] = {2.f, 2.f, hat, dens < .33f ? 1.5f : 3.f};
    float K = pval(s, P_RH_PULL) * .4f * (1.f + Fm * .5f * rhythm_slow(s, 8, 0.f));
    int last, bk = DSP_FAR(rh_bar)(s, m->bar, &last);
    if (bk == 3) K *= 1.5f;
    K += pval(s, P_RH_MOTION) * .1f * fclamp(2.2f * s->layer[0].g.pxs, -1.f, 1.f);
    if (K < 0.f) K = 0.f;
    float acc = pval(s, P_DR_ACCENT), loose = .5f + pval(s, P_EVOLVE);
    for (int d = 0; d < NUM_DRUMS; d++) {
        float r = rate[d], z = r * (((float)(m->bar % 2u)) + m->tau) - PH0[d]
                    - (bk >= 2 && (d & 1) ? .25f : 0.f);
        float err = z - m->lk[d]; err -= floorf(err + .5f);
        float q = fsin(err + .25f);
        m->lkq[d] += .05f * (q - m->lkq[d]);
        float old = m->lk[d], nw = old + (r * (1.f + DET[d] * loose) + K * r * fsin(err)) * dx;
        if (nw < old) nw = old;
        if (nw >= 1.f) {
            nw -= 1.f;
            float fr = (1.f - old) / (nw + 1.f - old + 1e-9f);
            float st = fclamp(.55f + .4f * q, .25f, 1.f);
            if (s->transport && !pat_idx(s, d)) rh_event_add(m, (int32_t)(fr * (float)SUB), st);
            if (run && pint(s, DP(d, P_D1_SRC)) == DSRC_STREAM && pval(s, DP(d, P_D1_DENS)) >= .01f && !pat_idx(s, d)) {
                emit(d, (1.f - acc) + acc * st, (int32_t)(fr * (float)SUB), 1);
                m->nev++; m->ev_s = st; m->ev_flash = 1.f;
                for (int j = 0; j < NUM_DRUMS; j++) if (j != d) m->lk[j] -= .06f * K * fsin(m->lk[j]) * (1.f / PI_F);
            }
        }
        m->lk[d] = nw;
    }
    for (int d = 0; d < NUM_DRUMS; d++) { if (m->lk[d] < 0.f) m->lk[d] += 1.f; if (m->lk[d] >= 1.f) m->lk[d] -= 1.f; }
}

/* a step's place in the bar (0..1), Swing bending it: within each pair (two 16ths, or two 8ths) the second moves
   from half way to f = 1/2 + Swing / 4 of the pair (the stream's own off-beat moves the same way) */
DSP_INL float pat_pos(int n, float f, int lev16) {
    if (lev16) return (float)(n >> 1) * .125f + ((n & 1) ? f * .125f : 0.f);
    int q = n & 3; float u = q == 0 ? 0.f : q == 1 ? f * .5f : q == 2 ? f : f + (1.f - f) * .5f;
    return (float)(n >> 2) * .25f + u * .25f;
}
/* the patterns: the steps that fall in this tick's window (1.5 ticks back, as the stream's events land) */
DSP_CTL static void pat_tick(Synth *s, float dx, int on) {
    Rhythm *m = &s->meter;
    float lag = 1.5f * dx, t1 = m->tau - lag, t0 = t1 - dx;
    float f = .5f + .25f * pval(s, P_RH_SWING), thn = m->th / (m->top > 1e-6f ? m->top : 1.f), acc = pval(s, P_DR_ACCENT), fill = pval(s, P_RH_FILL);
    int lev16 = pint(s, P_RH_SWLEV);
    int a0 = (int)floorf(t0 * 16.f) - 2, a1 = (int)floorf(t1 * 16.f) + 1;   /* (a step moves less than a 16th) */
    for (int d = 0; d < NUM_DRUMS; d++) {
        int pi = pat_idx(s, d);
        if (!pi || pi == PAT_CNT[d]) continue; /* Silent: no phrase-relative or fill substitution. */
        const PatLine *base_line = &PAT_LIB[PAT_OFF[d] + pi - 1];
        int lv = lev16 || pat_meter(base_line);   /* odd-meter cycles swing their 16ths, not bar-based 8ths */
        for (int a = a0; a <= a1; a++) {
            int n = a & 15, bo = (a - n) / 16;                 /* the step in its bar, the bar relative to this one */
            float pos = (float)bo + pat_pos(n, f, lv);
            if (!(pos > t0 && pos <= t1)) continue;
            int32_t bar = (int32_t)m->bar + bo; if (bar < 0) continue;
            int li = pi, last, bk = DSP_FAR(rh_bar)(s, (uint32_t)bar, &last);
            if (bk >= 2) li = DSP_FAR(pat_rel)(d, pi, bk);
            if (n >= 8 && fill > .01f && last) {      /* a phrase's last half-bar: sometimes a busier relative */
                uint32_t h = ((uint32_t)(bar >> 2) * 2654435761u) ^ ((uint32_t)d * 40503u) ^ ((uint32_t)pi * 97u);
                h ^= h >> 15; h *= 2246822519u; h ^= h >> 13;
                float u = (float)(h & 0xFFFF) * (1.f / 65536.f);
                if (u < fill * (d == 0 ? .4f : 1.f)) {       /* the first busier relative within five steps' change */
                    const PatLine *P = &PAT_LIB[PAT_OFF[d] + li - 1];
                    for (int k = li + 1 + (int)(h >> 16 & 1u); k <= li + 4 && k < PAT_CNT[d]; k++) {
                        const PatLine *Q = &PAT_LIB[PAT_OFF[d] + k - 1];
                        if (pat_meter(Q) == pat_meter(P)
                            && bits((P->hit ^ Q->hit) & 0xFFFFu) <= 5
                            && bits(Q->hit & 0xFFFFu) >= bits(P->hit & 0xFFFFu)) { li = k; break; }
                    }
                }
            }
            const PatLine *L = &PAT_LIB[PAT_OFF[d] + li - 1];
            int len = pint(s, P_D1_LEN + d); len = len > 0 ? len + 1 : L->len;
            int rot = pint(s, P_D1_ROT + d);
            int g = (int)((uint32_t)bar * 16u + (uint32_t)n) - rot; g %= len; if (g < 0) g += len;
            int bit = g % L->len;
            if (!(L->hit >> bit & 1u)) continue;
            int gh = (int)(L->ghost >> bit & 1u);
            /* the gate: odd-meter accents follow the step within the pattern's own cycle */
            float u = (float)((pat_meter(L) ? bit : n) & 15) * (1.f / 16.f), r0 = 0.f;
            for (int i = 0; i < RH_NH; i++) if (m->w0[i] > 1e-4f) r0 += m->w0[i] * bump(s->rkf[i] * u - m->ph[i]);
            r0 = m->top0 > 1e-6f ? r0 / m->top0 : 0.f;
            float gate = gh ? thn : .5f * thn;
            if (r0 < gate) continue;
            float st = fclamp((r0 - gate) / (1.f - gate + 1e-6f), 0.f, 1.f);
            float v = (gh ? .42f : 1.f) * ((1.f - .55f * acc) + .55f * acc * st);
            int32_t t = (int32_t)((pos - t0) / dx * (float)SUB);
            rh_event_add(m, t, st);
            m->pattern_flash[d] = 1.f; /* the pattern step happened, regardless of later output/mutes */
            if (on && pval(s, DP(d, P_D1_DENS)) >= .01f) {
                int open_hat = 0;
                if (d == 2 && li <= 81 && (MATHS_HAT_OPEN_MASK[li] & (1u << bit))) {
                    int cycle_step = (int)((uint32_t)bar * 16u + (uint32_t)n) - rot;
                    /* C integer division truncates toward zero; cadence needs floor. */
                    int cycle = cycle_step / len;
                    if (cycle_step < 0 && cycle_step % len) --cycle;
                    int cycle_mod4 = cycle % 4;
                    if (cycle_mod4 < 0) cycle_mod4 += 4;
                    int bar4 = (int)((uint32_t)bar & 3u);
                    switch (MATHS_HAT_OPEN_POLICY[li]) {
                    case HAT_OPEN_ALT_BAR: open_hat = (bar & 1) != 0; break;
                    case HAT_OPEN_BARS_2_4: open_hat = (bar4 == 1 || bar4 == 3); break;
                    case HAT_OPEN_BAR_4: open_hat = (bar4 == 3); break;
                    case HAT_OPEN_EVERY_4TH_BAR: open_hat = (bar4 == 3); break;
                    case HAT_OPEN_ALT_CYCLE: open_hat = (cycle % 2) != 0; break;
                    case HAT_OPEN_CYCLES_2_4: open_hat = (cycle_mod4 == 1 || cycle_mod4 == 3); break;
                    default: open_hat = 1; break;
                    }
                    /* Dense-pattern exceptions from the catalogue. */
                    if (li == 20) open_hat = open_hat && bit == 14;
                    if (li == 21) open_hat = open_hat && bit == 15;
                    if (li == 24) open_hat = open_hat && bit != 31;
                    if (li == 27 && (bar & 1) && bit == 4) open_hat = 0;
                    if (li == 31) open_hat = open_hat && (bar4 == 3 || bit == 14);
                    if (li == 38) open_hat = open_hat && bit == 12;
                    if (li == 40 || li == 41) open_hat = open_hat && bit == 15;
                    if (li == 42) open_hat = open_hat && (bit == 2 || bit == 10);
                    if (li == 46 || li == 47) open_hat = open_hat && bit == 14;
                    if (li == 50) open_hat = open_hat && bit == 14;
                }
                emit(d, v, t < 0 ? 0 : t, open_hat ? 2 : 0);
                m->nev++; m->ev_s = st; m->ev_flash = 1.f;
            }
        }
    }
}
/* the tick's hits: the mutes (a drum that plays mutes its target this tick; kick, snare, tom, hat in that order), then
   the drums */
DSP_CTL static void cand_flush(Synth *s) {
    static const int8_t ORD[NUM_DRUMS] = {0, 1, 3, 2};
    uint8_t gone[NCAND] = {0};
    for (int k = 0; k < NUM_DRUMS; k++) {
        int d = ORD[k], tgt = pint(s, P_D1_MUTE + d), plays = 0;
        if (tgt == PMUTE_NONE) continue;
        for (int c = 0; c < ncand; c++) if (!gone[c] && cand[c].d == d) plays = 1;
        if (!plays) continue;
        for (int c = 0; c < ncand; c++) {
            if (gone[c] || cand[c].d == d) continue;
            if (tgt == PMUTE_LINEAR ? cand[c].lin == 1 : cand[c].d == tgt - PMUTE_KICK) gone[c] = 1;
        }
    }
    for (int c = 0; c < ncand; c++) if (!gone[c]) drums_trigger(s, cand[c].d, cand[c].lin == 2 ? 1 : -1, cand[c].v, cand[c].t);
    ncand = 0;
}

DSP_CTL void rhythm_tick(Synth *s, float dt) {
    Rhythm *m = &s->meter;
    m->seq_event_count = 0;
    m->beats = 4.f;
    ClockIn *ck = &s->clk;
    int follow = ck->lock && (ck->bpm > 0.f || ck->n >= 2);
    m->bar_sec = follow ? 96.f * ck->per / SR : m->beats * 60.f / tempo_now(s);
    float dx = 0.f;
    if (s->transport) {
        dx = dt / m->bar_sec;
        if (follow) {
            ClockIn *c = ck;
            float f = ((float)(int32_t)(s->nsamp - c->ta) - c->e0) / c->per;
            if (f > -.5f && f < 1.5f) {
                float e = (float)(int32_t)(c->bar0 - m->bar) + c->tau0 + ((float)c->cnt + fclamp(f, 0.f, 1.f)) * (1.f / 96.f) - m->tau;
                if (e > .25f || e < -.25f || c->snap) { c->snap = 2; dx = 0.f; }
                else dx = fclamp(dx + e * dt * 4.f, 0.f, 2.f * dx);
            }
        }
    }
    /* Stopped: Moving advances the bar phase, but dx remains zero so no drum events are generated. */
    float adv = bar_runs(s) && !s->transport ? dt / m->bar_sec : dx;
    m->tau += adv;
    if (m->tau >= 1.f) { m->tau -= 1.f; m->bar++; m->cycle_flash = 1.f; s->rand_a = s->rand_b; s->rand_b = frand(&s->rng) * 2.f - 1.f; }
    {   /* SRC_RAND: a new random value each bar, reached smoothly across the bar (no steps) */
        float f = m->tau * m->tau * (3.f - 2.f * m->tau);
        s->rand_hold = s->rand_a + (s->rand_b - s->rand_a) * f;
    }
    weights(s);
    float th1 = m->th;
    m->R2 = m->R1; m->R1 = m->R;
    m->R = rhythm_R(s, m->tau) * m->top;
    m->Rn = m->top > 1e-6f ? m->R / m->top : 0.f;
    m->ev_flash *= .95f;
    m->cycle_flash *= .96f;
    for (int d = 0; d < NUM_DRUMS; d++) m->pattern_flash[d] *= .96f;
    int on = pint(s, P_DR_ON) && s->transport;
    ncand = 0;
    if (dx > 0.f) pat_tick(s, dx, on);
    if (pint(s, P_RH_ENGINE) == RH_LOCK) { lock_tick(s, adv, on); cand_flush(s); return; }
    if (dx <= 0.f) { cand_flush(s); return; }
    /* an event: R peaked at the tick before (R1 above both neighbours) and over the threshold. A parabola through
       the three values puts the peak within the tick; the hit lands a fixed 1.5 ticks (96 samples) after it */
    if (m->R1 > m->R && m->R1 >= m->R2 && m->R1 > th1) {
        float den = m->R2 - 2.f * m->R1 + m->R, off = den < -1e-9f ? .5f * (m->R2 - m->R) / den : 0.f;
        float pk = m->R1 - .25f * (m->R2 - m->R) * off;
        float st = fclamp((pk - th1) / (m->top - th1 + 1e-6f), 0.f, 1.f);
        int delay = (int)((float)(SUB / 2) + (float)SUB * fclamp(off, -.5f, .5f));
        rh_event_add(m, delay, st);
        m->nev++; m->ev_s = st; m->ev_flash = 1.f;
        if (on) { if (pint(s, P_RH_ASSIGN) == RH_COUNT) assign_count(s, st, delay); else assign_select(s, st, delay); }
    }

    cand_flush(s);
}

/* MIDI clock in: the pulses are timestamped at the render block that reads them. */
#define CLK_GONE (2u * (uint32_t)SR)
#define CLK_PER_LO (60.f * SR / (24.f * 300.f))
#define CLK_PER_HI (60.f * SR / (24.f * 20.f))
static void clock_lose(Synth *s)
{
    ClockIn *c = &s->clk;
    if (s->transport && c->bpm > 0.f) {
        const ParamMeta *tm = &g_param_meta[P_TEMPO];
        s->target[P_TEMPO] = s->base[P_TEMPO] = fclamp((c->bpm - tm->lo) / (tm->hi - tm->lo), 0.f, 1.f);
    }
    if (c->n || c->pend || c->lock) ++s->clock_generation;
    c->n = 0; c->bpm = 0.f; c->lock = 0; c->pend = 0; c->src = 0; c->mrun = 0; c->snap = 0;
}

void clock_age(Synth *s)
{
    ClockIn *c = &s->clk;
    if (c->snap == 2 && c->lock && c->per > 0.f) {
        Rhythm *m = &s->meter;
        float f = fclamp(((float)(int32_t)(s->nsamp - c->ta) - c->e0) / c->per, 0.f, 1.f);
        float x = (float)(int32_t)(c->bar0 - m->bar) + c->tau0 + ((float)c->cnt + f) * (1.f / 96.f);
        int32_t b = (int32_t)floorf(x);
        if ((int32_t)m->bar + b < 0) { b = -(int32_t)m->bar; x = (float)b; }
        m->bar += (uint32_t)b; m->tau = x - (float)b;
        ++s->clock_generation;
    }
    if (c->snap == 2) c->snap = 0;
    if (!c->on) c->held = 0;
    if ((c->n || c->pend || c->lock) && (!c->on || (c->n && s->nsamp - c->ta > CLK_GONE))) clock_lose(s);
}

void clock_transport(Synth *s, int on)
{
    ClockIn *c = &s->clk;
    c->held = 0;
    if (!on) {
        if (!(c->mrun && c->lock)) { c->lock = 0; c->pend = 0; }
    } else if (c->lock) c->snap = 1;
    else if (c->bpm > 0.f) c->pend = 3;
}

static void clock_pulse(Synth *s, uint32_t t)
{
    ClockIn *c = &s->clk;
    float d = (float)(int32_t)(t - c->ta);
    int gap = c->lock && c->lossy && c->n >= 2 && !c->stall && d > 4.f * c->per && d > .05f * SR;
    if (c->n && (d > 2.f * CLK_PER_HI || d < 0.f)) c->n = 0;
    if (!c->n) { c->n = 1; c->tfirst = t; c->e0 = 0.f; }
    else if (++c->n <= 24) {
        float per = (float)(int32_t)(t - c->tfirst) / (float)(c->n - 1);
        if (per < CLK_PER_LO * .8f || per > CLK_PER_HI * 1.2f) { c->n = 1; c->tfirst = t; }
        else { c->per = fclamp(per, CLK_PER_LO, CLK_PER_HI); c->e1 = c->per; }
        c->e0 = 0.f;
    } else {
        float err = fclamp(d - c->e1, -c->per, c->per);
        float w = 6.2831853f * .5f * c->per / SR, b = 1.4142136f * w;
        c->e0 = c->e1 + b * err;
        c->per = fclamp(c->per + w * w * err, CLK_PER_LO, CLK_PER_HI);
        c->e1 = c->e0 + c->per;
        c->e0 -= d; c->e1 -= d;
    }
    c->ta = t;
    if (c->n >= 12) c->bpm = 60.f * SR / (24.f * c->per);
    if (c->pend == 4) {
        float x = c->tau0 + (float)(c->cnt + 1u) * (1.f / 96.f);
        s->meter.bar = c->bar0 + (uint32_t)x; s->meter.tau = x - floorf(x);
        s->transport = 1; c->lock = 1; c->pend = 0; c->mrun = 1;
        if (++c->cnt >= 96u) { c->cnt -= 96u; c->bar0++; }
    } else if (c->pend) {
        if (c->pend == 1) { s->meter.tau = 0.f; s->meter.bar = 0; }
        if (c->pend < 3) { s->transport = 1; c->mrun = 1; }
        c->lock = 1; c->pend = 0; c->held = 0;
        c->bar0 = s->meter.bar; c->tau0 = s->meter.tau; c->cnt = 0;
    } else if (gap) { c->bar0 = s->meter.bar; c->tau0 = s->meter.tau; c->cnt = 0; }
    else if (c->lock && ++c->cnt >= 96u) { c->cnt -= 96u; c->bar0++; }
}

void clock_in(Synth *s, uint32_t st, int port, int lossy)
{
    ClockIn *c = &s->clk;
    if (!c->on) return;
    if (c->src && c->src != (uint8_t)(port + 1)) return;
    if (st == 0xF8u) {
        if (!c->src) { c->src = (uint8_t)(port + 1); c->lossy = (uint8_t)lossy; }
        clock_pulse(s, s->nsamp);
    } else if (st == 0xFAu) {
        ++s->clock_generation;
        s->transport = 0; c->lock = 0; c->pend = 1; c->held = 0;
        s->meter.tau = 0.f; s->meter.bar = 0;
    } else if (st == 0xFBu) {
        if (!s->transport) {
            ++s->clock_generation;
            c->lock = 0; c->pend = c->held ? 4 : 2; c->held = 0;
        }
    } else if (st == 0xFCu) {
        ++s->clock_generation;
        s->transport = 0; c->pend = 0; c->mrun = 0;
        if (c->lock) {
            float x = c->tau0 + (float)(c->cnt + 1u) * (1.f / 96.f);
            uint32_t b = c->bar0 + (uint32_t)x;
            s->meter.bar = b; s->meter.tau = x - floorf(x);
            c->held = 1;
        }
        c->lock = 0;
    }
}
