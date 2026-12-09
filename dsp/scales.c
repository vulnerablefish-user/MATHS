/*
 * The scales. Every note has two tunings and a place:
 *   just     a whole-number ratio to the ding (the harmonic series and its simplest inversions)
 *   equal    the same note in 12-tone equal temperament (to play with other instruments)
 *   Temper   moves every note continuously from the one to the other (engine.c)
 *   lattice  its exponents of 3, 5 and 7: where it sits on the Tonnetz the generators move on
 *
 * The bank starts from the harmonic series itself and works outward:
 *   Harmonic     the series as it is (partials 1, 2, 3 ... of the ding, not folded into an octave: wide in the bass,
 *                close in the treble, and every chord fuses into one tone), its odd partials, and octave scales cut
 *                from it (4-8, 6-12, 8-16), the undertone mirror
 *   Tongue drum  the tunings steel tongue drums and handpans are built in: the 1-3-5-9 hexany, Golden Gate, Celtic
 *                minor (Amara), Kurd, Integral, Pygmy, Akebono, Sabye, Aegean, Hijaz
 *   Pentatonic   two to five notes: fifths, suspended, the pentatonics and three Japanese ones
 *   Modes        the seven-note modes, harmonic and melodic minor, the acoustic (overtone) scale, two with an
 *                augmented second
 *   Other        blues, the hexatonics, whole tone, diminished, chromatic
 *
 * A note's tonal weight is its harmonicity to the ding (Tenney: 1.15 - 0.1 log2(n d), from 1 for the ding down to
 * 0.45): the generators lean toward the notes that hold the key. Rotation makes another note the ding.
 */
#define MANIFOLD_DSP_UNIT
#include "synth.h"
#include "mstring.h"

/* the palette: a just ratio and its 12-tone step */
typedef struct { uint8_t num, den, step; } Rat;
static const Rat PAL[] = {
    {1, 1, 0}, {16, 15, 1}, {10, 9, 2}, {9, 8, 2}, {8, 7, 2}, {7, 6, 3}, {6, 5, 3}, {5, 4, 4}, {4, 3, 5}, {11, 8, 6},
    {7, 5, 6}, {45, 32, 6}, {3, 2, 7}, {8, 5, 8}, {13, 8, 8}, {5, 3, 9}, {27, 16, 9}, {7, 4, 10}, {16, 9, 10}, {9, 5, 10},
    {15, 8, 11}, {11, 6, 10}, {16, 13, 4}, {16, 11, 6}, {15, 14, 1}, {10, 7, 6}, {12, 7, 9},
    /* (1.0.11) the maqam's neutral steps and the gamelan's: 27 12/11 (151 cents), 28 11/9 (347), 29 32/27 (294), 30 18/11
       (853), 31 13/10 (454), 32 17/11 (754), 33 21/16 (471), 34 11/7 (782); each 12-tone step the nearest that a
       Western player of it uses (Rast's neutral third as E, Bayati's second as E flat) */
    {12, 11, 1}, {11, 9, 4}, {32, 27, 3}, {18, 11, 9}, {13, 10, 5}, {17, 11, 8}, {21, 16, 5}, {11, 7, 8}};

typedef struct { const char *name; uint8_t series, n, deg[MAX_DEGREES]; } Def;
static const Def SC[] = {
    /* harmonic */
    {"Harmonic series", 1, 0, {0}},
    {"Odd harmonics", 2, 0, {0}},
    {"Harmonics 4-8", 0, 4, {0, 7, 12, 17}},
    {"Harmonics 6-12", 0, 6, {0, 5, 8, 12, 15, 21}},
    {"Harmonics 8-16", 0, 8, {0, 3, 7, 9, 12, 14, 17, 20}},
    {"Harmonic pentatonic", 0, 5, {0, 3, 7, 12, 17}},
    {"Undertones 8-16", 0, 8, {0, 1, 4, 22, 8, 23, 13, 18}},
    /* tongue drum and handpan tunings (the names their makers use) */
    {"Hexany 1-3-5-9", 0, 6, {0, 2, 7, 8, 12, 15}},
    {"Golden Gate", 0, 6, {0, 3, 7, 11, 12, 20}},
    {"Celtic minor (Amara)", 0, 6, {0, 3, 6, 8, 12, 19}},
    {"Kurd", 0, 7, {0, 3, 6, 8, 12, 13, 19}},
    {"Integral", 0, 6, {0, 3, 6, 12, 13, 19}},
    {"Pygmy", 0, 5, {0, 3, 6, 12, 19}},
    {"Akebono", 0, 5, {0, 3, 6, 12, 13}},
    {"Sabye", 0, 6, {0, 3, 7, 12, 15, 20}},
    {"Aegean", 0, 5, {0, 7, 11, 12, 20}},
    {"Hijaz", 0, 7, {0, 1, 7, 8, 12, 13, 19}},
    /* (1.0.9) the hexany's kin: as close to it as just tunings come (3 and 5 only, or a plain 7; no steps under 85 cents) */
    {"Lydian hexad", 0, 6, {0, 3, 7, 11, 12, 20}},
    {"Harmonic hexatonic", 0, 6, {0, 3, 7, 12, 17, 20}},
    {"Hexany pentatonic", 0, 5, {0, 2, 7, 12, 15}},
    {"Hexany major 7", 0, 7, {0, 2, 7, 8, 12, 15, 20}},
    {"Dorian hexad", 0, 6, {0, 3, 6, 8, 12, 19}},
    {"Hexany 1-3-5-7", 0, 6, {0, 24, 7, 25, 12, 26}},
    /* pentatonic and smaller */
    {"Fifths", 0, 2, {0, 12}},
    {"Suspended", 0, 3, {0, 3, 12}},
    {"Major pentatonic", 0, 5, {0, 3, 7, 12, 15}},
    {"Minor pentatonic", 0, 5, {0, 6, 8, 12, 19}},
    {"Egyptian", 0, 5, {0, 3, 8, 12, 18}},
    {"Septimal pentatonic", 0, 5, {0, 5, 8, 12, 17}},
    {"In", 0, 5, {0, 1, 8, 12, 13}},
    {"Kumoi", 0, 5, {0, 3, 6, 12, 15}},
    /* modes */
    {"Major", 0, 7, {0, 3, 7, 8, 12, 15, 20}},
    {"Dorian", 0, 7, {0, 3, 6, 8, 12, 15, 18}},
    {"Phrygian", 0, 7, {0, 1, 6, 8, 12, 13, 19}},
    {"Lydian", 0, 7, {0, 3, 7, 11, 12, 15, 20}},
    {"Mixolydian", 0, 7, {0, 3, 7, 8, 12, 15, 18}},
    {"Minor", 0, 7, {0, 3, 6, 8, 12, 13, 19}},
    {"Harmonic minor", 0, 7, {0, 3, 6, 8, 12, 13, 20}},
    {"Melodic minor", 0, 7, {0, 3, 6, 8, 12, 15, 20}},
    {"Acoustic (overtone)", 0, 7, {0, 3, 7, 9, 12, 15, 17}},
    {"Phrygian dominant", 0, 7, {0, 1, 7, 8, 12, 13, 19}},
    {"Double harmonic", 0, 7, {0, 1, 7, 8, 12, 13, 20}},
    /* other */
    {"Blues", 0, 6, {0, 6, 8, 10, 12, 17}},
    {"Major hexatonic", 0, 6, {0, 3, 7, 8, 12, 15}},
    {"Whole tone", 0, 6, {0, 3, 7, 10, 13, 19}},
    {"Diminished", 0, 8, {0, 3, 6, 8, 10, 13, 15, 20}},
    {"Chromatic", 0, 12, {0, 1, 3, 6, 7, 8, 11, 12, 13, 15, 19, 20}},
    /* (1.0.11) maqam, in 11-limit just intonation: the neutral (three-quarter-tone) steps as 12/11 and its kin; each
       step within a few cents of the Arab theory's quarter-tone grid. Rast (C D E-half-flat F G A B-half-flat),
       Bayati (D E-half-flat F G A Bb C), Saba (Bayati with its fourth a diminished one, Gb), Sikah (from E-half-flat: 150
       200 200 150 150 200 150 cents) and Huzam (Sikah with its Ab and B) */
    {"Rast", 0, 7, {0, 3, 28, 8, 12, 16, 21}},          /* (its A the Pythagorean 27/16: 204 143 151 204 204 143 151) */
    {"Bayati", 0, 7, {0, 27, 29, 8, 12, 13, 18}},
    {"Saba", 0, 7, {0, 27, 29, 7, 12, 13, 18}},
    {"Sikah", 0, 7, {0, 27, 28, 9, 12, 30, 21}},
    {"Huzam", 0, 7, {0, 27, 28, 31, 32, 30, 21}},
    /* gamelan, in 7-limit just intonation after Lou Harrison's: slendro, five near-equal steps (231 240 231 267 231
       cents); pelog, seven unequal ones (119 148 284 151 81 151 267: its small steps and its wide ones); and Bali's
       selisir, the gong kebyar's five of pelog (119 148 435 112 386) */
    {"Slendro", 0, 5, {0, 4, 33, 12, 17}},
    {"Pelog", 0, 7, {0, 24, 5, 9, 12, 34, 26}},
    {"Selisir", 0, 5, {0, 24, 5, 12, 13}},
    /* (1.0.14) additions; appended to preserve every existing scale index */
    {"Yo", 0, 5, {0, 3, 8, 12, 15}},                  /* 1 9/8 4/3 3/2 5/3 */
    {"Man Gong", 0, 5, {0, 6, 8, 13, 19}},            /* 1 6/5 4/3 8/5 9/5 */
    {"Major 9th", 0, 5, {0, 3, 7, 12, 20}},           /* 1 9/8 5/4 3/2 15/8 */
    {"Mixolydian hexatonic", 0, 6, {0, 3, 7, 8, 12, 18}}, /* 1 9/8 5/4 4/3 3/2 16/9 */
    {"Utonal pentatonic", 0, 5, {0, 4, 8, 13, 18}},    /* 1 8/7 4/3 8/5 16/9 */
};
#define SC_COUNT ((int)(sizeof SC / sizeof SC[0]))
/* 1.0.14 roll groups by membership: 0 harmonic, 1 tongue/hexany, 2 pentatonic,
   3 modes, 4 other, 5 maqam and gamelan. Existing catalogue indices are preserved. */
static const uint8_t SC_GRP[] = {
    0,0,0,0,0,0,0,  /* 0..6: harmonic family */
    1,1,1,3,1,1,1,1,1,3,1,1,1,1,1,1, /* 7..22: tongue/hexany; Kurd and Hijaz are modes */
    2,2,2,2,2,2,2,2, /* 23..30: pentatonic */
    3,3,3,3,3,3,3,3,3,3,3, /* 31..41: modes */
    4,4,4,4,4,       /* 42..46: other */
    5,5,5,5,5,5,5,5, /* 47..54: maqam and gamelan */
    2,2,2,1,0        /* 55..59: Yo, Man Gong, Major 9th, Mixolydian hexatonic, Utonal pentatonic */
};
#define SC_GRP_COUNT ((int)(sizeof SC_GRP / sizeof SC_GRP[0]))
_Static_assert(SC_GRP_COUNT == SC_COUNT, "scale group map must match the scale catalogue");
static const int GROUP[7] = {0, 7, 23, 31, 42, 47, 55};   /* legacy boundaries; 1.0.14 additions follow */

int scale_count(void) { return SC_COUNT; }
/* (1.0.14) accept a scale's short name before " (…)", and known alternate names. */
static int scale_name_hit(const char *a, const char *b, int prefix) {
    while (*a && *a != '|' && *a == *b) a++, b++;
    return !*b && (!*a || *a == '|' || (prefix && a[0] == ' ' && a[1] == '('));
}

typedef struct { const char *name; uint8_t index; uint8_t prefix; } ScaleAlias;
static const ScaleAlias SC_ALIAS[] = {
    {"Ritusen", 55, 0},             /* Yo */
    {"Dorian pentatonic", 30, 0},   /* Kumoi */
    {"Minor (Kurd)", 36, 1},        /* Minor */
    {"Phrygian dom (Hijaz)", 40, 1} /* Phrygian dominant */
};

int scale_find(const char *name) {   /* (1.0.8/1.0.14) a scale by its name, or -1 */
    /* Preserve every exact name and index already used by this fork. */
    for (int i = 0; i < SC_COUNT; i++)
        if (scale_name_hit(SC[i].name, name, 0)) return i;
    /* Upstream also accepts the part before a parenthetical qualifier. */
    for (int i = 0; i < SC_COUNT; i++)
        if (scale_name_hit(SC[i].name, name, 1)) return i;
    /* Alternate/upstream spellings, translated to this fork's stable indices. */
    for (int i = 0; i < (int)(sizeof SC_ALIAS / sizeof SC_ALIAS[0]); i++)
        if (scale_name_hit(SC_ALIAS[i].name, name, SC_ALIAS[i].prefix)) return SC_ALIAS[i].index;
    return -1;
}
int scale_group_start(int g) { return g < 0 ? 0 : g > 6 ? SC_COUNT : GROUP[g]; }
int scale_group_n(int g) {
    if (g < 0 || g > 5) return 0;
    int n = 0;
    for (int i = 0; i < SC_COUNT; i++) n += SC_GRP[i] == g;
    return n;
}
int scale_group_pick(int g, float u) {
    int n = scale_group_n(g);
    if (!n) return 0;
    int k = (int)(u * (float)n);
    if (k < 0) k = 0;
    if (k >= n) k = n - 1;
    for (int i = 0; i < SC_COUNT; i++) if (SC_GRP[i] == g && k-- == 0) return i;
    return 0;
}

static int gcd_i(int a, int b) { while (b) { int t = a % b; a = b; b = t; } return a; }
static float weight_of(int num, int den) {
    float w = 1.15f - .1f * flog2((float)num * (float)den);
    return num == den ? 1.f : w < .45f ? .45f : w > .95f ? .95f : w;
}

/* a series scale's notes: the first n partials (all, or the odd ones) */
void scale_series_n(Scale *s, int n) {
    if (n > MAX_NODES) n = MAX_NODES;
    if (n < 2) n = 2;
    s->n = n;
    for (int i = 0; i < n; i++) {
        int p = s->series == 2 ? 2 * i + 1 : i + 1, o = p;
        while (!(o & 1)) o >>= 1;                        /* its odd part: the pitch class */
        float lr = flog2((float)p), st = floorf(12.f * lr + .5f);
        s->num[i] = p; s->den[i] = 1; s->ratio[i] = (float)p; s->et[i] = fexp2(st / 12.f);
        float w = 1.05f - .12f * flog2((float)o);
        s->wt[i] = w < .45f ? .45f : w > 1.f ? 1.f : w;
    }
}

void scale_get_rot(int index, int rot, Scale *s) {
    memset(s, 0, sizeof *s);
    if (index < 0) index = 0;
    if (index >= SC_COUNT) index = SC_COUNT - 1;
    const Def *d = &SC[index];
    s->period = 2.f; s->family = index; s->series = d->series;
    if (d->series) { s->rot = 0; scale_series_n(s, 16); snprintf(s->name, sizeof s->name, "%s", d->name); return; }
    int n = d->n;
    rot %= n; if (rot < 0) rot += n;
    /* rotate: every note over the new ding, octave-reduced; the stored order is ascending, so the rotation is too */
    const Rat *r0 = &PAL[d->deg[rot]];
    for (int i = 0; i < n; i++) {
        const Rat *r = &PAL[d->deg[(i + rot) % n]];
        int a = r->num * r0->den, b = r->den * r0->num;
        while (a >= 2 * b) b *= 2;
        while (a < b) a *= 2;
        int g = gcd_i(a, b);
        s->num[i] = a / g; s->den[i] = b / g;
        s->ratio[i] = (float)s->num[i] / (float)s->den[i];
        int st = (r->step - r0->step + 12) % 12;
        s->et[i] = fexp2((float)st / 12.f);
        s->wt[i] = weight_of(s->num[i], s->den[i]);
    }
    s->n = n; s->rot = rot;
    if (rot) snprintf(s->name, sizeof s->name, "%s /%d", d->name, rot + 1);
    else snprintf(s->name, sizeof s->name, "%s", d->name);
}
void scale_get(int index, Scale *s) { scale_get_rot(index, 0, s); }
