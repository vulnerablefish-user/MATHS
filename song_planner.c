/* SPDX-License-Identifier: MPL-2.0 */
#include "song_planner.h"

#define PLANNER_NO_REPEAT SONG_PROJECT_NO_REPEAT

static uint32_t planner_mix(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7FEB352Du;
    x ^= x >> 15;
    x *= 0x846CA68Bu;
    x ^= x >> 16;
    return x;
}

static uint32_t planner_next(uint32_t *state)
{
    uint32_t x = *state;
    if (x == 0u) x = 0x6D2B79F5u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static unsigned planner_rand(uint32_t *state, unsigned limit)
{
    return limit ? (unsigned)(planner_next(state) % limit) : 0u;
}

static unsigned planner_clamp(int value)
{
    if (value < 0) return 0u;
    if (value > 3) return 3u;
    return (unsigned)value;
}

static unsigned planner_objective(uint8_t packed, unsigned index)
{
    return (unsigned)((packed >> (index * 2u)) & 3u);
}

static uint8_t planner_set_objective(uint8_t packed, unsigned index, unsigned value)
{
    unsigned shift = index * 2u;
    return (uint8_t)((packed & (uint8_t)~(3u << shift)) |
                     (uint8_t)((value & 3u) << shift));
}

static uint8_t planner_objectives(uint8_t base, unsigned role, unsigned profile,
                                  unsigned section_index, unsigned section_count)
{
    int v[4];
    unsigned i;
    for (i = 0; i < 4u; ++i) v[i] = (int)planner_objective(base, i);

    switch (role) {
    case SONG_PLANNER_ROLE_INTRO:
        v[0] -= 1; v[2] -= 1; break;
    case SONG_PLANNER_ROLE_ESTABLISHMENT:
        break;
    case SONG_PLANNER_ROLE_DEVELOPMENT:
        if ((section_index & 1u) != 0u) v[3] += 1;
        else v[1] += 1;
        break;
    case SONG_PLANNER_ROLE_BUILD:
        v[0] += 1; v[1] += 1; break;
    case SONG_PLANNER_ROLE_PEAK:
        v[0] += 1;
        if (profile == SONG_PLANNER_PROFILE_DANCE) v[2] += 1;
        break;
    case SONG_PLANNER_ROLE_BREAKDOWN:
        v[0] -= 1; v[2] -= 1; v[1] += 1; break;
    case SONG_PLANNER_ROLE_RESOLUTION:
        v[0] -= 1; v[1] -= 1; break;
    case SONG_PLANNER_ROLE_OUTRO:
        v[0] -= 1; v[2] -= 1; v[3] -= 1; break;
    default: break;
    }

    /* Cyclic and spacious strategies deliberately avoid a compulsory climb. */
    if (profile == SONG_PLANNER_PROFILE_CYCLIC && role == SONG_PLANNER_ROLE_DEVELOPMENT)
        v[0] = (int)planner_objective(base, 0);
    if (profile == SONG_PLANNER_PROFILE_SPACIOUS && role == SONG_PLANNER_ROLE_PEAK)
        v[2] = (int)planner_objective(base, 2);
    (void)section_count;
    for (i = 0; i < 4u; ++i)
        base = planner_set_objective(base, i, planner_clamp(v[i]));
    return base;
}

static unsigned planner_first_scene(uint8_t mask)
{
    unsigned i;
    for (i = 0; i < 4u; ++i) if (mask & (1u << i)) return i;
    return 0u;
}

static unsigned planner_popcount(uint8_t mask)
{
    unsigned n = 0u;
    while (mask) { n += (unsigned)(mask & 1u); mask >>= 1; }
    return n;
}

static unsigned planner_scene_distance(const song_planner_brief_t *b,
                                       unsigned a, unsigned c)
{
    unsigned i, score = 0u;
    if (b->scene_params[a] && b->scene_params[c]) {
        for (i = 0; i < b->parameter_count; ++i) {
            unsigned x = b->scene_params[a][i];
            unsigned y = b->scene_params[c][i];
            score += x > y ? x - y : y - x;
        }
    }
    if (b->scene_macros[a] && b->scene_macros[c]) {
        for (i = 0; i < b->macro_count; ++i) {
            int x = b->scene_macros[a][i];
            int y = b->scene_macros[c][i];
            score += (unsigned)(x > y ? x - y : y - x) * 257u;
        }
    }
    return score;
}

static unsigned planner_choose_scene(const song_planner_brief_t *b,
                                     uint32_t *rng, unsigned previous,
                                     unsigned section_index, unsigned profile)
{
    unsigned candidates[4], n = 0u, i, chosen;
    for (i = 0; i < 4u; ++i)
        if (b->scene_mask & (1u << i)) candidates[n++] = i;
    if (n <= 1u) return candidates[0];

    if (profile == SONG_PLANNER_PROFILE_CYCLIC ||
        (profile == SONG_PLANNER_PROFILE_SPACIOUS && (section_index & 1u) == 0u)) {
        unsigned best = 0xFFFFFFFFu;
        chosen = candidates[0];
        for (i = 0; i < n; ++i) {
            unsigned s = candidates[i];
            unsigned d = planner_scene_distance(b, previous, s);
            if (s == previous) d = 0u;
            if (d < best) { best = d; chosen = s; }
        }
        return chosen;
    }

    if (profile == SONG_PLANNER_PROFILE_DANCE || profile == SONG_PLANNER_PROFILE_GROOVE) {
        unsigned best = 0u;
        chosen = candidates[0];
        for (i = 0; i < n; ++i) {
            unsigned s = candidates[i];
            unsigned d = planner_scene_distance(b, previous, s);
            if (d > best) { best = d; chosen = s; }
        }
        if (best == 0u) return candidates[planner_rand(rng, n)];
        return chosen;
    }
    return candidates[planner_rand(rng, n)];
}

static unsigned planner_choose_archetype(const song_planner_brief_t *b,
                                         uint32_t *rng, unsigned scenes)
{
    if (b->archetype != SONG_PLANNER_ARCHETYPE_AUTO) return b->archetype;
    if (b->strategy_profile == SONG_PLANNER_PROFILE_CYCLIC)
        return SONG_PLANNER_ARCHETYPE_CYCLIC;
    if (b->strategy_profile == SONG_PLANNER_PROFILE_SPACIOUS)
        return scenes >= 3u ? SONG_PLANNER_ARCHETYPE_EVOLVING : SONG_PLANNER_ARCHETYPE_TRADITIONAL;
    if (b->strategy_profile == SONG_PLANNER_PROFILE_DANCE)
        return SONG_PLANNER_ARCHETYPE_CLUB;
    return (planner_rand(rng, 4u) == 0u) ? SONG_PLANNER_ARCHETYPE_EXPERIMENTAL :
                                           SONG_PLANNER_ARCHETYPE_TRADITIONAL;
}

static unsigned planner_make_roles(unsigned archetype, unsigned sections,
                                   uint32_t *rng, uint8_t *roles)
{
    static const uint8_t traditional[] = {0, 1, 2, 3, 4, 5, 6, 7};
    static const uint8_t club[] = {0, 1, 2, 3, 4, 2, 4, 5};
    static const uint8_t evolving[] = {0, 1, 2, 2, 3, 4, 5, 6};
    static const uint8_t cyclic[] = {1, 2, 1, 2, 1, 2, 1, 6};
    static const uint8_t experimental[] = {0, 2, 5, 3, 2, 4, 1, 6};
    const uint8_t *src;
    unsigned src_count, i;
    switch (archetype) {
    case SONG_PLANNER_ARCHETYPE_CLUB: src = club; src_count = sizeof(club); break;
    case SONG_PLANNER_ARCHETYPE_EVOLVING: src = evolving; src_count = sizeof(evolving); break;
    case SONG_PLANNER_ARCHETYPE_CYCLIC: src = cyclic; src_count = sizeof(cyclic); break;
    case SONG_PLANNER_ARCHETYPE_EXPERIMENTAL: src = experimental; src_count = sizeof(experimental); break;
    default: src = traditional; src_count = sizeof(traditional); break;
    }
    for (i = 0; i < sections; ++i) {
        unsigned pos = sections <= src_count ?
            (i * (src_count - 1u)) / (sections > 1u ? sections - 1u : 1u) :
            i % src_count;
        roles[i] = src[pos];
    }
    if (archetype == SONG_PLANNER_ARCHETYPE_EXPERIMENTAL && sections > 3u)
        roles[2u + planner_rand(rng, sections - 2u)] = SONG_PLANNER_ROLE_BREAKDOWN;
    if (sections >= 2u) {
        roles[0] = archetype == SONG_PLANNER_ARCHETYPE_CYCLIC ?
                   SONG_PLANNER_ROLE_ESTABLISHMENT : SONG_PLANNER_ROLE_INTRO;
        if (archetype != SONG_PLANNER_ARCHETYPE_CYCLIC)
            roles[sections - 1u] = SONG_PLANNER_ROLE_OUTRO;
    }
    return sections;
}

static unsigned planner_section_count(const song_planner_brief_t *b,
                                      unsigned archetype, uint32_t *rng)
{
    unsigned min_count, max_count, count;
    switch (archetype) {
    case SONG_PLANNER_ARCHETYPE_CYCLIC: min_count = 2u; max_count = 4u; break;
    case SONG_PLANNER_ARCHETYPE_EVOLVING: min_count = 3u; max_count = 6u; break;
    case SONG_PLANNER_ARCHETYPE_CLUB: min_count = 4u; max_count = 7u; break;
    case SONG_PLANNER_ARCHETYPE_EXPERIMENTAL: min_count = 4u; max_count = 7u; break;
    default: min_count = 4u; max_count = 7u; break;
    }
    if (b->length_bars < min_count * 2u) min_count = (b->length_bars + 1u) / 2u;
    if (min_count < 1u) min_count = 1u;
    max_count = b->length_bars / 2u;
    if (max_count > 8u) max_count = 8u;
    if (max_count < min_count) max_count = min_count;
    count = min_count + planner_rand(rng, max_count - min_count + 1u);
    if (count > SONG_PROJECT_MAX_SECTIONS) count = SONG_PROJECT_MAX_SECTIONS;
    return count;
}

static void planner_lengths(uint8_t total, unsigned count, uint32_t *rng,
                            uint8_t *lengths)
{
    unsigned remaining = total, i;
    for (i = 0; i < count; ++i) {
        unsigned left = count - i - 1u;
        unsigned min_len = 1u;
        unsigned max_len = remaining - left;
        unsigned target = remaining / (count - i);
        unsigned spread = target > 2u ? target / 2u : 1u;
        unsigned lo = target > spread ? target - spread : min_len;
        unsigned hi = target + spread;
        unsigned len;
        if (i == count - 1u) {
            lengths[i] = (uint8_t)remaining;
            remaining = 0u;
            continue;
        }
        if (lo < min_len) lo = min_len;
        if (hi > max_len) hi = max_len;
        if (hi < lo) hi = lo;
        len = lo + planner_rand(rng, hi - lo + 1u);
        lengths[i] = (uint8_t)len;
        remaining -= len;
    }
}

int song_planner_generate(const song_planner_brief_t *b, song_project_t *project)
{
    song_project_t out;
    uint8_t roles[SONG_PROJECT_MAX_SECTIONS];
    uint8_t lengths[SONG_PROJECT_MAX_SECTIONS];
    uint32_t generation_seed, structural_seed, gesture_seed, rng;
    unsigned scenes, archetype, count, i, bar, previous_scene;


    if (!b || !project || b->source_slot >= 64u || b->length_bars == 0u ||
        b->length_bars > SONG_PROJECT_MAX_BARS || b->scene_mask == 0u ||
        (b->scene_mask & 0xF0u) != 0u || b->strategy_profile > SONG_PLANNER_PROFILE_CYCLIC ||
        (b->archetype != SONG_PLANNER_ARCHETYPE_AUTO &&
         b->archetype > SONG_PROJECT_ARCHETYPE_MAX))
        return 0;
    for (i = 0; i < 4u; ++i) {
        if ((b->scene_mask & (1u << i)) &&
            ((b->parameter_count && !b->scene_params[i]) ||
             (b->macro_count && !b->scene_macros[i]))) return 0;
    }

    scenes = planner_popcount(b->scene_mask);
    generation_seed = planner_mix(b->seed ^ 0xA341316Cu);
    structural_seed = planner_mix(b->seed ^ 0xC8013EA4u);
    gesture_seed = planner_mix(b->seed ^ 0xAD90777Du);
    rng = structural_seed;
    if (rng == 0u) rng = 0x6D2B79F5u;
    archetype = planner_choose_archetype(b, &rng, scenes);
    count = planner_section_count(b, archetype, &rng);
    planner_make_roles(archetype, count, &rng, roles);
    planner_lengths(b->length_bars, count, &rng, lengths);

    song_project_bytes_zero((uint8_t *)&out, sizeof(out));
    out.source_slot = b->source_slot;
    out.source_fingerprint = b->source_fingerprint;
    out.seed = b->seed;
    out.page_count = (uint8_t)((b->length_bars + SONG_PROJECT_BARS_PER_PAGE - 1u) /
                               SONG_PROJECT_BARS_PER_PAGE);
    out.revision = 1u;
    out.archetype = (uint8_t)archetype;
    out.strategy = b->strategy_profile;
    out.generation_options = b->generation_options;
    out.generated_section_count = (uint8_t)count;
    out.section_count = (uint8_t)count;
    out.planner_version = SONG_PLANNER_VERSION;
    out.generation_stream_seed = generation_seed;
    out.structural_stream_seed = structural_seed;
    out.gesture_stream_seed = gesture_seed;
    out.blueprint_revision = 1u;

    bar = 0u;
    previous_scene = 0u;
    for (i = 0; i < count; ++i) {
        song_project_section_t *s = &out.sections[i];
        unsigned scene = i == 0u ?
            planner_first_scene(b->scene_mask) :
            planner_choose_scene(b, &rng, previous_scene, i, b->strategy_profile);
        s->start_bar = (uint8_t)bar;
        s->length_bars = lengths[i];
        s->scene = (uint8_t)scene;
        s->role = roles[i];
        s->objectives = planner_objectives(b->objectives, roles[i],
                                           b->strategy_profile, i, count);
        s->flags = 0u;
        s->repeat_ref = PLANNER_NO_REPEAT;
        s->repeat_count = 0u;
        if (archetype == SONG_PLANNER_ARCHETYPE_CYCLIC && i >= 2u)
            s->repeat_ref = (uint8_t)(i & 1u);
        else if (i >= 3u && roles[i] == SONG_PLANNER_ROLE_DEVELOPMENT &&
                 (planner_next(&rng) & 3u) == 0u)
            s->repeat_ref = (uint8_t)(i - 2u);
        previous_scene = scene;
        bar += lengths[i];
    }
    for (i = 0; i < count; ++i) out.generated_sections[i] = out.sections[i];

    for (i = 0; i < out.page_count; ++i) {
        unsigned page_bar = i * SONG_PROJECT_BARS_PER_PAGE;
        unsigned sidx = 0u;
        while (sidx + 1u < count &&
               page_bar >= (unsigned)out.sections[sidx].start_bar + out.sections[sidx].length_bars)
            ++sidx;
        out.pages[i].scene = out.sections[sidx].scene;
        out.pages[i].objectives = out.sections[sidx].objectives;
        out.pages[i].role = out.sections[sidx].role;
        out.pages[i].flags = 0u;
    }
    if (!song_project_validate(&out)) return 0;
    *project = out;
    return 1;
}
