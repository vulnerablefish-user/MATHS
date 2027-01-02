/* SPDX-License-Identifier: MPL-2.0 */
/* MANIFOLD for the M-VAVE FM-1 (fm1-base). The engine (dsp/) runs in the audio interrupt; this file is the rest:
 * the panel, the screen, MIDI, patches and scenes, Bluetooth audio and the profiler. Part of the platform's unity
 * build (device/unity.c, host/plat_host.c): gfx.c, announce.c and touch.h are in scope.
 *
 * Sharing between the main loop and the audio interrupt:
 *   - the main loop never writes the engine. Every change goes through a small queue (cmd()) that app_render
 *     drains at the start of each block, so a parameter, a note, a scene or a whole patch lands between blocks.
 *   - the main loop reads the engine freely (values, node levels, the profiler's sums): a torn read of a float
 *     costs one frame of a wrong number on the screen, nothing more.
 *   - a rebuild (new scale, engine, surface...) is too long for the interrupt (~15 ms): the render goes silent and
 *     raises S.build_req, the main loop builds (synth_build_now), the render carries on. */
#include <stddef.h>                     /* offsetof (patch_up) */
#include "plat.h"
#include "fastmath.h"
#include "dsp/synth.h"
#include "song_clock.h"
#include "song_grid.h"
#include "song_scheduler.h"
#include "song_gesture_director.h"
#include "song_project.h"
#include "song_director_settings.h"
#include "song_section_director.h"
#include "song_opportunity_detector.h"
#include "song_gesture_evaluator.h"
#include "song_gesture_profile.h"
#include "song_budget.h"
#include "sample_config.h"
/* SONG_BUDGET_9DA: production accounting in firmware unity build. */
#include "song_budget.c"
/* SONG_ARRANGEMENT_MEMORY_9DB: production history in firmware unity build. */
#include "song_arrangement_memory.h"
#include "song_arrangement_memory.c"
/* SONG_SECTION_DIRECTOR_9A: production state machine in unity build. */
#include "song_section_director.c"
#include "song_opportunity_detector.c"
#include "song_gesture_evaluator.c"
#include "song_gesture_profile.c"
#include "song_planner.h"
/* SONG_PROJECT_CREATION_8D1: firmware unity implementation. */
#include "song_planner.c"
#include "song_blueprint.h"
/* SONG_PROJECT_SAVE_8D2: unity-build Blueprint editor support. */
#include "song_blueprint.c"
#include "song_event_catalog.h"
#include "song_event_catalog.c"
#include "song_event_player.h"
#include "song_phrase.h"
#include "song_event_player.c"
/* Stage 10C: runtime-only grid, scheduler and Director implementation. */
#include "song_grid.c"
#include "song_scheduler.c"
#include "song_gesture_director.c"
/* Stage 1C: read-only sample-bank flash access and validation. */
#include "sample_bank.c"
#include "sample_bank_upload.c"

/* ------------------------------------------------------------------ the engine --- */
static Synth S __attribute__((section(".pool")));
static maths_sample_config_t sample_config_ui __attribute__((section(".pool"))); /* main-loop shadow; audio changes still travel through cmd() */

/* Stage 10C: coherent clock view shared by the DSP render ISR and main loop.
 * The ISR is the sole writer. An odd sequence means publication is in progress;
 * the main-loop reader retries if an interrupt overlaps its copy. */
static volatile uint32_t song_clock_seq;
static volatile song_clock_snapshot_t song_clock_snapshot;

/* Called from the render path after the DSP block has completed. Never waits. */
static void song_clock_publish(void)
{
    ++song_clock_seq;                 /* odd: publication in progress */
    __asm__ volatile("" ::: "memory");
    song_clock_snapshot.bar = S.meter.bar;
    song_clock_snapshot.tau = S.meter.tau;
    song_clock_snapshot.transport = (uint8_t)(S.transport != 0);
    song_clock_snapshot.discontinuity = S.clock_generation;
    __asm__ volatile("" ::: "memory");
    ++song_clock_seq;                 /* even: complete snapshot */
}

/* Main-loop reader: retry if the audio interrupt publishes during the copy. */
void song_clock_read(song_clock_snapshot_t *out)
{
    uint32_t before, after;
    if (!out) return;
    for (;;) {
        before = song_clock_seq;
        if (before & 1u) continue;
        __asm__ volatile("" ::: "memory");
        out->bar = song_clock_snapshot.bar;
        out->tau = song_clock_snapshot.tau;
        out->transport = song_clock_snapshot.transport;
        out->discontinuity = song_clock_snapshot.discontinuity;
        __asm__ volatile("" ::: "memory");
        after = song_clock_seq;
        if (before == after && !(after & 1u)) return;
    }
}
/* Main-loop mirror of the shared Sequence settings; Synth is updated through the command queue. */
static uint8_t seq_formula_ui, seq_voicing_ui;
static uint8_t seq_arp_ui[NUM_LAYERS];
static const char *const SEQ_CHORD_N[] = {
    "None", "1-3-5", "1-4-5", "1-3-6", "1-4-6", "1-2-5", "1-3-4",
    "1-3-5-7", "1-3-5-6", "1-4-5-7", "1-3-6-8", "1-4-6-8", "1-3-5-8"
};
static const char *const SEQ_VOICING_N[] = {"Close", "Spread", "Open"};
static const char *const SEQ_ARP_N[] = {
    "Off", "As played", "Up", "Down", "Up-Down", "Random", "Oct up", "Oct down"
};
static const char *const SEQ_NOTE_N[12] = {
    "C", "Db", "D", "Eb", "E", "F", "Gb", "G", "Ab", "A", "Bb", "B"
};
#define NUM_SEQ_CHORDS ((int)(sizeof SEQ_CHORD_N / sizeof SEQ_CHORD_N[0]))
#define NUM_SEQ_VOICINGS ((int)(sizeof SEQ_VOICING_N / sizeof SEQ_VOICING_N[0]))

#define BUDGET_US ((uint32_t)(APP_BLOCK * 1000000u / 44100u))   /* one block's time: 2902 us at 128 frames */
#define BARRIER() __asm__ volatile("" ::: "memory")

/* ------------------------------------------------------------------ accent colors --- */
/* The three neutral palette entries stay fixed; both accent slots are independent. */
static const uint16_t UI_ACCENT_COLORS[] = {
    RGB(64, 168, 232), RGB(168, 226, 255),   /* Glacier */
    RGB(232, 128, 32), RGB(255, 196, 96),    /* Ember */
    RGB(88, 196, 108), RGB(176, 248, 184),   /* Moss */
    RGB(228, 88, 132), RGB(255, 168, 196),   /* Rose */
    RGB(148, 112, 240), RGB(208, 184, 255),  /* Violet */
    RGB(240, 100, 64), RGB(255, 208, 128),   /* Sunset */
    RGB(40, 168, 168), RGB(128, 236, 220),   /* Lagoon */
    RGB(204, 164, 40), RGB(255, 228, 128),   /* Gold */
    RGB(184, 184, 192), RGB(244, 244, 248),  /* Mono */
};
#define NUI_ACCENT_COLORS ((int)(sizeof UI_ACCENT_COLORS / sizeof UI_ACCENT_COLORS[0]))

/* the engine's tick and render run from RAM, out of this code's direct call range: through a pointer */
static inline __attribute__((always_inline)) void *app_far(void *p) { void *volatile q = p; return q; }
static void theme_apply(int color1, int color2)
{
    color1 = color1 < 0 ? 0 : color1 % NUI_ACCENT_COLORS;
    color2 = color2 < 0 ? 1 : color2 % NUI_ACCENT_COLORS;
    pal[0] = RGB(34, 34, 40);
    pal[1] = RGB(76, 76, 86);
    pal[2] = RGB(156, 156, 166);
    pal[3] = UI_ACCENT_COLORS[color2]; /* Layer 2 / dim accent */
    pal[4] = UI_ACCENT_COLORS[color1]; /* Layer 1 / hi accent */
}

/* ------------------------------------------------------------------ settings --- */
#define SET_MAGIC 0x4D4E4632u            /* "MNF2" */
typedef struct {
    uint32_t magic;
    uint32_t seed;                       /* the last roll: the same patch at the next power-on */
    int8_t vel;                          /* (1.0.12) key velocity: 0 Soft, 1 Normal, 2 Hard, 3 Fixed */
    uint8_t style;
    uint8_t cap_pad, cap_uni, cap_nodes; /* cap_uni stores split point (lower-key count) */
    uint8_t ws_os, rv_full, cpu2;     /* rv_full stores split lower-layer: 0=L1, 1=L2 */
    uint8_t midi_ch;                     /* 0 = omni, 1..16 */
    int8_t last_patch;                   /* -1: none loaded; boot rolls set.seed */
    uint8_t color1;                      /* (settings v13) independent Color 1 accent index */
    uint8_t bt_on, bt_auto;              /* Bluetooth radio at power-on; reconnect the last audio device */
    uint8_t midi_out;                    /* MIDI out's notes: 0 none, 1 the keys, 2 the keys and the layers (1.0.6) */
    uint8_t setup_sub;                   /* the setup page last shown (HOME twice lands there) */
    uint8_t governor_depth;               /* (settings v14: 0 Relaxed, 1 Normal, 2 Strict) */
    uint8_t keys_to;                     /* the keys play layer 1 (0), layer 2 (1), both (2) or the drums (3) */
    uint8_t ver;                         /* settings version: 5 keys; 6 MIDI; 7 Velocity; 8 EQ; 9 Setup; 10 Split; 11 MIDI mode CCs */
    /* (1.0.6) MIDI out */
    uint8_t mo_mpe;                      /* the notes as MPE (just pitches) */
    uint8_t mo_drums;                    /* 0 off, 1 the kit's notes, 2 pitched (the note each hit lands on) */
    uint8_t mo_sync;                     /* bit 0 the knobs (CC 21..24), bit 1 the clock */
    uint8_t mo_floor;                    /* dB under a layer's peak where its notes start: 12 .. 36 */
    uint8_t mo_rate;                     /* new notes a second a layer: 6 12 24 48 96, no cap (MO_RATE) */
    uint8_t mo_level;                    /* a note's level as it moves: pressure (MPE) or poly aftertouch */
    uint8_t mo_ch[4];                    /* Standard: the channels (0-based) of layer 1, layer 2, the keys, the drums */
    uint8_t mo_kit[NUM_DRUMS];           /* the kit's notes: kick, snare, hat, tom */

    uint8_t clk_in;                      /* (1.0.12) MIDI clock in: 0 off, 1 follow */
    uint8_t drum_midi;                   /* Drums: 0 sound, 1 MIDI only */
    uint8_t gen_still;                   /* Stopped: 0 moving, 1 still */
    uint8_t key_lock;                    /* Key lock: 0 off, 1 on */
    uint8_t eq_cut;                      /* Master EQ low cut: 0 off, 1..4 = 25/30/40/60 Hz */
    int8_t eq_bass;                      /* Master EQ bass: -9..+6 dB */
    uint8_t eq_mud;                      /* Master EQ mud reduction: 0..9 dB */
    int8_t eq_air;                       /* Master EQ air: -6..+9 dB */
    uint8_t midi_perf_cc;                 /* enabled Home Perform commands: ENV, SEQ, ARP, LFO (bits 0..3) */
    uint8_t color2;                       /* (settings v13) independent Color 2 accent index */
} settings_t;
#define SET_SIZE_5 ((offsetof(settings_t, ver) + 1u + 3u) & ~3u)   /* (1.0.5's size: up to ver, padded: 28) */

#define SET_SIZE_6 offsetof(settings_t, clk_in)
#define SET_SIZE_7 offsetof(settings_t, eq_cut)
_Static_assert(offsetof(settings_t, clk_in) == 40u, "1.0.6 to 1.0.11 settings are 40 bytes");
_Static_assert(offsetof(settings_t, eq_cut) == 44u, "1.0.12 settings are 44 bytes");
_Static_assert(sizeof(settings_t) == 52u, "current settings are 52 bytes");
static settings_t set;
static uint8_t set_dirty;
int manifold_bt_on(void) { return set.bt_on; }

/* MATHS_SNARE_HAT_NOISE_REMOVED_20261227 */
/* a patch: every parameter, the matrix, the macros, the locks and four scenes */
#define PATCH_MAGIC 0x4D4E5049u          /* in-memory patch image (MNPI) */
#define PATCH_DISK_MAGIC 0x4D4E5032u     /* compact flash image (MNP2), half-float matrix depths + pulse seed */
#define PATCH_MAGIC_G 0x4D4E5047u        /* "MNPG" (1.0.6, 1.0.7): MNP9 with the patterns' 20, the colour's 12, the undertones' 4, Balance's 2
                                            and Dry after: read, its patterns moved to the new library */
#define PATCH_MAGIC_F 0x4D4E5046u        /* "MNPF" (1.0.5): read, wet */
#define PATCH_MAGIC_E 0x4D4E5045u        /* "MNPE": a 1.0.5 test build's, before Balance: read, it at its default */
#define PATCH_MAGIC_D 0x4D4E5044u        /* "MNPD": a 1.0.5 test build's, before the undertones: read, those at their defaults */
#define PATCH_MAGIC_C 0x4D4E5043u        /* "MNPC": a 1.0.5 test build's, before the hits' colour: read, those at their defaults */
#define PATCH_MAGIC_A 0x4D4E5041u        /* "MNPA": the 1.0.5 test builds' before the voices' colour: read, those at their defaults */
#define PATCH_MAGIC_9 0x4D4E5039u        /* "MNP9": 175 parameters, the tempo 10..180: read, the new ones at their defaults */
#define PATCH_MAGIC_8 0x4D4E5038u        /* "MNP8": the same, the tempo 60..180: read, its tempo moved to the new range */
#define PATCH_MAGIC_B 0x4D4E5042u        /* "MNPB": a withdrawn test build's (MNPA and 20 drum-hit parameters after it):
                                            read, those 20 dropped, so a patch saved there is neither lost nor erased */
#define NUM_PARAMS_B (NUM_PARAMS_A + 20)
#define NSCENE 4
typedef struct {
    uint32_t magic;
    uint16_t nparams, nslots;
    uint32_t seed;
    uint8_t style, scene_set, rsv[2], pulse_seed;
    float p[NUM_PARAMS];
    ModSlot slot[MOD_SLOTS];
    int8_t kpath[NUM_PARAMS][KNOB_WP];
    float macro[NUM_MACRO];
    uint8_t locked[NUM_SECTIONS];
    uint16_t scene[NSCENE][NUM_PARAMS];  /* normalized, 0..65535 */
    int8_t scene_macro[NSCENE][NUM_MACRO];
    uint32_t vocab_mask[NUM_LAYERS];
    uint8_t vocab_count[NUM_LAYERS];
    uint8_t vocab_notes[NUM_LAYERS][16];
    maths_sample_config_t sample_config;
} patch_t;
/* Flash stores the same patch fields, but each matrix depth is IEEE-754 binary16.
   The live Synth/ModSlot representation remains float and is never quantized. */
typedef struct { uint8_t src, dst; uint16_t depth; } patch_slot_disk_t;
typedef struct {
    uint32_t magic; uint16_t nparams, nslots; uint32_t seed;
    uint8_t style, scene_set, rsv[2], pulse_seed;
    float p[NUM_PARAMS];
    patch_slot_disk_t slot[MOD_SLOTS];
    int8_t kpath[NUM_PARAMS][KNOB_WP];
    float macro[NUM_MACRO];
    uint8_t locked[NUM_SECTIONS];
    uint16_t scene[NSCENE][NUM_PARAMS];
    int8_t scene_macro[NSCENE][NUM_MACRO];
    uint32_t vocab_mask[NUM_LAYERS];
    uint8_t vocab_count[NUM_LAYERS];
    uint8_t vocab_notes[NUM_LAYERS][16];
    maths_sample_config_t sample_config;
} patch_disk_t;
typedef char patch_slot_disk_fits[sizeof(patch_slot_disk_t) == 4u ? 1 : -1];
typedef char patch_disk_slot_offset[offsetof(patch_t, slot) == offsetof(patch_disk_t, slot) ? 1 : -1];
typedef char patch_disk_tail_size[(sizeof(patch_t) - offsetof(patch_t, kpath)) == (sizeof(patch_disk_t) - offsetof(patch_disk_t, kpath)) ? 1 : -1];
typedef char patch_disk_fits[sizeof(patch_disk_t) <= PLAT_STORE_MAX ? 1 : -1];
typedef struct {
    uint32_t magic; uint16_t nparams, nslots; uint32_t seed;
    uint8_t style, scene_set, rsv[2], pulse_seed;
    float p[NUM_PARAMS];
    patch_slot_disk_t slot[MOD_SLOTS];
    int8_t kpath[NUM_PARAMS][KNOB_WP];
    float macro[NUM_MACRO];
    uint8_t locked[NUM_SECTIONS];
    uint16_t scene[NSCENE][NUM_PARAMS];
    int8_t scene_macro[NSCENE][NUM_MACRO];
    uint32_t vocab_mask[NUM_LAYERS];
    uint8_t vocab_count[NUM_LAYERS];
    uint8_t vocab_notes[NUM_LAYERS][16];
} patch_disk_v3_t;
typedef struct {
    uint32_t magic; uint16_t nparams, nslots; uint32_t seed;
    uint8_t style, scene_set, rsv[2], pulse_seed;
    float p[NUM_PARAMS];
    patch_slot_disk_t slot[MOD_SLOTS];
    int8_t kpath[NUM_PARAMS][KNOB_WP];
    float macro[NUM_MACRO];
    uint8_t locked[NUM_SECTIONS];
    uint16_t scene[NSCENE][NUM_PARAMS];
    int8_t scene_macro[NSCENE][NUM_MACRO];
    uint32_t vocab_mask[NUM_LAYERS];
    uint8_t vocab_count[NUM_LAYERS];
    uint8_t vocab_notes[NUM_LAYERS][16];
    uint8_t noise_cfg[2][3];
} patch_disk_legacy_t;
typedef char patch_legacy_slot_offset[offsetof(patch_disk_legacy_t, slot) == offsetof(patch_disk_t, slot) ? 1 : -1];
typedef char patch_v3_slot_offset[offsetof(patch_disk_v3_t, slot) == offsetof(patch_disk_t, slot) ? 1 : -1];
typedef char patch_v3_size_before_sample[(sizeof(patch_disk_t) - sizeof(maths_sample_config_t)) == sizeof(patch_disk_v3_t) ? 1 : -1];
typedef char patch_legacy_kpath_offset[offsetof(patch_disk_legacy_t, kpath) == offsetof(patch_disk_t, kpath) ? 1 : -1];
typedef char patch_legacy_tail_offset[offsetof(patch_disk_legacy_t, vocab_notes) == offsetof(patch_disk_t, vocab_notes) ? 1 : -1];
typedef char patch_legacy_size_before_sample[(sizeof(patch_disk_legacy_t) >= sizeof(patch_disk_v3_t) && sizeof(patch_disk_legacy_t) < sizeof(patch_disk_t)) ? 1 : -1];
/* the older layouts, read and then laid out as patch_t (patch_up9, patch_upA): MNP9 and MNP8's (175 parameters),
   MNPA's (195) */
#define PATCH_OLD(T, NP) typedef struct { \
    uint32_t magic; uint16_t nparams, nslots; uint32_t seed; uint8_t style, scene_set, rsv[2]; \
    float p[NP]; ModSlot slot[MOD_SLOTS]; int8_t kpath[NP][KNOB_WP]; float macro[NUM_MACRO]; \
    uint8_t locked[NUM_SECTIONS]; uint16_t scene[NSCENE][NP]; int8_t scene_macro[NSCENE][NUM_MACRO]; } T
PATCH_OLD(patch9_t, NUM_PARAMS_9);
PATCH_OLD(patchA_t, NUM_PARAMS_A);
PATCH_OLD(patchC_t, NUM_PARAMS_C);
PATCH_OLD(patchD_t, NUM_PARAMS_D);
PATCH_OLD(patchE_t, NUM_PARAMS_E);
PATCH_OLD(patchF_t, NUM_PARAMS_F);
#undef PATCH_OLD
static patch_t pbuf __attribute__((section(".pool")));                     /* the patch in flight: a save's copy, or a load the render takes */
static patch_t undo_buf __attribute__((section(".pool")));                 /* the patch as it was before the last roll */
static uint8_t undo_ok;
static uint32_t rolls;                   /* rolls sent to the engine (the host's tests count them) */
static volatile uint8_t pbuf_busy;       /* 1: the render has a load queued from pbuf */
static uint64_t patch_here;              /* bit k: slot k holds a patch (slots 0..63: bank k / 16, key k % 16) */
/* Two bits per logical slot: EMPTY, PATCH, SONG_PROJECT or INVALID. */
enum { SLOT_EMPTY, SLOT_PATCH, SLOT_SONG_PROJECT, SLOT_INVALID };
static uint8_t slot_inventory_bits[(N_PATCH + 3u) / 4u]; /* 16 bytes for 64 slots */
static uint8_t backup_hold;              /* fm1-base backup: freeze persistent writes during the stream */
static uint8_t bank;                     /* the active bank (0..3: A..D): SAVE + key and HOME + key use its 16 slots */
static int8_t selected_project = -1;     /* selected Song Project; independent of last_patch */
enum { PLAY_MODE_PATCH = 0u, PLAY_MODE_SONG = 1u };
static uint8_t playback_mode = PLAY_MODE_PATCH; /* global mode; independent of the current screen */
static uint8_t selected_project_source_slot;
static song_project_t song_project_work __attribute__((section(".pool")));
static uint8_t song_editor_active, song_editor_page, song_editor_selected, song_editor_source_slot;
static uint8_t song_director_settings_active, song_director_settings_pending;
static uint8_t song_director_settings_open_pending;
static uint8_t song_editor_home_chord_latched;
/* Stage 11 G0: structural mode is transient editor state, never project data. */
static uint8_t song_editor_structural_mode;
static uint8_t song_editor_blueprint_dirty;
/* G2 rollback is Blueprint-only; event edits are intentionally excluded. */
static struct {
    uint32_t revision;
    uint32_t blueprint_revision;
    uint8_t page_count;
    uint8_t section_count;
    song_project_section_t sections[SONG_PROJECT_MAX_SECTIONS];
    song_project_page_t pages[SONG_PROJECT_MAX_PAGES];
} song_editor_blueprint_snapshot;
static uint8_t song_editor_structural_op; /* 0 scene, 1 length, 2 split, 3 playback */
static uint8_t song_editor_split_pending;
static uint8_t song_editor_split_section;
static uint8_t song_editor_split_left_length;
static uint8_t song_editor_split_scene;
static uint8_t song_editor_split_role;
/* Stage 11E: page-scoped recovery state; one 16-event snapshot, not a second project. */
static song_project_event_t song_editor_page_snapshot[SONG_PROJECT_EVENTS_PER_PAGE];
static uint8_t song_editor_prompt; /* 0 none, 1 page navigation, 2 editor exit */
static uint8_t song_editor_pending_page;
#define SONG_EDITOR_PROMPT_NONE 0u
#define SONG_EDITOR_PROMPT_PAGE 1u
#define SONG_EDITOR_PROMPT_EXIT 2u
#define SONG_EDITOR_PROMPT_G_EXIT 3u
/* Stage 11B/11D: transient Event Dictionary cursor; never persisted. */
#define SONG_EDITOR_FAMILY_OFF 0xFFu
static uint8_t song_editor_family = SONG_EDITOR_FAMILY_OFF;
static uint8_t song_editor_event_id = 0u;
/* Stage 10C runtime ownership. These are transient; project data remains in song_project_work. */
static song_grid_t song_runtime_grid;
static song_event_player_t song_runtime_event_player;
/* Stage 12D shared authored-executor pool foundation.
 * The event player remains the lifecycle authority. These eight reusable slots
 * hold only work that has started and is still being executed. Project capacity
 * (384 records) is not runtime concurrency. A full pool refuses a new allocation;
 * it never evicts or overwrites an active slot.
 */
#define SONG_AUTHORED_EXECUTOR_CAPACITY 8u

typedef struct {
    uint8_t active;
    uint8_t event_id;
    uint8_t flags;             /* handler-defined state/ownership bits */
    uint8_t target_count;      /* zero..two independently owned parameters */
    uint16_t event_index;      /* authoritative index in song_project_work */
    uint8_t target_param[2];   /* parameter IDs, meaningful up to target_count */
    uint8_t owns_mask;         /* bit 0/1: this slot still owns target_param[] */
    uint8_t function;          /* captured generator Function where applicable */
    uint32_t project_generation;
    uint32_t discontinuity;
    uint32_t start_index;
    uint16_t duration;
    uint16_t reserved;
    float value[6];            /* two targets x {start, destination, last sent} */
} song_authored_executor_slot_t;

/* Find the unique slot for a player event. Event index is the stable identity;
 * event ID is checked too so a stale/reused index cannot alias another type. */
static inline song_authored_executor_slot_t *
song_runtime_authored_executor_find(
    song_authored_executor_slot_t *pool, unsigned event_index, unsigned event_id)
{
    unsigned i;
    if (!pool)
        return (song_authored_executor_slot_t *)0;
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &pool[i];
        if (slot->active && slot->event_index == event_index &&
            slot->event_id == event_id)
            return slot;
    }
    return (song_authored_executor_slot_t *)0;
}

/* Return an existing matching slot or claim the first free slot. NULL means
 * capacity is exhausted; callers must leave all existing slots untouched. */
static inline song_authored_executor_slot_t *
song_runtime_authored_executor_alloc(
    song_authored_executor_slot_t *pool, unsigned event_index, unsigned event_id)
{
    unsigned i;
    song_authored_executor_slot_t *free_slot =
        (song_authored_executor_slot_t *)0;
    song_authored_executor_slot_t *existing;
    if (!pool || event_index >= SONG_PROJECT_MAX_EVENTS || event_id > 0xFFu)
        return (song_authored_executor_slot_t *)0;
    existing = song_runtime_authored_executor_find(pool, event_index, event_id);
    if (existing)
        return existing;
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &pool[i];
        if (!slot->active) {
            free_slot = slot;
            break;
        }
    }
    if (!free_slot)
        return (song_authored_executor_slot_t *)0;
    memset(free_slot, 0, sizeof *free_slot);
    free_slot->active = 1u;
    free_slot->event_index = (uint16_t)event_index;
    free_slot->event_id = (uint8_t)event_id;
    return free_slot;
}

/* Release only the selected slot. No parameter writes or value restoration
 * happen here; the event handler owns those semantics before releasing it. */
static inline void
song_runtime_authored_executor_release(song_authored_executor_slot_t *slot)
{
    if (slot)
        memset(slot, 0, sizeof *slot);
}

static inline void song_runtime_authored_executor_release_all(
    song_authored_executor_slot_t *pool)
{
    if (pool)
        memset(pool, 0, sizeof(*pool) * SONG_AUTHORED_EXECUTOR_CAPACITY);
}

/* Shared active authored-event storage. Eight slots total across event types. */
static song_authored_executor_slot_t song_runtime_authored_executor_pool[
    SONG_AUTHORED_EXECUTOR_CAPACITY];

static inline int song_runtime_authored_executor_has_param(unsigned param_id)
{
    unsigned i, target;
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        const song_authored_executor_slot_t *slot =
            &song_runtime_authored_executor_pool[i];
        if (!slot->active)
            continue;
        for (target = 0u; target < slot->target_count && target < 2u; ++target)
            if ((slot->owns_mask & (uint8_t)(1u << target)) &&
                slot->target_param[target] == (uint8_t)param_id)
                return 1;
    }
    return 0;
}

/* Event 40 uses only the agreed curated destinations. The family arrays are
 * selector vocabulary, not a second depth table: every destination's maximum
 * comes from MOD_DST through synth_mod_destination_max_depth(). */
static const uint8_t song_event40_voice_destinations[] = {
    P_V1_CENTER, P_V1_BAND, P_V1_TILT, P_V1_WAVE, P_V1_PHASE,
    P_V1_SPIN, P_V1_TONE, P_V1_BLOOM, P_V1_WIDTH, P_V1_PLUCK, P_V1_DEPTH,
    P_V2_CENTER, P_V2_BAND, P_V2_TILT, P_V2_WAVE, P_V2_PHASE,
    P_V2_SPIN, P_V2_TONE, P_V2_WIDTH, P_V2_PLUCK, P_V2_DEPTH
};
static const uint8_t song_event40_generator_destinations[] = {
    P_G1_A, P_G1_B, P_G1_REACH, P_G1_ENERGY, P_G1_SPREAD, P_G1_CONTOUR,
    P_G2_A, P_G2_B, P_G2_REACH, P_G2_SPREAD
};
static const uint8_t song_event40_drum_destinations[] = {
    P_D1_DECAY, P_D2_SNAP, P_D2_BRIGHT, P_D2_OE,
    P_D3_DECAY, P_D3_BRIGHT, P_D3_VOICE, P_D3_OE, P_D4_VOICE
};
static const uint8_t song_event40_rhythm_destinations[] = {
    P_RH_DENS, P_RH_SWING, P_RH_FINE, P_RH_THREES, P_RH_TURN, P_RH_GRIP
};
static const uint8_t song_event40_effect_destinations[] = {
    P_FLT_CUT, P_FLT_RES, P_FZ_MIX, P_DL_SEND, P_DL_TIME, P_DL_TONE,
    P_RV_SEND, P_RV_SIZE, P_RV_MOD, P_RV_DAMP, P_CMP_PUMP
};

static unsigned song_event40_destination_count(unsigned family)
{
    switch (family) {
    case 0u: return (unsigned)(sizeof song_event40_voice_destinations / sizeof song_event40_voice_destinations[0]);
    case 1u: return (unsigned)(sizeof song_event40_generator_destinations / sizeof song_event40_generator_destinations[0]);
    case 2u: return (unsigned)(sizeof song_event40_drum_destinations / sizeof song_event40_drum_destinations[0]);
    case 3u: return (unsigned)(sizeof song_event40_rhythm_destinations / sizeof song_event40_rhythm_destinations[0]);
    case 4u: return (unsigned)(sizeof song_event40_effect_destinations / sizeof song_event40_effect_destinations[0]);
    default: return 0u;
    }
}

static int song_event40_destination(unsigned family, unsigned choice)
{
    const uint8_t *list = (const uint8_t *)0;
    unsigned count = song_event40_destination_count(family);
    if (choice >= count) return -1;
    switch (family) {
    case 0u: list = song_event40_voice_destinations; break;
    case 1u: list = song_event40_generator_destinations; break;
    case 2u: list = song_event40_drum_destinations; break;
    case 3u: list = song_event40_rhythm_destinations; break;
    case 4u: list = song_event40_effect_destinations; break;
    default: return -1;
    }
    return (int)list[choice];
}

static int song_runtime_authored_executor_has_macro(unsigned macro)
{
    unsigned i;
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        const song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        if (slot->active && slot->target_count == 0u &&
            (slot->event_id == 31u || slot->event_id == 37u || slot->event_id == 38u) &&
            slot->function == (uint8_t)macro && (slot->flags & 1u))
            return 1;
    }
    return 0;
}

static int song_runtime_authored_executor_has_temporary_route(unsigned route)
{
    unsigned i;
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        const song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        if (slot->active && slot->event_id == 40u && (slot->flags & 1u) &&
            slot->target_param[0] == (uint8_t)route)
            return 1;
    }
    return 0;
}

static int song_runtime_authored_executor_has_temporary_destination(unsigned destination)
{
    unsigned i;
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        const song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        if (slot->active && slot->event_id == 40u && (slot->flags & 1u) &&
            slot->function == (uint8_t)destination)
            return 1;
    }
    return 0;
}

static inline int song_runtime_authored_executor_has_layer(unsigned layer)
{
    unsigned i, target;
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        const song_authored_executor_slot_t *slot =
            &song_runtime_authored_executor_pool[i];
        if (!slot->active || slot->event_id != SONG_EVENT_ID_27)
            continue;
        for (target = 0u; target < slot->target_count && target < 2u; ++target)
            if ((slot->owns_mask & (uint8_t)(1u << target)) &&
                slot->target_param[target] == (uint8_t)layer)
                return 1;
    }
    return 0;
}

typedef struct {
    uint8_t active;
    uint8_t pending_g1;
    uint8_t pending_g2;
    uint8_t owns_g1;
    uint8_t owns_g2;
    uint16_t event_index;
    uint32_t project_generation;
    uint32_t discontinuity;
    float target_g1;
    float target_g2;
} song_authored_discrete_pair_runtime_t;
static song_authored_discrete_pair_runtime_t song_runtime_authored_envelope;
static song_authored_discrete_pair_runtime_t song_runtime_authored_erate;

/* Stage 12E-I-C Task 2: bounded scheduler storage. Admission remains serial
 * until Task 3 adds persistent READY records and serialized multi-start dispatch. */
static song_scheduler_pool_t song_runtime_scheduler_pool
    __attribute__((section(".pool")));
static song_gesture_director_t song_runtime_director;

/* Stage 10F-A: one active gesture, deliberately separate from the Director's
 * pending decision and the scheduler's single reservation. QUEUED is not ACTIVE:
 * only a later audio-thread acknowledgement may advance that state. */
typedef enum {
    SONG_GESTURE_RUNTIME_IDLE = 0,
    SONG_GESTURE_RUNTIME_READY,
    SONG_GESTURE_RUNTIME_QUEUED,
    SONG_GESTURE_RUNTIME_ACTIVE,
    SONG_GESTURE_RUNTIME_RESTORING,
    SONG_GESTURE_RUNTIME_HELD
} song_gesture_runtime_state_t;

typedef struct {
    uint32_t token;             /* Director/scheduler reservation token */
    uint32_t audio_ack_id;      /* independent audio-command correlation ID */
    uint32_t prerequisite_token;/* ACTIVE reservation required by DEPENDENT */
    uint32_t project_generation;
    uint32_t start_bar;
    uint32_t discontinuity;
    uint32_t phrase_serial;
    uint8_t candidate_id;
    uint8_t target_param_id;
    uint8_t section_index;
    uint8_t duration_mode;
    uint8_t duration_bars;
    uint8_t transition;
    uint8_t completion;
    uint8_t release_after_completion;
    uint8_t ramp_step;
    uint8_t state;
    uint8_t owns_target;
    uint32_t ramp_start_bar;
    float return_value;
    float target_value;
    float start_tau;
    float ramp_start_tau;
    float ramp_start_value;
} song_gesture_runtime_t;

/* Stage 12E-I: bounded runtime records. Every lifecycle operation identifies
 * its record by pointer or reservation token; no rotating singleton alias. */
#define SONG_GESTURE_RUNTIME_CAPACITY 8u
static song_gesture_runtime_t song_runtime_gestures[SONG_GESTURE_RUNTIME_CAPACITY]
    __attribute__((section(".pool")));

static song_gesture_runtime_t *song_runtime_gesture_pool_allocate(void)
{
    unsigned i;
    for (i = 0u; i < SONG_GESTURE_RUNTIME_CAPACITY; ++i)
        if (song_runtime_gestures[i].state == SONG_GESTURE_RUNTIME_IDLE)
            return &song_runtime_gestures[i];
    return (song_gesture_runtime_t *)0;
}

static int song_runtime_gesture_pool_all_idle(void)
{
    unsigned i;
    for (i = 0u; i < SONG_GESTURE_RUNTIME_CAPACITY; ++i)
        if (song_runtime_gestures[i].state != SONG_GESTURE_RUNTIME_IDLE)
            return 0;
    return 1;
}

static void song_runtime_gesture_pool_reset(void)
{
    memset(song_runtime_gestures, 0, sizeof song_runtime_gestures);
}
/* Pool-wide ownership queries always inspect the records themselves; no
 * allocation cursor participates in target ownership. */
static song_gesture_runtime_t *
song_runtime_gesture_pool_find_target(unsigned param_id)
{
    unsigned i;
    if (param_id >= NUM_PARAMS)
        return (song_gesture_runtime_t *)0;
    for (i = 0u; i < SONG_GESTURE_RUNTIME_CAPACITY; ++i) {
        song_gesture_runtime_t *gesture = &song_runtime_gestures[i];
        if (gesture->state != SONG_GESTURE_RUNTIME_IDLE &&
            gesture->owns_target &&
            gesture->target_param_id == (uint8_t)param_id)
            return gesture;
    }
    return (song_gesture_runtime_t *)0;
}

static int song_runtime_gesture_pool_has_owned_param(unsigned param_id)
{
    return song_runtime_gesture_pool_find_target(param_id) !=
           (song_gesture_runtime_t *)0;
}

/* Return the first record in a requested lifecycle state. Pool order is stable
 * for a given pass; restoration remains serialized by the single audio ack. */
static song_gesture_runtime_t *
song_runtime_gesture_pool_find_state(unsigned state)
{
    unsigned i;
    for (i = 0u; i < SONG_GESTURE_RUNTIME_CAPACITY; ++i)
        if (song_runtime_gestures[i].state == (uint8_t)state)
            return &song_runtime_gestures[i];
    return (song_gesture_runtime_t *)0;
}

/* A post-application accounting failure is fail-closed: retain the Director
 * reservation and suppress further generated gestures until project reset. */
static uint8_t song_runtime_commit_fault;

/* Stage 10D: transient player ownership, shared with Director target arbitration.
 * The fixed footprint covers the full uint8_t parameter-ID space and 32 routes. */
typedef char song_target_param_capacity[(NUM_PARAMS <=
    SONG_GESTURE_TARGET_PARAM_WORDS * 32u) ? 1 : -1];
typedef char song_target_route_capacity[(MOD_SLOTS <=
    SONG_GESTURE_TARGET_MOD_ROUTE_WORDS * 32u) ? 1 : -1];
static song_gesture_target_set_t song_runtime_ownership;
static uint32_t song_runtime_generation;
static int8_t song_runtime_slot = -1;
static uint8_t song_runtime_armed;
/* Stage 12B-2: project playback uses a local bar origin; the synth clock stays global. */
static uint8_t song_runtime_playback;
static uint32_t song_runtime_origin_bar;
/* Stage 12C: defer scene actions across gesture restoration / scene morphs. */
static uint8_t song_runtime_scene_pending;
static uint8_t song_runtime_pending_scene;
static uint8_t song_runtime_manual_scene_pending;
static uint8_t song_runtime_manual_scene;
/* A player scene request waits here if another scene morph or the command queue is busy. */
static uint8_t song_runtime_manual_scene_request_pending;
static uint8_t song_runtime_manual_scene_request;
static int song_runtime_scene_recall_apply(int scene_id, uint8_t manual, uint8_t announce);
typedef char song_project_wire_fits_pbuf[(sizeof(pbuf) >= SONG_PROJECT_MAX_SIZE) ? 1 : -1];
static uint32_t patch_obj(int slot)      /* a slot's store object: 1.0's 16 kept their numbers, Bluetooth's after them */
{
    return slot < 16 ? OBJ_P0 + (uint32_t)slot : OBJ_P16 + (uint32_t)slot - 16u;
}
static void int_text(int32_t v, char *b);
static void slot_name(int slot, char *t) /* "B5": the bank's letter, the key's number */
{
    t[0] = (char)('A' + slot / 16);
    int_text(slot % 16 + 1, t + 1);
}

/* the scenes of the patch playing (RAM; saved with the patch) */
static uint16_t scene[NSCENE][NUM_PARAMS] __attribute__((section(".pool")));
static int8_t scene_macro[NSCENE][NUM_MACRO];
static uint8_t scene_set, scene_cur = 0xFF;
static float scene_buf[NUM_PARAMS], scene_mbuf[NUM_MACRO] __attribute__((section(".pool")));
static volatile uint8_t scene_busy;
static uint8_t scene_redraw_pending; /* redraw after the audio thread applies a recalled scene */


/* ------------------------------------------------------------------ the queue --- */
enum { C_PARAM, C_MACRO, C_ROLL, C_MUTATE, C_STYLE, C_NOTE, C_KEY_NOTE, C_TRANSPORT, C_LOAD, C_LOCK, C_PANIC, C_SCENE,
       C_LAYER, C_MUTESEQ, C_KEYS, C_SLOT, C_VOCAB, C_VOCAB_DATA, C_PERF, C_SEQ_SETTING, C_PULSES, C_MOD_BYPASS, C_SAMPLE_CONFIG, C_SAMPLE_TRIGGER };
typedef struct { uint8_t op, a; uint16_t b; float f; uint32_t u; } cmd_t;
#define QN 64u
static cmd_t q[QN];
static volatile uint32_t q_w, q_r;
/* Stage 10F-B: one tagged autonomous parameter command at a time. The audio
 * interrupt publishes only commands it actually applies; main-loop cancellation
 * invalidates a still-queued ID under the platform IRQ lock. */
static uint32_t song_audio_ack_next_id;
static volatile uint32_t song_audio_ack_applied_id;
static volatile uint32_t song_audio_ack_invalidated_id;
static volatile uint32_t song_audio_ack_skipped_id;
/* Musical position captured at the exact block where a tagged command applies. */
static volatile uint32_t song_audio_ack_applied_bar;
static volatile float song_audio_ack_applied_tau;
static volatile uint32_t song_audio_ack_applied_discontinuity;

static int cmd(uint8_t op, uint32_t a, uint32_t b, float f, uint32_t u)
{
    uint32_t w = q_w;
    if (w - q_r >= QN)
        return 0;                        /* full: dropped (64 a block: only a stuck render fills it) */
    q[w % QN].op = op;
    q[w % QN].a = (uint8_t)a;
    q[w % QN].b = (uint16_t)b;
    q[w % QN].f = f;
    q[w % QN].u = u;
    BARRIER();
    q_w = w + 1u;
    return 1;
}

/* Reserve two queue slots before a paired performance gesture. The audio
 * consumer can only free slots, so both commands then enqueue together. */
static int cmd_param_pair(unsigned id_a, float value_a,
                          unsigned id_b, float value_b)
{
    if ((uint32_t)(q_w - q_r) > QN - 2u)
        return 0;
    if (!cmd(C_PARAM, 0u, (uint32_t)id_a, value_a, 0u))
        return 0;
    return cmd(C_PARAM, 0u, (uint32_t)id_b, value_b, 0u);
}

static void midi_clear_owners(void);

static void release_all(void)
{
    synth_release_all(&S);
    midi_clear_owners();
}

static void drain(void)                  /* audio interrupt, start of a block */
{
    synth_roll_step(&S);                 /* a roll under way: its next part (a roll is spread over a few blocks) */
    while (q_r != q_w) {
        const cmd_t *c = &q[q_r % QN];
        switch (c->op) {
        case C_PARAM:
            if (!c->u || c->u != song_audio_ack_invalidated_id) {
                synth_set_param(&S, c->b, c->f);
                if (c->u) {
                    song_audio_ack_applied_bar = S.meter.bar;
                    song_audio_ack_applied_tau = S.meter.tau;
                    song_audio_ack_applied_discontinuity = S.clock_generation;
                    BARRIER();
                    song_audio_ack_applied_id = c->u;
                }
            } else {
                BARRIER();
                song_audio_ack_skipped_id = c->u;
            }
            break;
        case C_MACRO: synth_set_macro(&S, c->a, c->f); break;
        case C_ROLL: synth_roll_begin(&S, c->u, c->f, c->b); break;   /* (a part a block: synth_roll_step) */
        case C_MUTATE: synth_mutate(&S, c->f); break;
        case C_STYLE: synth_set_style(&S, c->a); break;
        case C_NOTE: synth_note(&S, c->b, c->f, c->a); break;
        case C_KEY_NOTE: synth_key_note(&S, c->b, c->f, (uint8_t)c->u, c->a); break;
        case C_TRANSPORT:
            if (c->a && song_runtime_playback) {
                /* A project/page preview starts at its own bar boundary.
                 * Capture the origin in the audio thread at the same instant
                 * that the transport phase is reset, avoiding a main-loop race. */
                S.meter.tau = 0.0f;
                song_runtime_origin_bar = S.meter.bar - c->u;
            }
            if (S.transport != (int)c->a) ++S.clock_generation;
            S.transport = c->a;
            clock_transport(&S, c->a);
            break;
        case C_LOCK: S.locked[c->a % NUM_SECTIONS] = (uint8_t)c->b; break;
        case C_LAYER: S.lay_t[c->a & 1u] = c->f; break;
        case C_MUTESEQ: S.mute_seq = c->a; break;
        case C_KEYS: S.keys_to = c->a; break;
        case C_PERF: S.drum_midi = (uint8_t)(c->a & 1u); S.gen_still = (uint8_t)((c->a >> 1) & 1u); S.key_lock = (uint8_t)((c->a >> 2) & 1u); break;
        case C_SEQ_SETTING:
            if (c->a == 0u) S.seq_chord_formula = c->b < 13u ? (uint8_t)c->b : 0u;
            else if (c->a == 1u) S.seq_voicing = c->b < 3u ? (uint8_t)c->b : 0u;
            else if (c->a == 2u && c->u < NUM_LAYERS) S.layer[c->u].arp_mode = c->b < 8u ? (uint8_t)c->b : 0u;
            break;
        case C_PULSES: S.pulse_seed = c->a; break;
        case C_VOCAB:
            if (c->a < NUM_LAYERS) {
                S.layer[c->a].vocab_mask = c->u;
                S.layer[c->a].vocab_count = c->b <= 16u ? (uint8_t)c->b : 0;
                S.layer[c->a].vocab_on = S.layer[c->a].vocab_count != 0;
                S.layer[c->a].vocab_revision++;
            }
            break;
        case C_VOCAB_DATA:
            if (c->a < NUM_LAYERS && c->b < 4u) {
                for (int i = 0; i < 4; i++)
                    S.layer[c->a].vocab_notes[c->b * 4u + (uint32_t)i] = (uint8_t)(c->u >> (i * 8));
            }
            break;
        case C_SLOT:                     /* a matrix route: a the route, b source << 8 | destination, f the depth */
            if (c->a < MOD_SLOTS) {
                ModSlot *m = &S.slot[c->a];
                uint8_t old_src = m->src;
                m->src = (uint8_t)(c->b >> 8);
                m->dst = (uint8_t)c->b;
                m->depth = c->f;
                /* Empty/new routes always start enabled; edits to an existing route keep its performance state. */
                if (c->a < 8u && (!old_src || !m->src))
                    S.mod_bypass &= (uint8_t)~(1u << c->a);
            }
            break;
        case C_MOD_BYPASS:
            if (c->a < 8u) {
                if (c->b)
                    S.mod_bypass |= (uint8_t)(1u << c->a);
                else
                    S.mod_bypass &= (uint8_t)~(1u << c->a);
            }
            break;
        case C_LOAD: {
            int i, structural = 0;
            for (i = 0; i < KEY_LOCK_N; i++)
                if (S.key_lock) pbuf.p[KEY_LOCK_P[i]] = S.target[KEY_LOCK_P[i]];
            if (!c->a && (S.base[P_SCALE] != pbuf.p[P_SCALE] || S.base[P_ROTATE] != pbuf.p[P_ROTATE] || S.base[P_OCTAVES] != pbuf.p[P_OCTAVES]))
                synth_vocab_clear(&S);
            for (i = 0; i < NUM_PARAMS; i++) {
                if (g_param_meta[i].structural && S.base[i] != pbuf.p[i])
                    structural = 1;
                S.target[i] = pbuf.p[i];
                if (!g_param_meta[i].structural && g_param_meta[i].curve == CURVE_DISC)
                    S.base[i] = pbuf.p[i];
            }
            memcpy(S.slot, pbuf.slot, sizeof S.slot);
            if (c->a) {
                /* A whole patch load starts every programmed route enabled. */
                S.mod_bypass = 0;
            } else {
                /* Undo is not a performance-state restore; only discard bypasses for now-empty slots. */
                for (i = 0; i < 8; i++)
                    if (!S.slot[i].src || S.slot[i].src >= NUM_SRC)
                        S.mod_bypass &= (uint8_t)~(1u << i);
            }
            memcpy(S.kpath, pbuf.kpath, sizeof S.kpath);
            memcpy(S.macro, pbuf.macro, sizeof S.macro);
            memcpy(S.locked, pbuf.locked, sizeof S.locked);
            S.sample_config = pbuf.sample_config;
            for (i = 0; i < (int)MATHS_SAMPLE_LANE_COUNT; ++i)
                DSP_FAR(maths_sample_playback_set_filter)(&S.sample_playback[i],
                    S.sample_config.lane[i].low_cut, S.sample_config.lane[i].high_cut);
            if (c->a) {
                S.pulse_seed = pbuf.pulse_seed;
                {
                    uint8_t formula = pbuf.rsv[0] & 0x0Fu;
                    uint8_t voicing = pbuf.rsv[1] & 0x03u;
                    S.seq_chord_formula = formula < 13u ? formula : 0u;
                    S.seq_voicing = voicing < 3u ? voicing : 0u;
                }
                int l;
                for (l = 0; l < NUM_LAYERS; l++) {
                    S.layer[l].vocab_mask = pbuf.vocab_mask[l];
                    S.layer[l].vocab_count = pbuf.vocab_count[l];
                    memcpy(S.layer[l].vocab_notes, pbuf.vocab_notes[l], sizeof S.layer[l].vocab_notes);
                    S.layer[l].vocab_on = S.layer[l].vocab_count != 0;
                    S.layer[l].vocab_revision++;
                }
                S.vocab_generation++;
            }
            S.style = pbuf.style;
            S.seed = pbuf.seed;
            S.morph_rate = 1.0f / (0.6f * SR / (float)SUB);   /* the continuous ones glide over 0.6 s */
            S.morphing = 1;
            if (c->a) {                  /* a whole patch (not an undo of a section roll): the groove restarts */
                synth_restart(&S, pbuf.seed);
            }
            if (structural) {
                S.rebuild_pending = 1;
                S.duck_tgt = 0.0f;
            }
            BARRIER();
            pbuf_busy = 0;
            break;
        }
        case C_SAMPLE_CONFIG:
            if (c->a < MATHS_SAMPLE_LANE_COUNT && c->b <= MATHS_SAMPLE_FIELD_END) {
                maths_sample_lane_config_t *lane = &S.sample_config.lane[c->a];
                switch (c->b) {
                case MATHS_SAMPLE_FIELD_SLOT: lane->slot = (uint8_t)c->u; break;
                case MATHS_SAMPLE_FIELD_LEVEL: lane->level = (uint8_t)c->u; break;
                case MATHS_SAMPLE_FIELD_PITCH: lane->pitch_cents = (int16_t)c->u; break;
                case MATHS_SAMPLE_FIELD_LOW_CUT: lane->low_cut = (uint8_t)c->u; break;
                case MATHS_SAMPLE_FIELD_HIGH_CUT: lane->high_cut = (uint8_t)c->u; break;
                case MATHS_SAMPLE_FIELD_START: lane->start = (uint16_t)c->u; break;
                case MATHS_SAMPLE_FIELD_END: lane->end = (uint16_t)c->u; break;
                }
                if (c->b == MATHS_SAMPLE_FIELD_LOW_CUT ||
                    c->b == MATHS_SAMPLE_FIELD_HIGH_CUT)
                    DSP_FAR(maths_sample_playback_set_filter)(&S.sample_playback[c->a],
                        lane->low_cut, lane->high_cut);
            }
            break;
        case C_SAMPLE_TRIGGER: {
            const maths_sample_lane_config_t *lane =
                &S.sample_config.lane[MATHS_SAMPLE_EVENT_LANE];
            if (c->a < MATHS_SAMPLE_BANK_SLOTS && lane->level)
                DSP_FAR(maths_sample_playback_trigger)(
                    &S.sample_playback[MATHS_SAMPLE_EVENT_LANE], c->a,
                    1.0f, 0, lane->pitch_cents,
                    (float)lane->level / 127.f, lane->start, lane->end);
            break;
        }
        case C_SCENE: {                  /* the continuous parameters and the macros glide to the scene */
            int i;
            for (i = 0; i < KEY_LOCK_N; i++)
                if (S.key_lock) scene_buf[KEY_LOCK_P[i]] = S.target[KEY_LOCK_P[i]];
            for (i = 0; i < NUM_PARAMS; i++) {
                if (g_param_meta[i].structural)
                    continue;
                /* Automatic scene morphs preserve a generated gesture's
                 * owned target until its lifecycle releases that target. */
                if (song_runtime_gesture_pool_has_owned_param((unsigned)i))
                    continue;
                S.target[i] = scene_buf[i];
                if (g_param_meta[i].curve == CURVE_DISC)
                    S.base[i] = scene_buf[i];
            }
            for (i = 0; i < NUM_MACRO; i++)
                S.macro[i] = scene_mbuf[i];
            S.morph_rate = 1.0f / (c->f * SR / (float)SUB);
            S.morphing = 1;
            BARRIER();
            scene_busy = 0;
            break;
        }
        case C_PANIC: {
            synth_silence(&S);
            release_all();
            break;
        }
        }
        BARRIER();
        q_r++;
    }
}

/* ------------------------------------------------------------------ notes --- */
/* the keys play the nodes in pitch order: key k is node rank (k + shift), shift = OCT in scale periods */
static uint8_t order[MAX_NODES];
static int n_order;
static uint32_t built_seen = 0xFFFFFFFFu;
static uint32_t builds;
static int8_t key_node[NKEYS];           /* the node each held key plays (its note off goes to the same) */
static uint8_t key_layer[NKEYS];        /* captured route: layer mask 1..3, or 4 for drums */
static uint8_t split_mode = 1;          /* preferred keyboard mode when Keys play is Both */
static uint32_t latched;                 /* keys held by LATCH (bit k: key k's node still sounding) */
/* MIDI note ownership is per input port, channel and note. Several MIDI notes can
 * map to the same scale node, so a node is released only when its last owner lets go. */
#define MIDI_IN_SOURCES 2u             /* USB and TRS; Bluetooth MIDI is disabled in this build */
static uint8_t midi_node[MIDI_IN_SOURCES][16][128]; /* node + 1; zero means unheld */
static uint16_t midi_node_refs[MAX_NODES];

static void midi_clear_owners(void)
{
    memset(midi_node, 0, sizeof midi_node);
    memset(midi_node_refs, 0, sizeof midi_node_refs);
}

static void midi_release_note(int src, uint32_t ch, uint32_t note)
{
    uint32_t encoded = midi_node[src][ch][note];
    uint32_t nd;
    if (!encoded)
        return;
    nd = encoded - 1u;
    midi_node[src][ch][note] = 0;
    if (nd < MAX_NODES && midi_node_refs[nd] && --midi_node_refs[nd] == 0)
        synth_note(&S, (int)nd, 0.0f, 0);
}

static void midi_release_channel(int src, uint32_t ch)
{
    uint32_t note;
    for (note = 0; note < 128u; note++)
        midi_release_note(src, ch, note);
}

static void midi_release_source(int port)
{
    int src = port == PORT_USB ? 0 : port == PORT_TRS ? 1 : -1;
    uint32_t ch;
    if (src < 0)
        return;
    for (ch = 0; ch < 16u; ch++)
        midi_release_channel(src, ch);
}

static void sort_nodes(void)
{
    int i, j, n = S.eng.n_nodes;
    if (n > MAX_NODES)
        n = MAX_NODES;
    for (i = 0; i < n; i++)
        order[i] = (uint8_t)i;
    for (i = 1; i < n; i++) {
        uint8_t v = order[i];
        float lv = S.eng.node[v].lr;
        for (j = i; j > 0 && S.eng.node[order[j - 1]].lr > lv; j--)
            order[j] = order[j - 1];
        order[j] = v;
    }
    n_order = n;
}

static uint32_t vel_of(uint32_t v)      /* a key's touch (1..127; 0 none read: 100) as it plays */
{
    float x;
    if (!v)
        v = 100u;
    if (set.vel == 3)
        return 100u;                     /* Fixed */
    if (set.vel == 1)
        return v;                        /* Normal */
    x = (float)v * (1.0f / 127.0f);
    x = fm_exp2f((set.vel == 0 ? 0.55f : 1.8f) * fm_log2f(x));
    v = (uint32_t)(x * 127.0f + 0.5f);
    return v < 1u ? 1u : v > 127u ? 127u : v;
}

static int key_to_node(uint32_t k)       /* (1.0.12) key k is the k-th note up from the lowest */
{
    if (n_order <= 0 || (int)k >= n_order)
        return -1;
    return order[k];
}

static uint32_t clk_from;                /* output mask of the MIDI clock source being followed */
#include "midi_out.h"                   /* MIDI out (1.0.6) */

static volatile uint32_t midi_count;
static volatile uint8_t midi_perf_pending; /* 1 ENV, 2 ARP, 3 SEQ, 4 LFO; consumed by app_frame */
static volatile uint8_t song_midi_macro_claim_pending; /* ISR -> app_frame ownership handoff */
static void midi_in(void)                /* audio interrupt: notes play the nearest node, CCs move the macros */
{
    uint32_t pkt;
    int port;
    if (plat_usb_lost())
        midi_release_source(PORT_USB);
    while (plat_midi_in(&pkt, &port)) {
        uint32_t st = (pkt >> 8) & 0xFFu, d1 = (pkt >> 16) & 0x7Fu, d2 = pkt >> 24, ch = st & 15u;
        int src;
        if (st >= 0xF8u) {
            uint8_t had = S.clk.src;
            if (had && plat_midi_in_from() != clk_from)
                continue;
            clock_in(&S, st, port, port == PORT_TRS);
            if (!had && S.clk.src)
                clk_from = plat_midi_in_from();
            continue;
        }
        src = port == PORT_USB ? 0 : port == PORT_TRS ? 1 : -1;
        if (st >= 0xF0u || src < 0)
            continue;
        if ((st & 0xF0u) == 0x80u || ((st & 0xF0u) == 0x90u && !d2)) {
            midi_release_note(src, ch, d1);
            continue;
        }
        if ((st & 0xF0u) == 0xB0u && (d1 == 120u || d1 == 123u)) {
            midi_release_channel(src, ch);
            continue;
        }
        if (set.midi_ch && ch + 1u != set.midi_ch)
            continue;
        midi_count++;
        if ((st & 0xF0u) == 0xB0u && d1 >= 25u && d1 <= 28u) {
            uint8_t bit = (uint8_t)(1u << (d1 - 25u));
            if ((set.midi_perf_cc & bit) && d2 >= 64u)
                midi_perf_pending = d1 == 25u ? 1u : d1 == 26u ? 3u : d1 == 27u ? 2u : 4u;
            continue;
        }
        if ((st & 0xF0u) == 0x90u && d2) {
            float ratio;
            int nd;
            /* A repeated note-on retriggers that key; first relinquish its previous owner. */
            midi_release_note(src, ch, d1);
            if (S.eng.n_nodes == 0)
                continue;
            ratio = fm_exp2f(((float)d1 - S.val[P_ROOT]) * (1.0f / 12.0f));
            nd = node_midi(&S, ratio);
            if (nd >= 0 && nd < MAX_NODES) {
                midi_node[src][ch][d1] = (uint8_t)(nd + 1);
                if (midi_node_refs[nd] != 0xFFFFu)
                    midi_node_refs[nd]++;
                synth_note(&S, nd, (float)d2 * (1.0f / 127.0f), 1);
            }
        } else if ((st & 0xF0u) == 0xB0u) {
            if (d1 == 1u) {
                synth_set_macro(&S, 0, (float)d2 * (2.0f / 127.0f) - 1.0f);
                song_midi_macro_claim_pending |= 1u;
            } else if (d1 >= 21u && d1 <= 24u) {
                unsigned macro = (unsigned)(d1 - 21u);
                synth_set_macro(&S, (int)macro, (float)d2 * (2.0f / 127.0f) - 1.0f);
                song_midi_macro_claim_pending |= (uint8_t)(1u << macro);
            }
        }
    }
}

/* ------------------------------------------------------------------ render --- */
static float mix_l[APP_BLOCK], mix_r[APP_BLOCK];
static float gain_now;
static volatile uint32_t overloads;

/* A block that ran past its budget (the platform calls this from the audio interrupt). The answer is fewer notes, at
   once: one off the cap for every such block, down to 3 a layer; app_frame gives them back, one every 4 s without an
   overrun, up to the setting. A dropout becomes a thinner chord. */
static volatile uint32_t gov_last_ms;
void app_overload(void)
{
    overloads++;
    int two = S.layer[1].n_osc > S.layer[0].n_osc;
    if (two && S.cap_pad_voices > 3) S.cap_pad_voices--;
    else if (S.cap_nodes > 3) S.cap_nodes--;
    else if (S.cap_pad_voices > 3) S.cap_pad_voices--;
    gov_last_ms = plat_ms();
}

/* (1.0.11) the block's engine run and output loop from RAM, out of the cache the screen shares (app_out); the commands
   and MIDI first, from the flash (rare work, calls into the flash; and the platform's interrupt calls app_render
   directly, which RAM is out of reach of) */
static uint8_t usb_recording_mode;
#define APP_FAR(fn) ((__typeof__(&fn))app_far((void *)&fn))
#ifdef PLAT_HOST
#define APP_RAM
#else
#define APP_RAM __attribute__((section(".c1_text")))
#endif
static APP_RAM void app_stem_tap(const Synth *s, uint32_t n)
{
#ifndef PLAT_HOST
    APP_FAR(plat_usb_record_stems)(s->stem_l1_l, s->stem_l1_r,
                                   s->stem_l2_l, s->stem_l2_r,
                                   s->stem_dr_l, s->stem_dr_r, n);
#else
    (void)s;
    (void)n;
#endif
}
APP_RAM __attribute__((noinline)) static void app_out(int32_t *lr, uint32_t n, float gain)
{
    uint32_t i, done = 0;
    while (done < n) {
        uint32_t m = n - done > APP_BLOCK ? APP_BLOCK : n - done;
#if defined(FELUCCA_UAC) && FELUCCA_UAC && !defined(PLAT_HOST)
        if (usb_recording_mode) {
            APP_FAR(synth_process_stems)(&S, mix_l, mix_r, (int)m, app_stem_tap);
            for (i = 0; i < 2u * m; i++)
                lr[2u * done + i] = 0;
        } else
#endif
        {
            APP_FAR(synth_process)(&S, mix_l, mix_r, (int)m);
            for (i = 0; i < m; i++) {
                float l, r;
                gain_now += (gain - gain_now) * 0.004f;
                l = mix_l[i] * gain_now;
                r = mix_r[i] * gain_now;
                l = l > 8388607.0f ? 8388607.0f : l < -8388607.0f ? -8388607.0f : l;
                r = r > 8388607.0f ? 8388607.0f : r < -8388607.0f ? -8388607.0f : r;
                lr[2u * (done + i)] = (int32_t)l;
                lr[2u * (done + i) + 1u] = (int32_t)r;
            }
        }
        done += m;
    }
}
void app_render(int32_t *lr, uint32_t n, uint32_t master_q12)
{
    const float gain = (float)master_q12 * (8388000.0f / 4096.0f);
    if (!S.build_req) {                  /* (a rebuild in the main loop: commands and MIDI wait their turn) */
        drain();
        midi_in();
        S.clk.stall = 0;
    } else
        S.clk.stall = 1;
    S.clk.on = set.clk_in;
    clock_age(&S);
    mo_blk_ms = plat_ms();               /* (MIDI out: this block plays a block from now; its hits go out then) */
    mo_blk_s = S.nsamp;
    APP_FAR(app_out)(lr, n, gain);
    song_clock_publish();             /* publish the completed DSP clock state */
}

void app_panic(void)
{
    cmd(C_PANIC, 0, 0, 0.0f, 0);
    gain_now = 0.0f;
}

/* ------------------------------------------------------------------ Bluetooth audio --- */
/* the platform's A2DP source (fm1.toml bt_audio, own stack); the host simulator has none, so it gets a stand-in
 * with the same states, for the screens and the tests */
#if FM1B_BT_AUDIO && !defined(PLAT_HOST)
#define bta_on plat_bta_on
#define bta_scan plat_bta_scan
#define bta_found plat_bta_found
#define bta_known plat_bta_known
#define bta_pick plat_bta_pick
#define bta_reconnect plat_bta_reconnect
#define bta_hangup plat_bta_hangup
#define bta_state plat_bta_state
static void bta_sim_tick(void) {}
#else
static struct { int st, nk; uint32_t t; char known[4][17]; int up, pages; } sim;
static void sim_cpy(char *d, const char *s) { int i; for (i = 0; i < 16 && s[i]; i++) d[i] = s[i]; d[i] = 0; }
static void bta_on(int on) { sim.up = on; sim.st = on ? PLAT_BTA_READY : PLAT_BTA_OFF; }
static void bta_scan(int on) { if (sim.up && on) { sim.st = PLAT_BTA_SCANNING; sim.t = plat_ms(); } }
static int bta_found(int i, char *name)
{
    static const char *const F[] = {"Sim Speaker", "Sim Headphones"};
    if (sim.st != PLAT_BTA_FOUND || i < 0 || i > 1)
        return 0;
    sim_cpy(name, F[i]);
    return 1;
}
static int bta_known(int i, char *name)
{
    if (i < 0 || i >= sim.nk)
        return 0;
    sim_cpy(name, sim.known[i]);
    return 1;
}
static void bta_pick(int i)
{
    char n[17];
    if (!bta_found(i, n))
        return;
    if (sim.nk < 4)
        sim.nk++;
    {
        int j;
        for (j = 3; j > 0; j--)
            sim_cpy(sim.known[j], sim.known[j - 1]);
    }
    sim_cpy(sim.known[0], n);
    sim.pages++;
    sim.st = PLAT_BTA_PAGING;
    sim.t = plat_ms();
}
static int bta_reconnect(int i)
{
    if (!sim.up || i >= sim.nk)
        return -1;
    sim.pages++;
    sim.st = PLAT_BTA_PAGING;
    sim.t = plat_ms();
    return 0;
}
static void bta_hangup(void) { if (sim.up) sim.st = PLAT_BTA_READY; }
static int bta_state(void) { return sim.st; }
static void bta_sim_tick(void)
{
    if (sim.st == PLAT_BTA_SCANNING && plat_ms() - sim.t > 1500u)
        sim.st = PLAT_BTA_FOUND;
    if (sim.st == PLAT_BTA_PAGING && plat_ms() - sim.t > 600u)
        sim.st = PLAT_BTA_STREAMING;
}
#endif

static const char *bta_state_text(int st)
{
    static const char *const N[] = {"Off", "Scanning...", "Devices found", "None found", "Connecting...", "Linked",
                                    "Setting up...", "Streaming", "Refused", "No last device", "Failed", "Ready"};
    return st >= 0 && st < (int)(sizeof N / sizeof N[0]) ? N[st] : "?";
}

/* ------------------------------------------------------------------ init --- */
static void mo_defaults(void)            /* MIDI out (1.0.6): notes from the keys and the layers, Standard, the kit,
                                            the knobs and the clock; it all stays idle until something listens */
{
    static const uint8_t ch[4] = {0, 1, 2, 9}, kit[NUM_DRUMS] = {36, 38, 42, 45};
    set.midi_out = 2;
    set.mo_mpe = 0;
    set.mo_drums = 1;
    set.mo_sync = 3;
    set.mo_floor = 18;
    set.mo_rate = 2;                     /* 24 a second: 32nd notes at 180 BPM */
    set.mo_level = 0;
    memcpy(set.mo_ch, ch, sizeof ch);
    memcpy(set.mo_kit, kit, sizeof kit);
    set.ver = 6;
}
static void settings_defaults(void)
{
    memset(&set, 0, sizeof set);
    set.magic = SET_MAGIC;
    set.seed = 501u;
    set.style = STYLE_COSMIC;
    set.cap_pad = MAX_VOICES;
    set.cap_uni = 12;
    set.cap_nodes = GOV_MAX_ACTIVE;
    set.governor_depth = 1u;             /* Normal: preserve the validated predictor behaviour */
    set.ws_os = 1;
    set.rv_full = 0;
    set.cpu2 = 1;
    set.last_patch = -1;
    set.color1 = 11;                 /* Sunset hi: Layer 1 / Color 1 */
    set.color2 = 10;                 /* Sunset dim: Layer 2 / Color 2 */
    set.bt_auto = 1;
    set.midi_out = 1;
    set.keys_to = 2;                     /* the keys play both layers (1.0.5) */
    set.ver = 5;
    mo_defaults();
    set.ver = 14;                    /* Governor Depth uses the retired settings byte */
}

/* an MNP9 (or MNP8) patch read into a patch_t's room, laid out as one in place: each field moved to its new place,
   the last first (every field only moves later), then the new parameters at their defaults (in the patch, its scenes
   and its knobs' paths) and the matrix's routes to the knobs moved past them */
static void mv_up(unsigned char *d, const unsigned char *s, size_t n)   /* a copy to a later place (d >= s): from the end */
{
    while (n--)
        d[n] = s[n];
}
#define PATCH_UP(FN, T, NP) \
static void FN(patch_t *p) \
{ \
    unsigned char *b = (unsigned char *)p; \
    int i, k; \
    mv_up(b + offsetof(patch_t, scene_macro), b + offsetof(T, scene_macro), sizeof p->scene_macro); \
    for (k = NSCENE - 1; k >= 0; k--) \
        mv_up(b + offsetof(patch_t, scene) + (size_t)k * NUM_PARAMS * 2u, b + offsetof(T, scene) + (size_t)k * (NP) * 2u, (size_t)(NP) * 2u); \
    mv_up(b + offsetof(patch_t, locked), b + offsetof(T, locked), sizeof p->locked); \
    mv_up(b + offsetof(patch_t, macro), b + offsetof(T, macro), sizeof p->macro); \
    mv_up(b + offsetof(patch_t, kpath), b + offsetof(T, kpath), (size_t)(NP) * KNOB_WP); \
    mv_up(b + offsetof(patch_t, slot), b + offsetof(T, slot), sizeof p->slot); \
    for (i = (NP); i < NUM_PARAMS; i++) { \
        p->p[i] = g_param_meta[i].def; \
        for (k = 0; k < KNOB_WP; k++) p->kpath[i][k] = 0; \
        for (k = 0; k < NSCENE; k++) p->scene[k][i] = (uint16_t)(g_param_meta[i].def * 65535.0f + 0.5f); \
    } \
    for (k = 0; k < MOD_SLOTS; k++) \
        if (p->slot[k].src && p->slot[k].dst >= (NP)) p->slot[k].dst = (uint8_t)(p->slot[k].dst + (NUM_PARAMS - (NP))); \
    p->nparams = NUM_PARAMS; \
}
PATCH_UP(patch_up9, patch9_t, NUM_PARAMS_9)
PATCH_UP(patch_upA, patchA_t, NUM_PARAMS_A)
PATCH_UP(patch_upC, patchC_t, NUM_PARAMS_C)
PATCH_UP(patch_upD, patchD_t, NUM_PARAMS_D)
PATCH_UP(patch_upE, patchE_t, NUM_PARAMS_E)
PATCH_UP(patch_upF, patchF_t, NUM_PARAMS_F)
#undef PATCH_UP

/* IEEE-754 binary32 to binary16, round-to-nearest-even. */
static uint16_t patch_float_to_half(float f)
{
    union { float f; uint32_t u; } v;
    uint32_t sign, exp, mant, q, rem;
    int e;
    v.f = f;
    sign = (v.u >> 16) & 0x8000u;
    exp = (v.u >> 23) & 0xFFu;
    mant = v.u & 0x7FFFFFu;
    if (exp == 0xFFu)
        return (uint16_t)(sign | 0x7C00u | (mant ? 0x0200u : 0u));
    if (exp == 0u)
        return (uint16_t)sign;
    e = (int)exp - 127 + 15;
    if (e >= 31)
        return (uint16_t)(sign | 0x7C00u);
    if (e <= 0) {
        if (e < -10)
            return (uint16_t)sign;
        mant |= 0x800000u;
        q = mant >> (14 - e);
        rem = mant & ((1u << (14 - e)) - 1u);
        if (rem > (1u << (13 - e)) ||
            (rem == (1u << (13 - e)) && (q & 1u)))
            q++;
        return (uint16_t)(sign | q);
    }
    q = mant >> 13;
    rem = mant & 0x1FFFu;
    if (rem > 0x1000u || (rem == 0x1000u && (q & 1u))) {
        q++;
        if (q == 0x400u) {
            q = 0u;
            e++;
            if (e >= 31)
                return (uint16_t)(sign | 0x7C00u);
        }
    }
    return (uint16_t)(sign | ((uint32_t)e << 10) | q);
}

/* IEEE-754 binary16 to binary32. */
static float patch_half_to_float(uint16_t h)
{
    union { uint32_t u; float f; } v;
    uint32_t sign = ((uint32_t)h & 0x8000u) << 16;
    uint32_t exp = ((uint32_t)h >> 10) & 0x1Fu;
    uint32_t mant = (uint32_t)h & 0x03FFu;
    if (exp == 0u) {
        if (!mant) {
            v.u = sign;
        } else {
            int e = -14;
            while (!(mant & 0x0400u)) { mant <<= 1; e--; }
            mant &= 0x03FFu;
            v.u = sign | ((uint32_t)(e + 127) << 23) | (mant << 13);
        }
    } else if (exp == 0x1Fu) {
        v.u = sign | 0x7F800000u | (mant << 13);
    } else {
        v.u = sign | ((exp - 15u + 127u) << 23) | (mant << 13);
    }
    return v.f;
}

/* Compress in place. The smaller flash image occupies the beginning of patch_t;
   moving the tail down avoids a second multi-kilobyte static buffer. */
static void patch_pack(patch_t *p)
{
    unsigned char *b = (unsigned char *)p;
    int i;
    size_t j, tail;
    tail = sizeof(patch_disk_t) - offsetof(patch_disk_t, kpath);
    for (i = 0; i < MOD_SLOTS; i++) {
        patch_slot_disk_t ds;
        ds.src = p->slot[i].src;
        ds.dst = p->slot[i].dst;
        ds.depth = patch_float_to_half(p->slot[i].depth);
        memcpy(b + offsetof(patch_disk_t, slot) + (size_t)i * sizeof ds, &ds, sizeof ds);
    }
    for (j = 0; j < tail; j++)
        b[offsetof(patch_disk_t, kpath) + j] = b[offsetof(patch_t, kpath) + j];
    p->magic = PATCH_DISK_MAGIC;
}

/* Expand a compact flash image in place back into the live float ModSlot layout. */
static void patch_unpack_image(patch_t *p, size_t disk_size, int has_sample_config)
{
    unsigned char *b = (unsigned char *)p;
    int i;
    size_t j, tail;
    tail = disk_size - offsetof(patch_disk_v3_t, kpath);
    for (j = tail; j > 0; j--)
        b[offsetof(patch_t, kpath) + j - 1] = b[offsetof(patch_disk_t, kpath) + j - 1];
    if (!has_sample_config) {
        size_t pad_start = offsetof(patch_t, vocab_notes) + sizeof p->vocab_notes;
        memset(b + pad_start, 0, offsetof(patch_t, sample_config) - pad_start);
        maths_sample_config_defaults(&p->sample_config);
    }
    for (i = MOD_SLOTS - 1; i >= 0; i--) {
        patch_slot_disk_t ds;
        memcpy(&ds, b + offsetof(patch_disk_t, slot) + (size_t)i * sizeof ds, sizeof ds);
        uint8_t src = ds.src, dst = ds.dst;
        uint16_t depth = ds.depth;
        p->slot[i].src = src;
        p->slot[i].dst = dst;
        p->slot[i].depth = patch_half_to_float(depth);
    }
    p->magic = PATCH_MAGIC;
}
static void patch_unpack(patch_t *p)
{
    patch_unpack_image(p, sizeof(patch_disk_t), 1);
}

typedef struct {                         /* MNPB's layout */
    uint32_t magic; uint16_t nparams, nslots; uint32_t seed; uint8_t style, scene_set, rsv[2];
    float p[NUM_PARAMS_B]; ModSlot slot[MOD_SLOTS]; int8_t kpath[NUM_PARAMS_B][KNOB_WP]; float macro[NUM_MACRO];
    uint8_t locked[NUM_SECTIONS]; uint16_t scene[NSCENE][NUM_PARAMS_B]; int8_t scene_macro[NSCENE][NUM_MACRO];
} patchB_t;
typedef char patchB_fits[sizeof(patchB_t) <= PLAT_STORE_MAX ? 1 : -1];
/* (1.0.8) an older patch's drum patterns, from the 1.0.5..1.0.7 library to the same lines in this one: the patch,
   its scenes, its knobs' paths and routes to them (their steps scaled to the new library's) */
static void patch_pat_v107(patch_t *p)
{
    int d, k;
    for (d = 0; d < NUM_DRUMS; d++) {
        int id = P_D1_PAT + d;
        float sc = pat_v107_scale(d);
        p->p[id] = pat_v107(d, p->p[id]);
        for (k = 0; k < NSCENE; k++) {
            float u = pat_v107(d, (float)p->scene[k][id] * (1.0f / 65535.0f));
            p->scene[k][id] = (uint16_t)(u * 65535.0f + 0.5f);
        }
        for (k = 0; k < KNOB_WP; k++) {
            float w = (float)p->kpath[id][k] * sc;
            p->kpath[id][k] = (int8_t)(w < 0.0f ? w - 0.5f : w + 0.5f);
        }
        for (k = 0; k < MOD_SLOTS; k++)
            if (p->slot[k].src && p->slot[k].dst == id)
                p->slot[k].depth *= sc;
    }
}
static int patch_read_b(int slot, patch_t *p)   /* an MNPB patch, its drum-hit parameters dropped (and routes to them), the
                                                   voices' colour at its defaults */
{
    static patchB_t o __attribute__((section(".pool")));
    int i, k;
    if (plat_store_load(patch_obj(slot), &o, sizeof o) != (int)sizeof o || o.magic != PATCH_MAGIC_B
        || o.nparams != NUM_PARAMS_B || o.nslots != MOD_SLOTS)
        return 0;
    p->magic = PATCH_MAGIC_G; p->nparams = NUM_PARAMS; p->nslots = MOD_SLOTS; p->seed = o.seed; p->style = o.style;
    p->scene_set = o.scene_set; p->rsv[0] = o.rsv[0]; p->rsv[1] = o.rsv[1];
    for (i = 0; i < NUM_PARAMS; i++) {
        int in = i < NUM_PARAMS_A;
        p->p[i] = in ? o.p[i] : g_param_meta[i].def;
        for (k = 0; k < KNOB_WP; k++) p->kpath[i][k] = in ? o.kpath[i][k] : 0;
        for (k = 0; k < NSCENE; k++) p->scene[k][i] = in ? o.scene[k][i] : (uint16_t)(g_param_meta[i].def * 65535.0f + 0.5f);
    }
    for (k = 0; k < MOD_SLOTS; k++) {
        p->slot[k] = o.slot[k];
        if (o.slot[k].dst >= NUM_PARAMS_B) p->slot[k].dst = (uint8_t)(o.slot[k].dst - NUM_PARAMS_B + NUM_PARAMS);
        else if (o.slot[k].dst >= NUM_PARAMS_A) { p->slot[k].src = 0; p->slot[k].dst = 0; p->slot[k].depth = 0.f; }
    }
    for (k = 0; k < NUM_MACRO; k++) p->macro[k] = o.macro[k];
    for (k = 0; k < NUM_SECTIONS; k++) p->locked[k] = o.locked[k];
    for (k = 0; k < NSCENE; k++) for (i = 0; i < NUM_MACRO; i++) p->scene_macro[k][i] = o.scene_macro[k][i];
    return 1;
}
static int patch_read(int slot, patch_t *p, uint32_t *fingerprint)
{
    int n, l, i;
    uint32_t source_fingerprint = 0u;
    if (fingerprint) *fingerprint = 0u;
    if (slot < 0 || slot >= N_PATCH)
        return 0;
    n = plat_store_size(patch_obj(slot));
    if (n != (int)sizeof(patch_disk_t) && n != (int)sizeof(patch_disk_v3_t) &&
        n != (int)sizeof(patch_disk_legacy_t))
        return 0;
    if (plat_store_load(patch_obj(slot), p, (uint32_t)(n == (int)sizeof(patch_disk_legacy_t) ?
            sizeof(patch_disk_v3_t) : n)) !=
            (int)(n == (int)sizeof(patch_disk_legacy_t) ? sizeof(patch_disk_v3_t) : n) ||
        p->magic != PATCH_DISK_MAGIC || p->nparams != NUM_PARAMS || p->nslots != MOD_SLOTS)
        return 0;
    if (fingerprint && n != (int)sizeof(patch_disk_t))
        source_fingerprint = song_project_source_fingerprint((const uint8_t *)p,
            sizeof(patch_disk_v3_t));
    patch_unpack_image(p, n == (int)sizeof(patch_disk_t) ? sizeof(patch_disk_t) :
                       sizeof(patch_disk_v3_t), n == (int)sizeof(patch_disk_t));
    if (fingerprint && n == (int)sizeof(patch_disk_t)) {
        patch_pack(p);
        source_fingerprint = song_project_source_fingerprint((const uint8_t *)p, sizeof(patch_disk_t));
        patch_unpack(p);
    }
    if (p->magic != PATCH_MAGIC || !maths_sample_config_valid(&p->sample_config))
        return 0;
    for (l = 0; l < NUM_LAYERS; l++) {
        uint32_t mask = 0;
        if (p->vocab_count[l] > 16u)
            return 0;
        for (i = 0; i < p->vocab_count[l]; i++) {
            uint8_t note = p->vocab_notes[l][i];
            if (note >= MAX_NODES)
                return 0;
            mask |= 1u << note;
        }
        if (mask != p->vocab_mask[l])
            return 0;
    }
    if (fingerprint) *fingerprint = source_fingerprint;
    return 1;
}

/* The application inventory is deliberately separate from patch_here. The latter
 * retains its historical patch-magic semantics for the existing browser/UI. */
static void slot_inventory_set(int slot, uint8_t type)
{
    unsigned shift;
    uint8_t mask;
    if (slot < 0 || slot >= (int)N_PATCH)
        return;
    shift = ((unsigned)slot & 3u) * 2u;
    mask = (uint8_t)(3u << shift);
    slot_inventory_bits[(unsigned)slot >> 2] = (uint8_t)(
        (slot_inventory_bits[(unsigned)slot >> 2] & (uint8_t)~mask) |
        (uint8_t)((type & 3u) << shift));
}

static uint8_t slot_inventory_get(int slot)
{
    unsigned shift;
    if (slot < 0 || slot >= (int)N_PATCH)
        return SLOT_INVALID;
    shift = ((unsigned)slot & 3u) * 2u;
    return (uint8_t)((slot_inventory_bits[(unsigned)slot >> 2] >> shift) & 3u);
}

/* Classify only fully loadable MNP2 patches and structurally valid MSP1 projects.
 * pbuf is the existing .pool scratch area. The explicit size bound prevents a
 * project read from ever writing beyond it; the compile-time check below ensures
 * it can hold the largest currently defined MSP1 image. */
typedef char slot_inventory_scratch_fits[
    sizeof(pbuf) >= SONG_PROJECT_MAX_SIZE ? 1 : -1];
static uint8_t slot_inventory_pending;
/* SAVE-page deletion is deliberately two-step: hold OCT- to arm, choose a slot,
 * then confirm with OCT+ or cancel with HOME. */
static uint8_t delete_mode;
static uint8_t delete_prompt;
static int8_t delete_slot = -1;
static uint32_t delete_hold_t;

static uint8_t slot_inventory_classify(int slot)
{
    int n, got;
    int status;
    if (slot < 0 || slot >= (int)N_PATCH)
        return SLOT_INVALID;
    status = plat_store_status(patch_obj(slot));
    if (status == PLAT_STORE_EMPTY)
        return SLOT_EMPTY;
    if (status != PLAT_STORE_PRESENT)
        return SLOT_INVALID;
    n = plat_store_size(patch_obj(slot));
    if (n < 0)
        return SLOT_INVALID;
    if ((n == (int)sizeof(patch_disk_t) || n == (int)sizeof(patch_disk_v3_t) || n == (int)sizeof(patch_disk_legacy_t)) &&
        patch_read(slot, &pbuf, 0))
        return SLOT_PATCH;
    if (n >= (int)SONG_PROJECT_HEADER_SIZE_V3 &&
        n <= (int)SONG_PROJECT_MAX_SIZE && n <= (int)sizeof(pbuf)) {
        got = plat_store_load(patch_obj(slot), &pbuf, (uint32_t)sizeof(pbuf));
        if (got == n && song_project_wire_valid((const uint8_t *)&pbuf, (size_t)got))
            return SLOT_SONG_PROJECT;
    }
    return SLOT_INVALID;
}

/* Pool lookup by the command's unique audio acknowledgement ID. */
static song_gesture_runtime_t *
song_runtime_gesture_pool_find_ack(uint32_t ack_id)
{
    unsigned i;
    if (!ack_id)
        return (song_gesture_runtime_t *)0;
    for (i = 0u; i < SONG_GESTURE_RUNTIME_CAPACITY; ++i) {
        song_gesture_runtime_t *gesture = &song_runtime_gestures[i];
        if (gesture->state != SONG_GESTURE_RUNTIME_IDLE &&
            gesture->audio_ack_id == ack_id)
            return gesture;
    }
    return (song_gesture_runtime_t *)0;
}

/* Reservation tokens identify queued work before its audio command is applied. */
static song_gesture_runtime_t *
song_runtime_gesture_pool_find_token(uint32_t token)
{
    unsigned i;
    if (!token)
        return (song_gesture_runtime_t *)0;
    for (i = 0u; i < SONG_GESTURE_RUNTIME_CAPACITY; ++i) {
        song_gesture_runtime_t *gesture = &song_runtime_gestures[i];
        if (gesture->state != SONG_GESTURE_RUNTIME_IDLE &&
            gesture->token == token)
            return gesture;
    }
    return (song_gesture_runtime_t *)0;
}

/* Stage 12E-K: terminate only the committed runtime record named by token.
 * Director budget/history were finalized at start acknowledgement and are not
 * released here. A terminal record is reusable only after its own restore ack
 * (or a confirmed no-restore terminal path) has been consumed. */
static int song_runtime_terminate_gesture(uint32_t token,
                                          uint32_t project_generation)
{
    song_gesture_runtime_t *gesture;

    if (!token)
        return 0;
    gesture = song_runtime_gesture_pool_find_token(token);
    if (!gesture || gesture->token != token ||
        gesture->project_generation != project_generation ||
        gesture->state != SONG_GESTURE_RUNTIME_RESTORING ||
        gesture->audio_ack_id)
        return 0;

    memset(gesture, 0, sizeof *gesture);
    gesture->state = SONG_GESTURE_RUNTIME_IDLE;
    return 1;
}

/* Resolve the audio-thread acknowledgement on the main loop. A queued command
 * becomes ACTIVE only after synth_set_param() has returned in drain(). If the
 * scheduler has already requested cancellation, the applied decision is committed
 * and the reservation is released through the cancellation handshake instead. */
static int song_runtime_process_audio_ack(void)
{
    uint32_t applied, token, applied_bar, applied_discontinuity;
    float applied_tau;
    int completed;
    song_gesture_runtime_t *gesture;

    uint32_t skipped;
    plat_irq_lock();
    applied = song_audio_ack_applied_id;
    applied_bar = song_audio_ack_applied_bar;
    applied_tau = song_audio_ack_applied_tau;
    applied_discontinuity = song_audio_ack_applied_discontinuity;
    skipped = song_audio_ack_skipped_id;
    if (skipped && skipped == song_audio_ack_invalidated_id) {
        song_audio_ack_invalidated_id = 0u;
        song_audio_ack_skipped_id = 0u;
        BARRIER();
    }
    plat_irq_unlock();

    gesture = song_runtime_gesture_pool_find_ack(skipped);
    if (!gesture)
        gesture = song_runtime_gesture_pool_find_ack(applied);

    /* A cancelled restoration is acknowledged separately from a gesture start:
     * it owns no Director or scheduler reservation and must never become ACTIVE. */
    if (gesture && gesture->state == SONG_GESTURE_RUNTIME_RESTORING &&
        gesture->audio_ack_id) {
        uint32_t restore_id = gesture->audio_ack_id;
        uint32_t restore_token = gesture->token;
        uint32_t restore_generation = gesture->project_generation;
        if (skipped == restore_id) {
            /* A skipped finalisation command is safe to discard only after
             * its matching acknowledgement is consumed. A manual takeover
             * has already relinquished ownership; otherwise retry next tick. */
            gesture->audio_ack_id = 0u;
            if (gesture->completion != SONG_GESTURE_COMPLETION_RESTORE &&
                gesture->owns_target)
                return 0;
            if (!song_runtime_terminate_gesture(restore_token,
                                                restore_generation)) {
                song_runtime_commit_fault = 1u;
                return 0;
            }
            return 1;
        }
        if (applied != restore_id)
            return 0;
        plat_irq_lock();
        if (song_audio_ack_applied_id == restore_id)
            song_audio_ack_applied_id = 0u;
        plat_irq_unlock();
        if (gesture->owns_target && gesture->target_param_id < NUM_PARAMS) {
            S.target[gesture->target_param_id] =
                gesture->completion == SONG_GESTURE_COMPLETION_RESTORE ?
                    gesture->return_value : gesture->target_value;
        }
        /* Clear this command's ID only after its acknowledgement was consumed. */
        gesture->audio_ack_id = 0u;
        if (gesture->completion == SONG_GESTURE_COMPLETION_HOLD &&
            !gesture->release_after_completion && gesture->owns_target) {
            gesture->state = SONG_GESTURE_RUNTIME_HELD;
            return 1;
        }
        if (!song_runtime_terminate_gesture(restore_token,
                                            restore_generation)) {
            song_runtime_commit_fault = 1u;
            return 0;
        }
        return 1;
    }

    if (!gesture || gesture->state != SONG_GESTURE_RUNTIME_QUEUED ||
        !gesture->audio_ack_id)
        return 0;
    if (applied != gesture->audio_ack_id)
        return 0;

    token = gesture->token;
    if (!token)
        return 0;

    /* The audio acknowledgement means the gesture has happened. Never
     * cancel its Director reservation after this point: doing so would
     * silently erase the budget/history accounting for a performed gesture.
     * A failed completion/commit is an invariant fault. Retain the Director
     * reservation and fail closed until the project runtime is reset. */
    {
        song_scheduler_t *scheduler =
            song_scheduler_pool_find_token(&song_runtime_scheduler_pool, token);
        if (!scheduler) {
            song_runtime_commit_fault = 1u;
            return 0;
        }
        if (scheduler->cancel_requested)
            completed = song_scheduler_pool_cancel_confirm(
                &song_runtime_scheduler_pool, token);
        else
            completed = song_scheduler_pool_finish(
                &song_runtime_scheduler_pool, token);
    }
    if (completed) {
        if (!song_gesture_director_commit(&song_runtime_director, token))
            song_runtime_commit_fault = 1u;
    } else {
        song_scheduler_result_t cancel_result;
        song_runtime_commit_fault = 1u;
        if (song_scheduler_pool_cancel(&song_runtime_scheduler_pool, token,
                                       &cancel_result) && cancel_result.cancelled)
            (void)song_scheduler_pool_cancel_confirm(
                &song_runtime_scheduler_pool, token);
    }

    plat_irq_lock();
    if (song_audio_ack_applied_id == applied)
        song_audio_ack_applied_id = 0u;
    plat_irq_unlock();
    /* The start acknowledgement has been consumed. Clear its ID so a later
     * RESTORING transition can queue and track a distinct restore command. */
    gesture->audio_ack_id = 0u;
    /* The lifetime begins at the audio-thread application boundary, not when
     * the main loop reserved or queued the command. */
    gesture->start_bar = applied_bar;
    gesture->start_tau = applied_tau;
    gesture->discontinuity = applied_discontinuity;
    /* Anchor Phrase duration to the phrase instance containing the actual
     * audio-application bar, not the earlier scheduler reservation. */
    gesture->phrase_serial =
        song_runtime_director.opportunity_detector.phrase_serial;
    if (gesture->duration_mode == SONG_GESTURE_DURATION_PHRASE) {
        gesture->duration_bars =
            song_phrase_length(pint(&S, P_RH_PHRASE));
    } else if (gesture->duration_mode == SONG_GESTURE_DURATION_SECTION) {
        /* The queued scheduler section may no longer contain the bar at which
         * the audio thread actually applied the gesture. Resolve the section
         * from the acknowledged bar in the project's local timeline. */
        uint32_t local_bar = applied_bar - song_runtime_origin_bar;
        unsigned section;
        uint8_t found = 0u;
        for (section = 0u; section < song_project_work.section_count; ++section) {
            const song_project_section_t *candidate =
                &song_project_work.sections[section];
            uint32_t section_end = (uint32_t)candidate->start_bar +
                                   (uint32_t)candidate->length_bars;
            if (candidate->length_bars &&
                local_bar >= (uint32_t)candidate->start_bar &&
                local_bar < section_end) {
                gesture->section_index = (uint8_t)section;
                gesture->duration_bars = candidate->length_bars;
                found = 1u;
                break;
            }
        }
        if (!found) {
            /* Fail closed: the duration check will request restoration rather
             * than leave a Section gesture active with an unknown lifetime. */
            gesture->section_index = 0xFFu;
            gesture->duration_bars = 0u;
        }
    }
    gesture->owns_target = 1u;
    gesture->ramp_step = 0u;
    gesture->ramp_start_bar = applied_bar;
    gesture->ramp_start_tau = applied_tau;
    gesture->ramp_start_value = gesture->return_value;
    BARRIER(); /* publish target ownership before the audio-side scene guard */
    gesture->state = SONG_GESTURE_RUNTIME_ACTIVE;
    return 1;
}

/* Invalidate only a command which has not reached the synth. The IRQ lock makes
 * the applied-ID check and invalidation atomic with respect to drain(). */
static int song_runtime_invalidate_queued(uint32_t token)
{
    uint32_t applied, ack_id;
    song_gesture_runtime_t *gesture =
        song_runtime_gesture_pool_find_token(token);
    if (!gesture || gesture->state != SONG_GESTURE_RUNTIME_QUEUED)
        return 1;

    (void)song_runtime_process_audio_ack();
    gesture = song_runtime_gesture_pool_find_token(token);
    if (!gesture || gesture->state != SONG_GESTURE_RUNTIME_QUEUED)
        return 0; /* It was applied; acknowledgement processing owns the commit. */

    ack_id = gesture->audio_ack_id;
    plat_irq_lock();
    applied = song_audio_ack_applied_id;
    if (applied != ack_id) {
        song_audio_ack_invalidated_id = ack_id;
        BARRIER();
    }
    plat_irq_unlock();
    if (applied == ack_id) {
        (void)song_runtime_process_audio_ack();
        return 0;
    }
    gesture->state = SONG_GESTURE_RUNTIME_IDLE;
    gesture->audio_ack_id = 0u;
    return 1;
}

/* A project identity change must not abandon a temporary gesture's restore.
 * If it has not been queued yet, leave RESTORING intact so the normal Director
 * tick can queue it. If queued, let drain() apply it and wait for its ack. */
static int song_runtime_cancel_restoration(void)
{
    unsigned i;
    (void)song_runtime_process_audio_ack();
    for (i = 0u; i < SONG_GESTURE_RUNTIME_CAPACITY; ++i) {
        const song_gesture_runtime_t *gesture = &song_runtime_gestures[i];
        if (gesture->state == SONG_GESTURE_RUNTIME_RESTORING)
            return 0;
    }
    return 1;
}

/* The project-transition path may need to release a latched Hold. */
static void song_runtime_cancel_active_gestures(void);

/* Cancel every scheduler reservation before changing project identity.
 * Each slot is cleared only after the Director confirms that token's cancellation. */
static int song_runtime_cancel_pending(void)
{
    song_scheduler_result_t result;
    song_gesture_runtime_t *gesture;
    (void)song_runtime_process_audio_ack();
    if (song_runtime_gesture_pool_find_state(
            SONG_GESTURE_RUNTIME_RESTORING) != (song_gesture_runtime_t *)0 &&
        !song_runtime_cancel_restoration())
        return 0;
    if (song_runtime_gesture_pool_find_state(
            SONG_GESTURE_RUNTIME_ACTIVE) != (song_gesture_runtime_t *)0) {
        song_runtime_cancel_active_gestures();
        return 0;
    }
    if (song_runtime_gesture_pool_find_state(
            SONG_GESTURE_RUNTIME_HELD) != (song_gesture_runtime_t *)0)
        song_runtime_cancel_active_gestures();
    {
        unsigned i;
        for (i = 0u; i < SONG_SCHEDULER_POOL_CAPACITY; ++i) {
            song_scheduler_t *scheduler = &song_runtime_scheduler_pool.slots[i];
            uint32_t token;
            if (!scheduler->pending)
                continue;
            token = scheduler->reservation_token;
            gesture = song_runtime_gesture_pool_find_token(token);
            if (gesture && gesture->state == SONG_GESTURE_RUNTIME_QUEUED &&
                !song_runtime_invalidate_queued(token))
                return 0;
            if (!song_scheduler_pool_cancel(&song_runtime_scheduler_pool,
                                            token, &result) || !result.cancelled)
                return 0;
            if (!song_gesture_director_cancel(&song_runtime_director,
                                              result.cancel_token))
                return 0;
            if (!song_scheduler_pool_cancel_confirm(
                    &song_runtime_scheduler_pool, result.cancel_token))
                return 0;
            if (gesture && gesture->state == SONG_GESTURE_RUNTIME_READY) {
                memset(gesture, 0, sizeof *gesture);
                gesture->state = SONG_GESTURE_RUNTIME_IDLE;
            }
        }
    }
    return song_scheduler_pool_pending_count(&song_runtime_scheduler_pool) == 0u;
}

/* A newly accepted player edit takes precedence over an already reserved gesture.
 * Keep the scheduler's request/Director-release/acknowledgement ordering. */
static void song_runtime_cancel_conflicting_pending(void)
{
    song_scheduler_result_t result;
    song_gesture_runtime_t *gesture;
    uint32_t token;

    (void)song_runtime_process_audio_ack();
    if (!song_gesture_director_find_conflicting_pending(
            &song_runtime_director, &song_runtime_ownership, &token))
        return;
    gesture = song_runtime_gesture_pool_find_token(token);
    if (gesture && gesture->state == SONG_GESTURE_RUNTIME_QUEUED &&
        !song_runtime_invalidate_queued(token))
        return;
    if (!song_scheduler_pool_cancel(&song_runtime_scheduler_pool, token, &result) ||
        !result.cancelled || result.cancel_token != token)
        return;
    if (!song_gesture_director_cancel(&song_runtime_director, token))
        return;
    if (!song_scheduler_pool_cancel_confirm(
            &song_runtime_scheduler_pool, token))
        return;
    if (gesture && gesture->state == SONG_GESTURE_RUNTIME_READY) {
        memset(gesture, 0, sizeof *gesture);
        gesture->state = SONG_GESTURE_RUNTIME_IDLE;
    }
}

/* Generic indexed-bit helpers keep ownership claims bounded and allocation-free. */
static inline void song_runtime_ownership_claim(uint32_t *bits, unsigned count,
                                               unsigned index)
{
    if (bits && index < count)
        bits[index >> 5] |= (uint32_t)1u << (index & 31u);
}

static inline int song_runtime_ownership_has(const uint32_t *bits, unsigned count,
                                             unsigned index)
{
    return bits && index < count &&
           (bits[index >> 5] & ((uint32_t)1u << (index & 31u))) != 0u;
}

/* Target-specific API: callers use the same indices as the corresponding
 * application commands. Sequence setting indices are formula=0, voicing=1,
 * arpeggiator=2 (with layer supplied only for the arpeggiator). */
static inline void song_runtime_claim_param(unsigned id)
{
    /* Resolve an audio application that may have raced this manual edit. */
    (void)song_runtime_process_audio_ack();
    song_runtime_ownership_claim(song_runtime_ownership.param, NUM_PARAMS, id);
    /* A successful manual edit takes over from an authored automation too.
     * The queued manual C_PARAM follows any earlier event command in FIFO order. */
    {
        unsigned i, target;
        for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
            song_authored_executor_slot_t *slot =
                &song_runtime_authored_executor_pool[i];
            if (!slot->active)
                continue;
            for (target = 0u; target < slot->target_count && target < 2u; ++target) {
                if (slot->target_param[target] == (uint8_t)id)
                    slot->owns_mask &= (uint8_t)~(1u << target);
            }
            if (slot->owns_mask == 0u)
                song_runtime_authored_executor_release(slot);
        }
    }
    if (id == (unsigned)P_G1_ENV) song_runtime_authored_envelope.pending_g1 = 0u;
    if (id == (unsigned)P_G2_ENV) song_runtime_authored_envelope.pending_g2 = 0u;
    if (id == (unsigned)P_G1_ERATE) song_runtime_authored_erate.pending_g1 = 0u;
    if (id == (unsigned)P_G2_ERATE) song_runtime_authored_erate.pending_g2 = 0u;
    if (!song_runtime_authored_envelope.pending_g1 &&
        !song_runtime_authored_envelope.pending_g2)
        song_runtime_authored_envelope.active = 0u;
    if (!song_runtime_authored_erate.pending_g1 &&
        !song_runtime_authored_erate.pending_g2)
        song_runtime_authored_erate.active = 0u;
    /* A successful player edit is authoritative immediately, including while a
     * temporary Song Mode gesture is waiting for its restoration path. */
    {
        song_gesture_runtime_t *gesture =
            song_runtime_gesture_pool_find_target(id);
        if (gesture && (gesture->state == SONG_GESTURE_RUNTIME_ACTIVE ||
                        gesture->state == SONG_GESTURE_RUNTIME_HELD)) {
            uint32_t token = gesture->token;
            uint32_t generation = gesture->project_generation;
            gesture->owns_target = 0u;
            gesture->state = SONG_GESTURE_RUNTIME_RESTORING;
            if (!song_runtime_terminate_gesture(token, generation))
                song_runtime_commit_fault = 1u;
        } else if (gesture &&
                   gesture->state == SONG_GESTURE_RUNTIME_RESTORING) {
            /* If restore is already queued, retain its ID until audio
             * acknowledges it. FIFO then lets this manual edit win. */
            gesture->owns_target = 0u;
            if (!gesture->audio_ack_id &&
                !song_runtime_terminate_gesture(
                    gesture->token, gesture->project_generation))
                song_runtime_commit_fault = 1u;
        }
    }
    song_runtime_cancel_conflicting_pending();
    /* invalidate_queued() may have discovered an acknowledgement after
     * the first ownership check. The already-queued manual C_PARAM is
     * later in FIFO order, so relinquish the generated target now. */
    {
        song_gesture_runtime_t *gesture =
            song_runtime_gesture_pool_find_target(id);
        if (gesture && (gesture->state == SONG_GESTURE_RUNTIME_ACTIVE ||
                        gesture->state == SONG_GESTURE_RUNTIME_HELD)) {
            uint32_t token = gesture->token;
            uint32_t generation = gesture->project_generation;
            gesture->owns_target = 0u;
            gesture->state = SONG_GESTURE_RUNTIME_RESTORING;
            if (!song_runtime_terminate_gesture(token, generation))
                song_runtime_commit_fault = 1u;
        }
    }
}

static inline int song_runtime_has_param(unsigned id)
{
    return song_runtime_ownership_has(song_runtime_ownership.param, NUM_PARAMS, id);
}

static inline void song_runtime_claim_macro(unsigned id)
{
    if (id < NUM_MACRO)
        song_runtime_ownership.macro_mask |= (uint8_t)(1u << id);
    song_runtime_cancel_conflicting_pending();
}

static inline int song_runtime_has_macro(unsigned id)
{
    return id < NUM_MACRO &&
           (song_runtime_ownership.macro_mask & (uint8_t)(1u << id)) != 0u;
}

static inline void song_runtime_claim_layer(unsigned id)
{
    if (id < NUM_LAYERS) {
        unsigned i, target;
        song_runtime_ownership.layer_mask |= (uint8_t)(1u << id);
        for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
            song_authored_executor_slot_t *slot =
                &song_runtime_authored_executor_pool[i];
            if (!slot->active || slot->event_id != SONG_EVENT_ID_27)
                continue;
            for (target = 0u; target < slot->target_count && target < 2u; ++target)
                if (slot->target_param[target] == (uint8_t)id)
                    slot->owns_mask &= (uint8_t)~(1u << target);
            if (!slot->owns_mask)
                song_runtime_authored_executor_release(slot);
        }
    }
    song_runtime_cancel_conflicting_pending();
}

static inline int song_runtime_has_layer(unsigned id)
{
    return id < NUM_LAYERS &&
           (song_runtime_ownership.layer_mask & (uint8_t)(1u << id)) != 0u;
}

static inline void song_runtime_claim_mod_route(unsigned route)
{
    unsigned i;
    song_runtime_ownership_claim(song_runtime_ownership.mod_route, MOD_SLOTS, route);
    /* A player edit replaces the temporary Song Mode route in this slot. */
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        if (slot->active && slot->event_id == 40u &&
            slot->target_param[0] == (uint8_t)route)
            song_runtime_authored_executor_release(slot);
    }
    song_runtime_cancel_conflicting_pending();
}

static inline int song_runtime_has_mod_route(unsigned route)
{
    return song_runtime_ownership_has(song_runtime_ownership.mod_route, MOD_SLOTS, route);
}

static inline void song_runtime_claim_mod_bypass(unsigned route)
{
    if (route < 8u)
        song_runtime_ownership.mod_bypass_mask |= (uint8_t)(1u << route);
    song_runtime_cancel_conflicting_pending();
}

static inline int song_runtime_has_mod_bypass(unsigned route)
{
    return route < 8u &&
           (song_runtime_ownership.mod_bypass_mask & (uint8_t)(1u << route)) != 0u;
}

static inline void song_runtime_claim_seq_setting(unsigned setting, unsigned layer)
{
    if (setting == 0u)
        song_runtime_ownership.seq_setting_mask |= 1u << 0;
    else if (setting == 1u)
        song_runtime_ownership.seq_setting_mask |= 1u << 1;
    else if (setting == 2u && layer < NUM_LAYERS)
        song_runtime_ownership.seq_setting_mask |= (uint8_t)(1u << (2u + layer));
    song_runtime_cancel_conflicting_pending();
}

static inline int song_runtime_has_seq_setting(unsigned setting, unsigned layer)
{
    if (setting == 0u)
        return (song_runtime_ownership.seq_setting_mask & (1u << 0)) != 0u;
    if (setting == 1u)
        return (song_runtime_ownership.seq_setting_mask & (1u << 1)) != 0u;
    return setting == 2u && layer < NUM_LAYERS &&
           (song_runtime_ownership.seq_setting_mask & (1u << (2u + layer))) != 0u;
}

static inline void song_runtime_claim_pulse_seed(void)
{
    song_runtime_ownership.pulse_seed = 1u;
    song_runtime_cancel_conflicting_pending();
}

static inline int song_runtime_has_pulse_seed(void)
{
    return song_runtime_ownership.pulse_seed != 0u;
}

/* MIDI runs in the audio interrupt. Transfer its compact macro-claim mask under
 * the platform's short main-loop critical section; the ownership bitsets remain
 * exclusively owned by the application context. */
static uint8_t song_runtime_take_midi_macro_claims(void)
{
    uint8_t pending;
    plat_irq_lock();
    pending = song_midi_macro_claim_pending;
    song_midi_macro_claim_pending = 0u;
    plat_irq_unlock();
    return pending;
}

static void song_runtime_clear_midi_macro_claims(void)
{
    plat_irq_lock();
    song_midi_macro_claim_pending = 0u;
    plat_irq_unlock();
}

static void song_runtime_reset_components(void)
{
    song_grid_init(&song_runtime_grid);
    song_event_player_init(&song_runtime_event_player);
    song_runtime_authored_executor_release_all(song_runtime_authored_executor_pool);
    memset(&song_runtime_authored_envelope, 0, sizeof song_runtime_authored_envelope);
    memset(&song_runtime_authored_erate, 0, sizeof song_runtime_authored_erate);
    song_scheduler_pool_init(&song_runtime_scheduler_pool);
    song_gesture_director_init(&song_runtime_director);
    song_runtime_gesture_pool_reset();
    song_runtime_commit_fault = 0u;
    memset(&song_runtime_ownership, 0, sizeof song_runtime_ownership);
}

/* Stage 12D: Event 4 temporary structural Function chain.
 * One shared slot represents the latest Event 4 in the chain. Its two targets
 * are fixed to Layer 1/Layer 2 Function, so each layer's first captured value
 * survives later Event 4 replacements. A later event updates only its selected
 * layer destination and becomes the chain's new lifecycle owner.
 * Structural Function changes use C_PARAM directly; A/B, Scale and Root are
 * deliberately untouched. */
static void song_runtime_authored_function_chain_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint8_t allow_start)
{
    unsigned i, target;
    song_authored_executor_slot_t *chain = (song_authored_executor_slot_t *)0;
    uint8_t can_start = (uint8_t)(allow_start && clock && clock->transport &&
                                  song_runtime_playback);

    /* Project replacement invalidates the old project's ownership. A clock
     * discontinuity or transport stop, by contrast, must restore still-owned
     * Functions and keep retrying if the command queue is temporarily full. */
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        if (slot->active && slot->event_id == 4u) {
            chain = slot;
            break;
        }
    }
    if (chain && chain->project_generation != song_runtime_generation) {
        song_runtime_authored_executor_release(chain);
        chain = (song_authored_executor_slot_t *)0;
    }
    if (chain && clock && chain->discontinuity != clock->discontinuity) {
        /* Restore the old transport generation first. Never transfer its
         * captured baseline into a seeked/restarted timeline. */
        can_start = 0u;
    }

    /* Admit starts before servicing completion: a new section's Event 4 must
     * replace the previous chain owner even if the previous event completes on
     * this same Director tick. */
    if (can_start && event_result && event_result->started &&
        song_runtime_gesture_pool_all_idle() &&
        !song_scheduler_pool_pending_count(&song_runtime_scheduler_pool)) {
        unsigned count = event_result->started;
        if (count > SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY)
            count = SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY;
        for (i = 0u; i < count; ++i) {
            unsigned index = event_result->started_indices[i];
            const song_project_event_t *event;
            const song_event_definition_t *definition;
            unsigned layer, param;
            float destination;
            uint8_t bit;

            if (index >= SONG_PROJECT_MAX_EVENTS)
                continue;
            event = &song_project_work.events[index];
            if (event->type != 4u ||
                song_event_player_state(&song_runtime_event_player, index) !=
                    SONG_EVENT_PLAYER_ACTIVE)
                continue;
            definition = song_event_definition(event->type);
            if (!definition || definition->family != SONG_EVENT_FAMILY_A ||
                definition->parameter_model != SONG_EVENT_PARAM_PAIR ||
                definition->boundary != SONG_EVENT_BOUNDARY_SECTION ||
                event->position >= 16u || event->param_a > 1u ||
                event->param_b > 11u ||
                (event->flags & (uint8_t)~SONG_PROJECT_EVENT_FLAGS_MASK) != 0u ||
                (event->flags & SONG_PROJECT_EVENT_FLAG_DISABLED))
                continue;

            layer = event->param_a;
            param = layer == 0u ? P_G1_FUNC : P_G2_FUNC;
            bit = (uint8_t)(1u << layer);
            destination = ((float)event->param_b + 0.5f) / (float)NUM_GENS;

            if (!chain) {
                chain = song_runtime_authored_executor_alloc(
                    song_runtime_authored_executor_pool, index, 4u);
                if (!chain)
                    continue;
                chain->event_id = 4u;
                chain->target_count = 2u;
                chain->target_param[0] = (uint8_t)P_G1_FUNC;
                chain->target_param[1] = (uint8_t)P_G2_FUNC;
                chain->project_generation = song_runtime_generation;
                chain->discontinuity = clock->discontinuity;
            }

            /* A target already owned by this chain keeps its original value.
             * A newly touched layer captures its own current Function. */
            if (!(chain->owns_mask & bit)) {
                if (song_runtime_has_param(param) ||
                    song_runtime_authored_executor_has_param(param))
                    continue;
                if (layer == 0u) {
                    chain->value[0] = fm_clampf(S.target[param], 0.0f, 1.0f);
                    chain->value[1] = destination;
                    chain->value[2] = S.target[param];
                } else {
                    chain->value[3] = fm_clampf(S.target[param], 0.0f, 1.0f);
                    chain->value[4] = destination;
                    chain->value[5] = S.target[param];
                }
                chain->owns_mask |= bit;
            } else if (layer == 0u) {
                chain->value[1] = destination;
            } else {
                chain->value[4] = destination;
            }

            chain->event_index = (uint16_t)index;
            chain->discontinuity = clock->discontinuity;
        }
    }

    if (chain && chain->owns_mask == 0u) {
        song_runtime_authored_executor_release(chain);
        chain = (song_authored_executor_slot_t *)0;
    }
    if (!chain)
        return;

    /* If the latest event is still active, apply/hold its selected destinations.
     * If stopped, cancelled, completed or discontinuous, restore each still-owned
     * layer independently. Failed C_PARAM sends remain owned and are retried. */
    {
        uint8_t state = can_start ?
            song_event_player_state(&song_runtime_event_player, chain->event_index) :
            0u; /* inactive state; restore path is selected explicitly */
        uint8_t restore = (uint8_t)(!can_start || state != SONG_EVENT_PLAYER_ACTIVE ||
            chain->discontinuity != (clock ? clock->discontinuity : chain->discontinuity));

        for (target = 0u; target < 2u; ++target) {
            uint8_t bit = (uint8_t)(1u << target);
            unsigned param = target == 0u ? P_G1_FUNC : P_G2_FUNC;
            float desired, current;
            if (!(chain->owns_mask & bit))
                continue;
            desired = restore ? (target == 0u ? chain->value[0] : chain->value[3]) :
                                (target == 0u ? chain->value[1] : chain->value[4]);
            current = S.target[param];
            if ((desired - current > 0.0015f) || (current - desired > 0.0015f)) {
                if (cmd(C_PARAM, 0u, param, desired, 0u))
                    S.target[param] = desired;
                else
                    continue;
            }
            if (restore)
                chain->owns_mask &= (uint8_t)~bit;
            else if (target == 0u)
                chain->value[2] = desired;
            else
                chain->value[5] = desired;
        }
    }

    if (chain->owns_mask == 0u)
        song_runtime_authored_executor_release(chain);
}

/* Event 59: temporary global filter type and cutoff. Both parameters are
 * captured together, applied immediately, and restored when the slot ends.
 * K3 selects one of the five existing filter morph regions; K4 is logarithmic
 * cutoff position over the DSP's 60..18000 Hz range. */
static void song_runtime_authored_temporary_filter_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint8_t allow_start)
{
    unsigned i, count;
    if (!clock)
        return;

    /* Retire only Event 59 slots. A completed event restores both captured
     * values; failed restore commands retain ownership for the next update. */
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        uint8_t state;
        unsigned target;
        if (!slot->active || slot->event_id != SONG_EVENT_ID_59)
            continue;
        if (slot->project_generation != song_runtime_generation ||
            slot->discontinuity != clock->discontinuity) {
            song_runtime_authored_executor_release(slot);
            continue;
        }
        state = (allow_start && clock->transport && song_runtime_playback) ?
            song_event_player_state(&song_runtime_event_player, slot->event_index) :
            SONG_EVENT_PLAYER_CANCELLED;
        if (state == SONG_EVENT_PLAYER_ACTIVE)
            continue;
        for (target = 0u; target < 2u; ++target) {
            uint8_t bit = (uint8_t)(1u << target);
            unsigned param = slot->target_param[target];
            float restore_value = slot->value[target * 3u];
            if (!(slot->owns_mask & bit))
                continue;
            if ((restore_value - S.target[param] > 0.0015f) ||
                (S.target[param] - restore_value > 0.0015f)) {
                if (!cmd(C_PARAM, 0u, param, restore_value, 0u))
                    continue;
                S.target[param] = restore_value;
            }
            slot->owns_mask &= (uint8_t)~bit;
        }
        if (!slot->owns_mask)
            song_runtime_authored_executor_release(slot);
    }

    if (!allow_start || !clock->transport || !song_runtime_playback ||
        !event_result || !event_result->started ||
        !song_runtime_gesture_pool_all_idle() ||
        song_scheduler_pool_pending_count(&song_runtime_scheduler_pool))
        return;

    count = event_result->started;
    if (count > SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY)
        count = SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY;
    for (i = 0u; i < count; ++i) {
        unsigned index = event_result->started_indices[i];
        const song_project_event_t *event;
        const song_event_definition_t *definition;
        song_authored_executor_slot_t *slot;
        float morph_target, cutoff_target;
        if (index >= SONG_PROJECT_MAX_EVENTS)
            continue;
        event = &song_project_work.events[index];
        if (event->type != SONG_EVENT_ID_59 || event->position >= 16u ||
            event->param_a > 4u || event->param_b > 127u ||
            (event->flags & (uint8_t)~SONG_PROJECT_EVENT_FLAGS_MASK) != 0u ||
            (event->flags & SONG_PROJECT_EVENT_FLAG_DISABLED) ||
            song_event_player_state(&song_runtime_event_player, index) !=
                SONG_EVENT_PLAYER_ACTIVE ||
            song_runtime_authored_executor_find(song_runtime_authored_executor_pool,
                                                index, SONG_EVENT_ID_59))
            continue;
        definition = song_event_definition(event->type);
        if (!definition || definition->parameter_model != SONG_EVENT_PARAM_PAIR ||
            definition->boundary != SONG_EVENT_BOUNDARY_NONE)
            continue;
        if (song_runtime_has_param(P_FLT_MORPH) ||
            song_runtime_authored_executor_has_param(P_FLT_MORPH) ||
            song_runtime_has_param(P_FLT_CUT) ||
            song_runtime_authored_executor_has_param(P_FLT_CUT))
            continue;
        slot = song_runtime_authored_executor_alloc(song_runtime_authored_executor_pool,
                                                    index, SONG_EVENT_ID_59);
        if (!slot)
            continue;
        morph_target = event->param_a == 0u ? 0.0f :
                       event->param_a == 1u ? 0.28f :
                       event->param_a == 2u ? 0.50f :
                       event->param_a == 3u ? 0.72f : 1.0f;
        cutoff_target = (float)event->param_b * (1.0f / 127.0f);
        slot->target_count = 2u;
        slot->target_param[0] = (uint8_t)P_FLT_MORPH;
        slot->target_param[1] = (uint8_t)P_FLT_CUT;
        slot->owns_mask = 3u;
        slot->project_generation = song_runtime_generation;
        slot->discontinuity = clock->discontinuity;
        slot->value[0] = fm_clampf(S.target[P_FLT_MORPH], 0.0f, 1.0f);
        slot->value[1] = morph_target;
        slot->value[2] = slot->value[0];
        slot->value[3] = fm_clampf(S.target[P_FLT_CUT], 0.0f, 1.0f);
        slot->value[4] = cutoff_target;
        slot->value[5] = slot->value[3];
        if (cmd(C_PARAM, 0u, P_FLT_MORPH, morph_target, 0u)) {
            S.target[P_FLT_MORPH] = morph_target;
            slot->value[2] = morph_target;
        } else {
            slot->owns_mask &= (uint8_t)~1u;
        }
        if (cmd(C_PARAM, 0u, P_FLT_CUT, cutoff_target, 0u)) {
            S.target[P_FLT_CUT] = cutoff_target;
            slot->value[5] = cutoff_target;
        } else {
            slot->owns_mask &= (uint8_t)~2u;
        }
        if (!slot->owns_mask)
            song_runtime_authored_executor_release(slot);
    }
}

/* Stage 12D-3: Event 42 Filter sweep, now hosted by the shared executor pool.
 * The event player remains authoritative for lifecycle. Pool saturation refuses
 * a new start without disturbing any currently active executor. */
static void song_runtime_authored_filter_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint32_t local_bar,
    uint8_t event_position, uint8_t allow_start)
{
    unsigned i, count, slot_index;
    float current_tau;

    (void)event_position;
    if (!allow_start || !clock || !clock->transport || !song_runtime_playback) {
        /* This handler may retire only its own slots; other event types share
         * the pool and must survive an Event 42 handler stop/skip. */
        for (slot_index = 0u; slot_index < SONG_AUTHORED_EXECUTOR_CAPACITY; ++slot_index) {
            song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[slot_index];
            if (slot->active && slot->event_id == SONG_EVENT_ID_42)
                song_runtime_authored_executor_release(slot);
        }
        return;
    }

    /* Retire completed/cancelled Filter slots; completion holds the last value. */
    for (slot_index = 0u; slot_index < SONG_AUTHORED_EXECUTOR_CAPACITY; ++slot_index) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[slot_index];
        uint8_t state;
        if (!slot->active || slot->event_id != SONG_EVENT_ID_42)
            continue;
        if (slot->project_generation != song_runtime_generation ||
            slot->discontinuity != clock->discontinuity) {
            song_runtime_authored_executor_release(slot);
            continue;
        }
        state = song_event_player_state(&song_runtime_event_player, slot->event_index);
        if (state != SONG_EVENT_PLAYER_ACTIVE) {
            /* Preserve the legacy completion behaviour: make one final attempt
             * to land the destination before releasing a completed event. */
            if (state == SONG_EVENT_PLAYER_COMPLETE && (slot->owns_mask & 1u) &&
                ((slot->value[1] - S.target[P_FLT_CUT] > 0.0015f) ||
                 (S.target[P_FLT_CUT] - slot->value[1] > 0.0015f))) {
                if (cmd(C_PARAM, 0u, P_FLT_CUT, slot->value[1], 0u))
                    S.target[P_FLT_CUT] = slot->value[1];
            }
            song_runtime_authored_executor_release(slot);
        }
    }

    /* Admit every eligible Filter start reported by the player, subject to the
     * shared eight-slot capacity and the existing target-arbitration rules. */
    if (allow_start && event_result && event_result->started &&
        song_runtime_gesture_pool_all_idle() &&
        !song_scheduler_pool_pending_count(&song_runtime_scheduler_pool) && !song_runtime_has_param(P_FLT_CUT) &&
        !g_param_meta[P_FLT_CUT].structural &&
        g_param_meta[P_FLT_CUT].curve != CURVE_DISC) {
        count = event_result->started;
        if (count > SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY)
            count = SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY;
        for (i = 0u; i < count; ++i) {
            unsigned index = event_result->started_indices[i];
            const song_project_event_t *event;
            const song_event_definition_t *definition;
            song_authored_executor_slot_t *slot;
            uint32_t start_index;
            float start_value, target, range;
            if (index >= SONG_PROJECT_MAX_EVENTS)
                continue;
            event = &song_project_work.events[index];
            if (event->type != SONG_EVENT_ID_42 ||
                song_event_player_state(&song_runtime_event_player, index) != SONG_EVENT_PLAYER_ACTIVE ||
                song_runtime_authored_executor_find(song_runtime_authored_executor_pool,
                                                    index, SONG_EVENT_ID_42))
                continue;
            definition = song_event_definition(event->type);
            if (!definition || definition->parameter_model != SONG_EVENT_PARAM_SCALAR ||
                definition->boundary != SONG_EVENT_BOUNDARY_NONE || event->position >= 16u ||
                (event->flags & (uint8_t)~SONG_PROJECT_EVENT_FLAGS_MASK) != 0u ||
                (event->flags & SONG_PROJECT_EVENT_FLAG_DISABLED))
                continue;
            {
                unsigned active_index, conflict = 0u;
                for (active_index = 0u; active_index < SONG_AUTHORED_EXECUTOR_CAPACITY; ++active_index) {
                    const song_authored_executor_slot_t *active_slot =
                        &song_runtime_authored_executor_pool[active_index];
                    if (active_slot->active && (active_slot->owns_mask & 1u) &&
                        active_slot->target_count && active_slot->target_param[0] == (uint8_t)P_FLT_CUT) {
                        conflict = 1u;
                        break;
                    }
                }
                if (conflict)
                    continue;
            }
            slot = song_runtime_authored_executor_alloc(song_runtime_authored_executor_pool,
                                                        index, SONG_EVENT_ID_42);
            if (!slot)
                continue;
            start_index = ((uint32_t)(index / SONG_PROJECT_EVENTS_PER_PAGE) *
                           SONG_PROJECT_BARS_PER_PAGE +
                           (uint32_t)((index % SONG_PROJECT_EVENTS_PER_PAGE) / 4u)) * 16u +
                          event->position;
            start_value = fm_clampf(S.target[P_FLT_CUT], 0.0f, 1.0f);
            target = (float)event->param_a * (1.0f / 127.0f);
            range = (float)event->param_b * (1.0f / 127.0f);
            slot->target_count = 1u;
            slot->target_param[0] = (uint8_t)P_FLT_CUT;
            slot->owns_mask = 1u;
            slot->project_generation = song_runtime_generation;
            slot->discontinuity = clock->discontinuity;
            slot->start_index = start_index;
            slot->duration = event->duration ? event->duration : 1u;
            slot->value[0] = start_value;
            slot->value[1] = start_value + (target - start_value) * range;
            slot->value[2] = start_value;
        }
    }

    current_tau = clock->tau;
    if (!(current_tau >= 0.0f)) current_tau = 0.0f;
    if (current_tau >= 1.0f) current_tau = 0.99999994f;
    for (slot_index = 0u; slot_index < SONG_AUTHORED_EXECUTOR_CAPACITY; ++slot_index) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[slot_index];
        float progress, value;
        if (!slot->active || slot->event_id != SONG_EVENT_ID_42 ||
            !(slot->owns_mask & 1u) ||
            slot->project_generation != song_runtime_generation ||
            slot->discontinuity != clock->discontinuity ||
            song_event_player_state(&song_runtime_event_player, slot->event_index) !=
                SONG_EVENT_PLAYER_ACTIVE)
            continue;
        progress = ((float)(local_bar * 16u) + current_tau * 16.0f -
                    (float)slot->start_index) / (float)slot->duration;
        if (progress < 0.0f) progress = 0.0f;
        if (progress > 1.0f) progress = 1.0f;
        value = slot->value[0] + (slot->value[1] - slot->value[0]) * progress;
        if ((value - slot->value[2] > 0.0015f) || (slot->value[2] - value > 0.0015f)) {
            if (cmd(C_PARAM, 0u, P_FLT_CUT, value, 0u)) {
                S.target[P_FLT_CUT] = value;
                slot->value[2] = value;
            }
        }
    }
}


/* Stage 12D-4: Event 43 Delay throw. Both parameters are absolute normalized
 * targets. Each unclaimed parameter ramps from its captured value to its target
 * over the event duration, then holds until a section handoff or manual edit.
 * Section scene recall is authoritative: the handoff clears this runtime before
 * recall, and this executor never queues a return value over the incoming scene. */
static void song_runtime_authored_delay_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint32_t local_bar,
    uint8_t allow_start)
{
    unsigned i, count, slot_index;
    float tau;

    if (!allow_start || !clock || !clock->transport || !song_runtime_playback) {
        /* Retire only Delay slots; other event types share this pool. */
        for (slot_index = 0u; slot_index < SONG_AUTHORED_EXECUTOR_CAPACITY; ++slot_index) {
            song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[slot_index];
            if (slot->active && slot->event_id == 43u)
                song_runtime_authored_executor_release(slot);
        }
        return;
    }

    /* The player owns lifecycle. Completed Delay events get one final attempt
     * for each still-owned target, then release their shared slot. */
    for (slot_index = 0u; slot_index < SONG_AUTHORED_EXECUTOR_CAPACITY; ++slot_index) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[slot_index];
        uint8_t state;
        if (!slot->active || slot->event_id != 43u)
            continue;
        if (slot->project_generation != song_runtime_generation ||
            slot->discontinuity != clock->discontinuity) {
            song_runtime_authored_executor_release(slot);
            continue;
        }
        state = song_event_player_state(&song_runtime_event_player, slot->event_index);
        if (state != SONG_EVENT_PLAYER_ACTIVE) {
            if (state == SONG_EVENT_PLAYER_COMPLETE) {
                if ((slot->owns_mask & 1u) &&
                    ((slot->value[1] - S.target[P_DL_SEND] > 0.0015f) ||
                     (S.target[P_DL_SEND] - slot->value[1] > 0.0015f))) {
                    if (cmd(C_PARAM, 0u, P_DL_SEND, slot->value[1], 0u))
                        S.target[P_DL_SEND] = slot->value[1];
                }
                if ((slot->owns_mask & 2u) &&
                    ((slot->value[4] - S.target[P_DL_TIME] > 0.0015f) ||
                     (S.target[P_DL_TIME] - slot->value[4] > 0.0015f))) {
                    if (cmd(C_PARAM, 0u, P_DL_TIME, slot->value[4], 0u))
                        S.target[P_DL_TIME] = slot->value[4];
                }
            }
            song_runtime_authored_executor_release(slot);
        }
    }

    /* Admit eligible starts independently. Conflicting parameter ownership is
     * skipped; a full pool refuses new work without evicting active slots. */
    if (event_result && event_result->started &&
        song_runtime_gesture_pool_all_idle() &&
        !song_scheduler_pool_pending_count(&song_runtime_scheduler_pool)) {
        count = event_result->started;
        if (count > SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY)
            count = SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY;
        for (i = 0u; i < count; ++i) {
            unsigned index = event_result->started_indices[i];
            const song_project_event_t *event;
            const song_event_definition_t *definition;
            song_authored_executor_slot_t *slot;
            uint8_t own_send, own_time;
            uint32_t start_index;
            if (index >= SONG_PROJECT_MAX_EVENTS)
                continue;
            event = &song_project_work.events[index];
            if (event->type != 43u ||
                song_event_player_state(&song_runtime_event_player, index) != SONG_EVENT_PLAYER_ACTIVE ||
                song_runtime_authored_executor_find(song_runtime_authored_executor_pool, index, 43u))
                continue;
            definition = song_event_definition(event->type);
            if (!definition || definition->parameter_model != SONG_EVENT_PARAM_PAIR ||
                definition->boundary != SONG_EVENT_BOUNDARY_SECTION || event->position >= 16u ||
                (event->flags & (uint8_t)~SONG_PROJECT_EVENT_FLAGS_MASK) != 0u ||
                (event->flags & SONG_PROJECT_EVENT_FLAG_DISABLED))
                continue;
            own_send = (uint8_t)(!song_runtime_has_param(P_DL_SEND) &&
                !song_runtime_authored_executor_has_param(P_DL_SEND));
            own_time = (uint8_t)(!song_runtime_has_param(P_DL_TIME) &&
                !song_runtime_authored_executor_has_param(P_DL_TIME));
            if (!own_send && !own_time)
                continue;
            slot = song_runtime_authored_executor_alloc(song_runtime_authored_executor_pool,
                                                        index, 43u);
            if (!slot)
                continue;
            start_index = ((uint32_t)(index / SONG_PROJECT_EVENTS_PER_PAGE) *
                           SONG_PROJECT_BARS_PER_PAGE +
                           (uint32_t)((index % SONG_PROJECT_EVENTS_PER_PAGE) / 4u)) * 16u +
                          event->position;
            slot->target_count = 2u;
            slot->target_param[0] = (uint8_t)P_DL_SEND;
            slot->target_param[1] = (uint8_t)P_DL_TIME;
            slot->owns_mask = (uint8_t)((own_send ? 1u : 0u) | (own_time ? 2u : 0u));
            slot->project_generation = song_runtime_generation;
            slot->discontinuity = clock->discontinuity;
            slot->start_index = start_index;
            slot->duration = event->duration ? event->duration : 1u;
            slot->value[0] = fm_clampf(S.target[P_DL_SEND], 0.0f, 1.0f);
            slot->value[1] = (float)event->param_a * (1.0f / 127.0f);
            slot->value[2] = slot->value[0];
            slot->value[3] = fm_clampf(S.target[P_DL_TIME], 0.0f, 1.0f);
            slot->value[4] = (float)event->param_b * (1.0f / 127.0f);
            slot->value[5] = slot->value[3];
        }
    }

    tau = clock->tau;
    if (!(tau >= 0.0f)) tau = 0.0f;
    if (tau >= 1.0f) tau = 0.99999994f;
    for (slot_index = 0u; slot_index < SONG_AUTHORED_EXECUTOR_CAPACITY; ++slot_index) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[slot_index];
        float progress, value;
        if (!slot->active || slot->event_id != 43u ||
            slot->project_generation != song_runtime_generation ||
            slot->discontinuity != clock->discontinuity ||
            song_event_player_state(&song_runtime_event_player, slot->event_index) !=
                SONG_EVENT_PLAYER_ACTIVE)
            continue;
        progress = ((float)(local_bar * 16u) + tau * 16.0f -
                    (float)slot->start_index) / (float)slot->duration;
        if (progress < 0.0f) progress = 0.0f;
        if (progress > 1.0f) progress = 1.0f;
        if (slot->owns_mask & 1u) {
            value = slot->value[0] + (slot->value[1] - slot->value[0]) * progress;
            if ((value - slot->value[2] > 0.0015f) || (slot->value[2] - value > 0.0015f)) {
                if (cmd(C_PARAM, 0u, P_DL_SEND, value, 0u)) {
                    S.target[P_DL_SEND] = value;
                    slot->value[2] = value;
                }
            }
        }
        if (slot->owns_mask & 2u) {
            value = slot->value[3] + (slot->value[4] - slot->value[3]) * progress;
            if ((value - slot->value[5] > 0.0015f) || (slot->value[5] - value > 0.0015f)) {
                if (cmd(C_PARAM, 0u, P_DL_TIME, value, 0u)) {
                    S.target[P_DL_TIME] = value;
                    slot->value[5] = value;
                }
            }
        }
    }
}

/* The incoming section owns its scene values. Relinquish only Delay slots before
 * scene_recall_apply() builds the incoming morph buffers. */
static void song_runtime_authored_delay_section_handoff(void)
{
    unsigned i;
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        if (slot->active && slot->event_id == 43u)
            song_runtime_authored_executor_release(slot);
    }
}

/* Stage 12D-5: Event 44 Reverb Size and Decay, hosted by the shared executor pool.
 * Each unclaimed control ramps from its captured value over the authored duration,
 * then holds until a section handoff or an independent manual player edit.
 * Reverb buffers are never cleared; existing tails finish naturally. */
static void song_runtime_authored_reverb_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint32_t local_bar,
    uint8_t allow_start)
{
    unsigned i, count, slot_index;
    float tau;

    if (!allow_start || !clock || !clock->transport || !song_runtime_playback) {
        /* Retire only Reverb slots; other event types share this pool. */
        for (slot_index = 0u; slot_index < SONG_AUTHORED_EXECUTOR_CAPACITY; ++slot_index) {
            song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[slot_index];
            if (slot->active && slot->event_id == 44u)
                song_runtime_authored_executor_release(slot);
        }
        return;
    }

    /* The player owns lifecycle. Completed Reverb events get one final attempt
     * for each still-owned target, then release their shared slot. */
    for (slot_index = 0u; slot_index < SONG_AUTHORED_EXECUTOR_CAPACITY; ++slot_index) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[slot_index];
        uint8_t state;
        if (!slot->active || slot->event_id != 44u)
            continue;
        if (slot->project_generation != song_runtime_generation ||
            slot->discontinuity != clock->discontinuity) {
            song_runtime_authored_executor_release(slot);
            continue;
        }
        state = song_event_player_state(&song_runtime_event_player, slot->event_index);
        if (state != SONG_EVENT_PLAYER_ACTIVE) {
            if (state == SONG_EVENT_PLAYER_COMPLETE) {
                if ((slot->owns_mask & 1u) &&
                    ((slot->value[1] - S.target[P_RV_SIZE] > 0.0015f) ||
                     (S.target[P_RV_SIZE] - slot->value[1] > 0.0015f))) {
                    if (cmd(C_PARAM, 0u, P_RV_SIZE, slot->value[1], 0u))
                        S.target[P_RV_SIZE] = slot->value[1];
                }
                if ((slot->owns_mask & 2u) &&
                    ((slot->value[4] - S.target[P_RV_DECAY] > 0.0015f) ||
                     (S.target[P_RV_DECAY] - slot->value[4] > 0.0015f))) {
                    if (cmd(C_PARAM, 0u, P_RV_DECAY, slot->value[4], 0u))
                        S.target[P_RV_DECAY] = slot->value[4];
                }
            }
            song_runtime_authored_executor_release(slot);
        }
    }

    /* Admit eligible starts independently. Conflicting parameter ownership is
     * skipped; a full pool refuses new work without evicting active slots. */
    if (event_result && event_result->started &&
        song_runtime_gesture_pool_all_idle() &&
        !song_scheduler_pool_pending_count(&song_runtime_scheduler_pool)) {
        count = event_result->started;
        if (count > SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY)
            count = SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY;
        for (i = 0u; i < count; ++i) {
            unsigned index = event_result->started_indices[i];
            const song_project_event_t *event;
            const song_event_definition_t *definition;
            song_authored_executor_slot_t *slot;
            uint8_t own_size, own_decay;
            uint32_t start_index;
            if (index >= SONG_PROJECT_MAX_EVENTS)
                continue;
            event = &song_project_work.events[index];
            if (event->type != 44u ||
                song_event_player_state(&song_runtime_event_player, index) !=
                    SONG_EVENT_PLAYER_ACTIVE ||
                song_runtime_authored_executor_find(song_runtime_authored_executor_pool,
                                                    index, 44u))
                continue;
            definition = song_event_definition(event->type);
            if (!definition || definition->parameter_model != SONG_EVENT_PARAM_GROUPED ||
                definition->boundary != SONG_EVENT_BOUNDARY_NONE || event->position >= 16u ||
                event->param_a > 127u || event->param_b > 127u ||
                (event->flags & (uint8_t)~SONG_PROJECT_EVENT_FLAGS_MASK) != 0u ||
                (event->flags & SONG_PROJECT_EVENT_FLAG_DISABLED))
                continue;

            own_size = (uint8_t)(!song_runtime_has_param(P_RV_SIZE) &&
                !song_runtime_authored_executor_has_param(P_RV_SIZE));
            own_decay = (uint8_t)(!song_runtime_has_param(P_RV_DECAY) &&
                !song_runtime_authored_executor_has_param(P_RV_DECAY));
            if (!own_size && !own_decay)
                continue;

            slot = song_runtime_authored_executor_alloc(song_runtime_authored_executor_pool,
                                                        index, 44u);
            if (!slot)
                continue;
            start_index = ((uint32_t)(index / SONG_PROJECT_EVENTS_PER_PAGE) *
                           SONG_PROJECT_BARS_PER_PAGE +
                           (uint32_t)((index % SONG_PROJECT_EVENTS_PER_PAGE) / 4u)) * 16u +
                          event->position;
            slot->target_count = 2u;
            slot->target_param[0] = (uint8_t)P_RV_SIZE;
            slot->target_param[1] = (uint8_t)P_RV_DECAY;
            slot->owns_mask = (uint8_t)((own_size ? 1u : 0u) | (own_decay ? 2u : 0u));
            slot->project_generation = song_runtime_generation;
            slot->discontinuity = clock->discontinuity;
            slot->start_index = start_index;
            slot->duration = event->duration ? event->duration : 1u;
            slot->value[0] = fm_clampf(S.target[P_RV_SIZE], 0.0f, 1.0f);
            slot->value[1] = (float)event->param_a * (1.0f / 127.0f);
            slot->value[2] = slot->value[0];
            slot->value[3] = fm_clampf(S.target[P_RV_DECAY], 0.0f, 1.0f);
            slot->value[4] = (float)event->param_b * (1.0f / 127.0f);
            slot->value[5] = slot->value[3];
        }
    }

    tau = clock->tau;
    if (!(tau >= 0.0f)) tau = 0.0f;
    if (tau >= 1.0f) tau = 0.99999994f;
    for (slot_index = 0u; slot_index < SONG_AUTHORED_EXECUTOR_CAPACITY; ++slot_index) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[slot_index];
        float progress, value;
        if (!slot->active || slot->event_id != 44u ||
            slot->project_generation != song_runtime_generation ||
            slot->discontinuity != clock->discontinuity ||
            song_event_player_state(&song_runtime_event_player, slot->event_index) !=
                SONG_EVENT_PLAYER_ACTIVE)
            continue;
        progress = ((float)(local_bar * 16u) + tau * 16.0f -
                    (float)slot->start_index) / (float)slot->duration;
        if (progress < 0.0f) progress = 0.0f;
        if (progress > 1.0f) progress = 1.0f;
        if (slot->owns_mask & 1u) {
            value = slot->value[0] + (slot->value[1] - slot->value[0]) * progress;
            if ((value - slot->value[2] > 0.0015f) || (slot->value[2] - value > 0.0015f)) {
                if (cmd(C_PARAM, 0u, P_RV_SIZE, value, 0u)) {
                    S.target[P_RV_SIZE] = value;
                    slot->value[2] = value;
                }
            }
        }
        if (slot->owns_mask & 2u) {
            value = slot->value[3] + (slot->value[4] - slot->value[3]) * progress;
            if ((value - slot->value[5] > 0.0015f) || (slot->value[5] - value > 0.0015f)) {
                if (cmd(C_PARAM, 0u, P_RV_DECAY, value, 0u)) {
                    S.target[P_RV_DECAY] = value;
                    slot->value[5] = value;
                }
            }
        }
    }
}

/* Incoming section scene values take priority over held Reverb values. */
static void song_runtime_authored_reverb_section_handoff(void)
{
    unsigned i;
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        if (slot->active && slot->event_id == 44u)
            song_runtime_authored_executor_release(slot);
    }
}



/* Stage 12D: Event 46 is a one-parameter latch, not a ramp. K3 selects
 * Freeze Off/On; K4 is reserved. A live On is always released at event
 * completion, transport stop, discontinuity, section handoff or project reset.
 * Failed release commands retain the slot and are retried on subsequent polls. */
static void song_runtime_authored_freeze_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint8_t allow_start)
{
    unsigned i, count, slot_index;

    for (slot_index = 0u; slot_index < SONG_AUTHORED_EXECUTOR_CAPACITY; ++slot_index) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[slot_index];
        uint8_t state;
        int must_release;
        if (!slot->active || slot->event_id != SONG_EVENT_ID_46)
            continue;
        if (!(slot->owns_mask & 1u)) {
            song_runtime_authored_executor_release(slot);
            continue;
        }
        state = song_event_player_state(&song_runtime_event_player, slot->event_index);
        must_release = !allow_start || !clock || !clock->transport ||
            !song_runtime_playback ||
            slot->project_generation != song_runtime_generation ||
            slot->discontinuity != clock->discontinuity ||
            state != SONG_EVENT_PLAYER_ACTIVE || (slot->flags & 0x80u);
        if (must_release) {
            if (S.target[P_RV_FREEZE] >= 0.5f) {
                if (!cmd(C_PARAM, 0u, P_RV_FREEZE, 0.25f, 0u))
                    continue;
                S.target[P_RV_FREEZE] = 0.25f;
            }
            song_runtime_authored_executor_release(slot);
        } else {
            float desired = slot->value[0] >= 0.5f ? 0.75f : 0.25f;
            if ((desired - S.target[P_RV_FREEZE] > 0.0015f) ||
                (S.target[P_RV_FREEZE] - desired > 0.0015f)) {
                if (cmd(C_PARAM, 0u, P_RV_FREEZE, desired, 0u))
                    S.target[P_RV_FREEZE] = desired;
            }
        }
    }

    if (!allow_start || !clock || !clock->transport || !song_runtime_playback ||
        !event_result || !event_result->started ||
        !song_runtime_gesture_pool_all_idle() ||
        song_scheduler_pool_pending_count(&song_runtime_scheduler_pool))
        return;

    count = event_result->started;
    if (count > SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY)
        count = SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY;
    for (i = 0u; i < count; ++i) {
        unsigned index = event_result->started_indices[i];
        const song_project_event_t *event;
        const song_event_definition_t *definition;
        song_authored_executor_slot_t *slot;
        if (index >= SONG_PROJECT_MAX_EVENTS)
            continue;
        event = &song_project_work.events[index];
        if (event->type != SONG_EVENT_ID_46 ||
            song_event_player_state(&song_runtime_event_player, index) !=
                SONG_EVENT_PLAYER_ACTIVE ||
            song_runtime_authored_executor_find(song_runtime_authored_executor_pool,
                                                index, SONG_EVENT_ID_46))
            continue;
        definition = song_event_definition(event->type);
        if (!definition || definition->parameter_model != SONG_EVENT_PARAM_LATCH ||
            definition->boundary != SONG_EVENT_BOUNDARY_EXPLICIT_RELEASE ||
            event->position >= 16u || event->param_a > 1u || event->param_b != 0u ||
            (event->flags & (uint8_t)~SONG_PROJECT_EVENT_FLAGS_MASK) != 0u ||
            (event->flags & SONG_PROJECT_EVENT_FLAG_DISABLED))
            continue;
        if (song_runtime_has_param(P_RV_FREEZE) ||
            song_runtime_authored_executor_has_param(P_RV_FREEZE))
            continue;
        slot = song_runtime_authored_executor_alloc(song_runtime_authored_executor_pool,
                                                    index, SONG_EVENT_ID_46);
        if (!slot)
            continue;
        slot->target_count = 1u;
        slot->target_param[0] = (uint8_t)P_RV_FREEZE;
        slot->owns_mask = 1u;
        slot->project_generation = song_runtime_generation;
        slot->discontinuity = clock->discontinuity;
        slot->start_index = ((uint32_t)(index / SONG_PROJECT_EVENTS_PER_PAGE) *
                             SONG_PROJECT_BARS_PER_PAGE +
                             (uint32_t)((index % SONG_PROJECT_EVENTS_PER_PAGE) / 4u)) * 16u +
                            event->position;
        slot->duration = event->duration ? event->duration : 1u;
        slot->value[0] = event->param_a ? 1.0f : 0.0f;
        {
            float desired = slot->value[0] >= 0.5f ? 0.75f : 0.25f;
            if ((desired - S.target[P_RV_FREEZE] > 0.0015f) ||
                (S.target[P_RV_FREEZE] - desired > 0.0015f)) {
                if (cmd(C_PARAM, 0u, P_RV_FREEZE, desired, 0u))
                    S.target[P_RV_FREEZE] = desired;
            }
        }
    }
}

/* A section Scene supersedes a Freeze latch. If the command queue is full,
 * mark the slot for release; the normal update path keeps retrying it. */
static void song_runtime_authored_freeze_section_handoff(void)
{
    unsigned i;
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        if (!slot->active || slot->event_id != SONG_EVENT_ID_46)
            continue;
        if ((slot->owns_mask & 1u) && S.target[P_RV_FREEZE] >= 0.5f) {
            if (!cmd(C_PARAM, 0u, P_RV_FREEZE, 0.25f, 0u)) {
                slot->flags |= 0x80u;
                continue;
            }
            S.target[P_RV_FREEZE] = 0.25f;
        }
        song_runtime_authored_executor_release(slot);
    }
}

/* A failed section-handoff release must hold the incoming automatic Scene.
 * song_runtime_authored_freeze_update() retries the command on later ticks;
 * once it succeeds, the executor slot is released and Scene recall may proceed. */
static int song_runtime_authored_freeze_release_pending(void)
{
    unsigned i;
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        const song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        if (slot->active && slot->event_id == SONG_EVENT_ID_46 &&
            (slot->flags & 0x80u))
            return 1;
    }
    return 0;
}

/* Project activation/disarm must not discard an owned Freeze latch. */
static int song_runtime_authored_freeze_release_for_reset(void)
{
    unsigned i;
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        if (!slot->active || slot->event_id != SONG_EVENT_ID_46)
            continue;
        if ((slot->owns_mask & 1u) && S.target[P_RV_FREEZE] >= 0.5f) {
            if (!cmd(C_PARAM, 0u, P_RV_FREEZE, 0.25f, 0u))
                return 0;
            S.target[P_RV_FREEZE] = 0.25f;
        }
        song_runtime_authored_executor_release(slot);
    }
    return 1;
}

/* Stage 12D-6: Event 11 Evolve intensity, hosted by the shared executor pool.
 * param_a is an absolute normalized P_EVOLVE target (0..127); param_b is
 * reserved and must be zero. Evolve is global and non-structural, so this
 * single-target executor uses the ordinary C_PARAM path and holds its final value.
 * A failed final command remains allocated and is retried on the next poll. */
static void song_runtime_authored_evolve_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint32_t local_bar,
    uint8_t allow_start)
{
    unsigned i, count, slot_index;
    float tau;

    if (!allow_start || !clock || !clock->transport || !song_runtime_playback) {
        for (slot_index = 0u; slot_index < SONG_AUTHORED_EXECUTOR_CAPACITY; ++slot_index) {
            song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[slot_index];
            if (slot->active && slot->event_id == SONG_EVENT_ID_11)
                song_runtime_authored_executor_release(slot);
        }
        return;
    }

    /* Retire cancelled/stale slots. A completed event retries its exact final
     * destination if the command queue was full on the previous application poll. */
    for (slot_index = 0u; slot_index < SONG_AUTHORED_EXECUTOR_CAPACITY; ++slot_index) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[slot_index];
        uint8_t state;
        if (!slot->active || slot->event_id != SONG_EVENT_ID_11)
            continue;
        if (slot->project_generation != song_runtime_generation ||
            slot->discontinuity != clock->discontinuity) {
            song_runtime_authored_executor_release(slot);
            continue;
        }
        state = song_event_player_state(&song_runtime_event_player, slot->event_index);
        if (state != SONG_EVENT_PLAYER_ACTIVE) {
            if (state == SONG_EVENT_PLAYER_COMPLETE && (slot->owns_mask & 1u) &&
                ((slot->value[1] - S.target[P_EVOLVE] > 0.0015f) ||
                 (S.target[P_EVOLVE] - slot->value[1] > 0.0015f))) {
                if (!cmd(C_PARAM, 0u, P_EVOLVE, slot->value[1], 0u))
                    continue;
                S.target[P_EVOLVE] = slot->value[1];
            }
            song_runtime_authored_executor_release(slot);
        }
    }

    if (event_result && event_result->started &&
        song_runtime_gesture_pool_all_idle() &&
        !song_scheduler_pool_pending_count(&song_runtime_scheduler_pool) && !song_runtime_has_param(P_EVOLVE) &&
        !song_runtime_authored_executor_has_param(P_EVOLVE) &&
        !g_param_meta[P_EVOLVE].structural &&
        g_param_meta[P_EVOLVE].curve != CURVE_DISC) {
        count = event_result->started;
        if (count > SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY)
            count = SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY;
        for (i = 0u; i < count; ++i) {
            unsigned index = event_result->started_indices[i];
            const song_project_event_t *event;
            const song_event_definition_t *definition;
            song_authored_executor_slot_t *slot;
            uint32_t start_index;
            if (index >= SONG_PROJECT_MAX_EVENTS)
                continue;
            event = &song_project_work.events[index];
            if (event->type != SONG_EVENT_ID_11 ||
                song_event_player_state(&song_runtime_event_player, index) !=
                    SONG_EVENT_PLAYER_ACTIVE ||
                song_runtime_authored_executor_find(song_runtime_authored_executor_pool,
                                                    index, SONG_EVENT_ID_11))
                continue;
            definition = song_event_definition(event->type);
            if (!definition ||
                definition->parameter_model != SONG_EVENT_PARAM_SCALAR ||
                definition->boundary != SONG_EVENT_BOUNDARY_NONE ||
                event->position >= 16u || event->param_a > 127u ||
                event->param_b != 0u ||
                (event->flags & (uint8_t)~SONG_PROJECT_EVENT_FLAGS_MASK) != 0u ||
                (event->flags & SONG_PROJECT_EVENT_FLAG_DISABLED))
                continue;

            slot = song_runtime_authored_executor_alloc(song_runtime_authored_executor_pool,
                                                        index, SONG_EVENT_ID_11);
            if (!slot)
                continue;
            start_index = ((uint32_t)(index / SONG_PROJECT_EVENTS_PER_PAGE) *
                           SONG_PROJECT_BARS_PER_PAGE +
                           (uint32_t)((index % SONG_PROJECT_EVENTS_PER_PAGE) / 4u)) * 16u +
                          event->position;
            slot->target_count = 1u;
            slot->target_param[0] = (uint8_t)P_EVOLVE;
            slot->owns_mask = 1u;
            slot->project_generation = song_runtime_generation;
            slot->discontinuity = clock->discontinuity;
            slot->start_index = start_index;
            slot->duration = event->duration ? event->duration : 1u;
            slot->value[0] = fm_clampf(S.target[P_EVOLVE], 0.0f, 1.0f);
            slot->value[1] = (float)event->param_a * (1.0f / 127.0f);
            slot->value[2] = slot->value[0];
            break; /* Evolve is global: at most one active owner. */
        }
    }

    tau = clock->tau;
    if (!(tau >= 0.0f)) tau = 0.0f;
    if (tau >= 1.0f) tau = 0.99999994f;
    for (slot_index = 0u; slot_index < SONG_AUTHORED_EXECUTOR_CAPACITY; ++slot_index) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[slot_index];
        float progress, value;
        if (!slot->active || slot->event_id != SONG_EVENT_ID_11 ||
            !(slot->owns_mask & 1u) ||
            slot->project_generation != song_runtime_generation ||
            slot->discontinuity != clock->discontinuity ||
            song_event_player_state(&song_runtime_event_player, slot->event_index) !=
                SONG_EVENT_PLAYER_ACTIVE)
            continue;
        progress = ((float)(local_bar * 16u) + tau * 16.0f -
                    (float)slot->start_index) / (float)slot->duration;
        if (progress < 0.0f) progress = 0.0f;
        if (progress > 1.0f) progress = 1.0f;
        value = slot->value[0] + (slot->value[1] - slot->value[0]) * progress;
        if ((value - slot->value[2] > 0.0015f) ||
            (slot->value[2] - value > 0.0015f)) {
            if (cmd(C_PARAM, 0u, P_EVOLVE, value, 0u)) {
                S.target[P_EVOLVE] = value;
                slot->value[2] = value;
            }
        }
    }
}

/* Incoming section Scene values supersede held Evolve values. */
static void song_runtime_authored_evolve_section_handoff(void)
{
    unsigned i;
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        if (slot->active && slot->event_id == SONG_EVENT_ID_11)
            song_runtime_authored_executor_release(slot);
    }
}

/* Stage 12D-7: Event 7 changes both generator Spread controls through a
 * shared executor slot. Each target captures and ramps independently; manual
 * takeover releases only that target. Completion retries exact final values. */
static void song_runtime_authored_spread_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint32_t local_bar,
    uint8_t allow_start)
{
    unsigned i, count, slot_index;
    float tau;

    if (!allow_start || !clock || !clock->transport || !song_runtime_playback) {
        for (slot_index = 0u; slot_index < SONG_AUTHORED_EXECUTOR_CAPACITY; ++slot_index) {
            song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[slot_index];
            if (slot->active && slot->event_id == SONG_EVENT_ID_07)
                song_runtime_authored_executor_release(slot);
        }
        return;
    }

    for (slot_index = 0u; slot_index < SONG_AUTHORED_EXECUTOR_CAPACITY; ++slot_index) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[slot_index];
        uint8_t state;
        unsigned target;
        if (!slot->active || slot->event_id != SONG_EVENT_ID_07)
            continue;
        if (slot->project_generation != song_runtime_generation ||
            slot->discontinuity != clock->discontinuity) {
            song_runtime_authored_executor_release(slot);
            continue;
        }
        state = song_event_player_state(&song_runtime_event_player, slot->event_index);
        if (state == SONG_EVENT_PLAYER_ACTIVE)
            continue;
        if (state == SONG_EVENT_PLAYER_COMPLETE) {
            for (target = 0u; target < slot->target_count && target < 2u; ++target) {
                unsigned param;
                if (!(slot->owns_mask & (uint8_t)(1u << target)))
                    continue;
                param = slot->target_param[target];
                if ((slot->value[target * 3u + 1u] - S.target[param] > 0.0015f) ||
                    (S.target[param] - slot->value[target * 3u + 1u] > 0.0015f)) {
                    if (!cmd(C_PARAM, 0u, param, slot->value[target * 3u + 1u], 0u))
                        break;
                    S.target[param] = slot->value[target * 3u + 1u];
                }
            }
            if (target < slot->target_count && target < 2u)
                continue;
        }
        song_runtime_authored_executor_release(slot);
    }

    if (event_result && event_result->started &&
        song_runtime_gesture_pool_all_idle() &&
        !song_scheduler_pool_pending_count(&song_runtime_scheduler_pool)) {
        count = event_result->started;
        if (count > SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY)
            count = SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY;
        for (i = 0u; i < count; ++i) {
            unsigned index = event_result->started_indices[i];
            const song_project_event_t *event;
            const song_event_definition_t *definition;
            song_authored_executor_slot_t *slot;
            uint32_t start_index;
            uint8_t own_g1, own_g2;

            if (index >= SONG_PROJECT_MAX_EVENTS)
                continue;
            event = &song_project_work.events[index];
            if (event->type != SONG_EVENT_ID_07 ||
                song_event_player_state(&song_runtime_event_player, index) !=
                    SONG_EVENT_PLAYER_ACTIVE ||
                song_runtime_authored_executor_find(song_runtime_authored_executor_pool,
                                                    index, SONG_EVENT_ID_07))
                continue;
            definition = song_event_definition(event->type);
            if (!definition ||
                definition->parameter_model != SONG_EVENT_PARAM_PAIR ||
                definition->boundary != SONG_EVENT_BOUNDARY_NONE ||
                event->position >= 16u ||
                event->param_a > 127u || event->param_b > 127u ||
                (event->flags & (uint8_t)~SONG_PROJECT_EVENT_FLAGS_MASK) != 0u ||
                (event->flags & SONG_PROJECT_EVENT_FLAG_DISABLED))
                continue;

            own_g1 = (uint8_t)(!song_runtime_has_param(P_G1_SPREAD) &&
                               !song_runtime_authored_executor_has_param(P_G1_SPREAD));
            own_g2 = (uint8_t)(!song_runtime_has_param(P_G2_SPREAD) &&
                               !song_runtime_authored_executor_has_param(P_G2_SPREAD));
            if (!own_g1 && !own_g2)
                continue;
            slot = song_runtime_authored_executor_alloc(song_runtime_authored_executor_pool,
                                                        index, SONG_EVENT_ID_07);
            if (!slot)
                continue;
            start_index = ((uint32_t)(index / SONG_PROJECT_EVENTS_PER_PAGE) *
                           SONG_PROJECT_BARS_PER_PAGE +
                           (uint32_t)((index % SONG_PROJECT_EVENTS_PER_PAGE) / 4u)) * 16u +
                          event->position;
            slot->target_count = 2u;
            slot->target_param[0] = (uint8_t)P_G1_SPREAD;
            slot->target_param[1] = (uint8_t)P_G2_SPREAD;
            slot->owns_mask = (uint8_t)((own_g1 ? 1u : 0u) | (own_g2 ? 2u : 0u));
            slot->project_generation = song_runtime_generation;
            slot->discontinuity = clock->discontinuity;
            slot->start_index = start_index;
            slot->duration = event->duration ? event->duration : 1u;
            slot->value[0] = fm_clampf(S.target[P_G1_SPREAD], 0.0f, 1.0f);
            slot->value[1] = (float)event->param_a * (1.0f / 127.0f);
            slot->value[2] = slot->value[0];
            slot->value[3] = fm_clampf(S.target[P_G2_SPREAD], 0.0f, 1.0f);
            slot->value[4] = (float)event->param_b * (1.0f / 127.0f);
            slot->value[5] = slot->value[3];
        }
    }

    tau = clock->tau;
    if (!(tau >= 0.0f)) tau = 0.0f;
    if (tau >= 1.0f) tau = 0.99999994f;
    for (slot_index = 0u; slot_index < SONG_AUTHORED_EXECUTOR_CAPACITY; ++slot_index) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[slot_index];
        float progress;
        unsigned target;
        if (!slot->active || slot->event_id != SONG_EVENT_ID_07 ||
            slot->project_generation != song_runtime_generation ||
            slot->discontinuity != clock->discontinuity ||
            song_event_player_state(&song_runtime_event_player, slot->event_index) !=
                SONG_EVENT_PLAYER_ACTIVE)
            continue;
        progress = ((float)(local_bar * 16u) + tau * 16.0f -
                    (float)slot->start_index) / (float)slot->duration;
        if (progress < 0.0f) progress = 0.0f;
        if (progress > 1.0f) progress = 1.0f;
        for (target = 0u; target < slot->target_count && target < 2u; ++target) {
            unsigned param = slot->target_param[target];
            float value;
            if (!(slot->owns_mask & (uint8_t)(1u << target)))
                continue;
            value = slot->value[target * 3u] +
                    (slot->value[target * 3u + 1u] - slot->value[target * 3u]) * progress;
            if ((value - slot->value[target * 3u + 2u] > 0.0015f) ||
                (slot->value[target * 3u + 2u] - value > 0.0015f)) {
                if (cmd(C_PARAM, 0u, param, value, 0u)) {
                    S.target[param] = value;
                    slot->value[target * 3u + 2u] = value;
                }
            }
        }
    }
}

/* Stage 12D: common storage/lifecycle primitives for paired ramp events.
 * Each event handler below retains its own validation and parameter mapping. */
static int song_runtime_authored_pair_retire(
    uint8_t event_id, const song_clock_snapshot_t *clock,
    uint8_t allow_start, uint8_t capture_function, unsigned function_id)
{
    unsigned i;
    int function_changed = 0;
    if (!allow_start || !clock || !clock->transport || !song_runtime_playback) {
        for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
            song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
            if (slot->active && slot->event_id == event_id)
                song_runtime_authored_executor_release(slot);
        }
        return 0;
    }
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        uint8_t state;
        unsigned target;
        if (!slot->active || slot->event_id != event_id)
            continue;
        if (slot->project_generation != song_runtime_generation ||
            slot->discontinuity != clock->discontinuity) {
            song_runtime_authored_executor_release(slot);
            continue;
        }
        if (capture_function && pint(&S, function_id) != (int)slot->function) {
            song_runtime_authored_executor_release(slot);
            function_changed = 1;
            continue;
        }
        state = song_event_player_state(&song_runtime_event_player, slot->event_index);
        if (state == SONG_EVENT_PLAYER_ACTIVE)
            continue;
        if (state == SONG_EVENT_PLAYER_COMPLETE) {
            for (target = 0u; target < slot->target_count && target < 2u; ++target) {
                unsigned param;
                float destination;
                if (!(slot->owns_mask & (uint8_t)(1u << target)))
                    continue;
                param = slot->target_param[target];
                destination = slot->value[target * 3u + 1u];
                if ((destination - S.target[param] > 0.0015f) ||
                    (S.target[param] - destination > 0.0015f)) {
                    if (!cmd(C_PARAM, 0u, param, destination, 0u))
                        break;
                    S.target[param] = destination;
                }
            }
            if (target < slot->target_count && target < 2u)
                continue;
        }
        song_runtime_authored_executor_release(slot);
    }
    return function_changed;
}

static song_authored_executor_slot_t *song_runtime_authored_pair_start(
    unsigned event_index, uint8_t event_id, const song_clock_snapshot_t *clock,
    unsigned param_a, unsigned param_b, uint8_t own_a, uint8_t own_b,
    float target_a, float target_b, uint8_t function)
{
    song_authored_executor_slot_t *slot;
    uint32_t start_index;
    float start_a, start_b;
    slot = song_runtime_authored_executor_alloc(
        song_runtime_authored_executor_pool, event_index, event_id);
    if (!slot)
        return (song_authored_executor_slot_t *)0;
    start_index = ((uint32_t)(event_index / SONG_PROJECT_EVENTS_PER_PAGE) *
                   SONG_PROJECT_BARS_PER_PAGE +
                   (uint32_t)((event_index % SONG_PROJECT_EVENTS_PER_PAGE) / 4u)) * 16u +
                  song_project_work.events[event_index].position;
    start_a = fm_clampf(S.target[param_a], 0.0f, 1.0f);
    start_b = fm_clampf(S.target[param_b], 0.0f, 1.0f);
    slot->target_count = 2u;
    slot->target_param[0] = (uint8_t)param_a;
    slot->target_param[1] = (uint8_t)param_b;
    slot->owns_mask = (uint8_t)((own_a ? 1u : 0u) | (own_b ? 2u : 0u));
    slot->function = function;
    slot->project_generation = song_runtime_generation;
    slot->discontinuity = clock->discontinuity;
    slot->start_index = start_index;
    slot->duration = song_project_work.events[event_index].duration
        ? song_project_work.events[event_index].duration : 1u;
    slot->value[0] = start_a;
    slot->value[1] = own_a ? target_a : start_a;
    slot->value[2] = start_a;
    slot->value[3] = start_b;
    slot->value[4] = own_b ? target_b : start_b;
    slot->value[5] = start_b;
    return slot;
}

static void song_runtime_authored_pair_apply(
    uint8_t event_id, const song_clock_snapshot_t *clock,
    uint32_t local_bar, uint8_t capture_function, unsigned function_id)
{
    unsigned i;
    float tau = clock->tau;
    if (!(tau >= 0.0f)) tau = 0.0f;
    if (tau >= 1.0f) tau = 0.99999994f;
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        float progress;
        unsigned target;
        if (!slot->active || slot->event_id != event_id ||
            slot->project_generation != song_runtime_generation ||
            slot->discontinuity != clock->discontinuity ||
            (capture_function && pint(&S, function_id) != (int)slot->function) ||
            song_event_player_state(&song_runtime_event_player, slot->event_index) !=
                SONG_EVENT_PLAYER_ACTIVE)
            continue;
        progress = ((float)(local_bar * 16u) + tau * 16.0f -
                    (float)slot->start_index) / (float)slot->duration;
        if (progress < 0.0f) progress = 0.0f;
        if (progress > 1.0f) progress = 1.0f;
        for (target = 0u; target < slot->target_count && target < 2u; ++target) {
            unsigned param = slot->target_param[target];
            float value;
            if (!(slot->owns_mask & (uint8_t)(1u << target)))
                continue;
            value = slot->value[target * 3u] +
                    (slot->value[target * 3u + 1u] -
                     slot->value[target * 3u]) * progress;
            if ((value - slot->value[target * 3u + 2u] > 0.0015f) ||
                (slot->value[target * 3u + 2u] - value > 0.0015f)) {
                if (cmd(C_PARAM, 0u, param, value, 0u)) {
                    S.target[param] = value;
                    slot->value[target * 3u + 2u] = value;
                }
            }
        }
    }
}

static int song_runtime_authored_pair_event_valid(
    unsigned index, uint8_t event_id, const song_project_event_t **event_out)
{
    const song_project_event_t *event;
    const song_event_definition_t *definition;
    if (index >= SONG_PROJECT_MAX_EVENTS)
        return 0;
    event = &song_project_work.events[index];
    if (event->type != event_id ||
        song_event_player_state(&song_runtime_event_player, index) !=
            SONG_EVENT_PLAYER_ACTIVE)
        return 0;
    definition = song_event_definition(event->type);
    if (!definition ||
        definition->parameter_model != SONG_EVENT_PARAM_PAIR ||
        definition->boundary != SONG_EVENT_BOUNDARY_NONE ||
        event->position >= 16u ||
        event->param_a > 127u || event->param_b > 127u ||
        (event->flags & (uint8_t)~SONG_PROJECT_EVENT_FLAGS_MASK) != 0u ||
        (event->flags & SONG_PROJECT_EVENT_FLAG_DISABLED))
        return 0;
    *event_out = event;
    return 1;
}

/* Stage 12D: Event 35 selects one of the first eight populated modulation slots and sets
 * its performance enable state (K4: 1=On, 0=Off). It never edits matrix wiring.
 */
static int song_runtime_authored_route_for_choice(unsigned choice)
{
    unsigned route;
    for (route = 0u; route < 8u; ++route) {
        if (!S.slot[route].src || S.slot[route].src >= NUM_SRC ||
            song_runtime_authored_executor_has_temporary_route(route))
            continue;
        if (!choice)
            return (int)route;
        --choice;
    }
    return -1;
}

static unsigned song_runtime_authored_route_count(void)
{
    unsigned route, count = 0u;
    for (route = 0u; route < 8u; ++route)
        if (S.slot[route].src && S.slot[route].src < NUM_SRC &&
            !song_runtime_authored_executor_has_temporary_route(route))
            ++count;
    return count;
}

static int song_runtime_authored_executor_has_mod_bypass(unsigned route)
{
    unsigned i;
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        const song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        if (slot->active && slot->event_id == SONG_EVENT_ID_35 &&
            slot->target_count && (slot->owns_mask & 1u) &&
            slot->target_param[0] == (uint8_t)route)
            return 1;
    }
    return 0;
}

static void song_runtime_authored_route_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint8_t allow_start)
{
    unsigned i, count;

    if (!allow_start || !clock || !clock->transport || !song_runtime_playback) {
        for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
            song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
            if (slot->active && slot->event_id == SONG_EVENT_ID_35)
                song_runtime_authored_executor_release(slot);
        }
        return;
    }

    /* Event 35 is a one-shot discrete route-state command. A pending command
       remains in its slot until accepted, even if the player event completes. */
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        uint8_t state;
        unsigned route;
        if (!slot->active || slot->event_id != SONG_EVENT_ID_35)
            continue;
        if (slot->project_generation != song_runtime_generation ||
            slot->discontinuity != clock->discontinuity) {
            song_runtime_authored_executor_release(slot);
            continue;
        }
        state = song_event_player_state(&song_runtime_event_player, slot->event_index);
        if (state != SONG_EVENT_PLAYER_ACTIVE && state != SONG_EVENT_PLAYER_COMPLETE) {
            song_runtime_authored_executor_release(slot);
            continue;
        }
        route = slot->target_param[0];
        if (!(slot->owns_mask & 1u) || route >= 8u ||
            !S.slot[route].src || S.slot[route].src >= NUM_SRC ||
            song_runtime_has_mod_bypass(route)) {
            song_runtime_authored_executor_release(slot);
            continue;
        }
        if (slot->value[2] < 0.0f &&
            cmd(C_MOD_BYPASS, route, (unsigned)slot->value[1], 0.0f, 0u)) {
            slot->value[2] = slot->value[1];
            song_runtime_authored_executor_release(slot);
        }
    }

    if (!song_runtime_gesture_pool_all_idle() ||
        song_scheduler_pool_pending_count(&song_runtime_scheduler_pool) || !event_result || !event_result->started)
        return;
    count = event_result->started;
    if (count > SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY)
        count = SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY;
    for (i = 0u; i < count; ++i) {
        unsigned index = event_result->started_indices[i];
        const song_project_event_t *event;
        song_authored_executor_slot_t *slot;
        if (index >= SONG_PROJECT_MAX_EVENTS)
            continue;
        event = &song_project_work.events[index];

        if (song_runtime_authored_pair_event_valid(index, SONG_EVENT_ID_35, &event) &&
            event->param_a < 8u && event->param_b <= 1u &&
            !song_runtime_authored_executor_find(song_runtime_authored_executor_pool,
                                                  index, SONG_EVENT_ID_35)) {
            int selected_route = song_runtime_authored_route_for_choice(event->param_a);
            unsigned route;
            if (selected_route < 0)
                continue;
            route = (unsigned)selected_route;
            if (song_runtime_has_mod_bypass(route) ||
                song_runtime_authored_executor_has_mod_bypass(route))
                continue;
            slot = song_runtime_authored_executor_alloc(
                song_runtime_authored_executor_pool, index, SONG_EVENT_ID_35);
            if (!slot)
                continue;
            slot->target_count = 1u;
            slot->target_param[0] = (uint8_t)route;
            slot->owns_mask = 1u;
            slot->project_generation = song_runtime_generation;
            slot->discontinuity = clock->discontinuity;
            slot->value[1] = event->param_b ? 0.0f : 1.0f; /* 0=enabled, 1=bypassed */
            slot->value[2] = -1.0f; /* command not yet accepted */
        }
    }
}

/* Event 25 is a one-shot command, not an authored gesture/executor. */
static void song_runtime_authored_sample_trigger_update(
    const song_event_player_result_t *event_result, uint8_t allow_start);

/* Event 27 runtime handler is defined after the UI state object below. */
static void song_runtime_authored_presence_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint8_t allow_start);

/* Stage 12D: Event 14 — Drum Voicing.
 * K3 selects Threshold/Lock; K4 selects Select/Count. Both are discrete,
 * independently owned settings. The selected modes persist after completion;
 * manual takeover releases only its own target. */
static void song_runtime_authored_drum_voicing_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint8_t allow_start)
{
    unsigned i, count;
    if (!allow_start || !clock || !clock->transport || !song_runtime_playback) {
        for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
            song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
            if (slot->active && slot->event_id == SONG_EVENT_ID_14)
                song_runtime_authored_executor_release(slot);
        }
        return;
    }

    /* Retire stale work; completed events retain only targets whose command
       could not yet enter the queue. */
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        unsigned target;
        uint8_t state;
        if (!slot->active || slot->event_id != SONG_EVENT_ID_14)
            continue;
        if (slot->project_generation != song_runtime_generation ||
            slot->discontinuity != clock->discontinuity) {
            song_runtime_authored_executor_release(slot);
            continue;
        }
        state = song_event_player_state(&song_runtime_event_player, slot->event_index);
        if (state != SONG_EVENT_PLAYER_ACTIVE && state != SONG_EVENT_PLAYER_COMPLETE) {
            song_runtime_authored_executor_release(slot);
            continue;
        }
        for (target = 0u; target < slot->target_count && target < 2u; ++target) {
            unsigned param = slot->target_param[target];
            float destination = slot->value[target * 3u + 1u];
            if (!(slot->owns_mask & (uint8_t)(1u << target)))
                continue;
            if (param >= NUM_PARAMS)
                continue;
            if (slot->value[target * 3u + 2u] == destination)
                continue;
            if (S.target[param] - destination < 0.0015f &&
                destination - S.target[param] < 0.0015f) {
                slot->value[target * 3u + 2u] = destination;
            } else if (cmd(C_PARAM, 0u, param, destination, 0u)) {
                S.target[param] = destination;
                slot->value[target * 3u + 2u] = destination;
            }
        }
        if (state == SONG_EVENT_PLAYER_COMPLETE) {
            uint8_t pending = 0u;
            for (target = 0u; target < slot->target_count && target < 2u; ++target)
                if ((slot->owns_mask & (uint8_t)(1u << target)) &&
                    slot->value[target * 3u + 2u] != slot->value[target * 3u + 1u])
                    pending = 1u;
            if (!pending)
                song_runtime_authored_executor_release(slot);
        }
    }

    if (!song_runtime_gesture_pool_all_idle() ||
        song_scheduler_pool_pending_count(&song_runtime_scheduler_pool) || !event_result || !event_result->started)
        return;

    count = event_result->started;
    if (count > SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY)
        count = SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY;
    for (i = 0u; i < count; ++i) {
        unsigned index = event_result->started_indices[i];
        const song_project_event_t *event;
        const song_event_definition_t *definition;
        song_authored_executor_slot_t *slot;
        uint8_t own_engine, own_assignment;
        if (index >= SONG_PROJECT_MAX_EVENTS)
            continue;
        event = &song_project_work.events[index];
        if (event->type != SONG_EVENT_ID_14 ||
            song_event_player_state(&song_runtime_event_player, index) !=
                SONG_EVENT_PLAYER_ACTIVE ||
            song_runtime_authored_executor_find(song_runtime_authored_executor_pool,
                index, SONG_EVENT_ID_14))
            continue;
        definition = song_event_definition(event->type);
        if (!definition ||
            definition->parameter_model != SONG_EVENT_PARAM_PAIR ||
            definition->boundary != SONG_EVENT_BOUNDARY_SECTION ||
            event->position >= 16u ||
            event->param_a > 1u || event->param_b > 1u ||
            (event->flags & (uint8_t)~SONG_PROJECT_EVENT_FLAGS_MASK) != 0u ||
            (event->flags & SONG_PROJECT_EVENT_FLAG_DISABLED))
            continue;

        own_engine = (uint8_t)(!song_runtime_has_param(P_RH_ENGINE) &&
            !song_runtime_authored_executor_has_param(P_RH_ENGINE));
        own_assignment = (uint8_t)(!song_runtime_has_param(P_RH_ASSIGN) &&
            !song_runtime_authored_executor_has_param(P_RH_ASSIGN));
        if (!own_engine && !own_assignment)
            continue;

        slot = song_runtime_authored_executor_alloc(
            song_runtime_authored_executor_pool, index, SONG_EVENT_ID_14);
        if (!slot)
            continue;
        slot->target_count = 2u;
        slot->target_param[0] = (uint8_t)P_RH_ENGINE;
        slot->target_param[1] = (uint8_t)P_RH_ASSIGN;
        slot->owns_mask = (uint8_t)((own_engine ? 1u : 0u) |
                                    (own_assignment ? 2u : 0u));
        slot->project_generation = song_runtime_generation;
        slot->discontinuity = clock->discontinuity;
        /* Both DSP enums use the existing two-position normalized encoding. */
        slot->value[1] = event->param_a ? 0.75f : 0.25f;
        slot->value[2] = -1.0f;
        slot->value[4] = event->param_b ? 0.75f : 0.25f;
        slot->value[5] = -1.0f;
    }

    /* Apply immediately; failed queue writes remain pending for the next tick. */
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        unsigned target;
        if (!slot->active || slot->event_id != SONG_EVENT_ID_14 ||
            slot->project_generation != song_runtime_generation ||
            slot->discontinuity != clock->discontinuity ||
            song_event_player_state(&song_runtime_event_player, slot->event_index) !=
                SONG_EVENT_PLAYER_ACTIVE)
            continue;
        for (target = 0u; target < slot->target_count && target < 2u; ++target) {
            unsigned param = slot->target_param[target];
            float destination = slot->value[target * 3u + 1u];
            if (!(slot->owns_mask & (uint8_t)(1u << target)) ||
                param >= NUM_PARAMS ||
                slot->value[target * 3u + 2u] == destination)
                continue;
            if (S.target[param] - destination < 0.0015f &&
                destination - S.target[param] < 0.0015f) {
                slot->value[target * 3u + 2u] = destination;
            } else if (cmd(C_PARAM, 0u, param, destination, 0u)) {
                S.target[param] = destination;
                slot->value[target * 3u + 2u] = destination;
            }
        }
    }
}

/* Stage 12D-14: Event 17 - phrase fill and ghost.
 * K3 sets Fill and K4 sets Ghost independently. The DSP already confines
 * Fill to its phrase-final-bar window; Ghost remains active throughout the
 * event. Both values are restored at the next phrase boundary after completion.
 */
static void song_runtime_authored_fill_ghost_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint8_t allow_start)
{
    unsigned i, count;
    if (!allow_start || !clock || !clock->transport || !song_runtime_playback) {
        for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
            song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
            if (slot->active && slot->event_id == SONG_EVENT_ID_17)
                song_runtime_authored_executor_release(slot);
        }
        return;
    }

    /* Keep the two controls active for the event. On completion, wait for a
       phrase boundary, then restore both captured values. Queue failures are
       retried without losing the restoration request. */
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        uint8_t state;
        unsigned target;
        if (!slot->active || slot->event_id != SONG_EVENT_ID_17)
            continue;
        if (slot->project_generation != song_runtime_generation ||
            slot->discontinuity != clock->discontinuity) {
            song_runtime_authored_executor_release(slot);
            continue;
        }
        state = song_event_player_state(&song_runtime_event_player, slot->event_index);
        if (state != SONG_EVENT_PLAYER_ACTIVE && state != SONG_EVENT_PLAYER_COMPLETE) {
            song_runtime_authored_executor_release(slot);
            continue;
        }
        if (state == SONG_EVENT_PLAYER_COMPLETE &&
            (slot->value[1] != slot->value[0] || slot->value[4] != slot->value[3])) {
            unsigned phrase_length = song_phrase_length(pint(&S, P_RH_PHRASE));
            if (phrase_length && clock->tau < 0.02f &&
                (clock->bar % phrase_length) == 0u) {
                slot->value[1] = slot->value[0];
                slot->value[4] = slot->value[3];
            }
        }
        for (target = 0u; target < slot->target_count && target < 2u; ++target) {
            unsigned param = slot->target_param[target];
            float destination = slot->value[target * 3u + 1u];
            if (!(slot->owns_mask & (uint8_t)(1u << target)) || param >= NUM_PARAMS)
                continue;
            if (song_runtime_has_param(param)) {
                slot->owns_mask &= (uint8_t)~(1u << target);
                slot->value[target * 3u + 1u] = slot->value[target * 3u];
                slot->value[target * 3u + 2u] = slot->value[target * 3u];
                continue;
            }
            if (slot->value[target * 3u + 2u] == destination)
                continue;
            if (cmd(C_PARAM, 0u, param, destination, 0u)) {
                S.target[param] = destination;
                slot->value[target * 3u + 2u] = destination;
            }
        }
        if (state == SONG_EVENT_PLAYER_COMPLETE) {
            uint8_t pending = 0u;
            for (target = 0u; target < slot->target_count && target < 2u; ++target)
                if ((slot->owns_mask & (uint8_t)(1u << target)) &&
                    slot->value[target * 3u + 2u] != slot->value[target * 3u + 1u])
                    pending = 1u;
            if (!pending && slot->value[1] == slot->value[0] &&
                slot->value[4] == slot->value[3])
                song_runtime_authored_executor_release(slot);
        }
    }

    if (!song_runtime_gesture_pool_all_idle() ||
        song_scheduler_pool_pending_count(&song_runtime_scheduler_pool) || !event_result || !event_result->started)
        return;
    count = event_result->started;
    if (count > SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY)
        count = SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY;
    for (i = 0u; i < count; ++i) {
        unsigned index = event_result->started_indices[i];
        const song_project_event_t *event;
        const song_event_definition_t *definition;
        song_authored_executor_slot_t *slot;
        unsigned phrase_length;
        uint8_t own_fill, own_ghost;
        if (index >= SONG_PROJECT_MAX_EVENTS)
            continue;
        event = &song_project_work.events[index];
        if (event->type != SONG_EVENT_ID_17 ||
            song_event_player_state(&song_runtime_event_player, index) !=
                SONG_EVENT_PLAYER_ACTIVE ||
            song_runtime_authored_executor_find(song_runtime_authored_executor_pool,
                index, SONG_EVENT_ID_17))
            continue;
        definition = song_event_definition(event->type);
        phrase_length = song_phrase_length(pint(&S, P_RH_PHRASE));
        if (!definition || definition->parameter_model != SONG_EVENT_PARAM_GROUPED ||
            definition->boundary != SONG_EVENT_BOUNDARY_PHRASE ||
            event->position != 0u || event->param_a > 127u || event->param_b > 127u ||
            (event->flags & (uint8_t)~SONG_PROJECT_EVENT_FLAGS_MASK) != 0u ||
            (event->flags & SONG_PROJECT_EVENT_FLAG_DISABLED) || !phrase_length ||
            clock->tau >= 0.02f || (clock->bar % phrase_length) != 0u)
            continue;
        own_fill = (uint8_t)(!song_runtime_has_param(P_RH_FILL) &&
            !song_runtime_authored_executor_has_param(P_RH_FILL));
        own_ghost = (uint8_t)(!song_runtime_has_param(P_RH_GHOST) &&
            !song_runtime_authored_executor_has_param(P_RH_GHOST));
        if (!own_fill && !own_ghost)
            continue;
        slot = song_runtime_authored_executor_alloc(
            song_runtime_authored_executor_pool, index, SONG_EVENT_ID_17);
        if (!slot)
            continue;
        slot->target_count = 2u;
        slot->target_param[0] = (uint8_t)P_RH_FILL;
        slot->target_param[1] = (uint8_t)P_RH_GHOST;
        slot->owns_mask = (uint8_t)((own_fill ? 1u : 0u) | (own_ghost ? 2u : 0u));
        slot->project_generation = song_runtime_generation;
        slot->discontinuity = clock->discontinuity;
        slot->value[0] = fm_clampf(S.target[P_RH_FILL], 0.0f, 1.0f);
        slot->value[1] = (float)event->param_a / 127.0f;
        slot->value[2] = slot->value[0];
        slot->value[3] = fm_clampf(S.target[P_RH_GHOST], 0.0f, 1.0f);
        slot->value[4] = (float)event->param_b / 127.0f;
        slot->value[5] = slot->value[3];
    }

    /* Apply both controls at phrase entry. Failed queue writes are retried. */
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        unsigned target;
        if (!slot->active || slot->event_id != SONG_EVENT_ID_17 ||
            slot->project_generation != song_runtime_generation ||
            slot->discontinuity != clock->discontinuity ||
            song_event_player_state(&song_runtime_event_player, slot->event_index) !=
                SONG_EVENT_PLAYER_ACTIVE)
            continue;
        for (target = 0u; target < slot->target_count && target < 2u; ++target) {
            unsigned param = slot->target_param[target];
            float destination = slot->value[target * 3u + 1u];
            if (!(slot->owns_mask & (uint8_t)(1u << target)) ||
                param >= NUM_PARAMS || slot->value[target * 3u + 2u] == destination)
                continue;
            if (cmd(C_PARAM, 0u, param, destination, 0u)) {
                S.target[param] = destination;
                slot->value[target * 3u + 2u] = destination;
            }
        }
    }
}

/* Stage 12D-13: Events 16, 18 and 26.
 * Event 16 selects one of the seven phrase architectures at a phrase boundary.
 * Event 18 sets Kick mute target (six choices) and Kick level independently.
 * Event 26 selects a drum and one of its complete pattern-library entries at a
 * pattern-cycle boundary. Event 26 packs the drum in param_a bits 0..1, the
 * pattern index high bits in param_a bits 2..3, and its low seven bits in
 * param_b. This preserves all 270 Snare choices despite byte-sized event data.
 */
static void song_runtime_authored_16_18_26_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint8_t allow_start)
{
    unsigned i, count;
    if (!allow_start || !clock || !clock->transport || !song_runtime_playback) {
        for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
            song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
            if (slot->active && slot->event_id == SONG_EVENT_ID_26) {
                unsigned param = slot->target_param[0];
                float restore = slot->value[0];
                if (slot->project_generation != song_runtime_generation ||
                    (clock && slot->discontinuity != clock->discontinuity) ||
                    !(slot->owns_mask & 1u) || param >= NUM_PARAMS || song_runtime_has_param(param)) {
                    song_runtime_authored_executor_release(slot);
                } else if ((S.target[param] - restore < 0.0015f && restore - S.target[param] < 0.0015f) ||
                           cmd(C_PARAM, 0u, param, restore, 0u)) {
                    S.target[param] = restore;
                    song_runtime_authored_executor_release(slot);
                } else {
                    slot->value[1] = restore;
                    slot->value[2] = -1.0f;
                }
            } else if (slot->active && (slot->event_id == SONG_EVENT_ID_16 || slot->event_id == SONG_EVENT_ID_18)) {
                song_runtime_authored_executor_release(slot);
            }
        }
        return;
    }

    /* Retry accepted-event commands until the queue takes them. Completed
       events retain only commands that are still pending. */
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        uint8_t state;
        unsigned target;
        if (!slot->active || (slot->event_id != SONG_EVENT_ID_16 &&
            slot->event_id != SONG_EVENT_ID_18 && slot->event_id != SONG_EVENT_ID_26))
            continue;
        if (slot->project_generation != song_runtime_generation ||
            slot->discontinuity != clock->discontinuity) {
            song_runtime_authored_executor_release(slot);
            continue;
        }
        state = song_event_player_state(&song_runtime_event_player, slot->event_index);
        if (state != SONG_EVENT_PLAYER_ACTIVE && state != SONG_EVENT_PLAYER_COMPLETE) {
            song_runtime_authored_executor_release(slot);
            continue;
        }
        if (slot->event_id == SONG_EVENT_ID_26 && state == SONG_EVENT_PLAYER_COMPLETE &&
            !(slot->flags & 1u) && slot->target_count && (slot->owns_mask & 1u)) {
            unsigned param = slot->target_param[0];
            unsigned drum = param >= P_D1_PAT && param <= P_D4_PAT ? param - P_D1_PAT : NUM_DRUMS;
            unsigned current = drum < NUM_DRUMS ? (unsigned)pint(&S, (int)param) : 0u;
            unsigned configured = drum < NUM_DRUMS ? (unsigned)pint(&S, (int)(P_D1_LEN + drum)) : 0u;
            unsigned rotation = drum < NUM_DRUMS ? (unsigned)pint(&S, (int)(P_D1_ROT + drum)) : 0u;
            unsigned cycle = current ? (configured ? configured + 1u :
                PAT_LIB[PAT_OFF[drum] + current - 1u].len) : 16u;
            float stepf = clock->tau * 16.0f;
            unsigned step = (unsigned)(stepf + 0.5f);
            float phase = stepf - (float)(unsigned)stepf;
            uint32_t absolute_step = clock->bar * 16u + step;
            if (phase < 0.12f && cycle &&
                ((absolute_step + cycle - (rotation % cycle)) % cycle) == 0u) {
                slot->value[1] = slot->value[0];
                slot->value[2] = -1.0f;
                slot->flags |= 1u;
            }
        }
        if (slot->event_id == SONG_EVENT_ID_16 &&
            state == SONG_EVENT_PLAYER_COMPLETE && slot->value[3] < 0.5f &&
            slot->value[2] == slot->value[1]) {
            unsigned phrase_length = song_phrase_length(pint(&S, P_RH_PHRASE));
            if (phrase_length && clock->tau < 0.02f &&
                (clock->bar % phrase_length) == 0u) {
                slot->value[1] = slot->value[0];
                slot->value[2] = -1.0f;
                slot->value[3] = 1.0f;
            }
        }
        for (target = 0u; target < slot->target_count && target < 2u; ++target) {
            unsigned param = slot->target_param[target];
            float destination = slot->value[target * 3u + 1u];
            if (!(slot->owns_mask & (uint8_t)(1u << target)) || param >= NUM_PARAMS)
                continue;
            if (song_runtime_has_param(param)) {
                slot->owns_mask &= (uint8_t)~(1u << target);
                continue;
            }
            if (slot->value[target * 3u + 2u] == destination)
                continue;
            if (S.target[param] - destination < 0.0015f &&
                destination - S.target[param] < 0.0015f) {
                slot->value[target * 3u + 2u] = destination;
            } else if (cmd(C_PARAM, 0u, param, destination, 0u)) {
                S.target[param] = destination;
                slot->value[target * 3u + 2u] = destination;
            }
        }
        if (state == SONG_EVENT_PLAYER_COMPLETE) {
            uint8_t pending = 0u;
            for (target = 0u; target < slot->target_count && target < 2u; ++target)
                if ((slot->owns_mask & (uint8_t)(1u << target)) &&
                    slot->value[target * 3u + 2u] != slot->value[target * 3u + 1u])
                    pending = 1u;
            if (!slot->owns_mask || (!pending &&
                !(slot->event_id == SONG_EVENT_ID_16 && slot->value[3] < 0.5f) &&
                !(slot->event_id == SONG_EVENT_ID_26 && !(slot->flags & 1u))))
                song_runtime_authored_executor_release(slot);
        }
    }

    if (!song_runtime_gesture_pool_all_idle() ||
        song_scheduler_pool_pending_count(&song_runtime_scheduler_pool) || !event_result || !event_result->started)
        return;

    count = event_result->started;
    if (count > SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY)
        count = SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY;
    for (i = 0u; i < count; ++i) {
        unsigned index = event_result->started_indices[i];
        const song_project_event_t *event;
        const song_event_definition_t *definition;
        song_authored_executor_slot_t *slot;
        if (index >= SONG_PROJECT_MAX_EVENTS)
            continue;
        event = &song_project_work.events[index];
        if ((event->type != SONG_EVENT_ID_16 && event->type != SONG_EVENT_ID_18 &&
             event->type != SONG_EVENT_ID_26) ||
            song_event_player_state(&song_runtime_event_player, index) !=
                SONG_EVENT_PLAYER_ACTIVE ||
            song_runtime_authored_executor_find(song_runtime_authored_executor_pool,
                index, event->type))
            continue;
        definition = song_event_definition(event->type);
        if (!definition || event->position >= 16u ||
            (event->flags & (uint8_t)~SONG_PROJECT_EVENT_FLAGS_MASK) != 0u ||
            (event->flags & SONG_PROJECT_EVENT_FLAG_DISABLED))
            continue;

        if (event->type == SONG_EVENT_ID_16) {
            if (definition->parameter_model != SONG_EVENT_PARAM_SCALAR ||
                definition->boundary != SONG_EVENT_BOUNDARY_PHRASE ||
                event->param_a >= NUM_PHRASES || event->param_b != 0u ||
                event->position != 0u || clock->tau >= 0.02f ||
                (clock->bar % song_phrase_length(pint(&S, P_RH_PHRASE))) != 0u ||
                song_runtime_has_param(P_RH_PHRASE) ||
                song_runtime_authored_executor_has_param(P_RH_PHRASE))
                continue;
            slot = song_runtime_authored_executor_alloc(
                song_runtime_authored_executor_pool, index, SONG_EVENT_ID_16);
            if (!slot) continue;
            slot->target_count = 1u;
            slot->target_param[0] = (uint8_t)P_RH_PHRASE;
            slot->owns_mask = 1u;
            slot->project_generation = song_runtime_generation;
            slot->discontinuity = clock->discontinuity;
            slot->value[0] = ((float)pint(&S, P_RH_PHRASE) + 0.5f) / (float)NUM_PHRASES;
            slot->value[1] = ((float)event->param_a + 0.5f) / (float)NUM_PHRASES;
            slot->value[2] = -1.0f;
            slot->value[3] = 0.0f; /* restore previous phrase after event duration */
        } else if (event->type == SONG_EVENT_ID_18) {
            uint8_t own_mute, own_level;
            if (definition->parameter_model != SONG_EVENT_PARAM_PAIR ||
                definition->boundary != SONG_EVENT_BOUNDARY_NONE ||
                event->param_a >= NUM_PMUTE || event->param_b > 127u)
                continue;
            own_mute = (uint8_t)(!song_runtime_has_param(P_D1_MUTE) &&
                !song_runtime_authored_executor_has_param(P_D1_MUTE));
            own_level = (uint8_t)(!song_runtime_has_param(P_D1_LEVEL) &&
                !song_runtime_authored_executor_has_param(P_D1_LEVEL));
            if (!own_mute && !own_level) continue;
            slot = song_runtime_authored_executor_alloc(
                song_runtime_authored_executor_pool, index, SONG_EVENT_ID_18);
            if (!slot) continue;
            slot->target_count = 2u;
            slot->target_param[0] = (uint8_t)P_D1_MUTE;
            slot->target_param[1] = (uint8_t)P_D1_LEVEL;
            slot->owns_mask = (uint8_t)((own_mute ? 1u : 0u) | (own_level ? 2u : 0u));
            slot->project_generation = song_runtime_generation;
            slot->discontinuity = clock->discontinuity;
            slot->value[1] = ((float)event->param_a + 0.5f) / (float)NUM_PMUTE;
            slot->value[2] = -1.0f;
            slot->value[4] = (float)event->param_b / 127.0f;
            slot->value[5] = -1.0f;
        } else {
            unsigned drum = (unsigned)event->param_a & 3u;
            unsigned pattern = (((unsigned)event->param_a >> 2) << 7) |
                               (unsigned)event->param_b;
            unsigned param = (unsigned)P_D1_PAT + drum;
            unsigned current_pattern = (unsigned)pint(&S, (int)param);
            unsigned configured_length = (unsigned)pint(&S, (int)(P_D1_LEN + drum));
            unsigned rotation = (unsigned)pint(&S, (int)(P_D1_ROT + drum));
            unsigned cycle_length = current_pattern ?
                (configured_length ? configured_length + 1u : 16u) : 16u;
            uint32_t absolute_step = (clock->bar * 16u) + (uint32_t)event->position;
            if (definition->parameter_model != SONG_EVENT_PARAM_PAIR ||
                definition->boundary != SONG_EVENT_BOUNDARY_PATTERN_CYCLE ||
                drum >= NUM_DRUMS || pattern > PAT_CNT[drum] ||
                current_pattern > PAT_CNT[drum] ||
                song_runtime_has_param(param) ||
                song_runtime_authored_executor_has_param(param))
                continue;
            if (!configured_length && current_pattern)
                cycle_length = PAT_LIB[PAT_OFF[drum] + current_pattern - 1u].len;
            if (!cycle_length ||
                ((absolute_step + cycle_length - (rotation % cycle_length)) % cycle_length) != 0u)
                continue;
            slot = song_runtime_authored_executor_alloc(
                song_runtime_authored_executor_pool, index, SONG_EVENT_ID_26);
            if (!slot) continue;
            slot->target_count = 1u;
            slot->target_param[0] = (uint8_t)param;
            slot->owns_mask = 1u;
            slot->project_generation = song_runtime_generation;
            slot->discontinuity = clock->discontinuity;
            slot->value[0] = ((float)current_pattern + 0.5f) / ((float)PAT_CNT[drum] + 1.0f);
            slot->value[1] = ((float)pattern + 0.5f) / ((float)PAT_CNT[drum] + 1.0f);
            slot->value[2] = -1.0f;
        }
    }

    /* Apply newly-created commands immediately; a full queue is retried next tick. */
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        unsigned target;
        if (!slot->active || (slot->event_id != SONG_EVENT_ID_16 &&
            slot->event_id != SONG_EVENT_ID_18 && slot->event_id != SONG_EVENT_ID_26) ||
            slot->project_generation != song_runtime_generation ||
            slot->discontinuity != clock->discontinuity ||
            song_event_player_state(&song_runtime_event_player, slot->event_index) !=
                SONG_EVENT_PLAYER_ACTIVE)
            continue;
        for (target = 0u; target < slot->target_count && target < 2u; ++target) {
            unsigned param = slot->target_param[target];
            float destination = slot->value[target * 3u + 1u];
            if (!(slot->owns_mask & (uint8_t)(1u << target)) ||
                param >= NUM_PARAMS || slot->value[target * 3u + 2u] == destination)
                continue;
            if (S.target[param] - destination < 0.0015f &&
                destination - S.target[param] < 0.0015f) {
                slot->value[target * 3u + 2u] = destination;
            } else if (cmd(C_PARAM, 0u, param, destination, 0u)) {
                S.target[param] = destination;
                slot->value[target * 3u + 2u] = destination;
            }
        }
    }
}

/* Stage 12D-12: Event 28 — Layer 1 Level and Drum Level.
 * These are independent output-level controls. Layer 2 Level and generator
 * Balance are deliberately not targets; Drum Level controls the drum bus. */
static void song_runtime_authored_prominence_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint32_t local_bar,
    uint8_t allow_start)
{
    unsigned i, count;
    (void)song_runtime_authored_pair_retire(SONG_EVENT_ID_28, clock, allow_start, 0u, 0u);
    if (!allow_start || !clock || !clock->transport || !song_runtime_playback)
        return;
    if (event_result && event_result->started &&
        song_runtime_gesture_pool_all_idle() &&
        !song_scheduler_pool_pending_count(&song_runtime_scheduler_pool)) {
        count = event_result->started;
        if (count > SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY)
            count = SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY;
        for (i = 0u; i < count; ++i) {
            unsigned index = event_result->started_indices[i];
            const song_project_event_t *event;
            uint8_t own_level, own_drums;
            if (!song_runtime_authored_pair_event_valid(index, SONG_EVENT_ID_28, &event) ||
                song_runtime_authored_executor_find(song_runtime_authored_executor_pool,
                    index, SONG_EVENT_ID_28))
                continue;
            own_level = (uint8_t)(!song_runtime_has_param(P_V1_LEVEL) &&
                !song_runtime_authored_executor_has_param(P_V1_LEVEL));
            own_drums = (uint8_t)(!song_runtime_has_param(P_DR_LEVEL) &&
                !song_runtime_authored_executor_has_param(P_DR_LEVEL));
            if (own_level || own_drums)
                (void)song_runtime_authored_pair_start(index, SONG_EVENT_ID_28, clock,
                    P_V1_LEVEL, P_DR_LEVEL, own_level, own_drums,
                    (float)event->param_a * (1.0f / 127.0f),
                    (float)event->param_b * (1.0f / 127.0f), 0u);
        }
    }
    song_runtime_authored_pair_apply(SONG_EVENT_ID_28, clock, local_bar, 0u, 0u);
}

/* Stage 12D-13: Event 32 — independent Layer 1 and Layer 2 Balance ramps.
 * Key Pull and Drum Notes are deliberately not targets. The two layer balances
 * retain their existing normalized 0..1 parameter range (dark .. balanced .. bright).
 */
static void song_runtime_authored_distribution_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint32_t local_bar,
    uint8_t allow_start)
{
    unsigned i, count;
    (void)song_runtime_authored_pair_retire(SONG_EVENT_ID_32, clock, allow_start, 0u, 0u);
    if (!allow_start || !clock || !clock->transport || !song_runtime_playback)
        return;
    if (event_result && event_result->started &&
        song_runtime_gesture_pool_all_idle() &&
        !song_scheduler_pool_pending_count(&song_runtime_scheduler_pool)) {
        count = event_result->started;
        if (count > SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY)
            count = SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY;
        for (i = 0u; i < count; ++i) {
            unsigned index = event_result->started_indices[i];
            const song_project_event_t *event;
            const song_event_definition_t *definition;
            uint8_t own_l1, own_l2;
            if (index >= SONG_PROJECT_MAX_EVENTS)
                continue;
            event = &song_project_work.events[index];
            if (event->type != SONG_EVENT_ID_32 ||
                song_event_player_state(&song_runtime_event_player, index) !=
                    SONG_EVENT_PLAYER_ACTIVE ||
                song_runtime_authored_executor_find(song_runtime_authored_executor_pool,
                    index, SONG_EVENT_ID_32))
                continue;
            definition = song_event_definition(event->type);
            if (!definition ||
                definition->family != SONG_EVENT_FAMILY_D ||
                definition->parameter_model != SONG_EVENT_PARAM_GROUPED ||
                definition->boundary != SONG_EVENT_BOUNDARY_NONE ||
                event->position >= 16u ||
                event->param_a > 127u || event->param_b > 127u ||
                (event->flags & (uint8_t)~SONG_PROJECT_EVENT_FLAGS_MASK) != 0u ||
                (event->flags & SONG_PROJECT_EVENT_FLAG_DISABLED))
                continue;
            own_l1 = (uint8_t)(!song_runtime_has_param(P_G1_BAL) &&
                !song_runtime_authored_executor_has_param(P_G1_BAL));
            own_l2 = (uint8_t)(!song_runtime_has_param(P_G2_BAL) &&
                !song_runtime_authored_executor_has_param(P_G2_BAL));
            if (own_l1 || own_l2)
                (void)song_runtime_authored_pair_start(index, SONG_EVENT_ID_32, clock,
                    P_G1_BAL, P_G2_BAL, own_l1, own_l2,
                    (float)event->param_a * (1.0f / 127.0f),
                    (float)event->param_b * (1.0f / 127.0f), 0u);
        }
    }
    song_runtime_authored_pair_apply(SONG_EVENT_ID_32, clock, local_bar, 0u, 0u);
}


/* Stage 12D-14: Event 29 — independent Layer 1 and Layer 2 output-level ramps. */
static void song_runtime_authored_layer_fade_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint32_t local_bar,
    uint8_t allow_start)
{
    unsigned i, count;
    (void)song_runtime_authored_pair_retire(SONG_EVENT_ID_29, clock, allow_start, 0u, 0u);
    if (!allow_start || !clock || !clock->transport || !song_runtime_playback)
        return;
    if (event_result && event_result->started &&
        song_runtime_gesture_pool_all_idle() &&
        !song_scheduler_pool_pending_count(&song_runtime_scheduler_pool)) {
        count = event_result->started;
        if (count > SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY)
            count = SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY;
        for (i = 0u; i < count; ++i) {
            unsigned index = event_result->started_indices[i];
            const song_project_event_t *event;
            const song_event_definition_t *definition;
            uint8_t own_l1, own_l2;
            if (index >= SONG_PROJECT_MAX_EVENTS)
                continue;
            event = &song_project_work.events[index];
            if (event->type != SONG_EVENT_ID_29 ||
                song_event_player_state(&song_runtime_event_player, index) !=
                    SONG_EVENT_PLAYER_ACTIVE ||
                song_runtime_authored_executor_find(song_runtime_authored_executor_pool,
                    index, SONG_EVENT_ID_29))
                continue;
            definition = song_event_definition(event->type);
            if (!definition || definition->family != SONG_EVENT_FAMILY_D ||
                definition->parameter_model != SONG_EVENT_PARAM_GROUPED ||
                definition->boundary != SONG_EVENT_BOUNDARY_NONE ||
                event->position >= 16u || event->param_a > 127u || event->param_b > 127u ||
                (event->flags & (uint8_t)~SONG_PROJECT_EVENT_FLAGS_MASK) != 0u ||
                (event->flags & SONG_PROJECT_EVENT_FLAG_DISABLED))
                continue;
            own_l1 = (uint8_t)(!song_runtime_has_param(P_V1_LEVEL) &&
                !song_runtime_authored_executor_has_param(P_V1_LEVEL));
            own_l2 = (uint8_t)(!song_runtime_has_param(P_V2_LEVEL) &&
                !song_runtime_authored_executor_has_param(P_V2_LEVEL));
            if (own_l1 || own_l2)
                (void)song_runtime_authored_pair_start(index, SONG_EVENT_ID_29, clock,
                    P_V1_LEVEL, P_V2_LEVEL, own_l1, own_l2,
                    (float)event->param_a * (1.0f / 127.0f),
                    (float)event->param_b * (1.0f / 127.0f), 0u);
        }
    }
    song_runtime_authored_pair_apply(SONG_EVENT_ID_29, clock, local_bar, 0u, 0u);
}

/* Stage 12D-14: Event 30 — one discrete layer-register write at a section boundary.
 * param_a selects Layer 1/2; param_b selects octave down/as tuned/octave up.
 * A failed queue write remains pending; a manual edit revokes only this target. */
static void song_runtime_authored_register_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint8_t allow_start)
{
    unsigned i, count;
    if (!allow_start || !clock || !clock->transport || !song_runtime_playback) {
        for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
            song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
            if (slot->active && slot->event_id == SONG_EVENT_ID_30)
                song_runtime_authored_executor_release(slot);
        }
        return;
    }
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        unsigned param;
        uint8_t state;
        float destination;
        if (!slot->active || slot->event_id != SONG_EVENT_ID_30)
            continue;
        if (slot->project_generation != song_runtime_generation ||
            slot->discontinuity != clock->discontinuity || !slot->owns_mask) {
            song_runtime_authored_executor_release(slot);
            continue;
        }
        state = song_event_player_state(&song_runtime_event_player, slot->event_index);
        if (state != SONG_EVENT_PLAYER_ACTIVE && state != SONG_EVENT_PLAYER_COMPLETE) {
            song_runtime_authored_executor_release(slot);
            continue;
        }
        param = slot->target_param[0];
        destination = slot->value[1];
        if (param >= NUM_PARAMS) {
            song_runtime_authored_executor_release(slot);
            continue;
        }
        if (slot->value[2] != destination) {
            if (S.target[param] - destination < 0.0015f &&
                destination - S.target[param] < 0.0015f) {
                slot->value[2] = destination;
            } else if (cmd(C_PARAM, 0u, param, destination, 0u)) {
                S.target[param] = destination;
                slot->value[2] = destination;
            }
        }
        if (state == SONG_EVENT_PLAYER_COMPLETE && slot->value[2] == destination)
            song_runtime_authored_executor_release(slot);
    }
    if (!song_runtime_gesture_pool_all_idle() ||
        song_scheduler_pool_pending_count(&song_runtime_scheduler_pool) || !event_result || !event_result->started)
        return;
    count = event_result->started;
    if (count > SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY)
        count = SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY;
    for (i = 0u; i < count; ++i) {
        unsigned index = event_result->started_indices[i];
        const song_project_event_t *event;
        const song_event_definition_t *definition;
        song_authored_executor_slot_t *slot;
        unsigned param, choice;
        if (index >= SONG_PROJECT_MAX_EVENTS)
            continue;
        event = &song_project_work.events[index];
        if (event->type != SONG_EVENT_ID_30 ||
            song_event_player_state(&song_runtime_event_player, index) !=
                SONG_EVENT_PLAYER_ACTIVE ||
            song_runtime_authored_executor_find(song_runtime_authored_executor_pool,
                index, SONG_EVENT_ID_30))
            continue;
        definition = song_event_definition(event->type);
        if (!definition || definition->family != SONG_EVENT_FAMILY_D ||
            definition->parameter_model != SONG_EVENT_PARAM_SCALAR ||
            definition->boundary != SONG_EVENT_BOUNDARY_SECTION ||
            event->position >= 16u || event->param_a > 1u || event->param_b > 2u ||
            (event->flags & (uint8_t)~SONG_PROJECT_EVENT_FLAGS_MASK) != 0u ||
            (event->flags & SONG_PROJECT_EVENT_FLAG_DISABLED))
            continue;
        param = event->param_a ? P_V2_REG : P_V1_REG;
        if (song_runtime_has_param(param) ||
            song_runtime_authored_executor_has_param(param))
            continue;
        choice = event->param_b;
        slot = song_runtime_authored_executor_alloc(
            song_runtime_authored_executor_pool, index, SONG_EVENT_ID_30);
        if (!slot)
            continue;
        slot->target_count = 1u;
        slot->target_param[0] = (uint8_t)param;
        slot->owns_mask = 1u;
        slot->project_generation = song_runtime_generation;
        slot->discontinuity = clock->discontinuity;
        slot->value[1] = ((float)choice + 0.5f) * (1.0f / 3.0f);
        slot->value[2] = -1.0f; /* force the discrete command, with retry on failure */
    }
    /* Newly admitted discrete events are applied in this same update. */
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        unsigned param;
        float destination;
        if (!slot->active || slot->event_id != SONG_EVENT_ID_30 ||
            slot->project_generation != song_runtime_generation ||
            slot->discontinuity != clock->discontinuity || !slot->owns_mask)
            continue;
        param = slot->target_param[0];
        destination = slot->value[1];
        if (param >= NUM_PARAMS || slot->value[2] == destination)
            continue;
        if (S.target[param] - destination < 0.0015f &&
            destination - S.target[param] < 0.0015f) {
            slot->value[2] = destination;
        } else if (cmd(C_PARAM, 0u, param, destination, 0u)) {
            S.target[param] = destination;
            slot->value[2] = destination;
        }
        if (song_event_player_state(&song_runtime_event_player, slot->event_index) ==
                SONG_EVENT_PLAYER_COMPLETE && slot->value[2] == destination)
            song_runtime_authored_executor_release(slot);
    }
}

/* Stage 12D-14: Event 31 — ramp the actual Timbre macro (macro 0), preserving
 * its configured modulation path. Manual movement of that macro ends ownership. */
static void song_runtime_authored_timbre_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint32_t local_bar,
    uint8_t allow_start)
{
    unsigned i, count;
    if (!allow_start || !clock || !clock->transport || !song_runtime_playback) {
        for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
            song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
            if (slot->active && slot->event_id == SONG_EVENT_ID_31)
                song_runtime_authored_executor_release(slot);
        }
        return;
    }
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        uint8_t state;
        float progress, value, destination;
        if (!slot->active || slot->event_id != SONG_EVENT_ID_31)
            continue;
        if (slot->project_generation != song_runtime_generation ||
            slot->discontinuity != clock->discontinuity ||
            song_runtime_has_macro(0u) || !(slot->flags & 1u)) {
            song_runtime_authored_executor_release(slot);
            continue;
        }
        state = song_event_player_state(&song_runtime_event_player, slot->event_index);
        if (state != SONG_EVENT_PLAYER_ACTIVE && state != SONG_EVENT_PLAYER_COMPLETE) {
            song_runtime_authored_executor_release(slot);
            continue;
        }
        progress = ((float)(local_bar * 16u) + fm_clampf(clock->tau, 0.0f, 0.99999994f) * 16.0f -
                    (float)slot->start_index) / (float)slot->duration;
        if (progress < 0.0f) progress = 0.0f;
        if (progress > 1.0f || state == SONG_EVENT_PLAYER_COMPLETE) progress = 1.0f;
        destination = slot->value[1];
        value = slot->value[0] + (destination - slot->value[0]) * progress;
        if ((value - slot->value[2] > 0.0015f) ||
            (slot->value[2] - value > 0.0015f)) {
            if (cmd(C_MACRO, 0u, 0u, value, 0u)) {
                S.macro[0] = value;
                slot->value[2] = value;
            }
        }
        if (state == SONG_EVENT_PLAYER_COMPLETE &&
            slot->value[2] - destination < 0.0015f &&
            destination - slot->value[2] < 0.0015f)
            song_runtime_authored_executor_release(slot);
    }
    if (!song_runtime_gesture_pool_all_idle() ||
        song_scheduler_pool_pending_count(&song_runtime_scheduler_pool) || !event_result || !event_result->started)
        return;
    count = event_result->started;
    if (count > SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY)
        count = SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY;
    for (i = 0u; i < count; ++i) {
        unsigned index = event_result->started_indices[i];
        const song_project_event_t *event;
        const song_event_definition_t *definition;
        song_authored_executor_slot_t *slot;
        uint32_t start_index;
        float start_value, destination;
        if (index >= SONG_PROJECT_MAX_EVENTS)
            continue;
        event = &song_project_work.events[index];
        if (event->type != SONG_EVENT_ID_31 ||
            song_event_player_state(&song_runtime_event_player, index) !=
                SONG_EVENT_PLAYER_ACTIVE ||
            song_runtime_authored_executor_find(song_runtime_authored_executor_pool,
                index, SONG_EVENT_ID_31))
            continue;
        definition = song_event_definition(event->type);
        if (!definition || definition->family != SONG_EVENT_FAMILY_D ||
            definition->parameter_model != SONG_EVENT_PARAM_GROUPED ||
            definition->boundary != SONG_EVENT_BOUNDARY_NONE ||
            event->position >= 16u || event->param_a > 127u || event->param_b != 0u ||
            (event->flags & (uint8_t)~SONG_PROJECT_EVENT_FLAGS_MASK) != 0u ||
            (event->flags & SONG_PROJECT_EVENT_FLAG_DISABLED) ||
            song_runtime_has_macro(0u))
            continue;
        slot = song_runtime_authored_executor_alloc(
            song_runtime_authored_executor_pool, index, SONG_EVENT_ID_31);
        if (!slot)
            continue;
        start_index = ((uint32_t)(index / SONG_PROJECT_EVENTS_PER_PAGE) *
                       SONG_PROJECT_BARS_PER_PAGE +
                       (uint32_t)((index % SONG_PROJECT_EVENTS_PER_PAGE) / 4u)) * 16u +
                      event->position;
        start_value = fm_clampf(S.macro[0], -1.0f, 1.0f);
        destination = ((float)event->param_a * (2.0f / 127.0f)) - 1.0f;
        slot->target_count = 0u; /* macro ownership is separate from parameter ownership */
        slot->function = 0u;     /* Timbre macro index */
        slot->flags = 1u;         /* Event31 owns the macro while this bit is set */
        slot->project_generation = song_runtime_generation;
        slot->discontinuity = clock->discontinuity;
        slot->start_index = start_index;
        slot->duration = event->duration ? event->duration : 1u;
        slot->value[0] = start_value;
        slot->value[1] = destination;
        slot->value[2] = start_value;
    }
}

/* Family E authored events: 36, 37 and 38. Rate and macro ramps use the event's
 * musical duration. Discrete LFO Shape and Immediate macro mode jump directly.
 * These events change live controls; completion holds the target. Manual edits
 * relinquish ownership through the existing parameter/macro claim paths.
 */
static void song_runtime_authored_modulation_controls_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint32_t local_bar,
    uint8_t allow_start)
{
    unsigned i, count;
    uint8_t can_start = (uint8_t)(allow_start && clock && clock->transport &&
                                  song_runtime_playback);

    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        uint8_t state;
        float progress, value;
        if (!slot->active ||
            (slot->event_id != 36u && slot->event_id != 37u && slot->event_id != 38u))
            continue;
        if (!can_start || slot->project_generation != song_runtime_generation ||
            slot->discontinuity != clock->discontinuity) {
            song_runtime_authored_executor_release(slot);
            continue;
        }
        state = song_event_player_state(&song_runtime_event_player, slot->event_index);
        if (state != SONG_EVENT_PLAYER_ACTIVE && state != SONG_EVENT_PLAYER_COMPLETE) {
            song_runtime_authored_executor_release(slot);
            continue;
        }

        if (slot->event_id == 36u) {
            unsigned param = slot->target_param[0];
            if (!(slot->owns_mask & 1u) || param >= NUM_PARAMS ||
                song_runtime_has_param(param)) {
                song_runtime_authored_executor_release(slot);
                continue;
            }
            progress = (slot->flags & 1u) ? 1.0f :
                (((float)(local_bar * 16u) +
                  fm_clampf(clock->tau, 0.0f, 0.99999994f) * 16.0f -
                  (float)slot->start_index) / (float)slot->duration);
            if (progress < 0.0f) progress = 0.0f;
            if (progress > 1.0f || state == SONG_EVENT_PLAYER_COMPLETE) progress = 1.0f;
            value = slot->value[0] + (slot->value[1] - slot->value[0]) * progress;
            if ((value - S.target[param] > 0.0015f) ||
                (S.target[param] - value > 0.0015f)) {
                if (cmd(C_PARAM, 0u, param, value, 0u))
                    S.target[param] = value;
            }
            if (state == SONG_EVENT_PLAYER_COMPLETE &&
                (value - S.target[param] < 0.0015f) &&
                (S.target[param] - value < 0.0015f))
                song_runtime_authored_executor_release(slot);
        } else {
            unsigned macro = slot->function;
            if (!(slot->flags & 1u) || macro >= NUM_MACRO ||
                song_runtime_has_macro(macro)) {
                song_runtime_authored_executor_release(slot);
                continue;
            }
            progress = (slot->flags & 2u) ? 1.0f :
                (((float)(local_bar * 16u) +
                  fm_clampf(clock->tau, 0.0f, 0.99999994f) * 16.0f -
                  (float)slot->start_index) / (float)slot->duration);
            if (progress < 0.0f) progress = 0.0f;
            if (progress > 1.0f || state == SONG_EVENT_PLAYER_COMPLETE) progress = 1.0f;
            value = slot->value[0] + (slot->value[1] - slot->value[0]) * progress;
            if ((value - S.macro[macro] > 0.0015f) ||
                (S.macro[macro] - value > 0.0015f)) {
                if (cmd(C_MACRO, macro, 0u, value, 0u))
                    S.macro[macro] = value;
            }
            if (state == SONG_EVENT_PLAYER_COMPLETE &&
                (value - S.macro[macro] < 0.0015f) &&
                (S.macro[macro] - value < 0.0015f))
                song_runtime_authored_executor_release(slot);
        }
    }

    if (!can_start || !song_runtime_gesture_pool_all_idle() ||
        song_scheduler_pool_pending_count(&song_runtime_scheduler_pool) || !event_result || !event_result->started)
        return;
    count = event_result->started;
    if (count > SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY)
        count = SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY;

    for (i = 0u; i < count; ++i) {
        unsigned index = event_result->started_indices[i];
        const song_project_event_t *event;
        const song_event_definition_t *definition;
        song_authored_executor_slot_t *slot;
        unsigned param = 0u, macro = 0u;
        float start_value, destination;
        uint8_t is_shape = 0u;
        if (index >= SONG_PROJECT_MAX_EVENTS) continue;
        event = &song_project_work.events[index];
        if ((event->type != 36u && event->type != 37u && event->type != 38u) ||
            song_event_player_state(&song_runtime_event_player, index) !=
                SONG_EVENT_PLAYER_ACTIVE ||
            song_runtime_authored_executor_find(song_runtime_authored_executor_pool,
                index, event->type))
            continue;
        definition = song_event_definition(event->type);
        if (!definition || definition->family != SONG_EVENT_FAMILY_E ||
            definition->parameter_model != SONG_EVENT_PARAM_GROUPED ||
            definition->boundary != SONG_EVENT_BOUNDARY_NONE ||
            event->position >= 16u ||
            (event->flags & (uint8_t)~SONG_PROJECT_EVENT_FLAGS_MASK) != 0u ||
            (event->flags & SONG_PROJECT_EVENT_FLAG_DISABLED))
            continue;

        if (event->type == 36u) {
            unsigned lfo, control;
            if (event->param_a > 11u) continue;
            lfo = (unsigned)event->param_a % 6u;
            control = (unsigned)event->param_a / 6u;
            is_shape = (uint8_t)(control != 0u);
            param = (unsigned)P_LFO1_RATE + lfo * 3u + control;
            if (is_shape) {
                if (event->param_b > 8u) continue;
                destination = (float)event->param_b * (1.0f / 9.0f);
            } else {
                destination = (float)event->param_b * (1.0f / 127.0f);
            }
            if (song_runtime_has_param(param) ||
                song_runtime_authored_executor_has_param(param))
                continue;
            start_value = fm_clampf(S.target[param], 0.0f, 1.0f);
        } else {
            macro = event->type == 37u ? 1u : 3u; /* Groove, Motion; Timbre is Event 31. */
            if (event->param_a > 127u || event->param_b > 1u ||
                song_runtime_has_macro(macro) ||
                song_runtime_authored_executor_has_macro(macro))
                continue;
            start_value = fm_clampf(S.macro[macro], -1.0f, 1.0f);
            destination = (float)event->param_a * (2.0f / 127.0f) - 1.0f;
        }

        slot = song_runtime_authored_executor_alloc(
            song_runtime_authored_executor_pool, index, event->type);
        if (!slot) continue;
        slot->project_generation = song_runtime_generation;
        slot->discontinuity = clock->discontinuity;
        slot->start_index = ((uint32_t)(index / SONG_PROJECT_EVENTS_PER_PAGE) *
                             SONG_PROJECT_BARS_PER_PAGE +
                             (uint32_t)((index % SONG_PROJECT_EVENTS_PER_PAGE) / 4u)) * 16u +
                            event->position;
        slot->duration = event->duration ? event->duration : 1u;
        slot->value[0] = start_value;
        slot->value[1] = destination;
        slot->value[2] = start_value;
        if (event->type == 36u) {
            slot->target_count = 1u;
            slot->target_param[0] = (uint8_t)param;
            slot->owns_mask = 1u;
            slot->flags = is_shape ? 1u : 0u; /* discrete Shape changes immediately */
        } else {
            slot->target_count = 0u; /* macro ownership is separate from parameter ownership */
            slot->function = (uint8_t)macro;
            slot->flags = (uint8_t)(1u | (event->param_b == 0u ? 2u : 0u));
            /* flags bit 0 owns the macro; bit 1 selects Immediate instead of Ramp. */
        }
    }
}

/* Event 40 owns one temporary matrix slot. The two flag bits record that the
 * install and removal commands have been accepted by the command queue. */
static int song_runtime_authored_random_route_matches(
    const song_authored_executor_slot_t *slot)
{
    unsigned route;
    if (!slot || slot->event_id != 40u) return 0;
    route = slot->target_param[0];
    return route < MOD_SLOTS && S.slot[route].src == SRC_RAND &&
           S.slot[route].dst == slot->function &&
           (S.slot[route].depth - slot->value[0] < 0.0001f) &&
           (slot->value[0] - S.slot[route].depth < 0.0001f);
}

static void song_runtime_authored_random_route_remove(song_authored_executor_slot_t *slot)
{
    unsigned route;
    if (!slot || !slot->active || slot->event_id != 40u) return;
    route = slot->target_param[0];
    if (!(slot->flags & 1u) || route >= MOD_SLOTS) {
        song_runtime_authored_executor_release(slot);
        return;
    }
    if (slot->flags & 2u) {
        if (!S.slot[route].src || !song_runtime_authored_random_route_matches(slot))
            song_runtime_authored_executor_release(slot);
        return;
    }
    /* If another route has replaced ours, never clear the player's route. If
     * the slot is still empty, the install may be queued; FIFO ordering makes
     * this removal safely follow it. */
    if (S.slot[route].src && !song_runtime_authored_random_route_matches(slot)) {
        song_runtime_authored_executor_release(slot);
        return;
    }
    if (cmd(C_SLOT, route, 0u, 0.0f, 0u))
        slot->flags |= 2u;
}

static void song_runtime_authored_random_route_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint8_t allow_start)
{
    unsigned i, count;
    uint8_t can_start = (uint8_t)(allow_start && clock && clock->transport &&
                                  song_runtime_playback);
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        uint8_t state, remove;
        unsigned route;
        if (!slot->active || slot->event_id != 40u) continue;
        if (slot->project_generation != song_runtime_generation) {
            song_runtime_authored_executor_release(slot);
            continue;
        }
        route = slot->target_param[0];
        if (route >= MOD_SLOTS || song_runtime_has_mod_route(route)) {
            song_runtime_authored_executor_release(slot);
            continue;
        }
        if (slot->flags & 2u) {
            if (!S.slot[route].src || !song_runtime_authored_random_route_matches(slot))
                song_runtime_authored_executor_release(slot);
            continue;
        }
        if (S.slot[route].src && !song_runtime_authored_random_route_matches(slot)) {
            song_runtime_authored_executor_release(slot);
            continue;
        }
        state = clock ? song_event_player_state(
            &song_runtime_event_player, slot->event_index) : SONG_EVENT_PLAYER_COMPLETE;
        remove = (uint8_t)(!can_start ||
            slot->discontinuity != (clock ? clock->discontinuity : slot->discontinuity) ||
            state != SONG_EVENT_PLAYER_ACTIVE ||
            (route < 8u && song_runtime_has_mod_bypass(route)));
        if (remove) {
            song_runtime_authored_random_route_remove(slot);
            continue;
        }
    }

    if (!can_start || !song_runtime_gesture_pool_all_idle() ||
        song_scheduler_pool_pending_count(&song_runtime_scheduler_pool) || !event_result || !event_result->started)
        return;
    count = event_result->started;
    if (count > SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY)
        count = SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY;
    for (i = 0u; i < count; ++i) {
        unsigned index = event_result->started_indices[i];
        const song_project_event_t *event;
        const song_event_definition_t *definition;
        song_authored_executor_slot_t *slot;
        unsigned route, family_count;
        int destination;
        float depth;
        if (index >= SONG_PROJECT_MAX_EVENTS) continue;
        event = &song_project_work.events[index];
        if (event->type != 40u ||
            song_event_player_state(&song_runtime_event_player, index) !=
                SONG_EVENT_PLAYER_ACTIVE ||
            song_runtime_authored_executor_find(song_runtime_authored_executor_pool,
                index, 40u))
            continue;
        definition = song_event_definition(event->type);
        if (!definition || definition->family != SONG_EVENT_FAMILY_E ||
            definition->parameter_model != SONG_EVENT_PARAM_GROUPED ||
            definition->boundary != SONG_EVENT_BOUNDARY_NONE ||
            event->position >= 16u || event->param_a > 4u ||
            (event->flags & (uint8_t)~SONG_PROJECT_EVENT_FLAGS_MASK) != 0u ||
            (event->flags & SONG_PROJECT_EVENT_FLAG_DISABLED))
            continue;
        family_count = song_event40_destination_count(event->param_a);
        if (!family_count || event->param_b >= family_count) continue;
        destination = song_event40_destination(event->param_a, event->param_b);
        if (destination < 0 || destination >= NUM_PARAMS) continue;
        depth = synth_mod_destination_max_depth((unsigned)destination);
        if (!(depth > 0.0f) ||
            song_runtime_authored_executor_has_temporary_destination((unsigned)destination))
            continue;

        for (route = 0u; route < MOD_SLOTS; ++route) {
            if (!S.slot[route].src && !song_runtime_has_mod_route(route) &&
                !(route < 8u && song_runtime_has_mod_bypass(route)) &&
                !song_runtime_authored_executor_has_temporary_route(route))
                break;
        }
        if (route >= MOD_SLOTS) continue;
        slot = song_runtime_authored_executor_alloc(
            song_runtime_authored_executor_pool, index, 40u);
        if (!slot) continue;
        slot->target_count = 0u;
        slot->target_param[0] = (uint8_t)route;
        slot->function = (uint8_t)destination;
        slot->project_generation = song_runtime_generation;
        slot->discontinuity = clock->discontinuity;
        slot->start_index = ((uint32_t)(index / SONG_PROJECT_EVENTS_PER_PAGE) *
                             SONG_PROJECT_BARS_PER_PAGE +
                             (uint32_t)((index % SONG_PROJECT_EVENTS_PER_PAGE) / 4u)) * 16u +
                            event->position;
        slot->duration = event->duration ? event->duration : 1u;
        slot->value[0] = depth;
        if (cmd(C_SLOT, route, ((uint32_t)SRC_RAND << 8) | (uint32_t)destination,
                depth, 0u)) {
            slot->flags = 1u;
        } else {
            song_runtime_authored_executor_release(slot);
        }
    }
}

/* Before a project identity is reset, queue removal of every still-owned
 * temporary Random route. A failed queue admission blocks the reset so the
 * route cannot be orphaned; accepted commands remain ordered before C_LOAD. */
static int song_runtime_authored_random_route_clear_for_reset(void)
{
    unsigned i;
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        unsigned route;
        if (!slot->active || slot->event_id != 40u || (slot->flags & 2u))
            continue;
        route = slot->target_param[0];
        if (!(slot->flags & 1u) || route >= MOD_SLOTS) {
            song_runtime_authored_executor_release(slot);
            continue;
        }
        if (S.slot[route].src && !song_runtime_authored_random_route_matches(slot)) {
            song_runtime_authored_executor_release(slot);
            continue;
        }
        if (!cmd(C_SLOT, route, 0u, 0.0f, 0u))
            return 0;
        slot->flags |= 2u;
    }
    return 1;
}

/* Stage 12D-14: Event 33 — Layer 1 Partials (discrete) and Layer 2 Clarity
 * (continuous). The partials target is held at its selected legal choice for
 * the whole gesture; it is never interpolated through invalid intermediate values. */
static void song_runtime_authored_harmonic_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint32_t local_bar,
    uint8_t allow_start)
{
    unsigned i, count;
    (void)song_runtime_authored_pair_retire(SONG_EVENT_ID_33, clock, allow_start, 0u, 0u);
    if (!allow_start || !clock || !clock->transport || !song_runtime_playback)
        return;
    if (event_result && event_result->started &&
        song_runtime_gesture_pool_all_idle() &&
        !song_scheduler_pool_pending_count(&song_runtime_scheduler_pool)) {
        count = event_result->started;
        if (count > SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY)
            count = SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY;
        for (i = 0u; i < count; ++i) {
            unsigned index = event_result->started_indices[i];
            const song_project_event_t *event;
            const song_event_definition_t *definition;
            song_authored_executor_slot_t *slot;
            uint8_t own_partials, own_clarity;
            unsigned choice;
            float partials_target, clarity_target;
            if (index >= SONG_PROJECT_MAX_EVENTS)
                continue;
            event = &song_project_work.events[index];
            if (event->type != SONG_EVENT_ID_33 ||
                song_event_player_state(&song_runtime_event_player, index) !=
                    SONG_EVENT_PLAYER_ACTIVE ||
                song_runtime_authored_executor_find(song_runtime_authored_executor_pool,
                    index, SONG_EVENT_ID_33))
                continue;
            definition = song_event_definition(event->type);
            if (!definition || definition->family != SONG_EVENT_FAMILY_D ||
                definition->parameter_model != SONG_EVENT_PARAM_PAIR ||
                definition->boundary != SONG_EVENT_BOUNDARY_SECTION ||
                event->position >= 16u || event->param_a > 2u || event->param_b > 127u ||
                (event->flags & (uint8_t)~SONG_PROJECT_EVENT_FLAGS_MASK) != 0u ||
                (event->flags & SONG_PROJECT_EVENT_FLAG_DISABLED))
                continue;
            own_partials = (uint8_t)(!song_runtime_has_param(P_V1_SERIES) &&
                !song_runtime_authored_executor_has_param(P_V1_SERIES));
            own_clarity = (uint8_t)(!song_runtime_has_param(P_V2_CLARITY) &&
                !song_runtime_authored_executor_has_param(P_V2_CLARITY));
            if (!own_partials && !own_clarity)
                continue;
            choice = event->param_a;
            partials_target = ((float)choice + 0.5f) * (1.0f / 3.0f);
            clarity_target = (float)event->param_b * (1.0f / 127.0f);
            slot = song_runtime_authored_pair_start(index, SONG_EVENT_ID_33, clock,
                P_V1_SERIES, P_V2_CLARITY, own_partials, own_clarity,
                partials_target, clarity_target, 0u);
            if (slot && own_partials) {
                /* A discrete structural parameter: command its final choice now,
                   then retain it for the common completion/retry lifecycle. */
                slot->value[0] = partials_target;
                slot->value[1] = partials_target;
                slot->value[2] = -1.0f;
            }
        }
    }
    song_runtime_authored_pair_apply(SONG_EVENT_ID_33, clock, local_bar, 0u, 0u);
}

/* Stage 12D-14: Event 34 — one Density ramp. Generator-side Sparse/Balanced/Full
 * region selection is encoded as an explicit final 0..127 target; K4 is unused. */
static void song_runtime_authored_density_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint32_t local_bar,
    uint8_t allow_start)
{
    unsigned i, count;
    if (!allow_start || !clock || !clock->transport || !song_runtime_playback) {
        for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
            song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
            if (slot->active && slot->event_id == SONG_EVENT_ID_34)
                song_runtime_authored_executor_release(slot);
        }
        return;
    }
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        unsigned param;
        uint8_t state;
        float progress, value, destination;
        if (!slot->active || slot->event_id != SONG_EVENT_ID_34)
            continue;
        if (slot->project_generation != song_runtime_generation ||
            slot->discontinuity != clock->discontinuity || !slot->owns_mask) {
            song_runtime_authored_executor_release(slot);
            continue;
        }
        state = song_event_player_state(&song_runtime_event_player, slot->event_index);
        if (state != SONG_EVENT_PLAYER_ACTIVE && state != SONG_EVENT_PLAYER_COMPLETE) {
            song_runtime_authored_executor_release(slot);
            continue;
        }
        param = slot->target_param[0];
        if (param >= NUM_PARAMS) {
            song_runtime_authored_executor_release(slot);
            continue;
        }
        progress = ((float)(local_bar * 16u) + fm_clampf(clock->tau, 0.0f, 0.99999994f) * 16.0f -
                    (float)slot->start_index) / (float)slot->duration;
        if (progress < 0.0f) progress = 0.0f;
        if (progress > 1.0f || state == SONG_EVENT_PLAYER_COMPLETE) progress = 1.0f;
        destination = slot->value[1];
        value = slot->value[0] + (destination - slot->value[0]) * progress;
        if ((value - slot->value[2] > 0.0015f) ||
            (slot->value[2] - value > 0.0015f)) {
            if (cmd(C_PARAM, 0u, param, value, 0u)) {
                S.target[param] = value;
                slot->value[2] = value;
            }
        }
        if (state == SONG_EVENT_PLAYER_COMPLETE &&
            slot->value[2] - destination < 0.0015f &&
            destination - slot->value[2] < 0.0015f)
            song_runtime_authored_executor_release(slot);
    }
    if (!song_runtime_gesture_pool_all_idle() ||
        song_scheduler_pool_pending_count(&song_runtime_scheduler_pool) || !event_result || !event_result->started)
        return;
    count = event_result->started;
    if (count > SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY)
        count = SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY;
    for (i = 0u; i < count; ++i) {
        unsigned index = event_result->started_indices[i];
        const song_project_event_t *event;
        const song_event_definition_t *definition;
        song_authored_executor_slot_t *slot;
        float start_value, destination;
        if (index >= SONG_PROJECT_MAX_EVENTS)
            continue;
        event = &song_project_work.events[index];
        if (event->type != SONG_EVENT_ID_34 ||
            song_event_player_state(&song_runtime_event_player, index) !=
                SONG_EVENT_PLAYER_ACTIVE ||
            song_runtime_authored_executor_find(song_runtime_authored_executor_pool,
                index, SONG_EVENT_ID_34))
            continue;
        definition = song_event_definition(event->type);
        if (!definition || definition->family != SONG_EVENT_FAMILY_D ||
            definition->parameter_model != SONG_EVENT_PARAM_GROUPED ||
            definition->boundary != SONG_EVENT_BOUNDARY_NONE ||
            event->position >= 16u || event->param_a > 127u || event->param_b != 0u ||
            (event->flags & (uint8_t)~SONG_PROJECT_EVENT_FLAGS_MASK) != 0u ||
            (event->flags & SONG_PROJECT_EVENT_FLAG_DISABLED) ||
            song_runtime_has_param(P_RH_DENS) ||
            song_runtime_authored_executor_has_param(P_RH_DENS))
            continue;
        slot = song_runtime_authored_executor_alloc(
            song_runtime_authored_executor_pool, index, SONG_EVENT_ID_34);
        if (!slot)
            continue;
        start_value = fm_clampf(S.target[P_RH_DENS], 0.0f, 1.0f);
        destination = (float)event->param_a * (1.0f / 127.0f);
        slot->target_count = 1u;
        slot->target_param[0] = (uint8_t)P_RH_DENS;
        slot->owns_mask = 1u;
        slot->project_generation = song_runtime_generation;
        slot->discontinuity = clock->discontinuity;
        slot->start_index = ((uint32_t)(index / SONG_PROJECT_EVENTS_PER_PAGE) *
                             SONG_PROJECT_BARS_PER_PAGE +
                             (uint32_t)((index % SONG_PROJECT_EVENTS_PER_PAGE) / 4u)) * 16u +
                            event->position;
        slot->duration = event->duration ? event->duration : 1u;
        slot->value[0] = start_value;
        slot->value[1] = destination;
        slot->value[2] = start_value;
    }
}

/* Section handoff retires temporary executors before Scene recall. Events 20, 22
 * and 23 are deliberately superseded by the incoming section anchor; this
 * is a section handoff, not normal event completion/restoration. */
static void song_runtime_authored_29_34_section_handoff(void)
{
    unsigned i;
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        if (slot->active &&
            (slot->event_id == SONG_EVENT_ID_29 ||
             slot->event_id == SONG_EVENT_ID_30 ||
             slot->event_id == SONG_EVENT_ID_31 ||
             slot->event_id == SONG_EVENT_ID_33 ||
             slot->event_id == SONG_EVENT_ID_34 ||
             slot->event_id == 20u || slot->event_id == 22u ||
             slot->event_id == 23u))
            song_runtime_authored_executor_release(slot);
    }
}


/* Stage 12D-12: Event 45 — Fuzz Sustain and Tone. Fuzz Mix remains manual. */
static void song_runtime_authored_fuzz_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint32_t local_bar,
    uint8_t allow_start)
{
    unsigned i, count;
    (void)song_runtime_authored_pair_retire(SONG_EVENT_ID_45, clock, allow_start, 0u, 0u);
    if (!allow_start || !clock || !clock->transport || !song_runtime_playback)
        return;
    if (event_result && event_result->started &&
        song_runtime_gesture_pool_all_idle() &&
        !song_scheduler_pool_pending_count(&song_runtime_scheduler_pool)) {
        count = event_result->started;
        if (count > SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY)
            count = SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY;
        for (i = 0u; i < count; ++i) {
            unsigned index = event_result->started_indices[i];
            const song_project_event_t *event;
            uint8_t own_sustain, own_tone;
            if (!song_runtime_authored_pair_event_valid(index, SONG_EVENT_ID_45, &event) ||
                song_runtime_authored_executor_find(song_runtime_authored_executor_pool,
                    index, SONG_EVENT_ID_45))
                continue;
            own_sustain = (uint8_t)(!song_runtime_has_param(P_FZ_SUSTAIN) &&
                !song_runtime_authored_executor_has_param(P_FZ_SUSTAIN));
            own_tone = (uint8_t)(!song_runtime_has_param(P_FZ_TONE) &&
                !song_runtime_authored_executor_has_param(P_FZ_TONE));
            if (own_sustain || own_tone)
                (void)song_runtime_authored_pair_start(index, SONG_EVENT_ID_45, clock,
                    P_FZ_SUSTAIN, P_FZ_TONE, own_sustain, own_tone,
                    (float)event->param_a * (1.0f / 127.0f),
                    (float)event->param_b * (1.0f / 127.0f), 0u);
        }
    }
    song_runtime_authored_pair_apply(SONG_EVENT_ID_45, clock, local_bar, 0u, 0u);
}

/* Stage 12D-11: Event 13 — Rhythm Motion and Turn. */
static void song_runtime_authored_rhythm_motion_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint32_t local_bar,
    uint8_t allow_start)
{
    unsigned i, count;
    if (song_runtime_authored_pair_retire(SONG_EVENT_ID_13, clock,
            allow_start, 0u, 0u))
        return;
    if (!allow_start || !clock || !clock->transport || !song_runtime_playback)
        return;
    if (event_result && event_result->started &&
        song_runtime_gesture_pool_all_idle() &&
        !song_scheduler_pool_pending_count(&song_runtime_scheduler_pool)) {
        count = event_result->started;
        if (count > SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY)
            count = SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY;
        for (i = 0u; i < count; ++i) {
            unsigned index = event_result->started_indices[i];
            const song_project_event_t *event;
            uint8_t own_a, own_b;
            if (!song_runtime_authored_pair_event_valid(index, SONG_EVENT_ID_13, &event) ||
                song_runtime_authored_executor_find(song_runtime_authored_executor_pool,
                    index, SONG_EVENT_ID_13))
                continue;
            own_a = (uint8_t)(!song_runtime_has_param(P_RH_MOTION) &&
                !song_runtime_authored_executor_has_param(P_RH_MOTION));
            own_b = (uint8_t)(!song_runtime_has_param(P_RH_TURN) &&
                !song_runtime_authored_executor_has_param(P_RH_TURN));
            if (own_a || own_b)
                (void)song_runtime_authored_pair_start(index, SONG_EVENT_ID_13, clock,
                    P_RH_MOTION, P_RH_TURN, own_a, own_b,
                    (float)event->param_a * (1.0f / 127.0f),
                    (float)event->param_b * (1.0f / 127.0f), 0u);
        }
    }
    song_runtime_authored_pair_apply(SONG_EVENT_ID_13, clock, local_bar, 0u, 0u);
}

/* Stage 12D: Event 6 — Rate. Zero means No change independently per generator. */
static void song_runtime_authored_rate_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint32_t local_bar,
    uint8_t allow_start)
{
    unsigned i, count;
    (void)song_runtime_authored_pair_retire(SONG_EVENT_ID_06, clock, allow_start, 0u, 0u);
    if (!allow_start || !clock || !clock->transport || !song_runtime_playback)
        return;
    if (event_result && event_result->started &&
        song_runtime_gesture_pool_all_idle() &&
        !song_scheduler_pool_pending_count(&song_runtime_scheduler_pool)) {
        count = event_result->started;
        if (count > SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY)
            count = SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY;
        for (i = 0u; i < count; ++i) {
            unsigned index = event_result->started_indices[i];
            const song_project_event_t *event;
            uint8_t own_a, own_b;
            if (!song_runtime_authored_pair_event_valid(index, SONG_EVENT_ID_06, &event) ||
                song_runtime_authored_executor_find(song_runtime_authored_executor_pool,
                    index, SONG_EVENT_ID_06))
                continue;
            own_a = (uint8_t)(event->param_a != 0u &&
                !song_runtime_has_param(P_G1_RATE) &&
                !song_runtime_authored_executor_has_param(P_G1_RATE));
            own_b = (uint8_t)(event->param_b != 0u &&
                !song_runtime_has_param(P_G2_RATE) &&
                !song_runtime_authored_executor_has_param(P_G2_RATE));
            if (own_a || own_b)
                (void)song_runtime_authored_pair_start(index, SONG_EVENT_ID_06, clock,
                    P_G1_RATE, P_G2_RATE, own_a, own_b,
                    own_a ? (float)(event->param_a - 1u) * (1.0f / 126.0f) : 0.0f,
                    own_b ? (float)(event->param_b - 1u) * (1.0f / 126.0f) : 0.0f,
                    0u);
        }
    }
    song_runtime_authored_pair_apply(SONG_EVENT_ID_06, clock, local_bar, 0u, 0u);
}

/* Stage 12D-8: Event 8 — paired generator Energy. */
static void song_runtime_authored_energy_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint32_t local_bar,
    uint8_t allow_start)
{
    unsigned i, count;
    (void)song_runtime_authored_pair_retire(SONG_EVENT_ID_08, clock, allow_start, 0u, 0u);
    if (!allow_start || !clock || !clock->transport || !song_runtime_playback)
        return;
    if (event_result && event_result->started &&
        song_runtime_gesture_pool_all_idle() &&
        !song_scheduler_pool_pending_count(&song_runtime_scheduler_pool)) {
        count = event_result->started;
        if (count > SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY)
            count = SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY;
        for (i = 0u; i < count; ++i) {
            unsigned index = event_result->started_indices[i];
            const song_project_event_t *event;
            uint8_t own_a, own_b;
            if (!song_runtime_authored_pair_event_valid(index, SONG_EVENT_ID_08, &event) ||
                song_runtime_authored_executor_find(song_runtime_authored_executor_pool,
                    index, SONG_EVENT_ID_08))
                continue;
            own_a = (uint8_t)(!song_runtime_has_param(P_G1_ENERGY) &&
                !song_runtime_authored_executor_has_param(P_G1_ENERGY));
            own_b = (uint8_t)(!song_runtime_has_param(P_G2_ENERGY) &&
                !song_runtime_authored_executor_has_param(P_G2_ENERGY));
            if (own_a || own_b)
                (void)song_runtime_authored_pair_start(index, SONG_EVENT_ID_08, clock,
                    P_G1_ENERGY, P_G2_ENERGY, own_a, own_b,
                    (float)event->param_a * (1.0f / 127.0f),
                    (float)event->param_b * (1.0f / 127.0f), 0u);
        }
    }
    song_runtime_authored_pair_apply(SONG_EVENT_ID_08, clock, local_bar, 0u, 0u);
}

/* Stage 12D-8: Event 55 — paired generator Reach. */
static void song_runtime_authored_reach_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint32_t local_bar,
    uint8_t allow_start)
{
    unsigned i, count;
    (void)song_runtime_authored_pair_retire(SONG_EVENT_ID_55, clock, allow_start, 0u, 0u);
    if (!allow_start || !clock || !clock->transport || !song_runtime_playback)
        return;
    if (event_result && event_result->started &&
        song_runtime_gesture_pool_all_idle() &&
        !song_scheduler_pool_pending_count(&song_runtime_scheduler_pool)) {
        count = event_result->started;
        if (count > SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY)
            count = SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY;
        for (i = 0u; i < count; ++i) {
            unsigned index = event_result->started_indices[i];
            const song_project_event_t *event;
            uint8_t own_a, own_b;
            if (!song_runtime_authored_pair_event_valid(index, SONG_EVENT_ID_55, &event) ||
                song_runtime_authored_executor_find(song_runtime_authored_executor_pool,
                    index, SONG_EVENT_ID_55))
                continue;
            own_a = (uint8_t)(!song_runtime_has_param(P_G1_REACH) &&
                !song_runtime_authored_executor_has_param(P_G1_REACH));
            own_b = (uint8_t)(!song_runtime_has_param(P_G2_REACH) &&
                !song_runtime_authored_executor_has_param(P_G2_REACH));
            if (own_a || own_b)
                (void)song_runtime_authored_pair_start(index, SONG_EVENT_ID_55, clock,
                    P_G1_REACH, P_G2_REACH, own_a, own_b,
                    (float)event->param_a * (1.0f / 127.0f),
                    (float)event->param_b * (1.0f / 127.0f), 0u);
        }
    }
    song_runtime_authored_pair_apply(SONG_EVENT_ID_55, clock, local_bar, 0u, 0u);
}

/* Stage 12D-9: Event 57 — paired generator Contour. */
static void song_runtime_authored_contour_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint32_t local_bar,
    uint8_t allow_start)
{
    unsigned i, count;
    (void)song_runtime_authored_pair_retire(SONG_EVENT_ID_57, clock, allow_start, 0u, 0u);
    if (!allow_start || !clock || !clock->transport || !song_runtime_playback)
        return;
    if (event_result && event_result->started &&
        song_runtime_gesture_pool_all_idle() &&
        !song_scheduler_pool_pending_count(&song_runtime_scheduler_pool)) {
        count = event_result->started;
        if (count > SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY)
            count = SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY;
        for (i = 0u; i < count; ++i) {
            unsigned index = event_result->started_indices[i];
            const song_project_event_t *event;
            uint8_t own_a, own_b;
            if (!song_runtime_authored_pair_event_valid(index, SONG_EVENT_ID_57, &event) ||
                song_runtime_authored_executor_find(song_runtime_authored_executor_pool,
                    index, SONG_EVENT_ID_57))
                continue;
            own_a = (uint8_t)(!song_runtime_has_param(P_G1_CONTOUR) &&
                !song_runtime_authored_executor_has_param(P_G1_CONTOUR));
            own_b = (uint8_t)(!song_runtime_has_param(P_G2_CONTOUR) &&
                !song_runtime_authored_executor_has_param(P_G2_CONTOUR));
            if (own_a || own_b)
                (void)song_runtime_authored_pair_start(index, SONG_EVENT_ID_57, clock,
                    P_G1_CONTOUR, P_G2_CONTOUR, own_a, own_b,
                    (float)event->param_a * (1.0f / 127.0f),
                    (float)event->param_b * (1.0f / 127.0f), 0u);
        }
    }
    song_runtime_authored_pair_apply(SONG_EVENT_ID_57, clock, local_bar, 0u, 0u);
}



/* Stage 12D-15: temporary phrase events 20, 22 and 23.
 * All three use the existing eight-slot authored executor pool. Each target is
 * independently owned and restored; discrete Shape is sent as a single choice.
 * A slot is retained until every still-owned target has accepted its restore.
 */
static void song_runtime_authored_temporary_drums_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint32_t local_bar,
    uint8_t allow_start)
{
    unsigned i, count, pool_index, target;
    uint8_t can_start;

    can_start = (uint8_t)(allow_start && clock && clock->transport &&
                          song_runtime_playback);

    /* Service existing slots first. A stop, cancellation, out-of-range state,
     * or clock discontinuity restores the captured values. Failed C_PARAM
     * commands leave the last-sent value unchanged, so the restore is retried
     * on the next director tick instead of releasing the slot prematurely.
     * A project-generation change is different: the old project no longer owns
     * the live parameter state, so its transient slots are simply discarded.
     */
    for (pool_index = 0u; pool_index < SONG_AUTHORED_EXECUTOR_CAPACITY; ++pool_index) {
        song_authored_executor_slot_t *slot =
            &song_runtime_authored_executor_pool[pool_index];
        uint8_t state, must_restore;
        float progress;

        if (!slot->active ||
            (slot->event_id != 20u && slot->event_id != 21u &&
             slot->event_id != 22u && slot->event_id != 23u))
            continue;

        if (slot->project_generation != song_runtime_generation) {
            song_runtime_authored_executor_release(slot);
            continue;
        }

        state = clock ? song_event_player_state(
            &song_runtime_event_player, slot->event_index) : SONG_EVENT_PLAYER_COMPLETE;
        must_restore = (uint8_t)(!can_start ||
            slot->discontinuity != (clock ? clock->discontinuity : slot->discontinuity) ||
            state != SONG_EVENT_PLAYER_ACTIVE);

        progress = 1.0f;
        if (!must_restore) {
            progress = ((float)(local_bar * 16u) +
                        fm_clampf(clock->tau, 0.0f, 0.99999994f) * 16.0f -
                        (float)slot->start_index) / (float)slot->duration;
            if (progress < 0.0f) progress = 0.0f;
            if (progress > 1.0f) progress = 1.0f;
        }

        for (target = 0u; target < slot->target_count && target < 2u; ++target) {
            unsigned param = slot->target_param[target];
            float value, last;
            uint8_t discrete = (uint8_t)(slot->event_id == 22u && target == 1u);

            if (!(slot->owns_mask & (uint8_t)(1u << target)))
                continue;
            if (param >= NUM_PARAMS) {
                slot->owns_mask &= (uint8_t)~(1u << target);
                continue;
            }

            last = slot->value[target * 3u + 2u];
            if (must_restore) {
                value = slot->value[target * 3u];
            } else if (discrete) {
                value = slot->value[target * 3u + 1u];
            } else {
                value = slot->value[target * 3u] +
                    (slot->value[target * 3u + 1u] -
                     slot->value[target * 3u]) * progress;
            }

            if ((value - last > 0.0015f) || (last - value > 0.0015f)) {
                if (cmd(C_PARAM, 0u, param, value, 0u)) {
                    S.target[param] = value;
                    slot->value[target * 3u + 2u] = value;
                }
            }
        }

        if (!slot->owns_mask) {
            song_runtime_authored_executor_release(slot);
        } else if (must_restore) {
            uint8_t pending = 0u;
            for (target = 0u; target < slot->target_count && target < 2u; ++target) {
                if ((slot->owns_mask & (uint8_t)(1u << target)) &&
                    (slot->value[target * 3u + 2u] - slot->value[target * 3u] > 0.0015f ||
                     slot->value[target * 3u] - slot->value[target * 3u + 2u] > 0.0015f))
                    pending = 1u;
            }
            if (!pending)
                song_runtime_authored_executor_release(slot);
        }
    }

    /* allow_start gates admission only; it must never discard an active slot. */
    if (!can_start || !song_runtime_gesture_pool_all_idle() ||
        song_scheduler_pool_pending_count(&song_runtime_scheduler_pool) || !event_result || !event_result->started)
        return;

    count = event_result->started;
    if (count > SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY)
        count = SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY;

    for (i = 0u; i < count; ++i) {
        unsigned index = event_result->started_indices[i];
        const song_project_event_t *event;
        const song_event_definition_t *definition;
        song_authored_executor_slot_t *slot;
        unsigned param_a = 0u, param_b = 0u;
        uint8_t target_count = 0u, own_a = 0u, own_b = 0u;
        float destination_a = 0.0f, destination_b = 0.0f;

        if (index >= SONG_PROJECT_MAX_EVENTS)
            continue;
        event = &song_project_work.events[index];
        if (event->type != 20u && event->type != 21u &&
            event->type != 22u && event->type != 23u)
            continue;
        if (song_event_player_state(&song_runtime_event_player, index) !=
                SONG_EVENT_PLAYER_ACTIVE ||
            song_runtime_authored_executor_find(song_runtime_authored_executor_pool,
                index, event->type))
            continue;
        definition = song_event_definition(event->type);
        if (!definition || definition->family != SONG_EVENT_FAMILY_C ||
            definition->parameter_model != SONG_EVENT_PARAM_GROUPED ||
            (event->type == 20u || event->type == 22u || event->type == 23u ?
                definition->boundary != SONG_EVENT_BOUNDARY_PHRASE :
                definition->boundary != SONG_EVENT_BOUNDARY_NONE) ||
            event->position >= 16u ||
            (event->flags & (uint8_t)~SONG_PROJECT_EVENT_FLAGS_MASK) != 0u ||
            (event->flags & SONG_PROJECT_EVENT_FLAG_DISABLED))
            continue;

        if (event->type == 20u) {
            if (event->param_a > 2u || event->param_b > 127u)
                continue;
            if (event->param_a == 0u) param_a = P_RH_SWING;
            else if (event->param_a == 1u) param_a = P_RH_DENS;
            else param_a = P_RH_THREES;
            target_count = 1u;
            destination_a = (float)event->param_b * (1.0f / 127.0f);
            own_a = (uint8_t)(!song_runtime_has_param(param_a) &&
                !song_runtime_authored_executor_has_param(param_a));
        } else if (event->type == 22u) {
            if (event->param_a > 127u || event->param_b > 2u)
                continue;
            param_a = P_DR_ACCENT;
            param_b = P_DR_SHAPE;
            target_count = 2u;
            destination_a = (float)event->param_a * (1.0f / 127.0f);
            destination_b = ((float)event->param_b + 0.5f) * (1.0f / 3.0f);
            own_a = (uint8_t)(!song_runtime_has_param(param_a) &&
                !song_runtime_authored_executor_has_param(param_a));
            own_b = (uint8_t)(!song_runtime_has_param(param_b) &&
                !song_runtime_authored_executor_has_param(param_b));
        } else if (event->type == 21u) {
            if (event->param_a > 127u || event->param_b > 127u)
                continue;
            param_a = P_D3_DENS;
            param_b = P_D3_DECAY;
            target_count = 2u;
            destination_a = (float)event->param_a * (1.0f / 127.0f);
            destination_b = (float)event->param_b * (1.0f / 127.0f);
            own_a = (uint8_t)(!song_runtime_has_param(param_a) &&
                !song_runtime_authored_executor_has_param(param_a));
            own_b = (uint8_t)(!song_runtime_has_param(param_b) &&
                !song_runtime_authored_executor_has_param(param_b));
        } else {
            if (event->param_a > 127u || event->param_b > 127u)
                continue;
            param_a = P_D1_DENS;
            param_b = P_D2_DENS;
            target_count = 2u;
            destination_a = (float)event->param_a * (1.0f / 127.0f);
            destination_b = (float)event->param_b * (1.0f / 127.0f);
            own_a = (uint8_t)(!song_runtime_has_param(param_a) &&
                !song_runtime_authored_executor_has_param(param_a));
            own_b = (uint8_t)(!song_runtime_has_param(param_b) &&
                !song_runtime_authored_executor_has_param(param_b));
        }
        if (!own_a && (target_count == 1u || !own_b))
            continue;

        slot = song_runtime_authored_executor_alloc(
            song_runtime_authored_executor_pool, index, event->type);
        if (!slot)
            continue;
        slot->target_count = target_count;
        slot->target_param[0] = (uint8_t)param_a;
        slot->owns_mask = (uint8_t)(own_a ? 1u : 0u);
        slot->project_generation = song_runtime_generation;
        slot->discontinuity = clock->discontinuity;
        slot->start_index = ((uint32_t)(index / SONG_PROJECT_EVENTS_PER_PAGE) *
                             SONG_PROJECT_BARS_PER_PAGE +
                             (uint32_t)((index % SONG_PROJECT_EVENTS_PER_PAGE) / 4u)) * 16u +
                            event->position;
        slot->duration = event->duration ? event->duration : 1u;
        slot->value[0] = fm_clampf(S.target[param_a], 0.0f, 1.0f);
        slot->value[1] = destination_a;
        slot->value[2] = slot->value[0];
        if (target_count == 2u) {
            slot->target_param[1] = (uint8_t)param_b;
            if (own_b) slot->owns_mask |= 2u;
            slot->value[3] = fm_clampf(S.target[param_b], 0.0f, 1.0f);
            slot->value[4] = destination_b;
            slot->value[5] = (event->type == 22u) ? -1.0f : slot->value[3];
        }
    }
}

/* Stage 12D: Events 1 and 2 apply paired discrete point-count changes.
 * Event 1 uses 64 as no change; distance from centre selects a 1..MAX_PTS-1
 * step change. Event 2 selects an absolute 1..MAX_PTS target. Sequence is
 * excluded because gen_tick() derives its active point count from the phrase. */
static void song_runtime_authored_points_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint8_t allow_start)
{
    unsigned i, count, slot_index, target;

    if (!allow_start || !clock || !clock->transport || !song_runtime_playback) {
        for (slot_index = 0u; slot_index < SONG_AUTHORED_EXECUTOR_CAPACITY; ++slot_index) {
            song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[slot_index];
            if (slot->active &&
                (slot->event_id == SONG_EVENT_ID_01 || slot->event_id == SONG_EVENT_ID_02))
                song_runtime_authored_executor_release(slot);
        }
        return;
    }

    /* Discard stale/cancelled work before admitting new starts. */
    for (slot_index = 0u; slot_index < SONG_AUTHORED_EXECUTOR_CAPACITY; ++slot_index) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[slot_index];
        uint8_t state;
        if (!slot->active ||
            (slot->event_id != SONG_EVENT_ID_01 && slot->event_id != SONG_EVENT_ID_02))
            continue;
        if (slot->project_generation != song_runtime_generation ||
            slot->discontinuity != clock->discontinuity) {
            song_runtime_authored_executor_release(slot);
            continue;
        }
        state = song_event_player_state(&song_runtime_event_player, slot->event_index);
        if (state != SONG_EVENT_PLAYER_ACTIVE && state != SONG_EVENT_PLAYER_COMPLETE)
            song_runtime_authored_executor_release(slot);
    }

    if (event_result && event_result->started &&
        song_runtime_gesture_pool_all_idle() &&
        !song_scheduler_pool_pending_count(&song_runtime_scheduler_pool)) {
        count = event_result->started;
        if (count > SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY)
            count = SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY;
        for (i = 0u; i < count; ++i) {
            unsigned index = event_result->started_indices[i];
            const song_project_event_t *event;
            const song_event_definition_t *definition;
            song_authored_executor_slot_t *slot;
            uint8_t owns_mask = 0u;
            uint8_t function_g1, function_g2;
            uint8_t target_param[2] = {(uint8_t)P_G1_POINTS, (uint8_t)P_G2_POINTS};
            float target_value[2] = {0.0f, 0.0f};

            if (index >= SONG_PROJECT_MAX_EVENTS)
                continue;
            event = &song_project_work.events[index];
            if ((event->type != SONG_EVENT_ID_01 && event->type != SONG_EVENT_ID_02) ||
                song_event_player_state(&song_runtime_event_player, index) !=
                    SONG_EVENT_PLAYER_ACTIVE ||
                song_runtime_authored_executor_find(song_runtime_authored_executor_pool,
                                                    index, event->type))
                continue;
            definition = song_event_definition(event->type);
            if (!definition || definition->parameter_model != SONG_EVENT_PARAM_PAIR ||
                definition->boundary != SONG_EVENT_BOUNDARY_NONE ||
                event->position >= 16u || event->param_a > 127u || event->param_b > 127u ||
                (event->flags & (uint8_t)~SONG_PROJECT_EVENT_FLAGS_MASK) != 0u ||
                (event->flags & SONG_PROJECT_EVENT_FLAG_DISABLED))
                continue;

            function_g1 = (uint8_t)pint(&S, P_G1_FUNC);
            function_g2 = (uint8_t)pint(&S, P_G2_FUNC);
            for (target = 0u; target < 2u; ++target) {
                unsigned param = target_param[target];
                unsigned control = target == 0u ? event->param_a : event->param_b;
                unsigned current, destination, distance, delta;
                int function = target == 0u ? function_g1 : function_g2;

                /* Sequence owns its own phrase/chord-derived point count. */
                if (function == GEN_SEQUENCE || song_runtime_has_param(param) ||
                    song_runtime_authored_executor_has_param(param))
                    continue;

                current = (unsigned)pint(&S, param);
                if (current >= MAX_PTS)
                    current = MAX_PTS - 1u;
                destination = current;

                if (event->type == SONG_EVENT_ID_01) {
                    if (control == 64u)
                        continue;
                    distance = control < 64u ? 64u - control : control - 64u;
                    delta = (distance * (MAX_PTS - 1u) + 62u) / 63u;
                    if (control < 64u)
                        destination = current > delta ? current - delta : 0u;
                    else
                        destination = current + delta < MAX_PTS ?
                            current + delta : MAX_PTS - 1u;
                } else {
                    destination = (control * (MAX_PTS - 1u) + 63u) / 127u;
                }
                if (destination == current)
                    continue;
                owns_mask |= (uint8_t)(1u << target);
                target_value[target] = ((float)destination + 0.5f) / (float)MAX_PTS;
            }
            if (!owns_mask)
                continue;

            slot = song_runtime_authored_executor_alloc(
                song_runtime_authored_executor_pool, index, event->type);
            if (!slot)
                continue;
            slot->target_count = 2u;
            slot->target_param[0] = target_param[0];
            slot->target_param[1] = target_param[1];
            slot->owns_mask = owns_mask;
            slot->function = function_g1;
            slot->reserved = function_g2;
            slot->project_generation = song_runtime_generation;
            slot->discontinuity = clock->discontinuity;
            if (owns_mask & 1u) slot->value[1] = target_value[0];
            if (owns_mask & 2u) slot->value[4] = target_value[1];
        }
    }

    /* Point counts are discrete: issue the selected bin directly, retrying
     * only a full command queue. Function changes cancel that layer's target. */
    for (slot_index = 0u; slot_index < SONG_AUTHORED_EXECUTOR_CAPACITY; ++slot_index) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[slot_index];
        for (target = 0u; slot->active &&
             target < slot->target_count && target < 2u; ++target) {
            unsigned param;
            unsigned function_id;
            unsigned captured_function;
            float destination;
            if (!(slot->owns_mask & (uint8_t)(1u << target)))
                continue;
            param = slot->target_param[target];
            function_id = target == 0u ? P_G1_FUNC : P_G2_FUNC;
            captured_function = target == 0u ? slot->function : slot->reserved;
            if ((unsigned)pint(&S, function_id) != captured_function) {
                slot->owns_mask &= (uint8_t)~(1u << target);
                continue;
            }
            destination = slot->value[target * 3u + 1u];
            if (cmd(C_PARAM, 0u, param, destination, 0u)) {
                S.target[param] = destination;
                slot->owns_mask &= (uint8_t)~(1u << target);
            }
        }
        if (slot->active && slot->owns_mask == 0u)
            song_runtime_authored_executor_release(slot);
    }
}

/* Stage 12D-9: Events 9 and 56 apply paired discrete choices once at event
 * start. The normalized target is the centre of the selected CURVE_DISC bin.
 * A full command queue leaves that side pending for retry on the next tick. */
static void song_runtime_authored_discrete_pair_update(
    song_authored_discrete_pair_runtime_t *runtime,
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint8_t allow_start,
    uint8_t event_id, unsigned param_g1, unsigned param_g2,
    unsigned choice_count)
{
    unsigned i, count;
    if (!runtime || !clock || !clock->transport || !song_runtime_playback ||
        !allow_start || runtime->project_generation != song_runtime_generation ||
        runtime->discontinuity != clock->discontinuity) {
        if (runtime && runtime->active) memset(runtime, 0, sizeof *runtime);
        if (!runtime || !clock || !clock->transport || !song_runtime_playback || !allow_start)
            return;
    }
    if (!runtime->active && event_result && event_result->started &&
        song_runtime_gesture_pool_all_idle() &&
        !song_scheduler_pool_pending_count(&song_runtime_scheduler_pool)) {
        count = event_result->started;
        if (count > SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY)
            count = SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY;
        for (i = 0u; i < count; ++i) {
            unsigned index = event_result->started_indices[i];
            const song_project_event_t *event;
            const song_event_definition_t *definition;
            uint8_t own_g1, own_g2;
            unsigned choice_g1, choice_g2;
            if (index >= SONG_PROJECT_MAX_EVENTS) continue;
            event = &song_project_work.events[index];
            if (event->type != event_id ||
                song_event_player_state(&song_runtime_event_player, index) !=
                    SONG_EVENT_PLAYER_ACTIVE) continue;
            definition = song_event_definition(event->type);
            if (!definition || definition->parameter_model != SONG_EVENT_PARAM_PAIR ||
                definition->boundary != SONG_EVENT_BOUNDARY_NONE ||
                event->position >= 16u || event->param_a > 127u || event->param_b > 127u ||
                (event->flags & (uint8_t)~SONG_PROJECT_EVENT_FLAGS_MASK) != 0u ||
                (event->flags & SONG_PROJECT_EVENT_FLAG_DISABLED) || !choice_count)
                continue;
            own_g1 = (uint8_t)!song_runtime_has_param(param_g1);
            own_g2 = (uint8_t)!song_runtime_has_param(param_g2);
            if (!own_g1 && !own_g2) continue;
            choice_g1 = ((unsigned)event->param_a * choice_count) / 128u;
            choice_g2 = ((unsigned)event->param_b * choice_count) / 128u;
            if (choice_g1 >= choice_count) choice_g1 = choice_count - 1u;
            if (choice_g2 >= choice_count) choice_g2 = choice_count - 1u;
            memset(runtime, 0, sizeof *runtime);
            runtime->active = 1u;
            runtime->pending_g1 = own_g1;
            runtime->pending_g2 = own_g2;
            runtime->owns_g1 = own_g1;
            runtime->owns_g2 = own_g2;
            runtime->event_index = (uint16_t)index;
            runtime->project_generation = song_runtime_generation;
            runtime->discontinuity = clock->discontinuity;
            runtime->target_g1 = ((float)choice_g1 + 0.5f) / (float)choice_count;
            runtime->target_g2 = ((float)choice_g2 + 0.5f) / (float)choice_count;
            break;
        }
    }
    if (!runtime->active || runtime->project_generation != song_runtime_generation ||
        runtime->discontinuity != clock->discontinuity) return;
    {
        uint8_t state = song_event_player_state(&song_runtime_event_player,
                                                runtime->event_index);
        if (state != SONG_EVENT_PLAYER_ACTIVE && state != SONG_EVENT_PLAYER_COMPLETE) {
            memset(runtime, 0, sizeof *runtime);
            return;
        }
    }
    if (runtime->pending_g1) {
        if (cmd(C_PARAM, 0u, param_g1, runtime->target_g1, 0u)) {
            S.target[param_g1] = runtime->target_g1;
            runtime->pending_g1 = 0u;
        }
    }
    if (runtime->pending_g2) {
        if (cmd(C_PARAM, 0u, param_g2, runtime->target_g2, 0u)) {
            S.target[param_g2] = runtime->target_g2;
            runtime->pending_g2 = 0u;
        }
    }
    if (!runtime->pending_g1 && !runtime->pending_g2)
        memset(runtime, 0, sizeof *runtime);
}

static void song_runtime_authored_envelope_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint8_t allow_start)
{
    song_runtime_authored_discrete_pair_update(&song_runtime_authored_envelope,
        event_result, clock, allow_start, SONG_EVENT_ID_09,
        P_G1_ENV, P_G2_ENV, NUM_ENVS);
}

static void song_runtime_authored_erate_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint8_t allow_start)
{
    song_runtime_authored_discrete_pair_update(&song_runtime_authored_erate,
        event_result, clock, allow_start, SONG_EVENT_ID_56,
        P_G1_ERATE, P_G2_ERATE, NUM_ERATES);
}

/* Each Motion event controls only one layer. A/B are normalized continuous
 * controls, but their names and interpretation belong to the captured Function.
 * Sequence has no A/B controls and is deliberately rejected. */
/* Stage 12D-10: Change Motion L1/L2 use shared slots. Each event handler
 * validates the active Function and captures it in its own executor slot. */
static void song_runtime_authored_motion_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint32_t local_bar,
    uint8_t allow_start, uint8_t event_id, unsigned layer)
{
    unsigned i, count;
    unsigned function_id = LP(layer, P_G1_FUNC);
    unsigned param_a = LP(layer, P_G1_A);
    unsigned param_b = LP(layer, P_G1_B);
    int function;
    if (song_runtime_authored_pair_retire(event_id, clock, allow_start, 1u, function_id))
        return;
    if (!allow_start || !clock || !clock->transport || !song_runtime_playback)
        return;
    if (event_result && event_result->started &&
        song_runtime_gesture_pool_all_idle() &&
        !song_scheduler_pool_pending_count(&song_runtime_scheduler_pool)) {
        count = event_result->started;
        if (count > SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY)
            count = SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY;
        for (i = 0u; i < count; ++i) {
            unsigned index = event_result->started_indices[i];
            const song_project_event_t *event;
            const char *name_a, *name_b;
            uint8_t own_a, own_b;
            if (!song_runtime_authored_pair_event_valid(index, event_id, &event) ||
                song_runtime_authored_executor_find(song_runtime_authored_executor_pool,
                    index, event_id))
                continue;
            function = pint(&S, function_id);
            if (function < 0 || function >= NUM_GENS || function == GEN_SEQUENCE)
                continue;
            name_a = gen_ab_name(function, 0);
            name_b = gen_ab_name(function, 1);
            if (!name_a || !name_a[0] || !name_b || !name_b[0])
                continue;
            own_a = (uint8_t)(!song_runtime_has_param(param_a) &&
                !song_runtime_authored_executor_has_param(param_a));
            own_b = (uint8_t)(!song_runtime_has_param(param_b) &&
                !song_runtime_authored_executor_has_param(param_b));
            if (own_a || own_b)
                (void)song_runtime_authored_pair_start(index, event_id, clock,
                    param_a, param_b, own_a, own_b,
                    (float)event->param_a * (1.0f / 127.0f),
                    (float)event->param_b * (1.0f / 127.0f),
                    (uint8_t)function);
        }
    }
    song_runtime_authored_pair_apply(event_id, clock, local_bar, 1u, function_id);
}

static void song_runtime_authored_motion_l1_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint32_t local_bar, uint8_t allow_start)
{
    song_runtime_authored_motion_update(event_result, clock, local_bar, allow_start,
        SONG_EVENT_ID_05, 0u);
}

static void song_runtime_authored_motion_l2_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint32_t local_bar, uint8_t allow_start)
{
    song_runtime_authored_motion_update(event_result, clock, local_bar, allow_start,
        SONG_EVENT_ID_58, 1u);
}



/* Incoming section Scenes supersede any point-count command still awaiting retry. */
static void song_runtime_authored_points_section_handoff(void)
{
    unsigned i;
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        if (slot->active &&
            (slot->event_id == SONG_EVENT_ID_01 || slot->event_id == SONG_EVENT_ID_02))
            song_runtime_authored_executor_release(slot);
    }
}

/* Incoming section Scene values supersede held Spread targets. */
static void song_runtime_authored_spread_section_handoff(void)
{
    unsigned i;
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        if (slot->active && slot->event_id == SONG_EVENT_ID_07)
            song_runtime_authored_executor_release(slot);
    }
}

static void song_runtime_authored_rhythm_motion_section_handoff(void)
{
    unsigned i;
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        if (slot->active && slot->event_id == SONG_EVENT_ID_13)
            song_runtime_authored_executor_release(slot);
    }
}

static void song_runtime_authored_rate_section_handoff(void)
{
    unsigned i;
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        if (slot->active && slot->event_id == SONG_EVENT_ID_06)
            song_runtime_authored_executor_release(slot);
    }
}

static void song_runtime_authored_energy_section_handoff(void)
{
    unsigned i;
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        if (slot->active && slot->event_id == SONG_EVENT_ID_08)
            song_runtime_authored_executor_release(slot);
    }
}

static void song_runtime_authored_reach_section_handoff(void)
{
    unsigned i;
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        if (slot->active && slot->event_id == SONG_EVENT_ID_55)
            song_runtime_authored_executor_release(slot);
    }
}

static void song_runtime_authored_contour_section_handoff(void)
{
    unsigned i;
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        if (slot->active && slot->event_id == SONG_EVENT_ID_57)
            song_runtime_authored_executor_release(slot);
    }
}

/* A section Scene supersedes any discrete envelope choice still awaiting a
 * command-queue retry from the outgoing section. */
static void song_runtime_authored_discrete_pair_section_handoff(void)
{
    memset(&song_runtime_authored_envelope, 0, sizeof song_runtime_authored_envelope);
    memset(&song_runtime_authored_erate, 0, sizeof song_runtime_authored_erate);
}

static void song_runtime_authored_prominence_section_handoff(void)
{
    unsigned i;
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        if (slot->active && slot->event_id == SONG_EVENT_ID_28)
            song_runtime_authored_executor_release(slot);
    }
}

static void song_runtime_authored_distribution_section_handoff(void)
{
    unsigned i;
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        if (slot->active && slot->event_id == SONG_EVENT_ID_32)
            song_runtime_authored_executor_release(slot);
    }
}

static void song_runtime_authored_fuzz_section_handoff(void)
{
    unsigned i;
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        if (slot->active && slot->event_id == SONG_EVENT_ID_45)
            song_runtime_authored_executor_release(slot);
    }
}

static void song_runtime_authored_motion_section_handoff(void)
{
    unsigned i;
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        if (slot->active &&
            (slot->event_id == SONG_EVENT_ID_05 ||
             slot->event_id == SONG_EVENT_ID_58))
            song_runtime_authored_executor_release(slot);
    }
}

/* Saved projects identify runtime by project slot; an unsaved Blueprint uses its source patch slot. */
static int song_runtime_identity_slot(void)
{
    if (selected_project >= 0)
        return (int)selected_project;
    if (playback_mode == PLAY_MODE_SONG && selected_project_source_slot < N_PATCH)
        return (int)selected_project_source_slot;
    return -1;
}

/* Explicit selection/creation is the only project-identity activation signal. */
static int song_runtime_activate(int slot)
{
    if (slot < 0 || slot >= (int)N_PATCH || !song_runtime_cancel_pending())
        return 0;
    if (!song_runtime_authored_random_route_clear_for_reset())
        return 0;
    if (!song_runtime_authored_freeze_release_for_reset())
        return 0;
    ++song_runtime_generation;
    if (!song_runtime_generation)
        ++song_runtime_generation;
    song_runtime_armed = 0u;
    song_runtime_playback = 0u;
    song_runtime_clear_midi_macro_claims();
    song_runtime_reset_components();
    song_runtime_slot = (int8_t)slot;
    song_runtime_armed = 1u;
    song_runtime_scene_pending = 0u;
    song_runtime_manual_scene_pending = 0u;
    song_runtime_manual_scene_request_pending = 0u;
    return 1;
}

static int song_runtime_disarm(void)
{
    if (!song_runtime_cancel_pending())
        return 0;
    if (!song_runtime_authored_random_route_clear_for_reset())
        return 0;
    if (!song_runtime_authored_freeze_release_for_reset())
        return 0;
    song_runtime_armed = 0u;
    song_runtime_playback = 0u;
    song_runtime_scene_pending = 0u;
    song_runtime_manual_scene_pending = 0u;
    song_runtime_manual_scene_request_pending = 0u;
    song_runtime_clear_midi_macro_claims();
    song_runtime_reset_components();
    song_runtime_slot = -1;
    return 1;
}

/* Initial tuning estimates for a four-bar Blueprint section.
 * These are weighted ceilings, not event quotas. Unused capacity is intentional. */
static const uint8_t song_runtime_four_bar_budget[SONG_BUDGET_CLASS_COUNT] = {
    2u, /* Structural */
    4u, /* Development */
    8u  /* Detail */
};

/* Scale the agreed four-bar baseline to the actual Blueprint section length.
 * Round up so short sections retain some room for meaningful gestures. */
static void song_runtime_section_budget_for_bar(
    const song_project_t *project, uint8_t bar,
    uint8_t limits[SONG_BUDGET_CLASS_COUNT])
{
    unsigned i, budget_class;

    if (!limits)
        return;
    memset(limits, 0, SONG_BUDGET_CLASS_COUNT);
    if (!project)
        return;

    for (i = 0u; i < project->section_count; ++i) {
        const song_project_section_t *section = &project->sections[i];
        unsigned start = section->start_bar;
        unsigned end = start + section->length_bars;
        unsigned length = section->length_bars;

        if ((unsigned)bar < start || (unsigned)bar >= end)
            continue;

        for (budget_class = 0u;
             budget_class < SONG_BUDGET_CLASS_COUNT; ++budget_class) {
            unsigned scaled =
                ((unsigned)song_runtime_four_bar_budget[budget_class] * length + 3u) / 4u;
            limits[budget_class] = (uint8_t)(scaled > 255u ? 255u : scaled);
        }
        return;
    }
}

/* Stage 12E-2: validate the immutable execution payload against the
 * firmware's parameter metadata and its exact single-parameter footprint. */
#define SONG_GESTURE_ID_FILTER_CUTOFF 1u
#define SONG_GESTURE_ID_REVERB_DAMP 2u
#define SONG_GESTURE_ID_FILTER_RESONANCE 3u
#define SONG_GESTURE_ID_DELAY_SEND 4u
#define SONG_GESTURE_ID_REVERB_SEND 5u
#define SONG_GESTURE_ID_REVERB_SIZE 6u
#define SONG_GESTURE_ID_REVERB_MOD 7u
#define SONG_GESTURE_ID_REVERB_PREDELAY 8u
#define SONG_GESTURE_ID_FILTER_MORPH 9u
#define SONG_GESTURE_ID_DELAY_TONE 10u
#define SONG_GESTURE_ID_FUZZ_MIX 11u
#define SONG_GESTURE_ID_DELAY_TO_REVERB 12u
#define SONG_GESTURE_ID_COMPRESSOR_MIX 13u
#define SONG_GESTURE_ID_FUZZ_SUSTAIN 14u
#define SONG_GESTURE_ID_FUZZ_TONE 15u
#define SONG_GESTURE_ID_COMPRESSOR_THRESHOLD 16u
#define SONG_GESTURE_ID_COMPRESSOR_RATIO 17u
#define SONG_GESTURE_ID_COMPRESSOR_ATTACK 18u
#define SONG_GESTURE_ID_COMPRESSOR_RELEASE 19u
#define SONG_GESTURE_ID_DELAY_TIME 20u
#define SONG_GESTURE_ID_DELAY_FEEDBACK 21u
#define SONG_GESTURE_ID_REVERB_DECAY 22u
#define SONG_GESTURE_ID_COMPRESSOR_PUMP 23u
#define SONG_GESTURE_ID_LFO1_RATE 24u
#define SONG_GESTURE_ID_LFO2_RATE 25u
#define SONG_GESTURE_ID_LFO3_RATE 26u
#define SONG_GESTURE_ID_LFO4_RATE 27u
#define SONG_GESTURE_ID_LFO5_RATE 28u
#define SONG_GESTURE_ID_LFO6_RATE 29u
#define SONG_GESTURE_ID_RHYTHM_DENSITY 30u
#define SONG_GESTURE_ID_RHYTHM_SWING 31u
#define SONG_GESTURE_ID_RHYTHM_FINE 32u
#define SONG_GESTURE_ID_RHYTHM_THREES 33u
#define SONG_GESTURE_ID_RHYTHM_TURN 34u
#define SONG_GESTURE_ID_RHYTHM_GRIP 35u
#define SONG_GESTURE_ID_DRUM1_DECAY 36u
#define SONG_GESTURE_ID_DRUM2_SNAP 37u
#define SONG_GESTURE_ID_DRUM2_BRIGHT 38u
#define SONG_GESTURE_ID_DRUM2_ODDEVEN 39u
#define SONG_GESTURE_ID_DRUM3_DECAY 40u
#define SONG_GESTURE_ID_DRUM3_BRIGHT 41u
#define SONG_GESTURE_ID_DRUM3_VOICE 42u
#define SONG_GESTURE_ID_DRUM3_ODDEVEN 43u
#define SONG_GESTURE_ID_DRUM4_VOICE 44u
#define SONG_GESTURE_ID_GEN1_A 45u
#define SONG_GESTURE_ID_GEN1_B 46u
#define SONG_GESTURE_ID_GEN1_REACH 47u
#define SONG_GESTURE_ID_GEN1_ENERGY 48u
#define SONG_GESTURE_ID_GEN1_SPREAD 49u
#define SONG_GESTURE_ID_GEN1_CONTOUR 50u
#define SONG_GESTURE_ID_GEN2_A 51u
#define SONG_GESTURE_ID_GEN2_B 52u
#define SONG_GESTURE_ID_GEN2_REACH 53u
#define SONG_GESTURE_ID_GEN2_SPREAD 54u
#define SONG_GESTURE_ID_VOICE1_CENTER 55u
#define SONG_GESTURE_ID_VOICE1_BAND 56u
#define SONG_GESTURE_ID_VOICE1_TILT 57u
#define SONG_GESTURE_ID_VOICE1_WAVE 58u
#define SONG_GESTURE_ID_VOICE1_PHASE 59u
#define SONG_GESTURE_ID_VOICE1_SPIN 60u
#define SONG_GESTURE_ID_VOICE1_TONE 61u
#define SONG_GESTURE_ID_VOICE1_BLOOM 62u
#define SONG_GESTURE_ID_VOICE1_WIDTH 63u
#define SONG_GESTURE_ID_VOICE1_PLUCK 64u
#define SONG_GESTURE_ID_VOICE1_DEPTH 65u
#define SONG_GESTURE_ID_VOICE2_CENTER 66u
#define SONG_GESTURE_ID_VOICE2_BAND 67u
#define SONG_GESTURE_ID_VOICE2_TILT 68u
#define SONG_GESTURE_ID_VOICE2_WAVE 69u
#define SONG_GESTURE_ID_VOICE2_PHASE 70u
#define SONG_GESTURE_ID_VOICE2_SPIN 71u
#define SONG_GESTURE_ID_VOICE2_TONE 72u
#define SONG_GESTURE_ID_VOICE2_WIDTH 73u
#define SONG_GESTURE_ID_VOICE2_PLUCK 74u
#define SONG_GESTURE_ID_VOICE2_DEPTH 75u
#define SONG_GESTURE_ID_VOICE1_STRIDE 76u
#define SONG_GESTURE_ID_VOICE1_ODDEVEN 77u
#define SONG_GESTURE_ID_VOICE1_WEIGHT 78u
#define SONG_GESTURE_ID_VOICE2_BLOOM 79u
#define SONG_GESTURE_ID_VOICE2_STRIDE 80u
#define SONG_GESTURE_ID_VOICE2_ODDEVEN 81u
#define SONG_GESTURE_ID_VOICE2_WEIGHT 82u
#define SONG_GESTURE_ID_RHYTHM_FORM 83u
#define SONG_GESTURE_ID_RHYTHM_MOTION 84u
#define SONG_GESTURE_ID_RHYTHM_FEEDBACK 85u
#define SONG_GESTURE_ID_RHYTHM_EVOLVE 86u
#define SONG_GESTURE_ID_GEN1_RATE 87u
#define SONG_GESTURE_ID_GEN1_BALANCE 88u
#define SONG_GESTURE_ID_GEN2_RATE 89u
#define SONG_GESTURE_ID_GEN2_BALANCE 90u

static int song_runtime_candidate_param_for_id(
    uint8_t candidate_id, unsigned *param_id)
{
    if (!param_id)
        return 0;
    switch (candidate_id) {
    case SONG_GESTURE_ID_FILTER_CUTOFF:
        *param_id = (unsigned)P_FLT_CUT;
        return 1;
    case SONG_GESTURE_ID_REVERB_DAMP:
        *param_id = (unsigned)P_RV_DAMP;
        return 1;
    case SONG_GESTURE_ID_FILTER_RESONANCE:
        *param_id = (unsigned)P_FLT_RES;
        return 1;
    case SONG_GESTURE_ID_DELAY_SEND:
        *param_id = (unsigned)P_DL_SEND;
        return 1;
    case SONG_GESTURE_ID_REVERB_SEND:
        *param_id = (unsigned)P_RV_SEND;
        return 1;
    case SONG_GESTURE_ID_REVERB_SIZE:
        *param_id = (unsigned)P_RV_SIZE;
        return 1;
    case SONG_GESTURE_ID_REVERB_MOD:
        *param_id = (unsigned)P_RV_MOD;
        return 1;
    case SONG_GESTURE_ID_REVERB_PREDELAY:
        *param_id = (unsigned)P_RV_PRE;
        return 1;
    case SONG_GESTURE_ID_FILTER_MORPH:
        *param_id = (unsigned)P_FLT_MORPH;
        return 1;
    case SONG_GESTURE_ID_DELAY_TONE:
        *param_id = (unsigned)P_DL_TONE;
        return 1;
    case SONG_GESTURE_ID_FUZZ_MIX:
        *param_id = (unsigned)P_FZ_MIX;
        return 1;
    case SONG_GESTURE_ID_DELAY_TO_REVERB:
        *param_id = (unsigned)P_DL_TO_RV;
        return 1;
    case SONG_GESTURE_ID_COMPRESSOR_MIX:
        *param_id = (unsigned)P_CMP_MIX;
        return 1;
    case SONG_GESTURE_ID_FUZZ_SUSTAIN:
        *param_id = (unsigned)P_FZ_SUSTAIN;
        return 1;
    case SONG_GESTURE_ID_FUZZ_TONE:
        *param_id = (unsigned)P_FZ_TONE;
        return 1;
    case SONG_GESTURE_ID_COMPRESSOR_THRESHOLD:
        *param_id = (unsigned)P_CMP_THRESH;
        return 1;
    case SONG_GESTURE_ID_COMPRESSOR_RATIO:
        *param_id = (unsigned)P_CMP_RATIO;
        return 1;
    case SONG_GESTURE_ID_COMPRESSOR_ATTACK:
        *param_id = (unsigned)P_CMP_ATT;
        return 1;
    case SONG_GESTURE_ID_COMPRESSOR_RELEASE:
        *param_id = (unsigned)P_CMP_REL;
        return 1;
    case SONG_GESTURE_ID_DELAY_TIME:
        *param_id = (unsigned)P_DL_TIME;
        return 1;
    case SONG_GESTURE_ID_DELAY_FEEDBACK:
        *param_id = (unsigned)P_DL_FB;
        return 1;
    case SONG_GESTURE_ID_REVERB_DECAY:
        *param_id = (unsigned)P_RV_DECAY;
        return 1;
    case SONG_GESTURE_ID_COMPRESSOR_PUMP:
        *param_id = (unsigned)P_CMP_PUMP;
        return 1;
    case SONG_GESTURE_ID_LFO1_RATE:
        *param_id = (unsigned)P_LFO1_RATE;
        return 1;
    case SONG_GESTURE_ID_LFO2_RATE:
        *param_id = (unsigned)P_LFO2_RATE;
        return 1;
    case SONG_GESTURE_ID_LFO3_RATE:
        *param_id = (unsigned)P_LFO3_RATE;
        return 1;
    case SONG_GESTURE_ID_LFO4_RATE:
        *param_id = (unsigned)P_LFO4_RATE;
        return 1;
    case SONG_GESTURE_ID_LFO5_RATE:
        *param_id = (unsigned)P_LFO5_RATE;
        return 1;
    case SONG_GESTURE_ID_LFO6_RATE:
        *param_id = (unsigned)P_LFO6_RATE;
        return 1;
    case SONG_GESTURE_ID_RHYTHM_DENSITY:
        *param_id = (unsigned)P_RH_DENS;
        return 1;
    case SONG_GESTURE_ID_RHYTHM_SWING:
        *param_id = (unsigned)P_RH_SWING;
        return 1;
    case SONG_GESTURE_ID_RHYTHM_FINE:
        *param_id = (unsigned)P_RH_FINE;
        return 1;
    case SONG_GESTURE_ID_RHYTHM_THREES:
        *param_id = (unsigned)P_RH_THREES;
        return 1;
    case SONG_GESTURE_ID_RHYTHM_TURN:
        *param_id = (unsigned)P_RH_TURN;
        return 1;
    case SONG_GESTURE_ID_RHYTHM_GRIP:
        *param_id = (unsigned)P_RH_GRIP;
        return 1;
    case SONG_GESTURE_ID_DRUM1_DECAY:
        *param_id = (unsigned)P_D1_DECAY;
        return 1;
    case SONG_GESTURE_ID_DRUM2_SNAP:
        *param_id = (unsigned)P_D2_SNAP;
        return 1;
    case SONG_GESTURE_ID_DRUM2_BRIGHT:
        *param_id = (unsigned)P_D2_BRIGHT;
        return 1;
    case SONG_GESTURE_ID_DRUM2_ODDEVEN:
        *param_id = (unsigned)P_D2_OE;
        return 1;
    case SONG_GESTURE_ID_DRUM3_DECAY:
        *param_id = (unsigned)P_D3_DECAY;
        return 1;
    case SONG_GESTURE_ID_DRUM3_BRIGHT:
        *param_id = (unsigned)P_D3_BRIGHT;
        return 1;
    case SONG_GESTURE_ID_DRUM3_VOICE:
        *param_id = (unsigned)P_D3_VOICE;
        return 1;
    case SONG_GESTURE_ID_DRUM3_ODDEVEN:
        *param_id = (unsigned)P_D3_OE;
        return 1;
    case SONG_GESTURE_ID_DRUM4_VOICE:
        *param_id = (unsigned)P_D4_VOICE;
        return 1;
    case SONG_GESTURE_ID_GEN1_A:
        *param_id = (unsigned)P_G1_A;
        return 1;
    case SONG_GESTURE_ID_GEN1_B:
        *param_id = (unsigned)P_G1_B;
        return 1;
    case SONG_GESTURE_ID_GEN1_REACH:
        *param_id = (unsigned)P_G1_REACH;
        return 1;
    case SONG_GESTURE_ID_GEN1_ENERGY:
        *param_id = (unsigned)P_G1_ENERGY;
        return 1;
    case SONG_GESTURE_ID_GEN1_SPREAD:
        *param_id = (unsigned)P_G1_SPREAD;
        return 1;
    case SONG_GESTURE_ID_GEN1_CONTOUR:
        *param_id = (unsigned)P_G1_CONTOUR;
        return 1;
    case SONG_GESTURE_ID_GEN2_A:
        *param_id = (unsigned)P_G2_A;
        return 1;
    case SONG_GESTURE_ID_GEN2_B:
        *param_id = (unsigned)P_G2_B;
        return 1;
    case SONG_GESTURE_ID_GEN2_REACH:
        *param_id = (unsigned)P_G2_REACH;
        return 1;
    case SONG_GESTURE_ID_GEN2_SPREAD:
        *param_id = (unsigned)P_G2_SPREAD;
        return 1;
    case SONG_GESTURE_ID_VOICE1_CENTER:
        *param_id = (unsigned)P_V1_CENTER;
        return 1;
    case SONG_GESTURE_ID_VOICE1_BAND:
        *param_id = (unsigned)P_V1_BAND;
        return 1;
    case SONG_GESTURE_ID_VOICE1_TILT:
        *param_id = (unsigned)P_V1_TILT;
        return 1;
    case SONG_GESTURE_ID_VOICE1_WAVE:
        *param_id = (unsigned)P_V1_WAVE;
        return 1;
    case SONG_GESTURE_ID_VOICE1_PHASE:
        *param_id = (unsigned)P_V1_PHASE;
        return 1;
    case SONG_GESTURE_ID_VOICE1_SPIN:
        *param_id = (unsigned)P_V1_SPIN;
        return 1;
    case SONG_GESTURE_ID_VOICE1_TONE:
        *param_id = (unsigned)P_V1_TONE;
        return 1;
    case SONG_GESTURE_ID_VOICE1_BLOOM:
        *param_id = (unsigned)P_V1_BLOOM;
        return 1;
    case SONG_GESTURE_ID_VOICE1_WIDTH:
        *param_id = (unsigned)P_V1_WIDTH;
        return 1;
    case SONG_GESTURE_ID_VOICE1_PLUCK:
        *param_id = (unsigned)P_V1_PLUCK;
        return 1;
    case SONG_GESTURE_ID_VOICE1_DEPTH:
        *param_id = (unsigned)P_V1_DEPTH;
        return 1;
    case SONG_GESTURE_ID_VOICE2_CENTER:
        *param_id = (unsigned)P_V2_CENTER;
        return 1;
    case SONG_GESTURE_ID_VOICE2_BAND:
        *param_id = (unsigned)P_V2_BAND;
        return 1;
    case SONG_GESTURE_ID_VOICE2_TILT:
        *param_id = (unsigned)P_V2_TILT;
        return 1;
    case SONG_GESTURE_ID_VOICE2_WAVE:
        *param_id = (unsigned)P_V2_WAVE;
        return 1;
    case SONG_GESTURE_ID_VOICE2_PHASE:
        *param_id = (unsigned)P_V2_PHASE;
        return 1;
    case SONG_GESTURE_ID_VOICE2_SPIN:
        *param_id = (unsigned)P_V2_SPIN;
        return 1;
    case SONG_GESTURE_ID_VOICE2_TONE:
        *param_id = (unsigned)P_V2_TONE;
        return 1;
    case SONG_GESTURE_ID_VOICE2_WIDTH:
        *param_id = (unsigned)P_V2_WIDTH;
        return 1;
    case SONG_GESTURE_ID_VOICE2_PLUCK:
        *param_id = (unsigned)P_V2_PLUCK;
        return 1;
    case SONG_GESTURE_ID_VOICE2_DEPTH:
        *param_id = (unsigned)P_V2_DEPTH;
        return 1;
    case SONG_GESTURE_ID_VOICE1_STRIDE:
        *param_id = (unsigned)P_V1_STRIDE;
        return 1;
    case SONG_GESTURE_ID_VOICE1_ODDEVEN:
        *param_id = (unsigned)P_V1_ODDEVEN;
        return 1;
    case SONG_GESTURE_ID_VOICE1_WEIGHT:
        *param_id = (unsigned)P_V1_WEIGHT;
        return 1;
    case SONG_GESTURE_ID_VOICE2_BLOOM:
        *param_id = (unsigned)P_V2_BLOOM;
        return 1;
    case SONG_GESTURE_ID_VOICE2_STRIDE:
        *param_id = (unsigned)P_V2_STRIDE;
        return 1;
    case SONG_GESTURE_ID_VOICE2_ODDEVEN:
        *param_id = (unsigned)P_V2_ODDEVEN;
        return 1;
    case SONG_GESTURE_ID_VOICE2_WEIGHT:
        *param_id = (unsigned)P_V2_WEIGHT;
        return 1;
    case SONG_GESTURE_ID_RHYTHM_FORM:
        *param_id = (unsigned)P_RH_FORM;
        return 1;
    case SONG_GESTURE_ID_RHYTHM_MOTION:
        *param_id = (unsigned)P_RH_MOTION;
        return 1;
    case SONG_GESTURE_ID_RHYTHM_FEEDBACK:
        *param_id = (unsigned)P_RH_FEED;
        return 1;
    case SONG_GESTURE_ID_RHYTHM_EVOLVE:
        *param_id = (unsigned)P_EVOLVE;
        return 1;
    case SONG_GESTURE_ID_GEN1_RATE:
        *param_id = (unsigned)P_G1_RATE;
        return 1;
    case SONG_GESTURE_ID_GEN1_BALANCE:
        *param_id = (unsigned)P_G1_BAL;
        return 1;
    case SONG_GESTURE_ID_GEN2_RATE:
        *param_id = (unsigned)P_G2_RATE;
        return 1;
    case SONG_GESTURE_ID_GEN2_BALANCE:
        *param_id = (unsigned)P_G2_BAL;
        return 1;
    default:
        return 0;
    }
}

static int song_runtime_param_target_valid(
    const song_gesture_pending_decision_t *pending)
{
    unsigned i;
    unsigned param_id;
    unsigned expected_param_id;
    unsigned bit;

    if (!pending || !pending->candidate_id ||
        pending->action_type != SONG_GESTURE_ACTION_PARAM ||
        !song_runtime_candidate_param_for_id(pending->candidate_id,
                                             &expected_param_id))
        return 0;
    param_id = (unsigned)pending->target_param_id;
    if (param_id != expected_param_id ||
        param_id >= (unsigned)NUM_PARAMS ||
        !(pending->target_value >= 0.0f && pending->target_value <= 1.0f) ||
        g_param_meta[param_id].structural ||
        g_param_meta[param_id].curve == CURVE_DISC)
        return 0;

    bit = param_id;
    for (i = 0u; i < SONG_GESTURE_TARGET_PARAM_WORDS; ++i) {
        uint32_t expected = i == (bit >> 5) ? (uint32_t)1u << (bit & 31u) : 0u;
        if (pending->targets.param[i] != expected)
            return 0;
    }
    for (i = 0u; i < SONG_GESTURE_TARGET_MOD_ROUTE_WORDS; ++i)
        if (pending->targets.mod_route[i]) return 0;
    return !pending->targets.macro_mask && !pending->targets.layer_mask &&
           !pending->targets.mod_bypass_mask && !pending->targets.seq_setting_mask &&
           !pending->targets.pulse_seed;
}

/* Stage 12E-J1: interaction-policy arbitration for the currently supported
 * single-parameter gesture executor. Unknown relationship policies fail closed. */
static int song_runtime_interaction_pair_allowed(
    const song_gesture_profile_t *left, unsigned left_param,
    const song_gesture_profile_t *right, unsigned right_param)
{
    if (!left || !right || !song_gesture_profile_validate(left) ||
        !song_gesture_profile_validate(right) ||
        left_param >= (unsigned)NUM_PARAMS ||
        right_param >= (unsigned)NUM_PARAMS || left_param == right_param)
        return 0;

    /* Dependent relationships are admitted separately against one exact,
     * acknowledged prerequisite token. They are never generic pairings. */
    if (left->interaction == SONG_GESTURE_INTERACTION_DEPENDENT ||
        right->interaction == SONG_GESTURE_INTERACTION_DEPENDENT)
        return 0;

    /* Exclusive reserves the whole autonomous gesture domain. */
    if (left->interaction == SONG_GESTURE_INTERACTION_EXCLUSIVE ||
        right->interaction == SONG_GESTURE_INTERACTION_EXCLUSIVE)
        return 0;

    /* The current executor applies one validated, non-structural C_PARAM
     * target per gesture. Distinct exact targets are its complete operational
     * footprint; shared-target composition is deliberately not supported. */
    return left->interaction == SONG_GESTURE_INTERACTION_COMPATIBLE &&
           right->interaction == SONG_GESTURE_INTERACTION_COMPATIBLE;
}

static uint32_t song_runtime_find_active_prerequisite(
    const song_gesture_profile_t *profile)
{
    unsigned i;
    if (!profile ||
        profile->interaction != SONG_GESTURE_INTERACTION_DEPENDENT ||
        !profile->prerequisite_profile_id)
        return 0u;
    for (i = 0u; i < SONG_GESTURE_RUNTIME_CAPACITY; ++i) {
        const song_gesture_runtime_t *other = &song_runtime_gestures[i];
        if (other->state == SONG_GESTURE_RUNTIME_ACTIVE &&
            other->candidate_id == profile->prerequisite_profile_id &&
            other->project_generation == song_runtime_generation &&
            other->owns_target)
            return other->token;
    }
    return 0u;
}

static int song_runtime_interaction_admit(
    uint32_t token, const song_gesture_pending_decision_t *pending,
    int check_authored)
{
    const song_gesture_profile_t *profile;
    uint32_t prerequisite_token = 0u;
    song_gesture_runtime_t *own_record;
    unsigned i;

    if (!token || !pending || pending->token != token ||
        !song_runtime_param_target_valid(pending))
        return 0;
    profile = song_gesture_profile_get(pending->candidate_id);
    if (!profile || !song_gesture_profile_validate(profile) ||
        profile->interaction == SONG_GESTURE_INTERACTION_UNSET ||
        song_runtime_has_param((unsigned)pending->target_param_id))
        return 0;
    if (check_authored && song_runtime_authored_executor_has_param(
            (unsigned)pending->target_param_id))
        return 0;

    own_record = song_runtime_gesture_pool_find_token(token);
    if (profile->interaction == SONG_GESTURE_INTERACTION_DEPENDENT) {
        prerequisite_token = song_runtime_find_active_prerequisite(profile);
        if (!prerequisite_token)
            return 0;
        if (own_record && own_record->prerequisite_token &&
            own_record->prerequisite_token != prerequisite_token)
            return 0;
    }

    /* Active, queued, READY and restoring records all retain their policy
     * footprint. A restoring record blocks admission until its ack clears.
     * A dependent may coexist with exactly its acknowledged prerequisite. */
    for (i = 0u; i < SONG_GESTURE_RUNTIME_CAPACITY; ++i) {
        const song_gesture_runtime_t *other = &song_runtime_gestures[i];
        const song_gesture_profile_t *other_profile;
        if (other->state == SONG_GESTURE_RUNTIME_IDLE || other->token == token)
            continue;
        if (other->state == SONG_GESTURE_RUNTIME_RESTORING ||
            other->target_param_id >= NUM_PARAMS)
            return 0;
        if (profile->interaction == SONG_GESTURE_INTERACTION_DEPENDENT) {
            if (other->token != prerequisite_token ||
                other->state != SONG_GESTURE_RUNTIME_ACTIVE ||
                other->candidate_id != profile->prerequisite_profile_id ||
                other->target_param_id == pending->target_param_id)
                return 0;
            continue;
        }
        /* Once a dependent is present, it owns the relationship exclusively:
         * no unrelated generated gesture may enter alongside it. */
        other_profile = song_gesture_profile_get(other->candidate_id);
        if (!other_profile ||
            other_profile->interaction == SONG_GESTURE_INTERACTION_DEPENDENT ||
            !song_runtime_interaction_pair_allowed(
                profile, (unsigned)pending->target_param_id,
                other_profile, (unsigned)other->target_param_id))
            return 0;
    }

    /* A dependent cannot be paired with another unstarted reservation. */
    for (i = 0u; i < SONG_BUDGET_MAX_RESERVATIONS; ++i) {
        const song_gesture_pending_decision_t *other =
            &song_runtime_director.pending[i];
        const song_gesture_profile_t *other_profile;
        if (!other->active || other->token == token)
            continue;
        if (!song_runtime_param_target_valid(other))
            return 0;
        other_profile = song_gesture_profile_get(other->candidate_id);
        if (profile->interaction == SONG_GESTURE_INTERACTION_DEPENDENT ||
            !other_profile ||
            other_profile->interaction == SONG_GESTURE_INTERACTION_DEPENDENT ||
            !song_runtime_interaction_pair_allowed(
                profile, (unsigned)pending->target_param_id,
                other_profile, (unsigned)other->target_param_id))
            return 0;
    }
    return 1;
}

static int song_runtime_interaction_admit_token(uint32_t token, int check_authored)
{
    song_gesture_pending_decision_t pending;
    return song_gesture_director_get_pending(
               &song_runtime_director, token, &pending) &&
           song_runtime_interaction_admit(token, &pending, check_authored);
}

/* Queue the validated action, but defer Director commit and scheduler finish
 * until the audio thread confirms that the parameter command was applied.
 * Queue rejection or failed validation releases both reservations. */
/* Capture a scheduler start notification in its own runtime record. The
 * command is deliberately not submitted here: all READY records are retained
 * until the shared tagged-audio channel is free. */
static int song_runtime_execute_ready(const song_scheduler_result_t *result)
{
    song_gesture_pending_decision_t pending;
    const song_gesture_profile_t *profile = 0;
    song_gesture_runtime_t *gesture = (song_gesture_runtime_t *)0;
    song_scheduler_t *scheduler = (song_scheduler_t *)0;
    uint32_t token;

    if (!result || !result->start_ready)
        return 1;
    token = result->start_token;
    scheduler = song_scheduler_pool_find_token(&song_runtime_scheduler_pool, token);
    if (result->candidate_id)
        profile = song_gesture_profile_get(result->candidate_id);
    if (token && scheduler && result->candidate_id && profile &&
        song_gesture_profile_validate(profile) &&
        (profile->transition == SONG_GESTURE_TRANSITION_INSTANT ||
         profile->transition == SONG_GESTURE_TRANSITION_GRADUAL) &&
        (profile->duration_mode == SONG_GESTURE_DURATION_FIXED ||
         profile->duration_mode == SONG_GESTURE_DURATION_PHRASE ||
         profile->duration_mode == SONG_GESTURE_DURATION_SECTION) &&
        (profile->completion == SONG_GESTURE_COMPLETION_RESTORE ||
         profile->completion == SONG_GESTURE_COMPLETION_HOLD ||
         profile->completion == SONG_GESTURE_COMPLETION_SETTLE) &&
        (gesture = song_runtime_gesture_pool_allocate()) != (song_gesture_runtime_t *)0 &&
        song_gesture_director_get_pending(&song_runtime_director, token, &pending) &&
        pending.candidate_id == result->candidate_id &&
        song_runtime_interaction_admit(token, &pending, 1)) {
        memset(gesture, 0, sizeof *gesture);
        gesture->token = token;
        gesture->prerequisite_token =
            profile->interaction == SONG_GESTURE_INTERACTION_DEPENDENT ?
                song_runtime_find_active_prerequisite(profile) : 0u;
        if (profile->interaction == SONG_GESTURE_INTERACTION_DEPENDENT &&
            !gesture->prerequisite_token)
            goto song_runtime_gesture_reject;
        gesture->project_generation = song_runtime_generation;
        gesture->phrase_serial = scheduler->phrase_serial;
        gesture->candidate_id = pending.candidate_id;
        gesture->target_param_id = pending.target_param_id;
        gesture->section_index = scheduler->section_index;
        gesture->duration_mode = profile->duration_mode;
        gesture->duration_bars = profile->duration_bars;
        if (profile->duration_mode == SONG_GESTURE_DURATION_PHRASE)
            gesture->duration_bars =
                song_phrase_length(pint(&S, P_RH_PHRASE));
        else if (profile->duration_mode == SONG_GESTURE_DURATION_SECTION) {
            if (scheduler->section_index >= song_project_work.section_count ||
                !song_project_work.sections[scheduler->section_index].length_bars)
                goto song_runtime_gesture_reject;
            gesture->duration_bars =
                song_project_work.sections[scheduler->section_index].length_bars;
        }
        gesture->transition = profile->transition;
        gesture->completion = profile->completion;
        gesture->release_after_completion = 0u;
        gesture->return_value = S.target[pending.target_param_id];
        gesture->target_value = pending.target_value;
        gesture->state = SONG_GESTURE_RUNTIME_READY;
        return 1;
    }

song_runtime_gesture_reject:
    if (gesture) {
        memset(gesture, 0, sizeof *gesture);
        gesture->state = SONG_GESTURE_RUNTIME_IDLE;
    }
    {
        song_scheduler_result_t cancel_result;
        if (!song_gesture_director_cancel(&song_runtime_director, token))
            return 0;
        if (!song_scheduler_pool_cancel(&song_runtime_scheduler_pool, token,
                                        &cancel_result) ||
            !cancel_result.cancelled || cancel_result.cancel_token != token)
            return 0;
        return song_scheduler_pool_cancel_confirm(
            &song_runtime_scheduler_pool, token);
    }
}

/* The tagged command/ack mailbox is global. Never submit a second start or
 * restore while any runtime record still owns an acknowledgement ID. */
static int song_runtime_audio_command_busy(void)
{
    unsigned i;
    if (song_audio_ack_invalidated_id)
        return 1;
    for (i = 0u; i < SONG_GESTURE_RUNTIME_CAPACITY; ++i)
        if (song_runtime_gestures[i].audio_ack_id)
            return 1;
    return 0;
}

/* A READY record has not submitted an audio command, so a late ownership
 * conflict can be released without touching the acknowledgement channel.
 * Keep the established scheduler -> Director -> scheduler-confirm ordering;
 * retain the record if any step fails so the caller can retry safely. */
static int song_runtime_cancel_ready_gesture(uint32_t token)
{
    song_gesture_pending_decision_t pending;
    song_scheduler_result_t result;
    song_gesture_runtime_t *gesture;
    song_scheduler_t *scheduler;

    if (!token)
        return 0;
    gesture = song_runtime_gesture_pool_find_token(token);
    scheduler = song_scheduler_pool_find_token(&song_runtime_scheduler_pool, token);
    if (!gesture || gesture->state != SONG_GESTURE_RUNTIME_READY ||
        gesture->audio_ack_id || !scheduler ||
        !song_gesture_director_get_pending(&song_runtime_director, token, &pending) ||
        pending.token != token)
        return 0;

    if (!song_scheduler_pool_cancel(&song_runtime_scheduler_pool, token, &result) ||
        !result.cancelled || result.cancel_token != token)
        return 0;
    if (!song_gesture_director_cancel(&song_runtime_director, token))
        return 0;
    if (!song_scheduler_pool_cancel_confirm(
            &song_runtime_scheduler_pool, token))
        return 0;

    memset(gesture, 0, sizeof *gesture);
    gesture->state = SONG_GESTURE_RUNTIME_IDLE;
    return 1;
}


/* A dependent's prerequisite is valid only while that exact reservation
 * remains ACTIVE. Loss of the prerequisite cancels pending work or begins the
 * dependent's ordinary acknowledged restoration; it never substitutes a
 * later activation of the same catalogue profile. */
static int song_runtime_cancel_dependents_without_prerequisite(void)
{
    unsigned i;
    for (i = 0u; i < SONG_GESTURE_RUNTIME_CAPACITY; ++i) {
        song_gesture_runtime_t *gesture = &song_runtime_gestures[i];
        const song_gesture_profile_t *profile;
        song_gesture_runtime_t *prerequisite;
        uint32_t token;
        song_scheduler_result_t result;

        if (gesture->state == SONG_GESTURE_RUNTIME_IDLE)
            continue;
        profile = song_gesture_profile_get(gesture->candidate_id);
        if (!profile ||
            profile->interaction != SONG_GESTURE_INTERACTION_DEPENDENT)
            continue;
        prerequisite = song_runtime_gesture_pool_find_token(
            gesture->prerequisite_token);
        if (gesture->prerequisite_token && prerequisite &&
            prerequisite->state == SONG_GESTURE_RUNTIME_ACTIVE &&
            prerequisite->candidate_id == profile->prerequisite_profile_id &&
            prerequisite->project_generation == gesture->project_generation)
            continue;

        token = gesture->token;
        if (gesture->state == SONG_GESTURE_RUNTIME_RESTORING)
            continue;
        if (gesture->state == SONG_GESTURE_RUNTIME_HELD) {
            uint32_t generation = gesture->project_generation;
            /* Hold has already applied and acknowledged its target. When its
             * exact prerequisite ends, release autonomous ownership without
             * restoring the captured value or disturbing the settled target. */
            gesture->owns_target = 0u;
            gesture->state = SONG_GESTURE_RUNTIME_RESTORING;
            if (!song_runtime_terminate_gesture(token, generation)) {
                song_runtime_commit_fault = 1u;
                return 0;
            }
            continue;
        }
        if (gesture->state == SONG_GESTURE_RUNTIME_ACTIVE) {
            gesture->state = SONG_GESTURE_RUNTIME_RESTORING;
            continue;
        }
        if (gesture->state == SONG_GESTURE_RUNTIME_READY) {
            if (!song_runtime_cancel_ready_gesture(token))
                return 0;
            continue;
        }
        if (gesture->state == SONG_GESTURE_RUNTIME_QUEUED) {
            /* Match the established cancellation order: first invalidate a
             * command that has not reached audio, then release both owners. */
            if (!song_runtime_invalidate_queued(token))
                return 0; /* Audio applied it; retry as ACTIVE on the next tick. */
            if (!song_scheduler_pool_cancel(&song_runtime_scheduler_pool,
                    token, &result) || !result.cancelled ||
                result.cancel_token != token)
                return 0;
            if (!song_gesture_director_cancel(&song_runtime_director, token))
                return 0;
            if (!song_scheduler_pool_cancel_confirm(
                    &song_runtime_scheduler_pool, token))
                return 0;
        }
    }
    return 1;
}

/* Submit at most one waiting start. READY records remain persistent if another
 * tagged command is outstanding or the ordinary command queue is full. */
static int song_runtime_dispatch_ready(void)
{
    song_gesture_runtime_t *gesture;
    uint32_t ack_id;

    if (song_runtime_audio_command_busy())
        return 0;
    gesture = song_runtime_gesture_pool_find_state(SONG_GESTURE_RUNTIME_READY);
    if (!gesture)
        return 0;
    if (!song_runtime_armed || gesture->project_generation != song_runtime_generation ||
        !song_scheduler_pool_find_token(&song_runtime_scheduler_pool, gesture->token))
        return 0;

    /* Authored events may have acquired this target after the reservation
     * became READY. Revalidate both performer and authored ownership at the
     * last safe point before submitting the tagged C_PARAM command. */
    if (!song_runtime_interaction_admit_token(gesture->token, 1)) {
        (void)song_runtime_cancel_ready_gesture(gesture->token);
        return 0;
    }

    ack_id = ++song_audio_ack_next_id;
    if (!ack_id) ack_id = ++song_audio_ack_next_id;
    plat_irq_lock();
    song_audio_ack_applied_id = 0u;
    song_audio_ack_skipped_id = 0u;
    gesture->audio_ack_id = ack_id;
    gesture->state = SONG_GESTURE_RUNTIME_QUEUED;
    BARRIER();
    plat_irq_unlock();

    if (!cmd(C_PARAM, 0u, gesture->target_param_id,
             gesture->transition == SONG_GESTURE_TRANSITION_GRADUAL ?
                 gesture->return_value : gesture->target_value,
             ack_id)) {
        plat_irq_lock();
        gesture->audio_ack_id = 0u;
        gesture->state = SONG_GESTURE_RUNTIME_READY;
        BARRIER();
        plat_irq_unlock();
        return 0;
    }
    /* Exactly one tagged command is now in flight. */
    return 1;
}

/* Stage 12E-I-A5: evaluate one explicit pool record's captured lifetime. */
static int song_runtime_gesture_record_duration_elapsed(
    song_gesture_runtime_t *gesture,
    const song_clock_snapshot_t *clock,
    const song_gesture_director_prepared_t *prepared)
{
    uint32_t bars_elapsed;
    int minimum_elapsed;

    if (!gesture || !clock ||
        gesture->state != SONG_GESTURE_RUNTIME_ACTIVE ||
        !clock->transport ||
        gesture->project_generation != song_runtime_generation ||
        clock->discontinuity != gesture->discontinuity)
        return 0;
    if (gesture->duration_mode == SONG_GESTURE_DURATION_SECTION &&
        (!gesture->duration_bars ||
         gesture->section_index >= song_project_work.section_count))
        return 1;
    bars_elapsed = clock->bar - gesture->start_bar;
    if (bars_elapsed > (uint32_t)gesture->duration_bars)
        minimum_elapsed = 1;
    else if (bars_elapsed < (uint32_t)gesture->duration_bars)
        minimum_elapsed = 0;
    else
        minimum_elapsed = clock->tau >= gesture->start_tau;
    if (gesture->duration_mode == SONG_GESTURE_DURATION_FIXED)
        return minimum_elapsed;
    if (!prepared)
        return 0;
    if (gesture->duration_mode == SONG_GESTURE_DURATION_PHRASE) {
        if (prepared->phrase_serial != gesture->phrase_serial) {
            gesture->phrase_serial = prepared->phrase_serial;
            return minimum_elapsed;
        }
        return 0;
    }
    if (!minimum_elapsed)
        return 0;
    if (gesture->duration_mode == SONG_GESTURE_DURATION_SECTION)
        return prepared->section_valid &&
               prepared->section.entered &&
               prepared->section.section_index != gesture->section_index;
    return 0;
}

/* Stage 10F-D: cancellation is a lifecycle transition, not restoration. Keep
 * the captured return value and ownership record until Stage 10F-E performs the
 * actual restore. Repeated cancellation requests are harmless. */
static void song_runtime_cancel_active_gesture_record(
    song_gesture_runtime_t *gesture)
{
    if (gesture && gesture->state == SONG_GESTURE_RUNTIME_ACTIVE) {
        /* Explicit cancellation releases a Hold latch after its final target
         * command is acknowledged; Restore keeps its captured return value. */
        gesture->release_after_completion = 1u;
        gesture->state = SONG_GESTURE_RUNTIME_RESTORING;
    } else if (gesture && gesture->state == SONG_GESTURE_RUNTIME_HELD) {
        uint32_t token = gesture->token;
        uint32_t generation = gesture->project_generation;
        gesture->owns_target = 0u;
        gesture->state = SONG_GESTURE_RUNTIME_RESTORING;
        if (!song_runtime_terminate_gesture(token, generation))
            song_runtime_commit_fault = 1u;
    }
}

/* Natural duration completion differs from explicit cancellation: Hold must
 * remain latched after its target is acknowledged. */
static void song_runtime_complete_active_gesture_record(
    song_gesture_runtime_t *gesture)
{
    if (gesture && gesture->state == SONG_GESTURE_RUNTIME_ACTIVE) {
        gesture->release_after_completion = 0u;
        gesture->state = SONG_GESTURE_RUNTIME_RESTORING;
    }
}

/* Preserve the existing all-active cancellation semantics, but apply them to
 * every record rather than whichever slot the rotating cursor currently names. */
static void song_runtime_cancel_active_gestures(void)
{
    unsigned i;
    for (i = 0u; i < SONG_GESTURE_RUNTIME_CAPACITY; ++i)
        song_runtime_cancel_active_gesture_record(&song_runtime_gestures[i]);
}

/* Stage 10G / 12E-I-A4: restore one record at a time. The tagged audio command
 * channel is intentionally serialized; the next record is serviced after the
 * current restoration acknowledgement has been consumed. */
static int song_runtime_restore_gesture_record(song_gesture_runtime_t *gesture)
{
    unsigned id;
    uint32_t ack_id;

    if (!gesture || gesture->state != SONG_GESTURE_RUNTIME_RESTORING)
        return 1;
    if (gesture->audio_ack_id) {
        (void)song_runtime_process_audio_ack();
        return gesture->state != SONG_GESTURE_RUNTIME_RESTORING;
    }
    if (!song_runtime_armed || song_runtime_identity_slot() < 0 ||
        song_runtime_identity_slot() != song_runtime_slot ||
        gesture->project_generation != song_runtime_generation ||
        !gesture->owns_target ||
        gesture->target_param_id >= NUM_PARAMS) {
        /* No restore command is outstanding here. End only this exact runtime
         * token; committed Director history and budget remain untouched. */
        if (!song_runtime_terminate_gesture(
                gesture->token, gesture->project_generation)) {
            song_runtime_commit_fault = 1u;
            return 0;
        }
        return 1;
    }

    if (song_runtime_audio_command_busy())
        return 0;
    id = gesture->target_param_id;
    ack_id = ++song_audio_ack_next_id;
    if (!ack_id) ack_id = ++song_audio_ack_next_id;
    plat_irq_lock();
    song_audio_ack_applied_id = 0u;
    song_audio_ack_skipped_id = 0u;
    gesture->audio_ack_id = ack_id;
    BARRIER();
    plat_irq_unlock();

    if (!cmd(C_PARAM, 0u, id,
             gesture->completion == SONG_GESTURE_COMPLETION_RESTORE ?
                 gesture->return_value : gesture->target_value,
             ack_id)) {
        gesture->audio_ack_id = 0u;
        return 0;
    }
    /* Do not update S.target or clear RESTORING until audio application is acked. */
    return 0;
}

/* A single acknowledgement channel is shared by the pool. Service the first
 * restoring record; an outstanding ack is consumed before another is queued. */
static int song_runtime_restore_next_gesture(void)
{
    song_gesture_runtime_t *gesture =
        song_runtime_gesture_pool_find_state(SONG_GESTURE_RUNTIME_RESTORING);
    if (!gesture)
        return 1;
    return song_runtime_restore_gesture_record(gesture);
}

/* Stage 12E-F / 12E-I-A5: bounded main-loop interpolation per pool record.
 * The audio ISR never interpolates; tagged lifecycle commands remain serialized. */
static void song_runtime_gesture_record_ramp_update(
    song_gesture_runtime_t *gesture,
    const song_clock_snapshot_t *clock)
{
    uint32_t bars;
    float elapsed, progress, value;
    unsigned step;

    if (!gesture || !clock ||
        gesture->state != SONG_GESTURE_RUNTIME_ACTIVE ||
        gesture->transition != SONG_GESTURE_TRANSITION_GRADUAL ||
        !clock->transport ||
        clock->discontinuity != gesture->discontinuity ||
        gesture->project_generation != song_runtime_generation)
        return;

    if (!gesture->duration_bars)
        return;
    bars = clock->bar - gesture->ramp_start_bar;
    elapsed = (float)bars + clock->tau - gesture->ramp_start_tau;
    if (elapsed <= 0.0f)
        return;
    /* A gradual transition spans the profile's captured lifetime. Reaching
     * the endpoint and ending/restoring the gesture therefore share one
     * musical boundary instead of the ramp silently finishing after one bar. */
    progress = elapsed / (float)gesture->duration_bars;
    if (progress >= 1.0f)
        step = 50u;
    else
        step = (unsigned)(progress * 50.0f);
    if (step > 50u) step = 50u;
    if (step <= gesture->ramp_step)
        return;

    value = gesture->ramp_start_value +
        (gesture->target_value - gesture->ramp_start_value) *
        ((float)step / 50.0f);
    if (!cmd(C_PARAM, 0u, gesture->target_param_id, value, 0u))
        return;
    gesture->ramp_step = (uint8_t)step;
}

static void song_runtime_gesture_ramp_update_all(
    const song_clock_snapshot_t *clock)
{
    unsigned i;
    for (i = 0u; i < SONG_GESTURE_RUNTIME_CAPACITY; ++i)
        song_runtime_gesture_record_ramp_update(&song_runtime_gestures[i], clock);
}

/* Return the Blueprint's defined extent in bars (not the 96-bar storage capacity). */
static uint8_t song_project_total_bars(const song_project_t *project)
{
    unsigned i;
    unsigned end = 0u;
    if (!project)
        return 0u;
    for (i = 0u; i < project->section_count; ++i) {
        unsigned section_end = (unsigned)project->sections[i].start_bar +
                               (unsigned)project->sections[i].length_bars;
        if (section_end > end)
            end = section_end;
    }
    if (end > SONG_PROJECT_MAX_BARS)
        end = SONG_PROJECT_MAX_BARS;
    return (uint8_t)end;
}

/* Start the selected project at its first bar, or preview the current editor page.
 * The global synth clock is deliberately not reset; origin subtraction makes the
 * project timeline local and prevents modulo wrap at the end of the arrangement. */
static int song_runtime_play_start(uint8_t preview)
{
    /* Do not reset runtime ownership while a gesture is queued, active,
       or awaiting restoration. Retry PLAY after cancellation is acknowledged. */
    if (!song_runtime_cancel_pending())
        return 0;

    uint8_t total_bars;
    unsigned start_bar = 0u;

    if (playback_mode != PLAY_MODE_SONG)
        return 0;
    if (selected_project >= 0) {
        if (slot_inventory_get((int)selected_project) != SLOT_SONG_PROJECT)
            return 0;
    } else if (selected_project_source_slot >= N_PATCH) {
        return 0;
    }
    total_bars = song_project_total_bars(&song_project_work);
    if (!total_bars)
        return 0;
    if (preview) {
        start_bar = (unsigned)song_editor_page * SONG_PROJECT_BARS_PER_PAGE;
        if (start_bar >= total_bars)
            return 0;
    }
    /* Each PLAY is a fresh performance pass: reset Director history and grid
     * phase rather than carrying a previous run's local bar numbering forward. */
    if (!song_runtime_activate(song_runtime_identity_slot()))
        return 0;
    song_runtime_playback = 1u;
    /* Pass the page's local starting bar to the audio-thread transport command.
     * It sets the clock origin and phase together when playback actually starts. */
    if (!cmd(C_TRANSPORT, 1u, 0u, 0.0f, (uint32_t)start_bar)) {
        song_runtime_playback = 0u;
        return 0;
    }
    return 1;
}

/* Stage 12E-4: on-demand candidate catalogue. Each call constructs exactly
 * one full descriptor; the Director never retains a catalogue-sized array. */
static int song_runtime_candidate_provider(
    void *context, uint8_t candidate_index,
    song_gesture_candidate_t *candidate)
{
    const song_section_context_t *section =
        (const song_section_context_t *)context;
    const song_gesture_profile_t *profile;
    unsigned param_id;

    if (!section || !candidate)
        return 0;
    memset(candidate, 0, sizeof *candidate);

    switch (candidate_index) {
    case 0u:
        candidate->id = SONG_GESTURE_ID_FILTER_CUTOFF;
        break;
    case 1u:
        candidate->id = SONG_GESTURE_ID_REVERB_DAMP;
        break;
    case 2u:
        candidate->id = SONG_GESTURE_ID_FILTER_RESONANCE;
        break;
    case 3u:
        candidate->id = SONG_GESTURE_ID_DELAY_SEND;
        break;
    case 4u:
        candidate->id = SONG_GESTURE_ID_REVERB_SEND;
        break;
    case 5u:
        candidate->id = SONG_GESTURE_ID_REVERB_SIZE;
        break;
    case 6u:
        candidate->id = SONG_GESTURE_ID_REVERB_MOD;
        break;
    case 7u:
        candidate->id = SONG_GESTURE_ID_REVERB_PREDELAY;
        break;
    case 8u:
        candidate->id = SONG_GESTURE_ID_FILTER_MORPH;
        break;
    case 9u:
        candidate->id = SONG_GESTURE_ID_DELAY_TONE;
        break;
    case 10u:
        candidate->id = SONG_GESTURE_ID_FUZZ_MIX;
        break;
    case 11u:
        candidate->id = SONG_GESTURE_ID_DELAY_TO_REVERB;
        break;
    case 12u:
        candidate->id = SONG_GESTURE_ID_COMPRESSOR_MIX;
        break;
    case 13u:
        candidate->id = SONG_GESTURE_ID_FUZZ_SUSTAIN;
        break;
    case 14u:
        candidate->id = SONG_GESTURE_ID_FUZZ_TONE;
        break;
    case 15u:
        candidate->id = SONG_GESTURE_ID_COMPRESSOR_THRESHOLD;
        break;
    case 16u:
        candidate->id = SONG_GESTURE_ID_COMPRESSOR_RATIO;
        break;
    case 17u:
        candidate->id = SONG_GESTURE_ID_COMPRESSOR_ATTACK;
        break;
    case 18u:
        candidate->id = SONG_GESTURE_ID_COMPRESSOR_RELEASE;
        break;
    case 19u:
        candidate->id = SONG_GESTURE_ID_DELAY_TIME;
        break;
    case 20u:
        candidate->id = SONG_GESTURE_ID_DELAY_FEEDBACK;
        break;
    case 21u:
        candidate->id = SONG_GESTURE_ID_REVERB_DECAY;
        break;
    case 22u:
        candidate->id = SONG_GESTURE_ID_COMPRESSOR_PUMP;
        break;
    case 23u:
        candidate->id = SONG_GESTURE_ID_LFO1_RATE;
        break;
    case 24u:
        candidate->id = SONG_GESTURE_ID_LFO2_RATE;
        break;
    case 25u:
        candidate->id = SONG_GESTURE_ID_LFO3_RATE;
        break;
    case 26u:
        candidate->id = SONG_GESTURE_ID_LFO4_RATE;
        break;
    case 27u:
        candidate->id = SONG_GESTURE_ID_LFO5_RATE;
        break;
    case 28u:
        candidate->id = SONG_GESTURE_ID_LFO6_RATE;
        break;
    case 29u:
        candidate->id = SONG_GESTURE_ID_RHYTHM_DENSITY;
        break;
    case 30u:
        candidate->id = SONG_GESTURE_ID_RHYTHM_SWING;
        break;
    case 31u:
        candidate->id = SONG_GESTURE_ID_RHYTHM_FINE;
        break;
    case 32u:
        candidate->id = SONG_GESTURE_ID_RHYTHM_THREES;
        break;
    case 33u:
        candidate->id = SONG_GESTURE_ID_RHYTHM_TURN;
        break;
    case 34u:
        candidate->id = SONG_GESTURE_ID_RHYTHM_GRIP;
        break;
    case 35u:
        candidate->id = SONG_GESTURE_ID_DRUM1_DECAY;
        break;
    case 36u:
        candidate->id = SONG_GESTURE_ID_DRUM2_SNAP;
        break;
    case 37u:
        candidate->id = SONG_GESTURE_ID_DRUM2_BRIGHT;
        break;
    case 38u:
        candidate->id = SONG_GESTURE_ID_DRUM2_ODDEVEN;
        break;
    case 39u:
        candidate->id = SONG_GESTURE_ID_DRUM3_DECAY;
        break;
    case 40u:
        candidate->id = SONG_GESTURE_ID_DRUM3_BRIGHT;
        break;
    case 41u:
        candidate->id = SONG_GESTURE_ID_DRUM3_VOICE;
        break;
    case 42u:
        candidate->id = SONG_GESTURE_ID_DRUM3_ODDEVEN;
        break;
    case 43u:
        candidate->id = SONG_GESTURE_ID_DRUM4_VOICE;
        break;
    case 44u:
        candidate->id = SONG_GESTURE_ID_GEN1_A;
        break;
    case 45u:
        candidate->id = SONG_GESTURE_ID_GEN1_B;
        break;
    case 46u:
        candidate->id = SONG_GESTURE_ID_GEN1_REACH;
        break;
    case 47u:
        candidate->id = SONG_GESTURE_ID_GEN1_ENERGY;
        break;
    case 48u:
        candidate->id = SONG_GESTURE_ID_GEN1_SPREAD;
        break;
    case 49u:
        candidate->id = SONG_GESTURE_ID_GEN1_CONTOUR;
        break;
    case 50u:
        candidate->id = SONG_GESTURE_ID_GEN2_A;
        break;
    case 51u:
        candidate->id = SONG_GESTURE_ID_GEN2_B;
        break;
    case 52u:
        candidate->id = SONG_GESTURE_ID_GEN2_REACH;
        break;
    case 53u:
        candidate->id = SONG_GESTURE_ID_GEN2_SPREAD;
        break;
    case 54u:
        candidate->id = SONG_GESTURE_ID_VOICE1_CENTER;
        break;
    case 55u:
        candidate->id = SONG_GESTURE_ID_VOICE1_BAND;
        break;
    case 56u:
        candidate->id = SONG_GESTURE_ID_VOICE1_TILT;
        break;
    case 57u:
        candidate->id = SONG_GESTURE_ID_VOICE1_WAVE;
        break;
    case 58u:
        candidate->id = SONG_GESTURE_ID_VOICE1_PHASE;
        break;
    case 59u:
        candidate->id = SONG_GESTURE_ID_VOICE1_SPIN;
        break;
    case 60u:
        candidate->id = SONG_GESTURE_ID_VOICE1_TONE;
        break;
    case 61u:
        candidate->id = SONG_GESTURE_ID_VOICE1_BLOOM;
        break;
    case 62u:
        candidate->id = SONG_GESTURE_ID_VOICE1_WIDTH;
        break;
    case 63u:
        candidate->id = SONG_GESTURE_ID_VOICE1_PLUCK;
        break;
    case 64u:
        candidate->id = SONG_GESTURE_ID_VOICE1_DEPTH;
        break;
    case 65u:
        candidate->id = SONG_GESTURE_ID_VOICE2_CENTER;
        break;
    case 66u:
        candidate->id = SONG_GESTURE_ID_VOICE2_BAND;
        break;
    case 67u:
        candidate->id = SONG_GESTURE_ID_VOICE2_TILT;
        break;
    case 68u:
        candidate->id = SONG_GESTURE_ID_VOICE2_WAVE;
        break;
    case 69u:
        candidate->id = SONG_GESTURE_ID_VOICE2_PHASE;
        break;
    case 70u:
        candidate->id = SONG_GESTURE_ID_VOICE2_SPIN;
        break;
    case 71u:
        candidate->id = SONG_GESTURE_ID_VOICE2_TONE;
        break;
    case 72u:
        candidate->id = SONG_GESTURE_ID_VOICE2_WIDTH;
        break;
    case 73u:
        candidate->id = SONG_GESTURE_ID_VOICE2_PLUCK;
        break;
    case 74u:
        candidate->id = SONG_GESTURE_ID_VOICE2_DEPTH;
        break;
    case 75u:
        candidate->id = SONG_GESTURE_ID_VOICE1_STRIDE;
        break;
    case 76u:
        candidate->id = SONG_GESTURE_ID_VOICE1_ODDEVEN;
        break;
    case 77u:
        candidate->id = SONG_GESTURE_ID_VOICE1_WEIGHT;
        break;
    case 78u:
        candidate->id = SONG_GESTURE_ID_VOICE2_BLOOM;
        break;
    case 79u:
        candidate->id = SONG_GESTURE_ID_VOICE2_STRIDE;
        break;
    case 80u:
        candidate->id = SONG_GESTURE_ID_VOICE2_ODDEVEN;
        break;
    case 81u:
        candidate->id = SONG_GESTURE_ID_VOICE2_WEIGHT;
        break;
    case 82u:
        candidate->id = SONG_GESTURE_ID_RHYTHM_FORM;
        break;
    case 83u:
        candidate->id = SONG_GESTURE_ID_RHYTHM_MOTION;
        break;
    case 84u:
        candidate->id = SONG_GESTURE_ID_RHYTHM_FEEDBACK;
        break;
    case 85u:
        candidate->id = SONG_GESTURE_ID_RHYTHM_EVOLVE;
        break;
    case 86u:
        candidate->id = SONG_GESTURE_ID_GEN1_RATE;
        break;
    case 87u:
        candidate->id = SONG_GESTURE_ID_GEN1_BALANCE;
        break;
    case 88u:
        candidate->id = SONG_GESTURE_ID_GEN2_RATE;
        break;
    case 89u:
        candidate->id = SONG_GESTURE_ID_GEN2_BALANCE;
        break;
    default:
        return 0;
    }
    /* Muted families are removed before Director scoring. This lets eligible
     * candidates from the remaining families use the same opportunity. */
    if (song_director_candidate_muted(&song_project_work, candidate->id))
        return 0;

    profile = song_gesture_profile_get(candidate->id);
    if (!profile ||
        !song_runtime_candidate_param_for_id(candidate->id, &param_id) ||
        song_runtime_authored_executor_has_param(param_id))
        return 0;

    candidate->profile = profile;
    candidate->role_mask = profile->role_mask;
    candidate->opportunity_mask = profile->start_opportunity_mask;
    candidate->budget_cost[SONG_BUDGET_DETAIL] = 1u;
    candidate->repeat_window_bars = 4u;
    candidate->repeat_max_count = 1u;
    candidate->repeat_min_spacing_bars = 2u;
    candidate->targets.param[param_id >> 5] =
        (uint32_t)1u << (param_id & 31u);
    candidate->action_type = SONG_GESTURE_ACTION_PARAM;
    candidate->target_param_id = (uint8_t)param_id;
    candidate->target_value = S.target[param_id];
    candidate->target_step = 0.06f;
    return 1;
}

/* Stage 12E-4: stream candidates through the existing Director and scheduler. */
static void song_runtime_director_tick(void)
{
    song_clock_snapshot_t clock;
    song_grid_result_t grid;
    song_gesture_director_input_t input;
    song_gesture_director_prepared_t prepared;
    song_gesture_director_result_t decision;
    song_scheduler_context_t scheduler_context;
    song_scheduler_decision_t scheduler_decision;
    song_scheduler_result_t scheduler_result;
    uint8_t section_budget[SONG_BUDGET_CLASS_COUNT];

    /* Restoration must run before transport/Director processing and before
     * the ordinary armed-project guard, so cancellation cannot strand it. */
    if (song_runtime_gesture_pool_find_state(
            SONG_GESTURE_RUNTIME_RESTORING) != (song_gesture_runtime_t *)0) {
        if (!song_runtime_cancel_dependents_without_prerequisite())
            return;
        (void)song_runtime_restore_next_gesture();
        return;
    }
    if (!song_runtime_armed || song_runtime_identity_slot() < 0 ||
        song_runtime_identity_slot() != song_runtime_slot)
        return;

    (void)song_runtime_process_audio_ack();
    if (!song_runtime_cancel_dependents_without_prerequisite())
        return;
    memset(&grid, 0, sizeof grid);
    memset(&input, 0, sizeof input);
    memset(&prepared, 0, sizeof prepared);
    memset(&decision, 0, sizeof decision);
    memset(&scheduler_context, 0, sizeof scheduler_context);
    memset(&scheduler_result, 0,
           sizeof scheduler_result);
    memset(&scheduler_decision, 0, sizeof scheduler_decision);

    song_clock_read(&clock);
    if (!song_runtime_playback) {
        /* A user stop can race the audio acknowledgement for a queued gesture.
           Never leave an acknowledged gesture ACTIVE while playback is stopped;
           the next Director tick will run its normal acknowledged restoration. */
        if ((song_runtime_gesture_pool_find_state(
                SONG_GESTURE_RUNTIME_ACTIVE) != (song_gesture_runtime_t *)0 ||
             song_runtime_gesture_pool_find_state(
                SONG_GESTURE_RUNTIME_HELD) != (song_gesture_runtime_t *)0))
            song_runtime_cancel_active_gestures();
        song_runtime_authored_function_chain_update((const song_event_player_result_t *)0, &clock, 0u);
        song_runtime_authored_temporary_drums_update((const song_event_player_result_t *)0,
            &clock, 0u, 0u);
        song_runtime_authored_modulation_controls_update((const song_event_player_result_t *)0,
            &clock, 0u, 0u);
        song_runtime_authored_random_route_update((const song_event_player_result_t *)0,
            &clock, 0u);
        return;
    }
    /* Retry a player scene choice once the previous morph/queue has cleared.
       The request remains the latest performer choice until it is accepted. */
    if (song_runtime_manual_scene_request_pending && !scene_busy &&
        song_runtime_gesture_pool_all_idle()) {
        int scene_result = song_runtime_scene_recall_apply(
            (int)song_runtime_manual_scene_request, 1u, 1u);
        if (scene_result != 0)
            song_runtime_manual_scene_request_pending = 0u;
    }
    if (!clock.transport) {
        song_event_player_result_t event_result;
        (void)song_event_player_update(&song_runtime_event_player,
            &song_project_work, 0u,
            song_project_total_bars(&song_project_work), 0u, 0u,
            clock.discontinuity, 0u, &event_result);
        song_runtime_authored_function_chain_update(&event_result, &clock, 0u);
        song_runtime_authored_filter_update(&event_result, &clock, 0u, 0u, 0u);
        song_runtime_authored_temporary_filter_update(&event_result, &clock, 0u);
        song_runtime_authored_prominence_update(&event_result, &clock, 0u, 0u);
        song_runtime_authored_distribution_update(&event_result, &clock, 0u, 0u);
        song_runtime_authored_layer_fade_update(&event_result, &clock, 0u, 0u);
        song_runtime_authored_register_update(&event_result, &clock, 0u);
        song_runtime_authored_timbre_update(&event_result, &clock, 0u, 0u);
        song_runtime_authored_harmonic_update(&event_result, &clock, 0u, 0u);
        song_runtime_authored_density_update(&event_result, &clock, 0u, 0u);
        song_runtime_authored_fuzz_update(&event_result, &clock, 0u, 0u);
        song_runtime_authored_delay_update(&event_result, &clock, 0u, 0u);
        song_runtime_authored_reverb_update(&event_result, &clock, 0u, 0u);
        song_runtime_authored_freeze_update(&event_result, &clock, 0u);
        song_runtime_authored_evolve_update(&event_result, &clock, 0u, 0u);
        song_runtime_authored_spread_update(&event_result, &clock, 0u, 0u);
        song_runtime_authored_rhythm_motion_update(&event_result, &clock, 0u, 0u);
        song_runtime_authored_rate_update(&event_result, &clock, 0u, 0u);
        song_runtime_authored_energy_update(&event_result, &clock, 0u, 0u);
        song_runtime_authored_reach_update(&event_result, &clock, 0u, 0u);
        song_runtime_authored_contour_update(&event_result, &clock, 0u, 0u);
        song_runtime_authored_envelope_update(&event_result, &clock, 0u);
        song_runtime_authored_erate_update(&event_result, &clock, 0u);
        song_runtime_authored_motion_l1_update(&event_result, &clock, 0u, 0u);
        song_runtime_authored_motion_l2_update(&event_result, &clock, 0u, 0u);
        song_runtime_authored_points_update(&event_result, &clock, 0u);
        song_runtime_authored_presence_update(&event_result, &clock, 0u);
        song_runtime_authored_drum_voicing_update(&event_result, &clock, 0u);
        song_runtime_authored_16_18_26_update(&event_result, &clock, 0u);
        song_runtime_authored_fill_ghost_update(&event_result, &clock, 0u);
        song_runtime_authored_route_update(&event_result, &clock, 0u);
        song_runtime_authored_temporary_drums_update(&event_result, &clock, 0u, 0u);
        song_runtime_authored_modulation_controls_update(&event_result, &clock, 0u, 0u);
        song_runtime_authored_random_route_update(&event_result, &clock, 0u);
        if ((song_runtime_gesture_pool_find_state(
                SONG_GESTURE_RUNTIME_ACTIVE) != (song_gesture_runtime_t *)0 ||
             song_runtime_gesture_pool_find_state(
                SONG_GESTURE_RUNTIME_HELD) != (song_gesture_runtime_t *)0))
            song_runtime_cancel_active_gestures();
        return;
    }
    {
        uint32_t local_bar = clock.bar - song_runtime_origin_bar;
        uint8_t total_bars = song_project_total_bars(&song_project_work);
        if (!total_bars || local_bar >= total_bars) {
            song_event_player_result_t event_result;
            (void)song_event_player_update(&song_runtime_event_player,
                &song_project_work, 0u, total_bars, local_bar, 0u,
                clock.discontinuity, 0u, &event_result);
            song_runtime_authored_function_chain_update(&event_result, &clock, 0u);
            song_runtime_authored_filter_update(&event_result, &clock, local_bar, 0u, 0u);
            song_runtime_authored_temporary_filter_update(&event_result, &clock, 0u);
            song_runtime_authored_prominence_update(&event_result, &clock, local_bar, 0u);
            song_runtime_authored_distribution_update(&event_result, &clock, local_bar, 0u);
            song_runtime_authored_layer_fade_update(&event_result, &clock, local_bar, 0u);
            song_runtime_authored_register_update(&event_result, &clock, 0u);
            song_runtime_authored_timbre_update(&event_result, &clock, local_bar, 0u);
            song_runtime_authored_harmonic_update(&event_result, &clock, local_bar, 0u);
            song_runtime_authored_density_update(&event_result, &clock, local_bar, 0u);
            song_runtime_authored_fuzz_update(&event_result, &clock, local_bar, 0u);
            song_runtime_authored_delay_update(&event_result, &clock, local_bar, 0u);
            song_runtime_authored_reverb_update(&event_result, &clock, local_bar, 0u);
            song_runtime_authored_freeze_update(&event_result, &clock, 0u);
            song_runtime_authored_evolve_update(&event_result, &clock, local_bar, 0u);
            song_runtime_authored_spread_update(&event_result, &clock, local_bar, 0u);
            song_runtime_authored_rhythm_motion_update(&event_result, &clock, local_bar, 0u);
            song_runtime_authored_rate_update(&event_result, &clock, local_bar, 0u);
            song_runtime_authored_energy_update(&event_result, &clock, local_bar, 0u);
            song_runtime_authored_reach_update(&event_result, &clock, local_bar, 0u);
        song_runtime_authored_contour_update(&event_result, &clock, local_bar, 0u);
        song_runtime_authored_envelope_update(&event_result, &clock, 0u);
        song_runtime_authored_erate_update(&event_result, &clock, 0u);
        song_runtime_authored_motion_l1_update(&event_result, &clock, local_bar, 0u);
        song_runtime_authored_motion_l2_update(&event_result, &clock, local_bar, 0u);
        song_runtime_authored_points_update(&event_result, &clock, 0u);
        song_runtime_authored_presence_update(&event_result, &clock, 0u);
        song_runtime_authored_drum_voicing_update(&event_result, &clock, 0u);
        song_runtime_authored_16_18_26_update(&event_result, &clock, 0u);
        song_runtime_authored_fill_ghost_update(&event_result, &clock, 0u);
        song_runtime_authored_route_update(&event_result, &clock, 0u);
        song_runtime_authored_temporary_drums_update(&event_result, &clock, 0u, 0u);
            song_runtime_authored_modulation_controls_update(&event_result, &clock, 0u, 0u);
            song_runtime_authored_random_route_update(&event_result, &clock, 0u);
            if ((song_runtime_gesture_pool_find_state(
                SONG_GESTURE_RUNTIME_ACTIVE) != (song_gesture_runtime_t *)0 ||
             song_runtime_gesture_pool_find_state(
                SONG_GESTURE_RUNTIME_HELD) != (song_gesture_runtime_t *)0))
                song_runtime_cancel_active_gestures();
            if (song_project_work.playback_mode == SONG_PROJECT_PLAYBACK_LOOP) {
                uint32_t completed_passes = local_bar / total_bars;
                song_runtime_origin_bar += completed_passes * total_bars;
                song_event_player_init(&song_runtime_event_player);
                return;
            }
            song_runtime_playback = 0u;
            (void)cmd(C_TRANSPORT, 0u, 0u, 0.0f, 0);
            return;
        }
    }
    {
        unsigned i;
        for (i = 0u; i < SONG_GESTURE_RUNTIME_CAPACITY; ++i) {
            const song_gesture_runtime_t *gesture = &song_runtime_gestures[i];
            if (gesture->state == SONG_GESTURE_RUNTIME_ACTIVE &&
                (!clock.transport ||
                 clock.discontinuity != gesture->discontinuity)) {
                song_runtime_cancel_active_gestures();
                return;
            }
        }
    }
    song_runtime_gesture_ramp_update_all(&clock);
    /* Continue lifecycle/restoration above, but do not make new Director
     * decisions after an acknowledged start could not be accounted for. */
    if (song_runtime_commit_fault)
        return;
    (void)song_grid_update(&song_runtime_grid, clock.transport,
                           clock.bar, clock.tau, clock.discontinuity, &grid);
    {
        song_event_player_result_t event_result;
        uint32_t local_bar = clock.bar - song_runtime_origin_bar;
        unsigned event_position;
        float tau = clock.tau;
        if (!(tau >= 0.0f)) tau = 0.0f;
        if (tau >= 1.0f) tau = 0.99999994f;
        event_position = (unsigned)(tau * 16.0f);
        if (event_position > 15u) event_position = 15u;
        (void)song_event_player_update(&song_runtime_event_player,
            &song_project_work, clock.transport,
            song_project_total_bars(&song_project_work), local_bar,
            (uint8_t)event_position, clock.discontinuity,
            grid.opportunity, &event_result);
        song_runtime_authored_function_chain_update(&event_result, &clock, 1u);
        song_runtime_authored_filter_update(&event_result, &clock, local_bar,
                                             (uint8_t)event_position, 1u);
        song_runtime_authored_temporary_filter_update(&event_result, &clock, 1u);
        song_runtime_authored_prominence_update(&event_result, &clock, local_bar, 1u);
        song_runtime_authored_distribution_update(&event_result, &clock, local_bar, 1u);
        song_runtime_authored_layer_fade_update(&event_result, &clock, local_bar, 1u);
        song_runtime_authored_register_update(&event_result, &clock, 1u);
        song_runtime_authored_timbre_update(&event_result, &clock, local_bar, 1u);
        song_runtime_authored_harmonic_update(&event_result, &clock, local_bar, 1u);
        song_runtime_authored_density_update(&event_result, &clock, local_bar, 1u);
        song_runtime_authored_fuzz_update(&event_result, &clock, local_bar, 1u);
        song_runtime_authored_delay_update(&event_result, &clock, local_bar, 1u);
        song_runtime_authored_reverb_update(&event_result, &clock, local_bar, 1u);
        song_runtime_authored_freeze_update(&event_result, &clock, 1u);
        song_runtime_authored_evolve_update(&event_result, &clock, local_bar, 1u);
        song_runtime_authored_spread_update(&event_result, &clock, local_bar, 1u);
        song_runtime_authored_rhythm_motion_update(&event_result, &clock, local_bar, 1u);
        song_runtime_authored_rate_update(&event_result, &clock, local_bar, 1u);
        song_runtime_authored_energy_update(&event_result, &clock, local_bar, 1u);
        song_runtime_authored_reach_update(&event_result, &clock, local_bar, 1u);
        song_runtime_authored_contour_update(&event_result, &clock, local_bar, 1u);
        song_runtime_authored_envelope_update(&event_result, &clock, 1u);
        song_runtime_authored_erate_update(&event_result, &clock, 1u);
        song_runtime_authored_motion_l1_update(&event_result, &clock, local_bar, 1u);
        song_runtime_authored_motion_l2_update(&event_result, &clock, local_bar, 1u);
        song_runtime_authored_points_update(&event_result, &clock, 1u);
        song_runtime_authored_presence_update(&event_result, &clock, 1u);
        song_runtime_authored_sample_trigger_update(&event_result, 1u);
        song_runtime_authored_drum_voicing_update(&event_result, &clock, 1u);
        song_runtime_authored_16_18_26_update(&event_result, &clock, 1u);
        song_runtime_authored_fill_ghost_update(&event_result, &clock, 1u);
        song_runtime_authored_route_update(&event_result, &clock, 1u);
        song_runtime_authored_temporary_drums_update(&event_result, &clock, local_bar, 1u);
        song_runtime_authored_modulation_controls_update(&event_result, &clock, local_bar, 1u);
        song_runtime_authored_random_route_update(&event_result, &clock, 1u);
    }

    input.project = &song_project_work;
    input.new_project = (uint8_t)!song_runtime_director.initialized;
    input.transport_running = clock.transport;
    input.scene_busy = (uint8_t)(scene_busy != 0);
    input.blueprint_bar = (uint8_t)(clock.bar - song_runtime_origin_bar);
    input.absolute_bar = input.blueprint_bar;
    input.phrase_index = pint(&S, P_RH_PHRASE);
    input.manual_scene_valid = song_runtime_manual_scene_pending;
    input.manual_scene = song_runtime_manual_scene;
    song_runtime_section_budget_for_bar(&song_project_work,
                                        input.blueprint_bar, section_budget);
    input.section_budget_limits = section_budget;
    /* Candidate descriptors are populated immediately before evaluation. */
    input.minimum_score = 0u;
    input.player_owned_targets = &song_runtime_ownership;

    if (!song_gesture_director_prepare(&song_runtime_director, &input,
                                       &prepared)) {
        if ((song_runtime_gesture_pool_find_state(
                SONG_GESTURE_RUNTIME_ACTIVE) != (song_gesture_runtime_t *)0 ||
             song_runtime_gesture_pool_find_state(
                SONG_GESTURE_RUNTIME_HELD) != (song_gesture_runtime_t *)0))
            song_runtime_cancel_active_gestures();
        return;
    }
    /* The Section Director consumes the manual-scene pulse only after a
       successful prepare. Retain it across any earlier failed update. */
    if (song_runtime_manual_scene_pending && prepared.section_valid)
        song_runtime_manual_scene_pending = 0u;
    /* A manual recall on the boundary already performed the scene change;
       otherwise queue the Blueprint scene for execution below. */
    if (prepared.section_valid && prepared.section.entered) {
        /* The incoming section (and its Scene recall, if present) takes priority
         * over any held Delay throw. Never restore the previous section's values. */
        song_runtime_authored_delay_section_handoff();
        song_runtime_authored_freeze_section_handoff();
        song_runtime_authored_reverb_section_handoff();
        song_runtime_authored_evolve_section_handoff();
        song_runtime_authored_spread_section_handoff();
        song_runtime_authored_rhythm_motion_section_handoff();
        song_runtime_authored_rate_section_handoff();
        song_runtime_authored_energy_section_handoff();
        song_runtime_authored_reach_section_handoff();
        song_runtime_authored_contour_section_handoff();
        song_runtime_authored_discrete_pair_section_handoff();
        song_runtime_authored_points_section_handoff();
        song_runtime_authored_motion_section_handoff();
        song_runtime_authored_prominence_section_handoff();
        song_runtime_authored_distribution_section_handoff();
        song_runtime_authored_29_34_section_handoff();
        song_runtime_authored_fuzz_section_handoff();
    }
    if (prepared.section_valid && prepared.section.scene_transition_due) {
        song_runtime_pending_scene = prepared.section.transition_scene;
        song_runtime_scene_pending = 1u;
    }
    if (prepared.section_valid && prepared.section.entered &&
        !prepared.section.scene_pretransitioned && !input.manual_scene_valid) {
        song_runtime_pending_scene = prepared.section.scene;
        song_runtime_scene_pending = 1u;
    }
    /* Section changes remain interruption boundaries for Fixed gestures.
     * Phrase and Section durations intentionally span them and terminate at
     * their own captured-duration boundary instead. */
    {
        unsigned i;
        uint8_t cancelled = 0u;
        for (i = 0u; i < SONG_GESTURE_RUNTIME_CAPACITY; ++i) {
            song_gesture_runtime_t *gesture = &song_runtime_gestures[i];
            if (gesture->state != SONG_GESTURE_RUNTIME_ACTIVE)
                continue;
            if (!prepared.section_valid ||
                (prepared.section.section_index != gesture->section_index &&
                 gesture->duration_mode == SONG_GESTURE_DURATION_FIXED) ||
                song_runtime_gesture_record_duration_elapsed(
                    gesture, &clock, &prepared)) {
                song_runtime_complete_active_gesture_record(gesture);
                cancelled = 1u;
            }
        }
        if (cancelled) {
            if (!song_runtime_cancel_dependents_without_prerequisite())
                return;
            return;
        }
    }
    /* Blueprint scene changes are arrangement-level commands. Do not wait for
       unrelated gesture slots to become idle; owned parameters remain protected
       by scene_recall_apply(). A freeze-release handoff or busy morph still
       leaves the request pending for retry. */
    if (song_runtime_scene_pending &&
        !song_runtime_authored_freeze_release_pending() && !scene_busy) {
        int scene_result = song_runtime_scene_recall_apply(
            (int)song_runtime_pending_scene, 0u, 0u);
        if (scene_result != 0)
            song_runtime_scene_pending = 0u; /* success, or an empty source scene */
        if (scene_result > 0)
            return; /* let the morph complete before evaluating gestures */
    }
    scheduler_context.transport_running = input.transport_running;
    scheduler_context.section_active = prepared.section_valid;
    scheduler_context.section_index = prepared.section.section_index;
    scheduler_context.phrase_serial = prepared.phrase_serial;
    scheduler_context.discontinuity = clock.discontinuity;
    scheduler_context.project_generation = song_runtime_generation;

    /* Each scheduler slot owns an independent notification. Capture every
     * READY result before moving on; no slot's one-shot notification is lost. */
    {
        unsigned slot;
        for (slot = 0u; slot < SONG_SCHEDULER_POOL_CAPACITY; ++slot) {
            if (!song_scheduler_pool_update_slot(&song_runtime_scheduler_pool,
                    slot, &scheduler_context, &grid, &scheduler_result))
                return;
            if (scheduler_result.cancelled) {
                uint32_t cancel_token = scheduler_result.cancel_token;
                song_gesture_runtime_t *gesture;
                (void)song_runtime_process_audio_ack();
                gesture = song_runtime_gesture_pool_find_token(cancel_token);
                if (gesture && gesture->state == SONG_GESTURE_RUNTIME_QUEUED &&
                    !song_runtime_invalidate_queued(cancel_token))
                    return;
                if (!song_gesture_director_cancel(&song_runtime_director,
                                                  cancel_token))
                    return;
                if (!song_scheduler_pool_cancel_confirm(
                        &song_runtime_scheduler_pool, cancel_token))
                    return;
                if (gesture && gesture->state == SONG_GESTURE_RUNTIME_READY) {
                    memset(gesture, 0, sizeof *gesture);
                    gesture->state = SONG_GESTURE_RUNTIME_IDLE;
                }
            }
            if (scheduler_result.start_ready &&
                !song_runtime_execute_ready(&scheduler_result))
                return;
        }
    }
    /* A pending restore has priority (the early restore path above handles
     * it); otherwise submit one READY start if the shared ack channel is free. */
    (void)song_runtime_dispatch_ready();

    /* The provider synthesizes one descriptor on demand. Authored-event
       ownership is checked per candidate before it enters Director scoring. */
    input.candidate_provider = song_runtime_candidate_provider;
    input.candidate_context = &prepared.section;
    input.candidate_count = 90u;

    if (!song_gesture_director_evaluate(&song_runtime_director, &input,
                                        &prepared, &decision))
        return;

    if (decision.has_decision) {
        /* Admission precedes scheduler reservation: rejected policies do not
         * acquire an executable slot and never evict existing gestures. */
        if (!song_runtime_interaction_admit_token(decision.reservation_token, 1)) {
            (void)song_gesture_director_cancel(&song_runtime_director,
                                               decision.reservation_token);
            return;
        }
        scheduler_decision.valid = 1u;
        scheduler_decision.candidate_id = decision.candidate_id;
        scheduler_decision.reservation_token = decision.reservation_token;
        /* The pool admits independent reservations. Any immediate start-ready
         * notification is captured as READY and dispatched through the shared
         * one-command audio channel on this or a later Director tick. */
        if (!song_scheduler_pool_accept(&song_runtime_scheduler_pool,
                                        &scheduler_decision, &scheduler_context,
                                        &grid, &scheduler_result)) {
            (void)song_gesture_director_cancel(&song_runtime_director,
                                               decision.reservation_token);
        } else if (scheduler_result.start_ready &&
                   !song_runtime_execute_ready(&scheduler_result)) {
            return;
        }
        (void)song_runtime_dispatch_ready();
    }
}

static void slot_inventory_rebuild(void)
{
    int slot;
    /* The render may still be consuming pbuf after a queued patch load. Defer
     * until the main loop sees it released rather than touching live render data. */
    if (pbuf_busy) {
        slot_inventory_pending = 1u;
        return;
    }
    slot_inventory_pending = 0u;
    memset(slot_inventory_bits, 0, sizeof slot_inventory_bits);
    for (slot = 0; slot < (int)N_PATCH; ++slot)
        slot_inventory_set(slot, slot_inventory_classify(slot));
    if (selected_project >= 0 &&
        slot_inventory_get((int)selected_project) != SLOT_SONG_PROJECT) {
        if (song_runtime_disarm())
            selected_project = -1;
    }
}

/* the power-on scale: Hijaz, unrotated, its ding on A1 (MIDI 33) */
static void start_set(int id, float v)
{
    S.target[id] = S.base[id] = S.mod[id] = v;
}
static int name_is(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}
static Scale scale_tmp __attribute__((section(".pool")));                 /* main loop only: a scale for the screen, or looked up by name */
static void start_scale(void)
{
    int i = scale_find("Hijaz");
    if (i >= 0)
        start_set(P_SCALE, ((float)i + 0.5f) / g_param_meta[P_SCALE].hi);
    start_set(P_ROTATE, 0.5f / g_param_meta[P_ROTATE].hi);
    start_set(P_ROOT, (33.0f - g_param_meta[P_ROOT].lo) / (g_param_meta[P_ROOT].hi - g_param_meta[P_ROOT].lo));
}

static void scenes_from(const patch_t *p)
{
    memcpy(scene, p->scene, sizeof scene);
    memcpy(scene_macro, p->scene_macro, sizeof scene_macro);
    scene_set = p->scene_set;
    scene_cur = 0xFF;
}

#define STARTUP_SAMPLE_TEMPLATE_MAGIC 0x3154534Du /* "MST1" */
#define STARTUP_SAMPLE_TEMPLATE_VERSION 1u

typedef struct {
    uint32_t magic;
    uint8_t version;
    uint8_t reserved[3];
    maths_sample_config_t config;
} startup_sample_template_t;

static void startup_sample_template_apply(void)
{
    startup_sample_template_t stored;
    maths_sample_entry_t entry;
    int got = plat_store_load(OBJ_SAMPLE_TEMPLATE, &stored, (uint32_t)sizeof stored);
    unsigned i;

    if (got != (int)sizeof stored || stored.magic != STARTUP_SAMPLE_TEMPLATE_MAGIC ||
        stored.version != STARTUP_SAMPLE_TEMPLATE_VERSION ||
        stored.reserved[0] || stored.reserved[1] || stored.reserved[2] ||
        !maths_sample_config_valid(&stored.config)) {
        memset(&stored, 0, sizeof stored);
        stored.magic = STARTUP_SAMPLE_TEMPLATE_MAGIC;
        stored.version = STARTUP_SAMPLE_TEMPLATE_VERSION;
        maths_sample_config_defaults(&stored.config);
        stored.config.lane[0].slot = 0u; /* kick */
        stored.config.lane[0].level = 32u; /* about 25% */
        stored.config.lane[1].slot = 1u; /* snare */
        stored.config.lane[1].level = 19u; /* about 15% */
        stored.config.lane[2].slot = 2u; /* closed hat; slot 3 is its open pair */
        stored.config.lane[2].level = 19u; /* about 15% */
        (void)plat_store_save(OBJ_SAMPLE_TEMPLATE, &stored, (uint32_t)sizeof stored);
    }

    /* Keep the persistent template intact; disable only unavailable lanes in this boot's live copy. */
    sample_config_ui = stored.config;
    if (!maths_sample_bank_ready()) {
        for (i = 0; i < MATHS_SAMPLE_EVENT_LANE; ++i)
            sample_config_ui.lane[i].slot = MATHS_SAMPLE_SLOT_NONE;
    } else {
        for (i = 0; i < 2u; ++i) {
            if (!DSP_FAR(maths_sample_bank_get)(sample_config_ui.lane[i].slot, &entry) ||
                !entry.sample_count || !entry.sample_rate)
                sample_config_ui.lane[i].slot = MATHS_SAMPLE_SLOT_NONE;
        }
        /* A hat is a closed/open pair: leave the whole lane empty unless both slots exist. */
        if (sample_config_ui.lane[2].slot == MATHS_SAMPLE_SLOT_NONE ||
            sample_config_ui.lane[2].slot + 1u >= MATHS_SAMPLE_BANK_SLOTS ||
            !DSP_FAR(maths_sample_bank_get)(sample_config_ui.lane[2].slot, &entry) ||
            !entry.sample_count || !entry.sample_rate ||
            !DSP_FAR(maths_sample_bank_get)((uint8_t)(sample_config_ui.lane[2].slot + 1u), &entry) ||
            !entry.sample_count || !entry.sample_rate)
            sample_config_ui.lane[2].slot = MATHS_SAMPLE_SLOT_NONE;
    }
    sample_config_ui.lane[MATHS_SAMPLE_EVENT_LANE].slot = MATHS_SAMPLE_SLOT_NONE;
    S.sample_config = sample_config_ui;
    for (i = 0; i < MATHS_SAMPLE_LANE_COUNT; ++i)
        DSP_FAR(maths_sample_playback_set_filter)(&S.sample_playback[i],
            S.sample_config.lane[i].low_cut, S.sample_config.lane[i].high_cut);
}

void app_init(void)
{
    int k;
    uint32_t i;
    int sn = plat_store_load(OBJ_SETTINGS, &set, sizeof set);
    if ((sn != (int)sizeof set && sn != 52 && sn != 48 && sn != (int)SET_SIZE_7 && sn != (int)SET_SIZE_6 && sn != (int)SET_SIZE_5) || set.magic != SET_MAGIC ||
        set.style >= NUM_STYLES || set.cap_pad < 4 || set.cap_pad > MAX_VOICES ||
        set.keys_to > 3 ||
        set.midi_ch > 16 || set.last_patch >= N_PATCH ||
        set.color1 >= NUI_ACCENT_COLORS || set.color2 >= NUI_ACCENT_COLORS)
        settings_defaults();
    /* caps from older firmware (32 ringing nodes; no harmonics cap): bring them into range, keep the rest */
    set.cpu2 = 1;                        /* (the second core is always used: 1.0.4 and earlier let the Load page turn it
                                            off, and kept that) */
    if (set.ver < 5) {                   /* (settings from before 1.0.5: the keys on both layers, once) */
        set.keys_to = 2;
        set.ver = 5;
    }
    if (set.ver < 6 || sn < (int)SET_SIZE_6 || set.midi_out > 2 || set.mo_drums > 2 || set.mo_sync > 3 ||
        set.mo_floor < 12 || set.mo_floor > 36 || set.mo_rate > 5 || set.mo_ch[0] > 15 || set.mo_ch[1] > 15 ||
        set.mo_ch[2] > 15 || set.mo_ch[3] > 15)
        mo_defaults();                   /* (settings from before 1.0.6: MIDI out's defaults) */
    if (sn < (int)SET_SIZE_7 || set.clk_in > 1)
        set.clk_in = 1;                  /* (1.0.12: older settings default to Clock in Follow) */
    if (sn < (int)SET_SIZE_7 || set.drum_midi > 1 || set.gen_still > 1 || set.key_lock > 1)
        set.drum_midi = set.gen_still = set.key_lock = 0;   /* sound, moving, key lock off */
    if (set.ver < 7 || set.vel < 0 || set.vel > 3) {   /* (1.0.12: Key octave's byte is now Velocity) */
        set.vel = 1;
        set.ver = 7;
    }
    if (set.ver < 8 || sn < 48 || set.eq_cut > 4 || set.eq_bass < -9 || set.eq_bass > 6 ||
        set.eq_mud > 9 || set.eq_air < -6 || set.eq_air > 9) {
        set.eq_cut = 0; set.eq_bass = 0; set.eq_mud = 0; set.eq_air = 0;
        set.ver = 8;
    }
    /* (1.0.15) Manual caps are gone: keep the saved bytes for layout, but always use full limits. */
    set.cap_nodes = GOV_MAX_ACTIVE;
    set.cap_pad = MAX_VOICES;
    /* Governor Depth now occupies this retired settings byte. */
    /* The old Load cuts page was index 3; later Setup pages move back one slot. */
    if (set.ver < 9) {
        if (set.setup_sub >= 3 && set.setup_sub <= 10)
            set.setup_sub--;
        set.ver = 9;
    }
    if (set.ver < 10) {
        set.cap_uni = 12;          /* first 12 physical keys are the lower half */
        set.rv_full = 0;           /* lower half defaults to Layer 1 */
        set.ver = 10;
    }
    if (set.cap_uni < 1 || set.cap_uni > 26) set.cap_uni = 12;
    if (set.rv_full > 1) set.rv_full = 0;
    if (set.ver < 11) {
        set.midi_perf_cc = 0;              /* new external mode commands are opt-in */
        set.ver = 11;
    }
    /* Version 12 removes the Bluetooth Setup page; preserve the selected
     * page for every later Setup item in settings saved by older firmware. */
    if (set.ver < 12) {
        if (set.setup_sub >= 2u)
            set.setup_sub--;
        set.ver = 12;
    }
    /* Version 13: retain each old theme as its original dim/hi color pair. */
    if (set.ver < 13) {
        uint8_t old_theme = set.color1 < 9u ? set.color1 : 5u;
        set.color1 = (uint8_t)(old_theme * 2u + 1u); /* old hi accent / Layer 1 */
        set.color2 = (uint8_t)(old_theme * 2u);      /* old dim accent / Layer 2 */
        set.ver = 13;
    }
    if (set.ver < 14 || set.governor_depth > 2u) {
        set.governor_depth = 1u;             /* existing users retain the validated Normal behaviour */
        set.ver = 14;
    }
    set.midi_perf_cc &= 0x0Fu;
    mo_reset();                          /* (MIDI out: nothing held) */
    midi_clear_owners();
    for (k = 0; k < (int)NKEYS; k++) {
        key_node[k] = -1;
        key_layer[k] = 0;
    }
    /* MATHS startup advertises the Both + Split keyboard feature; session changes remain available. */
    set.keys_to = 2;
    split_mode = 1;
    plat_cpu2_set(1);                    /* the second core: only now may it start (power-on, before the audio) */
    playback_mode = PLAY_MODE_PATCH;
    selected_project = -1;
    selected_project_source_slot = 0xFFu;
    song_runtime_generation = 0u;
    song_runtime_slot = -1;
    song_runtime_armed = 0u;
    song_runtime_reset_components();
    synth_init(&S, set.seed);
    voices_set_governor_depth(set.governor_depth);
    sample_config_ui = S.sample_config;
    S.clock = plat_ticks24;
    S.par_run = plat_cpu2_run;
    S.par_wait = plat_cpu2_wait;
    S.par_sync = plat_cpu2_sync;
    S.eq_cut = set.eq_cut; S.eq_bass = set.eq_bass;
    S.eq_mud = set.eq_mud; S.eq_air = set.eq_air;
    voices_eq(&S);
    S.build_defer = 1;
    S.cap_pad_voices = set.cap_pad;
    S.cap_nodes = set.cap_nodes;
    S.cap_harm = MAX_HARM;
    S.par_on = set.cpu2 && plat_cpu2_on();
    S.keys_to = set.keys_to;
    S.drum_midi = set.drum_midi;
    S.gen_still = set.gen_still;
    S.key_lock = set.key_lock;
    S.transport = 0;                     /* silent at power-on: PLAY starts the generators (the keys play at once) */
    for (i = 0; i < N_PATCH; i++) {
        uint32_t magic;
        if (plat_store_head(patch_obj((int)i), &magic, 4) == 4 && magic == PATCH_DISK_MAGIC)
            patch_here |= 1ull << i;
    }
    slot_inventory_rebuild();
    /* Cold boot always starts fresh. Saved patch slots remain available for manual loading. */
    set.last_patch = -1;
    {
        uint32_t sd = plat_ticks24();    /* (when the boot reached here, in 24 MHz ticks, with the last roll's seed) */
        sd ^= sd >> 16;
        sd *= 0x45D9F3Bu;
        sd ^= set.seed * 0x9E3779B1u;
        sd ^= sd >> 15;
        sd %= 100000u;
        set.style = STYLE_BOOM_BAP;
        set.seed = sd;
        synth_set_style(&S, STYLE_BOOM_BAP);
        synth_randomize(&S, sd, 0.0f);
        start_scale();
    }
    params_cache_all(&S);
    engine_build(&S);                    /* here, not in the render: the audio has not started */
    S.rebuild_pending = 0;
    S.duck = S.duck_tgt = 1.0f;
    (void)maths_sample_bank_init(); /* validate an optional sample bank before audio starts */
    startup_sample_template_apply(); /* global defaults apply only to the fresh cold-boot patch */
    builds++;
}

/* ------------------------------------------------------------------ text --- */
static void text_cat(char *d, const char *s)
{
    while (*d)
        d++;
    while (*s)
        *d++ = *s++;
    *d = 0;
}

static void text_cpy(char *d, const char *s, int max)
{
    int i;
    for (i = 0; s[i] && i < max - 1; i++)
        d[i] = s[i];
    d[i] = 0;
}

static void int_text(int32_t v, char *b)
{
    char t[12];
    int n = 0;
    uint32_t u = (uint32_t)(v < 0 ? -v : v);
    do
        t[n++] = (char)('0' + u % 10u);
    while ((u /= 10u) && n < 11);
    if (v < 0)
        *b++ = '-';
    while (n)
        *b++ = t[--n];
    *b = 0;
}

static void fix_text(float v, int dec, char *b)
{
    int32_t sc = dec == 0 ? 1 : dec == 1 ? 10 : dec == 2 ? 100 : 1000, w, d;
    char t[12], *e;
    int neg = v < 0.0f;
    if (neg)
        v = -v;
    w = (int32_t)(v * (float)sc + 0.5f);
    *b = 0;
    if (neg && w)
        text_cat(b, "-");
    int_text(w / sc, t);
    text_cat(b, t);
    if (dec) {
        text_cat(b, ".");
        e = b;
        while (*e)
            e++;
        for (d = sc / 10; d >= 1; d /= 10)
            *e++ = (char)('0' + (w % sc / d) % 10);
        *e = 0;
    }
}

static void num_text(float v, char *b)
{
    float a = v < 0 ? -v : v;
    fix_text(v, a >= 100.0f ? 0 : a >= 10.0f ? 1 : a >= 1.0f ? 2 : 3, b);
}

static void time_text(float s, char *b)  /* seconds: ms below one */
{
    if (s < 1.0f) {
        int_text((int32_t)(s * 1000.0f + 0.5f), b);
        text_cat(b, " ms");
    } else {
        fix_text(s, s < 10.0f ? 2 : 1, b);
        text_cat(b, " s");
    }
}

static const char *const SURF_N[] = {"Plane", "Torus", "Sphere"};
static const char *const STYLE_N[] = {
    "Wild", "Hip-hop", "Groove", "Ambient", "Cosmic", "House", "Machine", "Breakbeat", "Funk", "Latin", "Indie",
    "Chicago House", "Deep House", "Minimal", "Techno", "UK Garage", "Disco",
    "Classic Breaks", "Big Beat", "Nu-skool / Electro Breaks", "Drum & Bass",
    "Boom Bap", "Lo-fi", "West Coast", "Trap / Drill", "Southern",
    "James Brown", "Minneapolis", "New Orleans", "P-Funk", "Go-Go", "Modern Funk",
    "Motorik", "Dance-Punk", "Post-Punk", "Garage Rock", "Dream Pop", "Punk",
    "Dub", "Dub / Ska & Rocksteady", "Dub / Roots & One Drop", "Dub / Rockers & Steppers", "Dub / Digital Dancehall", "Dub / Sound System",
    "Afrobeat", "Afrobeat / Compound Rhythms", "Afrobeat / Highlife", "Afrobeat / Dance Bands", "Afrobeat / Electronic",
    "Gamelan", "Gamelan / Gong Cycles", "Gamelan / Wayang & Action", "Gamelan / Interlocking", "Gamelan / Dance & Procession",
    "Iqa", "Iqa / 4/4", "Iqa / 2/4 & 5/8", "Iqa / 3/4 & 6/8", "Iqa / 7/8", "Iqa / 9/8", "Iqa / 10/8 & 10/16", "Iqa / Gnawa",
    "Drum Kit"
};
typedef char style_n_all[sizeof STYLE_N / sizeof STYLE_N[0] == NUM_STYLES ? 1 : -1];
/* Home-only style presentation: show the parent genre and its family.
   Keep STYLE_N itself unchanged for menus, saved style IDs and engine descriptions. */
static void home_style_text(int style, char *buf, int max)
{
    const char *parent = 0;
    const char *name = STYLE_N[style % NUM_STYLES];

    if (style == STYLE_HOUSE || (style >= STYLE_CHICAGO_HOUSE && style <= STYLE_DISCO))
        parent = "House";
    else if (style == STYLE_BREAKS || (style >= STYLE_CLASSIC_BREAKS && style <= STYLE_NUSKOOL_ELECTRO_BREAKS))
        parent = "Breakbeat";
    else if (style == STYLE_HIPHOP || (style >= STYLE_BOOM_BAP && style <= STYLE_SOUTHERN))
        parent = "Hip-Hop";
    else if (style == STYLE_FUNK || (style >= STYLE_JAMES_BROWN && style <= STYLE_MODERN_FUNK))
        parent = "Funk";
    else if (style == STYLE_INDIE || (style >= STYLE_MOTORIK && style <= STYLE_PUNK))
        parent = "Indie";
    else if (style == STYLE_DUB)
        parent = "Dub";
    else if (style == STYLE_AFROBEAT)
        parent = "Afrobeat";
    else if (style == STYLE_GAMELAN)
        parent = "Gamelan";
    else if (style == STYLE_IQA)
        parent = "Iqa";

    if (!parent) {
        text_cpy(buf, name, max);
    } else {
        text_cpy(buf, parent, max);
        text_cat(buf, " / ");
        if (style == STYLE_HOUSE || style == STYLE_BREAKS || style == STYLE_HIPHOP ||
            style == STYLE_FUNK || style == STYLE_INDIE || style == STYLE_DUB ||
            style == STYLE_AFROBEAT || style == STYLE_GAMELAN || style == STYLE_IQA) {
            text_cat(buf, name);
            text_cat(buf, " other");
        } else {
            text_cat(buf, name);
        }
    }
}

static const char *const KEYS_N[] = {"Layer 1", "Layer 2", "Both layers", "Drums"};
static const char *const KEYS_SHORT_N[] = {"L1", "L2", "Both", "Drum"};
static const char *const REG_N[] = {"Octave down", "As tuned", "Octave up"};

static const char *const LFO_N[] = {"Sine", "Triangle", "Saw", "Square", "Step random", "Smooth random", "Chaos",
                                    "Rhythm", "Shape 9"};
static const char *const NOTE_N[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};

static const char *pick(const char *const *tab, int n, int i) { return i >= 0 && i < n ? tab[i] : "?"; }
#define PICK(tab, i) pick(tab, (int)(sizeof tab / sizeof tab[0]), i)

/* a parameter's full name, for the screen and a screen reader */
static float norm_of(int id);
static int ui_func(int l)  /* the Motion currently shown in the UI */
{
    int f = (int)(norm_of(LP(l, P_G1_FUNC)) * (float)NUM_GENS);
    return f < 0 ? 0 : f >= NUM_GENS ? NUM_GENS - 1 : f;
}
static void param_name(int id, char *b, int max)
{
    const char *n = g_param_meta[id].name;
    switch (id) {
    case P_FZ_SUSTAIN: n = "Fuzz sustain"; break;
    case P_FZ_TONE: n = "Fuzz tone"; break;
    case P_FZ_MIX: n = "Fuzz mix"; break;
    case P_TEMPER: n = "Temper"; break;
    case P_RH_ENGINE: n = "Rhythm"; break;
    case P_RH_DENS: n = "Density"; break;
    case P_RH_THREES: n = S.pulse_seed ? "Pulses" : "Threes"; break;
    case P_RH_FINE: n = "Fine"; break;
    case P_RH_SWING: n = "Swing"; break;
    case P_RH_TURN: n = "Turn"; break;
    case P_RH_FORM: n = "Form"; break;
    case P_RH_MOTION: n = "Motion"; break;
    case P_RH_ASSIGN: n = "Drum choice"; break;
    case P_RH_SELRATE: n = "Selector"; break;
    case P_RH_FEED: n = "Feedback"; break;
    case P_RH_COUNT: n = "Kick every"; break;
    case P_RH_PULL: n = "Pull"; break;
    case P_RH_GRIP: n = "Grip"; break;
    case P_V1_SERIES: case P_V2_SERIES: n = "Partials"; break;
    case P_RH_PHRASE: n = "Phrase"; break;
    case P_SN_FBAM: n = drum_name(1); break;
    case P_HH_FBAM: n = drum_name(2); break;
    case P_V1_CENTER: case P_V2_CENTER: n = "Center"; break;
    case P_V1_BAND: case P_V2_BAND: n = "Band"; break;
    case P_V1_TILT: case P_V2_TILT: n = "Tilt"; break;
    case P_V1_STRIDE: case P_V2_STRIDE: n = "Stride"; break;
    case P_V1_WAVE: case P_V2_WAVE: n = "Wave"; break;
    case P_V1_PHASE: case P_V2_PHASE: n = "Phase"; break;
    case P_V1_SPIN: case P_V2_SPIN: n = "Detune"; break;
    case P_V1_TONE: case P_V2_TONE: n = "Tone"; break;
    case P_V1_BLOOM: case P_V2_BLOOM: n = "Bloom"; break;
    case P_V1_WIDTH: case P_V2_WIDTH: n = "Width"; break;
    case P_D1_HOLD: case P_D2_HOLD: case P_D3_HOLD: case P_D4_HOLD: n = drum_name((id - P_D1_HOLD) / DR_STRIDE); break;
    case P_D1_VOICE: case P_D2_VOICE: case P_D3_VOICE: case P_D4_VOICE: n = "Voice"; break;
    case P_D1_ATTACK: case P_D2_ATTACK: case P_D3_ATTACK: case P_D4_ATTACK: n = "Attack"; break;
    case P_D1_CURVE: case P_D2_CURVE: case P_D3_CURVE: case P_D4_CURVE: n = "Curve"; break;
    case P_D1_BRIGHT: case P_D2_BRIGHT: case P_D3_BRIGHT: case P_D4_BRIGHT: n = "Bright"; break;
    case P_D1_SETTLE: case P_D2_SETTLE: case P_D3_SETTLE: case P_D4_SETTLE: n = "Settle"; break;
    case P_D1_SNAP: case P_D2_SNAP: case P_D3_SNAP: case P_D4_SNAP: n = "Snap"; break;
    case P_DL_TO_RV: n = "Delay into reverb"; break;
    case P_LFO_COUPLE: n = "LFO coupling"; break;
    case P_RV_FREEZE: n = "Reverb freeze"; break;
    case P_DRY: n = "Space knob"; break;
    case P_DR_NOTES: n = "Drum notes"; break;
    case P_FLT_MORPH: n = "Filter type"; break;
    case P_FLT_CUT: n = "Filter cutoff"; break;
    case P_FLT_RES: n = "Filter resonance"; break;
    case P_ROTATE: n = "Rotation (the ding)"; break;
    case P_V1_LEVEL: n = "Layer 1 level"; break;
    case P_V2_LEVEL: n = "Layer 2 level"; break;
    case P_G1_RATE: case P_G2_RATE: n = ui_func(id >= P_V2_CENTER) == GEN_PERC ? "Body" : "Rate"; break;
    case P_G1_A: case P_G1_B: case P_G2_A: case P_G2_B: {
        int l = id >= P_V2_CENTER;
        n = gen_ab_name(ui_func(l), id == LP(l, P_G1_B));
    } break;
    case P_DR_ON: n = "Drums"; break;
    case P_DR_LEVEL: n = "Drum level"; break;
    case P_DR_LAYER: n = "Drum layer"; break;
    case P_DR_SHAPE: n = "Shape by"; break;
    case P_DR_DEPTH: n = "Shape depth"; break;
    case P_DR_DUCK: n = "Kick duck"; break;
    case P_D1_LEVEL: case P_D2_LEVEL: case P_D3_LEVEL: case P_D4_LEVEL: n = drum_name((id - P_D1_LEVEL) / DR_STRIDE); break;
    case P_DR_ACCENT: n = "Accent"; break;
    case P_D1_DENS: case P_D2_DENS: case P_D3_DENS: case P_D4_DENS: n = drum_name((id - P_D1_DENS) / DR_STRIDE); break;
    case P_D1_SRC: case P_D2_SRC: case P_D3_SRC: case P_D4_SRC: n = drum_name((id - P_D1_SRC) / DR_STRIDE); break;
    case P_D1_PLACE: case P_D2_PLACE: case P_D3_PLACE: case P_D4_PLACE:
        n = drum_name((id - P_D1_PLACE) / DR_STRIDE); break;
    case P_D1_DECAY: case P_D2_DECAY: case P_D3_DECAY: case P_D4_DECAY: n = "Decay"; break;
    case P_G1_FUNC: case P_G2_FUNC: n = "Motion"; break;
    case P_G1_ENV: case P_G2_ENV: n = "Envelope"; break;
    case P_G1_ERATE: case P_G2_ERATE: n = "Envelope rate"; break;
    case P_G1_CONTOUR: case P_G2_CONTOUR: n = "Contour"; break;
    case P_G1_ROUTE: case P_G2_ROUTE: n = "Route"; break;
    case P_EVOLVE: n = "Evolve"; break;
    case P_D1_PAT: case P_D2_PAT: case P_D3_PAT: case P_D4_PAT: n = drum_name(id - P_D1_PAT); break;
    case P_D1_ROT: case P_D2_ROT: case P_D3_ROT: case P_D4_ROT: n = drum_name(id - P_D1_ROT); break;
    case P_D1_LEN: case P_D2_LEN: case P_D3_LEN: case P_D4_LEN: n = drum_name(id - P_D1_LEN); break;
    case P_D1_MUTE: case P_D2_MUTE: case P_D3_MUTE: case P_D4_MUTE: n = drum_name(id - P_D1_MUTE); break;
    case P_RH_GHOST: n = "Ghosts"; break;
    case P_RH_FILL: n = "Fills"; break;
    case P_RH_SWLEV: n = "Swing on"; break;
    case P_KEY_PULL: n = "Keys pull the points"; break;
    case P_V1_ODDEVEN: case P_V2_ODDEVEN: n = "Odd / even"; break;
    case P_V1_PLUCK: case P_V2_PLUCK: n = "Pluck"; break;
    case P_V1_DEPTH: case P_V2_DEPTH: n = "Depth (undertones)"; break;
    case P_V1_CLARITY: case P_V2_CLARITY: n = "Clarity"; break;
    case P_G1_BAL: case P_G2_BAL: n = "Balance"; break;
    case P_D1_HPLUCK: case P_D2_HPLUCK: case P_D3_HPLUCK: case P_D4_HPLUCK: n = "Pluck"; break;
    case P_D1_OE: case P_D2_OE: case P_D3_OE: case P_D4_OE: n = drum_name(id - P_D1_OE); break;
    }
    if (id >= P_LFO1_RATE && id <= P_LFO6_SYNC) {
        static const char *const W[] = {" rate", " shape", " sync"};
        char t[4] = {(char)('1' + (id - P_LFO1_RATE) / 3), 0, 0, 0};
        text_cpy(b, "LFO ", max);
        text_cat(b, t);
        text_cat(b, W[(id - P_LFO1_RATE) % 3]);
        return;
    }
    text_cpy(b, n, max);
    if (b[0] >= 'a' && b[0] <= 'z')
        b[0] = (char)(b[0] - 32);
}

static float real_of(int id, float n)
{
    const ParamMeta *m = &g_param_meta[id];
    if (n < 0.0f) n = 0.0f;
    if (n > 1.0f) n = 1.0f;
    if (m->curve == CURVE_DISC) {
        int c = (int)m->hi, i = (int)(n * (float)c);
        return (float)(i >= c ? c - 1 : i);
    }
    return m->curve == CURVE_LOG ? m->lo * fm_exp2f(n * fm_log2f(m->hi / m->lo)) : m->lo + n * (m->hi - m->lo);
}

static const char *const VEL_N[] = {"Soft", "Normal", "Hard", "Fixed"};
/* The user-facing order differs from the engine's internal P_OCTAVES indices. */
static const uint8_t OCT_ORDER[10] = {0, 1, 2, 3, 8, 9, 4, 5, 6, 7};

static void octs_text(int i, char *t, int max)
{
    char u[8];
    uint8_t dg[MAX_NODES], og[MAX_NODES];
    uint16_t pp[MAX_NODES];
    int ng, n;
    float root = 440.0f * fm_exp2f((fm_floorf(S.val[P_ROOT] + 0.5f) - 69.0f) / 12.0f);
    if (i < 0) i = 0;
    if (i > 9) i = 9;
    n = node_plan(&S.scale, root, i, dg, og, pp, &ng);
    if (S.scale.series) {
        int_text(ng, u);
        text_cpy(t, u, max);
        text_cat(t, " partials");
        return;
    }
    if (i < 4 || i >= 8) {
        int deg = S.scale.n > 0 ? S.scale.n : 1;
        int_text((ng - 1) / deg, u);
        text_cpy(t, u, max);
        text_cat(t, ng - 1 > deg ? " octaves" : " octave");
        return;
    }
    {
        int deg = S.scale.n > 0 ? S.scale.n : 1;
        int sp = n > 18 ? (int)og[18] - 18 / deg : 0;
        if (sp <= 0) {
            text_cpy(t, "Keys in a row", max);
            return;
        }
        int_text(sp, u);
        text_cpy(t, "Spread ", max);
        text_cat(t, u);
    }
}

/* True when this exact P_OCTAVES value displays "Keys in a row". */
static int octs_is_keys_in_row(int i)
{
    uint8_t dg[MAX_NODES], og[MAX_NODES];
    uint16_t pp[MAX_NODES];
    int ng, n;
    float root;

    if (i < 0) i = 0;
    if (i > 9) i = 9;
    if (S.scale.series || i < 4 || i >= 8)
        return 0;

    root = 440.0f * fm_exp2f((fm_floorf(S.val[P_ROOT] + 0.5f) - 69.0f) / 12.0f);
    n = node_plan(&S.scale, root, i, dg, og, pp, &ng);
    {
        int deg = S.scale.n > 0 ? S.scale.n : 1;
        int sp = n > 18 ? (int)og[18] - 18 / deg : 0;
        return sp <= 0;
    }
}

static int octs_step(int k, int32_t det)
{
    int pos = 0, dir = det > 0 ? 1 : -1, n = det > 0 ? (int)det : (int)-det;
    uint32_t cur;
    while (pos < 9 && OCT_ORDER[pos] != k)
        pos++;
    cur = node_plan_sig(&S, k);
    while (n--) {
        int q = pos;
        do
            q += dir;
        while (q >= 0 && q < 10 && node_plan_sig(&S, OCT_ORDER[q]) == cur);
        if (q < 0 || q >= 10)
            break;
        pos = q;
        cur = node_plan_sig(&S, OCT_ORDER[pos]);
    }
    return OCT_ORDER[pos];
}

static void value_text(int id, float n, char *b, int max)
{
    const ParamMeta *m = &g_param_meta[id];
    float v = real_of(id, n);
    int i = (int)v;
    char t[40];
    t[0] = 0;
    if (m->curve == CURVE_DISC) {
        switch (id) {
        case P_V1_SERIES: case P_V2_SERIES: {
            static const char *const SERIES_N[NUM_SERIES] = {"Natural", "Genus", "Wide"};
            text_cpy(t, SERIES_N[i >= 0 && i < NUM_SERIES ? i : 0], sizeof t);
        } break;
        case P_RH_PHRASE: text_cpy(t, phrase_name(i), sizeof t); break;
        case P_SCALE:
            scale_get(i, &scale_tmp);
            text_cpy(t, scale_tmp.name, sizeof t);
            break;
        case P_ROTATE:
            scale_get_rot(pint(&S, P_SCALE), i, &scale_tmp);
            text_cpy(t, scale_tmp.name, sizeof t);
            break;
        case P_SURFACE: text_cpy(t, PICK(SURF_N, i), sizeof t); break;
        case P_OCTAVES: octs_text(i, t, sizeof t); break;
        case P_G1_FUNC: case P_G2_FUNC: text_cpy(t, gen_name(i), sizeof t); break;
        case P_G1_ENV: case P_G2_ENV: text_cpy(t, env_name(i), sizeof t); break;
        case P_G1_ERATE: case P_G2_ERATE: {
            text_cpy(t, erate_name(i), sizeof t);
        } break;
        case P_DR_ON: text_cpy(t, i ? "On" : "Off", sizeof t); break;
        case P_DR_LAYER: text_cpy(t, drum_layer_name(i), sizeof t); break;
        case P_DR_SHAPE: { static const char *const SN[] = {"None", "Layer 1", "Layer 2"}; text_cpy(t, PICK(SN, i), sizeof t); } break;
        case P_D1_SRC: case P_D2_SRC: case P_D3_SRC: case P_D4_SRC: text_cpy(t, drum_src_name(i), sizeof t); break;
        case P_G1_ROUTE: case P_G2_ROUTE: {
            int l = id >= P_V2_CENTER;
            static const char *const RS[NUM_ROUTES] = {"Plays", "Moves ", "Adds to ", "Multiplies "};
            text_cpy(t, RS[i < NUM_ROUTES ? i : 0], sizeof t);
            if (i != ROUTE_PLAY) text_cat(t, l ? "1" : "2");
            if (l == 0 && i != ROUTE_PLAY && pint(&S, P_G2_ROUTE) != ROUTE_PLAY) text_cpy(t, "Plays (2 routes)", sizeof t);
        } break;
        case P_G1_POINTS: case P_G2_POINTS: int_text(i + 1, t); text_cat(t, i ? " points" : " point"); break;
        case P_V1_REG: case P_V2_REG: text_cpy(t, PICK(REG_N, i), sizeof t); break;
        case P_RH_ENGINE: text_cpy(t, rh_engine_name(i), sizeof t); break;
        case P_RH_ASSIGN: text_cpy(t, rh_assign_name(i), sizeof t); break;
        case P_RH_SELRATE: text_cpy(t, selrate_name(i), sizeof t); break;
        case P_RH_COUNT: int_text(i + 2, t); text_cat(t, " events"); break;
        case P_RV_FREEZE: case P_RV_TUNED: text_cpy(t, i ? "On" : "Off", sizeof t); break;
        case P_DRY: text_cpy(t, i ? "Shape" : "Effects", sizeof t); break;
        case P_LFO1_SHAPE: case P_LFO2_SHAPE: case P_LFO3_SHAPE: case P_LFO4_SHAPE: case P_LFO5_SHAPE:
        case P_LFO6_SHAPE: text_cpy(t, PICK(LFO_N, i), sizeof t); break;
        case P_LFO1_SYNC: case P_LFO2_SYNC: case P_LFO3_SYNC: case P_LFO4_SYNC: case P_LFO5_SYNC:
        case P_LFO6_SYNC: text_cpy(t, i ? "Tempo" : "Free", sizeof t); break;
        case P_D1_PAT: case P_D2_PAT: case P_D3_PAT: case P_D4_PAT: {  /* (the strip under it shows the steps) */
            int d = id - P_D1_PAT, k;
            if (!i) { text_cpy(t, "Linear", sizeof t); break; }
            if (i == PAT_CNT[d]) { text_cpy(t, "Silent", sizeof t); break; }
            const PatLine *L = &PAT_LIB[PAT_OFF[d] + i - 1];
            int_text(i, t); text_cat(t, " of "); { char u[6]; int_text(PAT_CNT[d], u); text_cat(t, u); }
            for (k = 0; k < 1; k++) if (L->len == 32) text_cat(t, ", 2 bars");
        } break;
        case P_D1_ROT: case P_D2_ROT: case P_D3_ROT: case P_D4_ROT:
            if (!i) text_cpy(t, "On time", sizeof t);
            else { text_cpy(t, "+", sizeof t); { char u[6]; int_text(i, u); text_cat(t, u); } text_cat(t, i == 1 ? " 16th" : " 16ths"); }
            break;
        case P_D1_LEN: case P_D2_LEN: case P_D3_LEN: case P_D4_LEN:
            if (!i) text_cpy(t, "Its own", sizeof t);
            else { int_text(i + 1, t); text_cat(t, " steps"); }
            break;
        case P_D1_MUTE: case P_D2_MUTE: case P_D3_MUTE: case P_D4_MUTE: text_cpy(t, pmute_name(i), sizeof t); break;
        case P_RH_SWLEV: text_cpy(t, i ? "16ths" : "8ths", sizeof t); break;
        case P_KEY_PULL: text_cpy(t, i ? "On" : "Off: notes only", sizeof t); break;
        default: {
            char u[8];
            int_text(i + 1, t);
            {
                text_cat(t, " of ");
                int_text((int32_t)m->hi, u);
                text_cat(t, u);
            }
        }
        }
    } else if (id == P_G1_A || id == P_G1_B || id == P_G2_A || id == P_G2_B) {
        int l = id >= P_V2_CENTER;
        gen_ab_text(ui_func(l), id == LP(l, P_G1_B), n, t, sizeof t);
    } else if (id == P_SN_FBAM || id == P_HH_FBAM) {
        if (n < .005f) text_cpy(t, "Off", sizeof t);
        else { int_text((int32_t)(n * 100.0f + 0.5f), t); text_cat(t, "%"); }
        if (n >= .005f && ui_func(0) != GEN_PERC && ui_func(1) != GEN_PERC) text_cat(t, "  no Perc");
    } else if (id == P_V1_CENTER || id == P_V2_CENTER) {          /* the partial the bank is centred on */
        float c = 1.0f + 11.0f * fm_powf(n, 1.6f);
        text_cpy(t, "Partial ", sizeof t); { char u[8]; fix_text(c, 1, u); text_cat(t, u); }
    } else if (id == P_V1_STRIDE || id == P_V2_STRIDE) {
        float st = 1.0f + 3.0f * n;
        if (st < 1.05f) text_cpy(t, "Every partial", sizeof t);
        else if (st > 1.95f && st < 2.05f) text_cpy(t, "Odd partials", sizeof t);
        else { text_cpy(t, "Every ", sizeof t); { char u[8]; fix_text(st, 1, u); text_cat(t, u); } }
    } else if (id == P_V1_TONE || id == P_V2_TONE) {              /* where the partials stop */
        float hz = 250.0f * fm_exp2f(6.0f * n);
        if (hz < 1000.0f) { int_text((int32_t)(hz + 0.5f), t); text_cat(t, " Hz"); }
        else { fix_text(hz * 0.001f, 1, t); text_cat(t, " kHz"); }
    } else if (id == P_V1_ODDEVEN || id == P_V2_ODDEVEN || (id >= P_D1_OE && id <= P_D4_OE)) {   /* hollow .. as is .. even */
        int pc = (int)((n < .5f ? .5f - n : n - .5f) * 200.0f + 0.5f);
        if (pc < 3) text_cpy(t, (id >= P_D1_OE) ? "None" : "As is", sizeof t);
        else { text_cpy(t, n < .5f ? "Hollow " : "Even ", sizeof t); { char u[6]; int_text(pc, u); text_cat(t, u); } text_cat(t, "%"); }
    } else if (id == P_V1_PLUCK || id == P_V2_PLUCK || (id >= P_D1_HPLUCK && id <= P_D4_HPLUCK)) {   /* its time */
        if (n <= .01f) text_cpy(t, (id >= P_D1_HPLUCK) ? "Off: the layer's" : "Off", sizeof t);
        else {
            float ms = 1500.0f * fm_exp2f(-6.0f * n);
            if (ms < 1000.0f) { int_text((int32_t)(ms + 0.5f), t); text_cat(t, " ms"); }
            else { fix_text(ms * 0.001f, 1, t); text_cat(t, " s"); }
        }
    } else if (id >= P_D1_DENS && id < P_D1_DENS + NUM_DRUMS * DR_STRIDE && (id - P_D1_DENS) % DR_STRIDE == P_D1_BRIGHT - P_D1_DENS) {
        int pc = (int)((n < .5f ? .5f - n : n - .5f) * 200.0f + 0.5f);   /* (dark .. as is .. bright) */
        if (pc < 3) text_cpy(t, "As is", sizeof t);
        else { text_cpy(t, n < .5f ? "Dark " : "Bright ", sizeof t); { char u[6]; int_text(pc, u); text_cat(t, u); } text_cat(t, "%"); }
    } else if (id == P_RV_DAMP) {                    /* how long the top rings, of the rest's decay */
        text_cpy(t, "Top ", sizeof t); { char u[6]; int_text((int32_t)((1.f - .75f * n) * 100.0f + 0.5f), u); text_cat(t, u); }
        text_cat(t, "% as long");
    } else if (id == P_DR_NOTES) {                  /* (1.0.6) Follow .. Fixed */
        int pc = (int)(n * 100.0f + 0.5f);
        if (pc <= 1) text_cpy(t, "Follow", sizeof t);
        else if (pc >= 99) text_cpy(t, "Fixed (a kit)", sizeof t);
        else { char u[6]; int_text(pc, u); text_cpy(t, u, sizeof t); text_cat(t, "% fixed"); }
    } else if (id == P_G1_BAL || id == P_G2_BAL) {  /* (dark .. balanced .. bright) */
        int pc = (int)((n < .5f ? .5f - n : n - .5f) * 200.0f + 0.5f);
        if (pc < 3) text_cpy(t, "Balanced", sizeof t);
        else { text_cpy(t, n < .5f ? "Dark " : "Bright ", sizeof t); { char u[6]; int_text(pc, u); text_cat(t, u); } text_cat(t, "%"); }
    } else if (id == P_V1_CLARITY || id == P_V2_CLARITY) {
        if (n <= .001f) text_cpy(t, "Open", sizeof t);
        else { int_text((int32_t)(n * 100.0f + 0.5f), t); text_cat(t, "%"); }
    } else if (id == P_RH_SWING) {
        int pc = (int)(n * 100.0f + 0.5f);
        int_text(pc, t);
        text_cat(t, pc < 8 ? "%  straight" : pc > 58 && pc < 75 ? "%  triplet" : pc > 92 ? "%  hard" : "%");
    } else if (id == P_RH_THREES && S.pulse_seed) {     /* (1.0.15) Linear's drawn pulses: each fraction of the bar drawn
                                                           (1/k: its k), the strongest (drawn the most) first */
        int k, j, best, bk; uint8_t pk[RH_NH], cnt[33] = {0};
        rhythm_pulses_of(S.pulse_seed, pk);
        for (j = 0; j < RH_NH - 1; j++) if (pk[j] <= 32) cnt[pk[j]]++;
        for (;;) {
            for (best = 0, bk = 0, k = 1; k <= 32; k++) if (cnt[k] > best) { best = cnt[k]; bk = k; }
            if (!best) break;
            { char u[6]; if (t[0]) text_cat(t, "  "); int_text(bk, u); text_cat(t, u); }
            cnt[bk] = 0;
        }
    } else if (id == P_RH_THREES) {
        int pc = (int)(n * 100.0f + 0.5f);
        int_text(pc, t);
        text_cat(t, pc < 20 ? "%  twos" : pc > 80 ? "%  threes" : pc > 40 && pc < 60 ? "%  3 against 4" : "%");
    } else if (id == P_TEMPER) {
        int pc = (int)(n * 100.0f + 0.5f);
        if (pc < 3) text_cpy(t, "Just", sizeof t);
        else if (pc > 97) text_cpy(t, "Equal (12-tone)", sizeof t);
        else { int_text(pc, t); text_cat(t, "% toward equal"); }
    } else if (id == P_FLT_MORPH) {
        text_cpy(t, n < 0.17f ? "Low-pass" : n < 0.4f ? "Low > band" : n < 0.6f ? "Band-pass" : n < 0.83f ? "Band > high" : "High-pass", sizeof t);
    } else if (id >= P_D1_DENS && id <= P_D4_SNAP && (id - P_D1_DENS) % DR_STRIDE == P_D1_LEVEL - P_D1_DENS) {
        if (v < 0.001f) text_cpy(t, "Off", sizeof t);
        else { int db = (int)(6.0206f * fm_log2f(v) - 0.5f); int_text(db, t); text_cat(t, " dB"); }
    } else if (id >= P_D1_DENS && id <= P_D4_SNAP && (id - P_D1_DENS) % DR_STRIDE == P_D1_PLACE - P_D1_DENS) {
        int d = (id - P_D1_DENS) / DR_STRIDE;
        if (pint(&S, DP(d, P_D1_SRC)) >= DSRC_L1) {      /* following a layer: which point */
            const GenSt *g = &S.layer[pint(&S, DP(d, P_D1_SRC)) - DSRC_L1].g;
            int np = g->npts > 0 ? g->npts : 1;
            text_cpy(t, "Point ", sizeof t); { char u[6]; int_text((int)(v * (float)(np - 1) + .5f) + 1, u); text_cat(t, u); }
        } else {                                          /* the level of the hierarchy it prefers */
            static const char *const PL[] = {"Strongest", "Strong", "Middling", "Weak", "Weakest"};
            int k = (int)(v * 4.0f + 0.5f);
            text_cpy(t, PL[k < 0 ? 0 : k > 4 ? 4 : k], sizeof t);
        }
    } else if (id >= P_D1_DENS && id <= P_D4_SNAP && (id - P_D1_DENS) % DR_STRIDE == P_D1_VOICE - P_D1_DENS) {
        if (n < 0.04f) text_cpy(t, "Lowest note", sizeof t);       /* which of the layer's sounding notes it rides */
        else if (n > 0.96f) text_cpy(t, "Highest note", sizeof t);
        else { int_text((int)(n * 100.0f + 0.5f), t); text_cat(t, "% up the notes"); }
    } else if (id >= P_D1_DENS && id <= P_D4_SNAP && (id - P_D1_DENS) % DR_STRIDE == P_D1_CURVE - P_D1_DENS) {
        if (n < 0.04f) text_cpy(t, "Exponential", sizeof t);
        else if (n > 0.96f) text_cpy(t, "Straight", sizeof t);
        else { int_text((int)(n * 100.0f + 0.5f), t); text_cat(t, "% straight"); }
    } else if (id >= P_D1_DENS && id <= P_D4_SNAP && ((id - P_D1_DENS) % DR_STRIDE == P_D1_DECAY - P_D1_DENS || (id - P_D1_DENS) % DR_STRIDE == P_D1_ATTACK - P_D1_DENS
                                                      || (id - P_D1_DENS) % DR_STRIDE == P_D1_HOLD - P_D1_DENS)) {
        if (v < 0.01f && v >= 0.001f) { fix_text(v * 1000.0f, 1, t); text_cat(t, " ms"); }   /* (attacks: tenths of a ms) */
        else time_text(v, t);
    } else if ((id == P_G1_RATE || id == P_G2_RATE) && ui_func(id == P_G2_RATE) == GEN_PERC) {
        int_text((int32_t)(150.0f * fm_exp2f(3.0f * n) + 0.5f), t);
        text_cat(t, n < 0.3f ? " Hz, tight" : n > 0.7f ? " Hz, a boom" : " Hz");
    } else if (id == P_G1_RATE || id == P_G2_RATE) {
        num_text(v, t);
        text_cat(t, " a bar");
    } else if (id == P_ROOT) {
        int nn = (int)(v + 0.5f);
        char o[6];
        text_cpy(t, NOTE_N[nn % 12], sizeof t);
        int_text(nn / 12 - 1, o);
        text_cat(t, o);
    } else if (id == P_TEMPO) {
        int_text((int32_t)(v + 0.5f), t);
        text_cat(t, " BPM");
    } else if (m->lo == 0.0f && (m->hi == 1.0f || m->hi == 1.5f || m->hi == 1.1f)) {
        int_text((int32_t)(v * 100.0f + 0.5f), t);
        text_cat(t, "%");
    } else if (id == P_RV_DECAY || id == P_RV_PRE) {
        time_text(v, t);
    } else if (id >= P_LFO1_RATE && id <= P_LFO6_SYNC &&
               (id - P_LFO1_RATE) % 3 == 0 && pint(&S, id + 2)) {
        static const char *const SY[LFO_N_SYNC] = {
            "16/1", "8/1", "4/1", "3/1", "2/1", "1/1.", "1/1",
            "1/2.", "1/2", "1/4.", "1/2T", "5/16", "1/4", "1/5",
            "1/8.", "1/4T", "1/8", "1/8T", "1/16"
        };
        int k = (int)(n * (float)LFO_N_SYNC);
        text_cpy(t, SY[k < 0 ? 0 : k > LFO_N_SYNC - 1 ? LFO_N_SYNC - 1 : k], sizeof t);
    } else {
        num_text(v, t);
        if (id == P_FLT_CUT || (id >= P_LFO1_RATE && id <= P_LFO6_SYNC))
            text_cat(t, " Hz");
        else if (id == P_CMP_THRESH)
            text_cat(t, " dB");
        else if (id == P_CMP_ATT || id == P_CMP_REL)
            text_cat(t, " ms");
        else if (id == P_CMP_RATIO)
            text_cat(t, ":1");
    }
    if (t[0] >= 'a' && t[0] <= 'z')
        t[0] = (char)(t[0] - 32);        /* names from the engine are lower case */
    text_cpy(b, t, max);
}

/* ------------------------------------------------------------------ pages --- */
/* An item on a page is a parameter (an id), a setting (V_*) or nothing (-1). A page is a few sub-pages of four
 * items each, one item a knob: K1..K4, top to bottom. SELECT moves between the sub-pages. */
enum { V_COLOR1 = 1000, V_COLOR2, V_VEL, V_MIDI_CH, V_MIDI_OUT, V_BT_ON, V_BT_DEV, V_BT_LINK, V_BT_AUTO,
       V_GOVERNOR, V_PEAK, V_STYLE, V_KEYS,
       V_MX_ROUTE, V_MX_SRC, V_MX_DST, V_MX_DEPTH,
       V_MO_TUNE, V_MO_DRUMS, V_MO_SYNC, V_MO_FLOOR, V_MO_RATE, V_MO_LEVEL, V_MO_CH1, V_MO_CH2, V_MO_CHK, V_MO_CHD,
       V_MO_KIT1, V_MO_KIT2, V_MO_KIT3, V_MO_KIT4, V_CLK_IN, V_DRUM_MIDI, V_GEN_STILL, V_KEY_LOCK,
       V_EQ_CUT, V_EQ_BASS, V_EQ_MUD, V_EQ_AIR, V_USB_RECORD, V_SPLIT_POINT, V_SPLIT_LOWER,
       V_USB_MODE,
       V_MIDI_ENV, V_MIDI_SEQ, V_MIDI_ARP, V_MIDI_LFO,
       V_SAMPLE_BASE };
enum { SAMPLE_UI_SLOT = MATHS_SAMPLE_FIELD_SLOT, SAMPLE_UI_LEVEL = MATHS_SAMPLE_FIELD_LEVEL,
       SAMPLE_UI_PITCH = MATHS_SAMPLE_FIELD_PITCH, SAMPLE_UI_LOW_CUT = MATHS_SAMPLE_FIELD_LOW_CUT,
       SAMPLE_UI_HIGH_CUT = MATHS_SAMPLE_FIELD_HIGH_CUT, SAMPLE_UI_START = MATHS_SAMPLE_FIELD_START,
       SAMPLE_UI_END = MATHS_SAMPLE_FIELD_END, SAMPLE_UI_FIELDS = 7 };
#define V_SAMPLE_ITEM(lane, field) (V_SAMPLE_BASE + 1 + (lane) * SAMPLE_UI_FIELDS + (field))
#define V_SAMPLE_FIRST (V_SAMPLE_BASE + 1)
#define V_SAMPLE_LAST  (V_SAMPLE_FIRST + MATHS_SAMPLE_LANE_COUNT * SAMPLE_UI_FIELDS - 1)
/* Runtime-only: USB starts in stereo on every boot; not part of saved settings. */
typedef struct { const char *name; int16_t it[4]; } sub_t;
#define _ (-1)
static int sub_item(const sub_t *sb, int k)
{
    int it = sb->it[k];
    if ((it == P_G1_A || it == P_G1_B) && pint(&S, P_G1_FUNC) == GEN_SEQUENCE) return -1;
    if ((it == P_G2_A || it == P_G2_B) && pint(&S, P_G2_FUNC) == GEN_SEQUENCE) return -1;
    return it;
}
static const sub_t SUB_SCALE[] = {
    {"Tuning", {P_SCALE, P_ROTATE, P_ROOT, P_OCTAVES}},
    {"Temper & surface", {P_TEMPER, P_SURFACE, _, _}},
};
static const sub_t SUB_VOICE1[] = {
    {"Tone", {P_V1_TONE, P_V1_TILT, P_V1_SPIN, P_V1_WAVE}},
    {"Spectrum", {P_V1_CENTER, P_V1_BAND, P_V1_STRIDE, P_V1_PHASE}},
    {"Voice", {P_V1_BLOOM, P_V1_WIDTH, P_V1_REG, P_V1_LEVEL}},
    {"Colour", {P_V1_ODDEVEN, P_V1_PLUCK, P_V1_DEPTH, P_V1_CLARITY}},       /* (1.0.5) */
    {"Partials", {P_V1_SERIES, _, _, _}},
};
static const sub_t SUB_GEN1[] = {
    {"Motion", {P_G1_FUNC, P_G1_A, P_G1_B, P_G1_RATE}},
    {"Points", {P_G1_POINTS, P_G1_SPREAD, P_G1_REACH, P_G1_ENERGY}},
    {"Envelope", {P_G1_ENV, P_G1_ERATE, P_G1_CONTOUR, P_G1_ROUTE}},
    {"Path view", {P_PATH_SCALE, P_PATH_ROT, P_PATH_X, P_PATH_Y}},
    {"Notes", {P_G1_BAL, P_KEY_PULL, _, _}},     /* (1.0.5: Balance; the keys' pull) */
};
static const sub_t SUB_METER[] = {           /* the rhythm and the drums it plays */
    {"Patterns", {P_D1_PAT, P_D2_PAT, P_D3_PAT, P_D4_PAT}},       /* (1.0.5: each drum's line, or Linear) */
    {"Groove", {P_RH_DENS, P_RH_SWING, P_RH_THREES, P_RH_FINE}},
    {"Pattern feel", {P_RH_GHOST, P_RH_FILL, P_RH_SWLEV, _}},
    {"Drums", {P_D1_DENS, P_D2_DENS, P_D3_DENS, P_D4_DENS}},
    {"Levels", {P_D1_LEVEL, P_D2_LEVEL, P_D3_LEVEL, P_D4_LEVEL}},
    {"Mix", {P_DR_ON, P_DR_LAYER, P_DR_LEVEL, P_DR_ACCENT}},
    {"Kick", {P_D1_VOICE, P_D1_ATTACK, P_D1_DECAY, P_D1_CURVE}},
    {"Snare", {P_D2_VOICE, P_D2_ATTACK, P_D2_DECAY, P_D2_CURVE}},
    {"Hat", {P_D3_VOICE, P_D3_ATTACK, P_D3_DECAY, P_D3_CURVE}},
    {"Tom", {P_D4_VOICE, P_D4_ATTACK, P_D4_DECAY, P_D4_CURVE}},
    {"Rhythm", {P_TEMPO, P_RH_ENGINE, P_RH_FORM, P_RH_TURN}},
    {"Phrase", {P_RH_PHRASE, _, _, _}},
    {"Drum choice", {P_RH_ASSIGN, P_RH_SELRATE, P_RH_FEED, P_RH_COUNT}},
    {"Lock & motion", {P_RH_PULL, P_RH_MOTION, P_EVOLVE, P_RH_GRIP}},
    {"Hold", {P_D1_HOLD, P_D2_HOLD, P_D3_HOLD, P_D4_HOLD}},
    {"Place", {P_D1_PLACE, P_D2_PLACE, P_D3_PLACE, P_D4_PLACE}},
    {"Shape, duck, notes", {P_DR_SHAPE, P_DR_DEPTH, P_DR_DUCK, P_DR_NOTES}},
    {"Follow", {P_D1_SRC, P_D2_SRC, P_D3_SRC, P_D4_SRC}},
    {"Rotate", {P_D1_ROT, P_D2_ROT, P_D3_ROT, P_D4_ROT}},
    {"Length", {P_D1_LEN, P_D2_LEN, P_D3_LEN, P_D4_LEN}},
    {"Mutes", {P_D1_MUTE, P_D2_MUTE, P_D3_MUTE, P_D4_MUTE}},
    {"Kick sound", {P_D1_BRIGHT, P_D1_SETTLE, P_D1_SNAP, P_D1_HPLUCK}},
    {"Kick sample", {V_SAMPLE_ITEM(0, SAMPLE_UI_SLOT), V_SAMPLE_ITEM(0, SAMPLE_UI_LEVEL), V_SAMPLE_ITEM(0, SAMPLE_UI_PITCH), _}},
    {"Kick sample 2", {V_SAMPLE_ITEM(0, SAMPLE_UI_LOW_CUT), V_SAMPLE_ITEM(0, SAMPLE_UI_HIGH_CUT), V_SAMPLE_ITEM(0, SAMPLE_UI_START), V_SAMPLE_ITEM(0, SAMPLE_UI_END)}},
    {"Snare sound", {P_D2_BRIGHT, P_D2_SETTLE, P_D2_SNAP, P_D2_HPLUCK}},
    {"Snare sample", {V_SAMPLE_ITEM(1, SAMPLE_UI_SLOT), V_SAMPLE_ITEM(1, SAMPLE_UI_LEVEL), V_SAMPLE_ITEM(1, SAMPLE_UI_PITCH), P_SN_FBAM}},
    {"Snare sample 2", {V_SAMPLE_ITEM(1, SAMPLE_UI_LOW_CUT), V_SAMPLE_ITEM(1, SAMPLE_UI_HIGH_CUT), V_SAMPLE_ITEM(1, SAMPLE_UI_START), V_SAMPLE_ITEM(1, SAMPLE_UI_END)}},
    {"Hat sound", {P_D3_BRIGHT, P_D3_SETTLE, P_D3_SNAP, P_D3_HPLUCK}},
    {"Hat sample", {V_SAMPLE_ITEM(2, SAMPLE_UI_SLOT), V_SAMPLE_ITEM(2, SAMPLE_UI_LEVEL), V_SAMPLE_ITEM(2, SAMPLE_UI_PITCH), P_HH_FBAM}},
    {"Hat sample 2", {V_SAMPLE_ITEM(2, SAMPLE_UI_LOW_CUT), V_SAMPLE_ITEM(2, SAMPLE_UI_HIGH_CUT), V_SAMPLE_ITEM(2, SAMPLE_UI_START), V_SAMPLE_ITEM(2, SAMPLE_UI_END)}},
    {"Tom sound", {P_D4_BRIGHT, P_D4_SETTLE, P_D4_SNAP, P_D4_HPLUCK}},
    {"Event Sample Sound", {V_SAMPLE_ITEM(3, SAMPLE_UI_SLOT), V_SAMPLE_ITEM(3, SAMPLE_UI_LEVEL), V_SAMPLE_ITEM(3, SAMPLE_UI_PITCH), _}},
    {"Event Sample Sound 2", {V_SAMPLE_ITEM(3, SAMPLE_UI_LOW_CUT), V_SAMPLE_ITEM(3, SAMPLE_UI_HIGH_CUT), V_SAMPLE_ITEM(3, SAMPLE_UI_START), V_SAMPLE_ITEM(3, SAMPLE_UI_END)}},
    {"Odd / even", {P_D1_OE, P_D2_OE, P_D3_OE, P_D4_OE}},          /* (1.0.5: the hit's push on its note's colour) */
};
static const sub_t SUB_GEN2[] = {
    {"Motion", {P_G2_FUNC, P_G2_A, P_G2_B, P_G2_RATE}},
    {"Points", {P_G2_POINTS, P_G2_SPREAD, P_G2_REACH, P_G2_ENERGY}},
    {"Envelope", {P_G2_ENV, P_G2_ERATE, P_G2_CONTOUR, P_G2_ROUTE}},
    {"Notes", {P_G2_BAL, _, _, _}},             /* (1.0.5) */
};
static const sub_t SUB_LFO[] = {             /* the matrix first: a route at a time (K1), what (K2), where (K3), how much (K4) */
    {"Matrix", {V_MX_ROUTE, V_MX_SRC, V_MX_DST, V_MX_DEPTH}},
    {"LFO 1", {P_LFO1_RATE, P_LFO1_SHAPE, P_LFO1_SYNC, P_LFO_COUPLE}},
    {"LFO 2", {P_LFO2_RATE, P_LFO2_SHAPE, P_LFO2_SYNC, P_LFO_COUPLE}},
    {"LFO 3", {P_LFO3_RATE, P_LFO3_SHAPE, P_LFO3_SYNC, P_LFO_COUPLE}},
    {"LFO 4", {P_LFO4_RATE, P_LFO4_SHAPE, P_LFO4_SYNC, P_LFO_COUPLE}},
    {"LFO 5", {P_LFO5_RATE, P_LFO5_SHAPE, P_LFO5_SYNC, P_LFO_COUPLE}},
    {"LFO 6", {P_LFO6_RATE, P_LFO6_SHAPE, P_LFO6_SYNC, P_LFO_COUPLE}},
};
static const sub_t SUB_FX[] = {
    {"Fuzz", {P_FZ_MIX, P_FZ_SUSTAIN, P_FZ_TONE, _}},
    {"Filter", {P_FLT_CUT, P_FLT_RES, P_FLT_MORPH, _}},
    {"Delay", {P_DL_SEND, P_DL_TIME, P_DL_FB, P_DL_TONE}},
    {"Delay 2", {P_DL_TAP, P_DL_TO_RV, _, _}},
    {"Reverb", {P_RV_SEND, P_RV_SIZE, P_RV_DECAY, P_RV_DAMP}},
    {"Space", {P_RV_PRE, P_RV_MOD, P_RV_TUNED, P_RV_FREEZE}},
    {"Compressor", {P_CMP_THRESH, P_CMP_RATIO, P_CMP_ATT, P_CMP_REL}},
    {"Output", {P_CMP_MIX, P_CMP_PUMP, P_MASTER, P_DRY}},
};
static const sub_t SUB_VOICE2[] = {
    {"Tone", {P_V2_TONE, P_V2_TILT, P_V2_SPIN, P_V2_WAVE}},
    {"Spectrum", {P_V2_CENTER, P_V2_BAND, P_V2_STRIDE, P_V2_PHASE}},
    {"Voice", {P_V2_BLOOM, P_V2_WIDTH, P_V2_REG, P_V2_LEVEL}},
    {"Colour", {P_V2_ODDEVEN, P_V2_PLUCK, P_V2_DEPTH, P_V2_CLARITY}},       /* (1.0.5) */
    {"Partials", {P_V2_SERIES, _, _, _}},
};
enum { SS_GENERAL, SS_LOAD, SS_KEYS, SS_MIDI_OUT, SS_MIDI_NOTES, SS_MIDI_CHANNELS, SS_MIDI_DRUMS, SS_EQ = 7, SS_USB = 8 };
static const sub_t SUB_SETUP[] = {
    {"General", {V_COLOR1, V_COLOR2, V_VEL, _}},
    {"Load", {V_GOVERNOR, V_PEAK, _, _}},
    {"Keys", {V_KEYS, V_DRUM_MIDI, V_GEN_STILL, V_KEY_LOCK}},
    {"MIDI out", {V_MIDI_OUT, V_MO_TUNE, V_MO_DRUMS, V_MO_SYNC}},           /* (1.0.6) */
    {"MIDI out notes", {V_MO_FLOOR, V_MO_RATE, V_MO_LEVEL, _}},
    {"MIDI out channels", {V_MO_CH1, V_MO_CH2, V_MO_CHK, V_MO_CHD}},
    {"MIDI out drum notes", {V_MO_KIT1, V_MO_KIT2, V_MO_KIT3, V_MO_KIT4}},
    {"EQ", {V_EQ_CUT, V_EQ_BASS, V_EQ_MUD, V_EQ_AIR}},
    {"USB", {V_USB_RECORD, V_USB_MODE, _, _}},
    {"Split", {V_SPLIT_POINT, V_SPLIT_LOWER, _, _}},
    {"MIDI In", {V_MIDI_CH, V_CLK_IN, V_MIDI_ENV, V_MIDI_SEQ}},
    {"MIDI Modes", {V_MIDI_ARP, V_MIDI_LFO, _, _}},
};
#undef _

enum { PG_HOME, PG_SCALE, PG_ENGINE, PG_EXCITE, PG_SEQ, PG_ARP, PG_LFO, PG_FX, PG_PAD, PG_SETUP, PG_PATCH, NPG };
typedef struct {
    const char *name;
    int btn;
    uint32_t secs;                       /* the sections REC + its button rolls and SAVE + its button locks */
    const sub_t *sub;
    int nsub;
} page_t;
#define NS(a) ((int)(sizeof(a) / sizeof((a)[0])))
static const page_t PAGES[NPG] = {
    {"Perform", B_HOME, ROLL_KNOBS, 0, 0},
    {"Scale", B_SEL, 1u << SEC_SCALE, SUB_SCALE, NS(SUB_SCALE)},
    {"Voice 1", B_ENV, 1u << SEC_VOICE1, SUB_VOICE1, NS(SUB_VOICE1)},
    {"Layer 1", B_EDIT, 1u << SEC_GEN1, SUB_GEN1, NS(SUB_GEN1)},
    {"Drums", B_SEQ, 1u << SEC_DRUMS | 1u << SEC_METER, SUB_METER, NS(SUB_METER)},
    {"Layer 2", B_ARP, 1u << SEC_GEN2, SUB_GEN2, NS(SUB_GEN2)},
    {"Modulation", B_LFO, 1u << SEC_LFO, SUB_LFO, NS(SUB_LFO)},
    {"Effects", B_FX, 1u << SEC_FX, SUB_FX, NS(SUB_FX)},
    {"Voice 2", B_GLO, 1u << SEC_VOICE2, SUB_VOICE2, NS(SUB_VOICE2)},
    {"Setup", B_HOME, 0, SUB_SETUP, NS(SUB_SETUP)},
    {"Patches", B_SAVE, 0, 0, 0},        /* a SAVE tap: the banks, the slots, the settings (draw_patches) */
};

/* The PLAY-held white keys, in 4x4 screen order: rows, left to right. */
enum { PK_MBANK, PK_MPAD, PK_MDRUM, PK_MSEQ,
       PK_S1, PK_S2, PK_S3, PK_S4,
       PK_FILL, PK_LATCH, PK_FREEZE, PK_LOCK,
       PK_TAP, PK_DKEYS, PK_PANIC, PK_UNDO, PK_NONE };
static const char *const PK_N[] = {"Layer 1", "Layer 2", "Drums", "Generators",
                                   "Scene 1", "Scene 2", "Scene 3", "Scene 4",
                                   "Fill", "Latch", "Freeze", "Lock",
                                   "Tap", "Drum keys", "Panic", "Undo"};
static const uint8_t WK[16] = PLAT_WHITE_KEYS;
static const uint8_t BK[11] = PLAT_BLACK_KEYS;

static int black_key_step(uint32_t k)
{
    int i;
    for (i = 0; i < 11; i++)
        if (BK[i] == k)
            return i < 5 ? i - 5 : i - 4;
    return 0;
}

static struct {
    int page, sub[NPG], prev_page;      /* prev_page: where a SAVE tap on the Patches page goes back to */
    uint32_t btn, keys;
    uint32_t rec_t, home_t, save_t, play_t, rec_tap;   /* rec_tap: a REC tap waiting to see if a second follows */
    uint8_t rec_used, home_used, save_used, play_used;
    uint8_t sel_pending, sel_used;
    /* Home Perform modes: 0 normal, 1 envelopes, 2 arpeggiator, 3 drums,
     * 4 LFO routes, 5 FX Performance. */
    uint8_t perf_mode, perf_moved;
    uint16_t fx_perf_keys;           /* FX-screen keys currently held */
    uint8_t fx_filter_active;        /* 1 low-pass, 2 high-pass; zero means no override */
    float fx_filter_saved_cut, fx_filter_saved_morph;
    uint32_t perf_flash_t;
    /* Map retains its existing LFO-held overlay gesture. */
    uint32_t lfo_t;
    uint8_t map_view;                 /* full-screen map is a Perform display mode */
    uint8_t map_tempo_show;
    uint32_t map_tempo_t;
    uint8_t map_info_show;
    uint32_t map_info_t;
    char map_info_text[40];
    uint8_t oct_pending, oct_combo;     /* defer OCT +/- until release; both together form a gesture */
    uint8_t sel_oct_combo;              /* SEL + one OCT: scale navigation */
    char msg[2][40];
    uint32_t msg_until;
    uint8_t redraw;
    int pend_id;                         /* a structural edit waits for the knob to rest: each one is a rebuild */
    float pend_v;
    uint32_t pend_t;
    uint32_t edit_t[4];
    /* performance */
    uint8_t latch, mute[4], fill, keys_prev;
    uint8_t fill_release_pending, fill_owner_g1, fill_owner_g2;
    uint8_t fill_manual_mask;
    uint16_t play_perf_keys;          /* keys pressed as PLAY performance modifiers; release only those */
    uint8_t vocab_recording, vocab_targets, vocab_full;
    uint8_t roll_pend;                  /* 1: a style roll waits for PRESET to rest; 2: a seed for ALGO */
    uint32_t roll_t, seed_pend;
    uint8_t glo_pending, seed_entry, seed_count;
    uint32_t glo_t, seed_value;
    float fill_dens, fill_rat;
    uint32_t tap_t[4];
    int ntap;
    uint32_t scene_down_t[NSCENE];       /* raw press timestamps; zero is a valid timestamp */
    uint8_t scene_stored[NSCENE];
    uint8_t scene_down_mask;             /* scene keys currently held with PLAY */
    /* Bluetooth */
    int bt_sel;
    /* the matrix page: the route shown */
    int mx_sel;
    /* profiler */
    uint32_t pf_last[PROF_N], pf_blocks_last, pf_t;
    uint32_t pf_us[PROF_N], pf_peak_us, pf_peak_hold, pf_cpu;
} ui;

/* Stage 12D: Event 25 — project-triggered one-shot sample.
 * K3 selects a global sample-bank slot (0..31); K4 and event duration are unused.
 * The Event Sample lane supplies level, pitch, filters and trim. Its saved slot
 * is deliberately not changed. This action owns no gesture or executor state.
 */
static void song_runtime_authored_sample_trigger_update(
    const song_event_player_result_t *event_result, uint8_t allow_start)
{
    unsigned i, count;
    if (!allow_start || !song_runtime_playback || !event_result ||
        !event_result->started)
        return;
    count = event_result->started;
    if (count > SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY)
        count = SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY;
    for (i = 0u; i < count; ++i) {
        unsigned index = event_result->started_indices[i];
        const song_project_event_t *event;
        const song_event_definition_t *definition;
        if (index >= SONG_PROJECT_MAX_EVENTS)
            continue;
        event = &song_project_work.events[index];
        /* A one-grid-unit event can already be COMPLETE in this same update;
         * started_indices still records its exact trigger opportunity. */
        if (event->type != SONG_EVENT_ID_25)
            continue;
        definition = song_event_definition(event->type);
        if (!definition ||
            definition->parameter_model != SONG_EVENT_PARAM_SCALAR ||
            definition->boundary != SONG_EVENT_BOUNDARY_NONE ||
            event->position >= 16u ||
            event->param_a >= MATHS_SAMPLE_BANK_SLOTS || event->param_b != 0u ||
            (event->flags & (uint8_t)~SONG_PROJECT_EVENT_FLAGS_MASK) != 0u ||
            (event->flags & SONG_PROJECT_EVENT_FLAG_DISABLED))
            continue;
        (void)cmd(C_SAMPLE_TRIGGER, event->param_a, 0u, 0.0f, 0u);
    }
}

/* Stage 12D: Event 27 — independent Layer 1 / Layer 2 presence.
 * Stored values are binary: 0 = On, 1 = Muted. C_LAYER uses the inverse
 * convention (1.0 = On, 0.0 = Muted). Each layer is independently owned;
 * a manual mute/unmute releases only that layer. The global Generators mute
 * (C_MUTESEQ) is deliberately unrelated. The selected state persists after
 * normal event completion; cancellation/discontinuity simply releases slots.
 */
static void song_runtime_authored_presence_update(
    const song_event_player_result_t *event_result,
    const song_clock_snapshot_t *clock, uint8_t allow_start)
{
    unsigned i, count;
    if (!allow_start || !clock || !clock->transport || !song_runtime_playback) {
        for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
            song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
            if (slot->active && slot->event_id == SONG_EVENT_ID_27)
                song_runtime_authored_executor_release(slot);
        }
        return;
    }

    /* Retire stale slots first. A completed event still retries any target
       whose C_LAYER command could not enter the command queue. */
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        unsigned target;
        uint8_t state;
        if (!slot->active || slot->event_id != SONG_EVENT_ID_27)
            continue;
        if (slot->project_generation != song_runtime_generation ||
            slot->discontinuity != clock->discontinuity) {
            song_runtime_authored_executor_release(slot);
            continue;
        }
        state = song_event_player_state(&song_runtime_event_player, slot->event_index);
        if (state != SONG_EVENT_PLAYER_ACTIVE && state != SONG_EVENT_PLAYER_COMPLETE) {
            song_runtime_authored_executor_release(slot);
            continue;
        }
        for (target = 0u; target < slot->target_count && target < 2u; ++target) {
            unsigned layer = slot->target_param[target];
            float value = slot->value[target * 3u + 1u];
            if (!(slot->owns_mask & (uint8_t)(1u << target)))
                continue;
            if (layer >= NUM_LAYERS)
                continue;
            if (slot->value[target * 3u + 2u] != value &&
                cmd(C_LAYER, layer, 0u, value, 0u)) {
                ui.mute[layer] = (uint8_t)(value < 0.5f);
                slot->value[target * 3u + 2u] = value;
                ui.redraw = 1u;
            }
        }
        if (state == SONG_EVENT_PLAYER_COMPLETE) {
            uint8_t pending = 0u;
            for (target = 0u; target < slot->target_count && target < 2u; ++target)
                if ((slot->owns_mask & (uint8_t)(1u << target)) &&
                    slot->value[target * 3u + 2u] != slot->value[target * 3u + 1u])
                    pending = 1u;
            if (!pending)
                song_runtime_authored_executor_release(slot);
        }
    }

    if (!song_runtime_gesture_pool_all_idle() ||
        song_scheduler_pool_pending_count(&song_runtime_scheduler_pool) || !event_result || !event_result->started)
        return;
    count = event_result->started;
    if (count > SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY)
        count = SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY;
    for (i = 0u; i < count; ++i) {
        unsigned index = event_result->started_indices[i];
        const song_project_event_t *event;
        song_authored_executor_slot_t *slot;
        uint8_t own_l1, own_l2;
        if (index >= SONG_PROJECT_MAX_EVENTS)
            continue;
        event = &song_project_work.events[index];
        if (!song_runtime_authored_pair_event_valid(index, SONG_EVENT_ID_27, &event) ||
            event->param_a > 1u || event->param_b > 1u ||
            song_runtime_authored_executor_find(song_runtime_authored_executor_pool,
                index, SONG_EVENT_ID_27))
            continue;
        own_l1 = (uint8_t)(!song_runtime_has_layer(0u) &&
            !song_runtime_authored_executor_has_layer(0u));
        own_l2 = (uint8_t)(!song_runtime_has_layer(1u) &&
            !song_runtime_authored_executor_has_layer(1u));
        if (!own_l1 && !own_l2)
            continue;
        slot = song_runtime_authored_executor_alloc(
            song_runtime_authored_executor_pool, index, SONG_EVENT_ID_27);
        if (!slot)
            continue;
        slot->target_count = 2u;
        slot->target_param[0] = 0u;
        slot->target_param[1] = 1u;
        slot->owns_mask = (uint8_t)((own_l1 ? 1u : 0u) | (own_l2 ? 2u : 0u));
        slot->project_generation = song_runtime_generation;
        slot->discontinuity = clock->discontinuity;
        slot->value[1] = event->param_a ? 0.0f : 1.0f;
        slot->value[2] = -1.0f; /* command not yet accepted */
        slot->value[4] = event->param_b ? 0.0f : 1.0f;
        slot->value[5] = -1.0f; /* command not yet accepted */
    }

    /* Apply newly allocated targets in this same update; failed commands remain
       pending in their slots and are retried on subsequent runtime ticks. */
    for (i = 0u; i < SONG_AUTHORED_EXECUTOR_CAPACITY; ++i) {
        song_authored_executor_slot_t *slot = &song_runtime_authored_executor_pool[i];
        unsigned target;
        if (!slot->active || slot->event_id != SONG_EVENT_ID_27 ||
            slot->project_generation != song_runtime_generation ||
            slot->discontinuity != clock->discontinuity ||
            song_event_player_state(&song_runtime_event_player, slot->event_index) !=
                SONG_EVENT_PLAYER_ACTIVE)
            continue;
        for (target = 0u; target < slot->target_count && target < 2u; ++target) {
            unsigned layer = slot->target_param[target];
            float value = slot->value[target * 3u + 1u];
            if (!(slot->owns_mask & (uint8_t)(1u << target)) || layer >= NUM_LAYERS)
                continue;
            if (slot->value[target * 3u + 2u] != value &&
                cmd(C_LAYER, layer, 0u, value, 0u)) {
                ui.mute[layer] = (uint8_t)(value < 0.5f);
                slot->value[target * 3u + 2u] = value;
                ui.redraw = 1u;
            }
        }
    }
}


/* Home Perform envelope-history graphics are sampled only in ENV mode. */
static uint8_t home_env_clear = 1;

#define VOCAB_MAX 16
static uint8_t vocab_notes[NUM_LAYERS][VOCAB_MAX];
static uint8_t vocab_count[NUM_LAYERS];

static uint32_t rng_ui = 0x1234567u;
static uint32_t rnd(void)
{
    rng_ui ^= rng_ui << 13;
    rng_ui ^= rng_ui >> 17;
    rng_ui ^= rng_ui << 5;
    return rng_ui;
}

void app_say(const char *a, const char *b)
{
    char t[84];
    text_cpy(ui.msg[0], a ? a : "", sizeof ui.msg[0]);
    text_cpy(ui.msg[1], b ? b : "", sizeof ui.msg[1]);
    ui.msg_until = plat_ms() + 1400u;
    ui.redraw = 1;
    if (ann_on()) {
        t[0] = 0;
        text_cat(t, ui.msg[0]);
        if (ui.msg[1][0]) {
            text_cat(t, " ");
            text_cat(t, ui.msg[1]);
        }
        ann_say(t, 0, ANN_NOW);
    }
}

static void vocab_note(int nd, uint8_t layer_mask)
{
    if (!ui.vocab_recording || nd < 0 || nd >= MAX_NODES)
        return;
    layer_mask &= ui.vocab_targets;
    for (int l = 0; l < NUM_LAYERS; l++) {
        uint8_t bit = (uint8_t)(1u << l);
        if (!(layer_mask & bit))
            continue;
        if (vocab_count[l] < VOCAB_MAX) {
            vocab_notes[l][vocab_count[l]++] = (uint8_t)nd;
        } else if (!(ui.vocab_full & bit)) {
            ui.vocab_full |= bit;
            app_say("Vocabulary full", l ? "Layer 2: 16 notes" : "Layer 1: 16 notes");
        }
    }
}

static void vocab_toggle(void)
{
    if (!ui.vocab_recording) {
        uint8_t targets = set.keys_to == 3 ? 0 :
                          set.keys_to == 2 ? 3 :
                          set.keys_to < NUM_LAYERS ? (uint8_t)(1u << set.keys_to) : 0;
        if (!targets) {
            app_say("Pitch vocabulary", "Select a synth layer, not drums");
            return;
        }
        if (q_w - q_r > QN - ((targets & 1u ? 1u : 0u) + (targets & 2u ? 1u : 0u))) {
            app_say("Vocabulary", "Command queue busy");
            return;
        }
        ui.vocab_targets = targets;
        ui.vocab_full = 0;
        for (int l = 0; l < NUM_LAYERS; l++) {
            if (targets & (1u << l)) {
                vocab_count[l] = 0;
                if (!cmd(C_VOCAB, (uint32_t)l, 0, 0.0f, 0)) {
                    app_say("Vocabulary", "Command queue busy");
                    return;
                }
            }
        }
        ui.vocab_recording = 1;
        app_say("Pitch vocabulary", targets == 3 ? "Recording both layers" :
                targets == 1 ? "Recording Layer 1" : "Recording Layer 2");
    } else {
        int any_notes = 0;
        uint32_t needed = 5u * ((ui.vocab_targets & 1u ? 1u : 0u) + (ui.vocab_targets & 2u ? 1u : 0u));
        if (q_w - q_r > QN - needed) {
            app_say("Vocabulary", "Command queue busy");
            return;
        }
        for (int l = 0; l < NUM_LAYERS; l++) {
            if (ui.vocab_targets & (1u << l)) {
                if (vocab_count[l]) any_notes = 1;
                for (int chunk = 0; chunk < 4; chunk++) {
                    uint32_t packed = 0;
                    for (int i = 0; i < 4; i++) {
                        uint32_t ix = (uint32_t)chunk * 4u + (uint32_t)i;
                        if (ix < vocab_count[l])
                            packed |= (uint32_t)vocab_notes[l][ix] << (i * 8);
                    }
                    if (!cmd(C_VOCAB_DATA, (uint32_t)l, (uint32_t)chunk, 0.0f, packed)) {
                        app_say("Vocabulary", "Command queue busy");
                        return;
                    }
                }
                uint32_t mask = 0;
                for (int i = 0; i < vocab_count[l]; i++)
                    mask |= 1u << vocab_notes[l][i];
                if (!cmd(C_VOCAB, (uint32_t)l, vocab_count[l], 0.0f, mask)) {
                    app_say("Vocabulary", "Command queue busy");
                    return;
                }
            }
        }
        ui.vocab_recording = 0;
        app_say("Pitch vocabulary", any_notes ? "Vocabulary active" : "No notes recorded");
    }
}

static int flush_pending_structural(void);

static float norm_of(int id)
{
    return ui.pend_id == id ? ui.pend_v : S.target[id];
}

static void transpose_root(int steps)
{
    const ParamMeta *m = &g_param_meta[P_ROOT];
    int root, next;
    float nv;

    root = (int)(real_of(P_ROOT, norm_of(P_ROOT)) + 0.5f);
    next = clamp(root + steps, (int)m->lo, (int)m->hi);
    if (next == root)
        return;

    nv = ((float)next - m->lo) / (m->hi - m->lo);

    if (ui.pend_id >= 0 && ui.pend_id != P_ROOT &&
        !flush_pending_structural())
        return;

    ui.pend_id = P_ROOT;
    ui.pend_v = nv;
    ui.pend_t = plat_ms();
    ui.redraw = 1;
}

/* ------------------------------------------------------------------ settings items --- */
/* Keep a staged structural edit until its command is actually accepted. */
static int flush_pending_structural(void)
{
    if (ui.pend_id < 0)
        return 1;
    if (!cmd(C_PARAM, 0u, (uint32_t)ui.pend_id, ui.pend_v, 0u))
        return 0;
    ui.pend_id = -1;
    return 1;
}

static int bt_list(int i, char *name)    /* the device list: what a scan found, else the ones remembered */
{
    int st = bta_state();
    if (st == PLAT_BTA_FOUND || st == PLAT_BTA_SCANNING)
        return bta_found(i, name);
    return bta_known(i, name);
}

static int bt_count(void)
{
    char n[17];
    int i = 0;
    while (i < 8 && bt_list(i, n))
        i++;
    return i;
}

/* ------------------------------------------------------------------ the matrix page --- */
/* 24 routes, a source to a destination at a depth (-100..+100% of the destination's range; on a knob, of its turn).
 * The sources in the engine's order; the destinations: the four knobs, then the LFOs, the layers' generators, the
 * voices, the drums, the rhythm, the effects (every parameter the matrix may move but the master level). */
static const char *const MXS_N[] = {"None", "LFO 1", "LFO 2", "LFO 3", "LFO 4", "LFO 5", "LFO 6", "Timbre knob",
                                    "Groove knob", "Space knob", "Motion knob", "Output level", "Layer 1 onsets",
                                    "Random (a bar)", "Path X", "Path Y", "Velocity", "Layer 1 motion", "Layer 2 motion"};
typedef char mxs_n_check[sizeof MXS_N / sizeof MXS_N[0] == NUM_SRC ? 1 : -1];
static uint8_t mx_dl[MOD_NUM_DST];
static int mx_ndl;

static void mx_list(void)
{
    static const uint8_t ORD[] = {SEC_LFO, SEC_GEN1, SEC_GEN2, SEC_VOICE1, SEC_VOICE2, SEC_DRUMS, SEC_METER, SEC_FX, SEC_SCALE};
    int k, i, n = 0;
    if (mx_ndl)
        return;
    for (k = 0; k < NUM_MACRO; k++)
        mx_dl[n++] = (uint8_t)(MOD_DST_KNOB + k);
    for (k = 0; k < (int)sizeof ORD; k++)
        for (i = 0; i < NUM_PARAMS; i++)
            if (g_param_meta[i].section == ORD[k] && g_param_meta[i].moddable && i != P_MASTER)
                mx_dl[n++] = (uint8_t)i;
    mx_ndl = n;
}

static int mx_index(int dst)
{
    int i;
    mx_list();
    for (i = 0; i < mx_ndl; i++)
        if (mx_dl[i] == dst)
            return i;
    return -1;
}

static void cat_lower(char *b, const char *t)
{
    char u[32];
    text_cpy(u, t, sizeof u);
    if (u[0] >= 'A' && u[0] <= 'Z')
        u[0] = (char)(u[0] + 32);
    text_cat(b, u);
}

/* a destination's name with its place: "Kick decay", "LFO 3 rate", "Layer 2 rate", "Space knob" */
static void mx_dst_name(int d, char *b, int max)
{
    char t[32];
    const char *pre = 0;
    if (d >= MOD_DST_KNOB && d < MOD_NUM_DST) {
        text_cpy(b, knob_name(d - MOD_DST_KNOB), max);
        text_cat(b, " knob");
        return;
    }
    if (d < 0 || d >= NUM_PARAMS) {
        text_cpy(b, "-", max);
        return;
    }
    param_name(d, t, sizeof t);
    switch (g_param_meta[d].section) {
    case SEC_VOICE1: pre = d == P_V1_LEVEL ? 0 : "Voice 1 "; break;
    case SEC_VOICE2: pre = d == P_V2_LEVEL ? 0 : "Voice 2 "; break;
    case SEC_GEN1: pre = d >= P_PATH_SCALE && d <= P_PATH_Y ? 0 : "Layer 1 "; break;
    case SEC_GEN2: pre = "Layer 2 "; break;
    case SEC_METER: pre = "Rhythm "; break;
    case SEC_DRUMS:
        {   /* a drum's own: its name, then what (the per-drum blocks, the patterns' and the hits' colour by fours) */
            int dn = d >= P_D1_DENS && d < P_D1_DENS + NUM_DRUMS * DR_STRIDE ? (d - P_D1_DENS) / DR_STRIDE
                   : d >= P_D1_PAT && d <= P_D4_MUTE ? (d - P_D1_PAT) % NUM_DRUMS
                   : d >= P_D1_OE && d <= P_D4_HPLUCK ? (d - P_D1_OE) % NUM_DRUMS
                   : d == P_SN_FBAM ? 1 : d == P_HH_FBAM ? 2 : -1;
            if (dn >= 0) {
                text_cpy(b, drum_name(dn), max);
                text_cat(b, " ");
                cat_lower(b, g_param_meta[d].name);
                return;
            }
        }
        pre = d == P_DR_ACCENT ? "Drum " : 0;
        break;
    case SEC_LFO:
        if (d != P_LFO_COUPLE) {
            char u[4];
            int_text((d - P_LFO1_RATE) / (P_LFO2_RATE - P_LFO1_RATE) + 1, u);
            text_cpy(b, "LFO ", max);
            text_cat(b, u);
            text_cat(b, " rate");
            return;
        }
        break;
    }
    if (pre) {
        text_cpy(b, pre, max);
        cat_lower(b, t);
    } else
        text_cpy(b, t, max);
}

/* an edit to the route shown: sent to the engine, and written here so the screen (and the next turn) sees it at once
 * (depth, then destination, then source: an interrupt between them sees, for a tick, a route that could have been) */
static void mx_edit(int it, int32_t det)
{
    ModSlot m = S.slot[ui.mx_sel];
    int d = det > 0 ? 1 : -1;
    mx_list();
    if (it == V_MX_SRC) {
        int was = m.src;
        m.src = (uint8_t)clamp((int)m.src % NUM_SRC + d, 0, NUM_SRC - 1);
        if (!was && m.src) {             /* a new route: somewhere to go, and enough to hear */
            if (mx_index(m.dst) < 0)
                m.dst = mx_dl[0];
            if (m.depth == 0.0f)
                m.depth = 0.25f;
        }
    } else if (!m.src) {
        return;
    } else if (it == V_MX_DST) {
        int i = mx_index(m.dst);
        i = i < 0 ? 0 : clamp(i + (det > 1 || det < -1 ? 4 * d : d), 0, mx_ndl - 1);
        m.dst = mx_dl[i];
    } else {
        float v = m.depth + (float)det * (det > 1 || det < -1 ? 0.05f : 0.01f);
        v = fm_clampf(v, -1.0f, 1.0f);
        m.depth = (float)(int32_t)(v * 100.0f + (v < 0.0f ? -0.5f : 0.5f)) * 0.01f;   /* whole percents */
    }
    if (cmd(C_SLOT, (uint32_t)ui.mx_sel, (uint32_t)m.src << 8 | m.dst, m.depth, 0)) {
        S.slot[ui.mx_sel].depth = m.depth;
        S.slot[ui.mx_sel].dst = m.dst;
        BARRIER();
        S.slot[ui.mx_sel].src = m.src;
        song_runtime_claim_mod_route((unsigned)ui.mx_sel);
    }
}

static void item_name(int it, char *b, int max)
{
    if (it >= V_SAMPLE_FIRST && it <= V_SAMPLE_LAST) {
        unsigned field = (unsigned)(it - V_SAMPLE_FIRST) % SAMPLE_UI_FIELDS;
        static const char *const names[SAMPLE_UI_FIELDS] = {
            "Sample", "Level", "Pitch", "HPF", "LPF", "Start point", "End point"
        };
        text_cpy(b, names[field], max);
        return;
    }
    if (it == P_SN_FBAM || it == P_HH_FBAM) {
        text_cpy(b, "FBAM", max);
        return;
    }
    static const char *const N[] = {"Color 1", "Color 2", "Velocity", "MIDI channel", "Notes", "Bluetooth",
                                    "Device", "Connection", "Reconnect at power-on", "Governor", "Peak",
                                    "Style", "Keys play", "Route", "Source", "Destination", "Depth",
                                    "Tuning", "Drums", "Knobs and clock", "Note floor", "Notes a second",
                                    "Level", "Layer 1 channel", "Layer 2 channel", "Keys channel", "Drums channel",
                                    "Kick note", "Snare note", "Hat note", "Tom note", "Clock in",
                                    "Drums", "Stopped", "Key lock", "Low cut", "Bass", "Mud", "Air", "Recording mode", "Split point", "Lower half",
                                    "USB mode",
                                    "ENV CC 25", "SEQ CC 26", "ARP CC 27", "LFO CC 28"};
    if (it >= V_COLOR1)
        text_cpy(b, N[it - V_COLOR1], max);
    else if (it >= 0)
        param_name(it, b, max);
    else
        b[0] = 0;
}

/* the item's value as text, and where its bar sits (0..1; -1: no bar) */
static float item_value(int it, char *b, int max)
{
    char t[24];
    b[0] = 0;
    if (it >= V_SAMPLE_FIRST && it <= V_SAMPLE_LAST) {
        unsigned index = (unsigned)(it - V_SAMPLE_FIRST);
        unsigned lane_index = index / SAMPLE_UI_FIELDS;
        unsigned field = index % SAMPLE_UI_FIELDS;
        const maths_sample_lane_config_t *lane = &sample_config_ui.lane[lane_index];
        if (field == SAMPLE_UI_SLOT) {
            maths_sample_entry_t entry;
            if (lane->slot == MATHS_SAMPLE_SLOT_NONE) text_cpy(b, "Off", max);
            else if (maths_sample_bank_get(lane->slot, &entry)) {
                char number[8], sample_name[MATHS_SAMPLE_NAME_BYTES + 1u];
                int_text((int32_t)lane->slot + 1, number);
                memcpy(sample_name, entry.name, MATHS_SAMPLE_NAME_BYTES);
                sample_name[MATHS_SAMPLE_NAME_BYTES] = 0;
                text_cpy(b, number, max); text_cat(b, ": ");
                text_cat(b, sample_name);
            } else {
                char number[16];
                int_text((int32_t)lane->slot + 1, number);
                text_cpy(b, "Slot ", max); text_cat(b, number); text_cat(b, " (empty)");
            }
            return lane->slot == MATHS_SAMPLE_SLOT_NONE ? 0.f : (float)lane->slot / 31.f;
        }
        if (field == SAMPLE_UI_LEVEL) {
            int_text((int32_t)((unsigned)lane->level * 100u / 127u), b); text_cat(b, "%");
            return (float)lane->level / 127.f;
        }
        if (field == SAMPLE_UI_PITCH) {
            int cents = lane->pitch_cents, magnitude = cents < 0 ? -cents : cents;
            if (cents > 0) text_cpy(b, "+", max);
            if (cents < 0) text_cpy(b, "-", max);
            int_text(magnitude / 100, t); text_cat(b, t); text_cat(b, " st");
            if (magnitude % 100) { int_text(magnitude % 100, t); text_cat(b, " "); text_cat(b, t); text_cat(b, "c"); }
            return (float)(cents + 2400) / 4800.f;
        }
        if (field == SAMPLE_UI_LOW_CUT || field == SAMPLE_UI_HIGH_CUT) {
            uint8_t value = field == SAMPLE_UI_LOW_CUT ? lane->low_cut : lane->high_cut;
            if (!value) text_cpy(b, "Off", max); else { int_text(value, b); }
            return (float)value / 127.f;
        }
        if (field == SAMPLE_UI_START || field == SAMPLE_UI_END) {
            uint16_t value = field == SAMPLE_UI_START ? lane->start : lane->end;
            if (field == SAMPLE_UI_END && value == 0xFFFFu) text_cpy(b, "100%", max);
            else { int_text((int32_t)((unsigned)value * 100u / 65535u), b); text_cat(b, "%"); }
            return (float)value / 65535.f;
        }
    }
    if (it >= 0 && it < NUM_PARAMS) {
        value_text(it, norm_of(it), b, max);
        if (it == P_RH_THREES && S.pulse_seed)
            return (float)(S.pulse_seed - 1u) / 254.0f;
        return norm_of(it);
    }
    switch (it) {
    case V_SPLIT_POINT: int_text(set.cap_uni, b); return -1.0f;
    case V_SPLIT_LOWER: text_cpy(b, set.rv_full ? "Layer 2" : "Layer 1", max); return -1.0f;
    case V_COLOR1: case V_COLOR2: return -1.0f; /* shown as live color swatches */
    case V_VEL: text_cpy(b, PICK(VEL_N, set.vel), max); return -1.0f;
    case V_MIDI_CH:
        if (!set.midi_ch)
            text_cpy(b, "Omni", max);
        else
            int_text(set.midi_ch, b);
        return (float)set.midi_ch / 16.0f;
    case V_CLK_IN: text_cpy(b, !set.clk_in ? "Off" : S.clk.bpm > 0.0f ? "Following" : "Follow", max); return -1.0f;
    case V_MIDI_OUT: text_cpy(b, set.midi_out == 2 ? "Keys + layers" : set.midi_out ? "Keys" : "Off", max); return -1.0f;
    case V_MO_TUNE: text_cpy(b, set.mo_mpe ? "MPE (just)" : "Standard", max); return -1.0f;
    case V_MO_DRUMS: text_cpy(b, set.mo_drums == 2 ? "Pitched" : set.mo_drums ? "Kit" : "Off", max); return -1.0f;
    case V_MO_SYNC: {
        static const char *const SY[] = {"Off", "Knobs", "Clock", "Knobs + clock"};
        text_cpy(b, SY[set.mo_sync & 3u], max);
        return -1.0f;
    }
    case V_MO_FLOOR: text_cpy(b, "-", max); int_text(set.mo_floor, t); text_cat(b, t); text_cat(b, " dB");
        return (float)(set.mo_floor - 12) / 24.0f;
    case V_MO_RATE:
        if (set.mo_rate >= 5)
            text_cpy(b, "No cap", max);
        else {
            int_text((int32_t)MO_RATE[set.mo_rate], b);
            text_cat(b, " a layer");
        }
        return (float)set.mo_rate / 5.0f;
    case V_MO_LEVEL: text_cpy(b, set.mo_level ? (set.mo_mpe ? "On: pressure" : "On: aftertouch") : "Off", max); return -1.0f;
    case V_MO_CH1: case V_MO_CH2: case V_MO_CHK: case V_MO_CHD:
        if (set.mo_mpe && it != V_MO_CHD) {
            text_cpy(b, "MPE: 2-15", max);
            return -1.0f;
        }
        if (set.mo_mpe) {
            text_cpy(b, set.mo_drums == 2 ? "MPE: 2-15" : "16 (MPE)", max);
            return -1.0f;
        }
        int_text(set.mo_ch[it - V_MO_CH1] + 1, b);
        return (float)set.mo_ch[it - V_MO_CH1] / 15.0f;
    case V_MO_KIT1: case V_MO_KIT2: case V_MO_KIT3: case V_MO_KIT4: {
        static const char *const NN[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
        int n = set.mo_kit[it - V_MO_KIT1];
        int_text(n, b);
        text_cat(b, " (");
        text_cat(b, NN[n % 12]);
        int_text(n / 12 - 1, t);
        text_cat(b, t);
        text_cat(b, ")");
        return (float)n / 127.0f;
    }
    case V_BT_ON: text_cpy(b, set.bt_on ? "On" : "Off", max); return -1.0f;
    case V_BT_DEV: {
        char n[17];
        if (bt_list(ui.bt_sel, n))
            text_cpy(b, n, max);
        else
            text_cpy(b, set.bt_on ? "None: REC scans" : "Bluetooth is off", max);
        return -1.0f;
    }
    case V_BT_LINK: text_cpy(b, bta_state_text(bta_state()), max); return -1.0f;
    case V_BT_AUTO: text_cpy(b, set.bt_auto ? "On" : "Off", max); return -1.0f;
    case V_KEYS:
        text_cpy(b,
                 set.keys_to == 2 &&
                 pint(&S, P_G1_FUNC) == GEN_PERC &&
                 pint(&S, P_G2_FUNC) == GEN_PERC ?
                 "Drums (Perc)" : PICK(KEYS_N, set.keys_to), max);
        return -1.0f;
    case V_DRUM_MIDI: text_cpy(b, set.drum_midi ? "MIDI only" : "Sound", max); return -1.0f;
    case V_GEN_STILL: text_cpy(b, set.gen_still ? "Still" : "Moving", max); return -1.0f;
    case V_KEY_LOCK: text_cpy(b, set.key_lock ? "On" : "Off", max); return -1.0f;
    case V_USB_RECORD: text_cpy(b, usb_recording_mode ? "Six channels" : "Stereo", max); return -1.0f;
    case V_USB_MODE: {
        int state = plat_usb_host_state();
        text_cpy(b, state == USBH_CONNECTED ? "Controller" :
                    state == USBH_LOOKING ? "Searching" : "Device", max);
        return -1.0f;
    }
    case V_MIDI_ENV: case V_MIDI_SEQ: case V_MIDI_ARP: case V_MIDI_LFO: {
        uint8_t bit = (uint8_t)(1u << (it - V_MIDI_ENV));
        text_cpy(b, (set.midi_perf_cc & bit) ? "On" : "Off", max);
        return -1.0f;
    }
    case V_EQ_CUT: {
        static const char *const CUT_N[5] = {"Off", "25 Hz", "30 Hz", "40 Hz", "60 Hz"};
        text_cpy(b, CUT_N[set.eq_cut <= 4 ? set.eq_cut : 0], max);
        return (float)set.eq_cut / 4.0f;
    }
    case V_EQ_BASS: case V_EQ_MUD: case V_EQ_AIR: {
        int v = it == V_EQ_BASS ? set.eq_bass : it == V_EQ_MUD ? -(int)set.eq_mud : set.eq_air;
        text_cpy(b, v > 0 ? "+" : "", max);
        int_text(v, t); text_cat(b, t); text_cat(b, " dB");
        return it == V_EQ_BASS ? (float)(set.eq_bass + 9) / 15.0f :
               it == V_EQ_MUD ? (float)set.eq_mud / 9.0f : (float)(set.eq_air + 6) / 15.0f;
    }
    case V_GOVERNOR: {
        static const char *const DEPTH_N[] = {"Relaxed", "Normal", "Strict"};
        text_cpy(b, DEPTH_N[set.governor_depth <= 2u ? set.governor_depth : 1u], max);
        return (float)(set.governor_depth <= 2u ? set.governor_depth : 1u) * 0.5f;
    }
    case V_PEAK: {
        int_text((int32_t)(ui.pf_peak_hold * 100u / BUDGET_US), b);
        text_cat(b, "%  (turn: reset)");
        return -1.0f;
    }
    case V_STYLE: text_cpy(b, STYLE_N[S.style % NUM_STYLES], max); return (float)S.style / (float)(NUM_STYLES - 1);
    case V_MX_ROUTE:
        int_text(ui.mx_sel + 1, b);
        text_cat(b, S.slot[ui.mx_sel].src ? " of 24" : " of 24, empty");
        return (float)ui.mx_sel / (float)(MOD_SLOTS - 1);
    case V_MX_SRC: text_cpy(b, MXS_N[S.slot[ui.mx_sel].src % NUM_SRC], max); return -1.0f;
    case V_MX_DST:
        if (!S.slot[ui.mx_sel].src)
            text_cpy(b, "-", max);
        else
            mx_dst_name(S.slot[ui.mx_sel].dst, b, max);
        return -1.0f;
    case V_MX_DEPTH: {
        float v = S.slot[ui.mx_sel].depth;
        int32_t pc = (int32_t)(v * 100.0f + (v < 0.0f ? -0.5f : 0.5f));
        if (!S.slot[ui.mx_sel].src) {
            text_cpy(b, "-", max);
            return -1.0f;
        }
        text_cpy(b, pc > 0 ? "+" : "", max);
        int_text(pc, t);
        text_cat(b, t);
        text_cat(b, "%");
        return fm_clampf((v + 1.0f) * 0.5f, 0.0f, 1.0f);
    }
    }
    return -1.0f;
}

static void item_say(int it)
{
    char n[40], v[40];
    item_name(it, n, sizeof n);
    item_value(it, v, sizeof v);
    app_say(n, v);
}

static void save_settings(void)
{
    if (backup_hold)
        return;
    if (plat_store_save(OBJ_SETTINGS, &set, sizeof set) == 0)
        set_dirty = 0;
}

void app_say(const char *a, const char *b);
static void keep_settings(void)          /* SAVE + OCT+, or K4 on the Patches page */
{
    save_settings();
    app_say(set_dirty ? "Save failed" : "Settings kept", set_dirty ? "settings" : "theme, MIDI, Bluetooth, keys");
}

static void fill_patch(patch_t *p);
static void fill_end_for_roll(void);
static void roll(uint32_t mask, const char *what);

static void bt_power(int on)
{
    set.bt_on = (uint8_t)on;
    set_dirty = 1;
    bta_on(on);
    if (!on)
        ui.bt_sel = 0;
}

/* a link being made (or made): another connect now would page again and end it */
static int bt_busy(void)
{
    int st = bta_state();
    return st == PLAT_BTA_PAGING || st == PLAT_BTA_LINKED || st == PLAT_BTA_SETUP || st == PLAT_BTA_STREAMING;
}

static void bt_connect(void)             /* K3 right: once (the knob's further detents do nothing while it connects) */
{
    int st = bta_state();
    if (!set.bt_on)
        bt_power(1);
    if (bt_busy())
        return;
    if (st == PLAT_BTA_FOUND || st == PLAT_BTA_SCANNING) {
        bta_pick(ui.bt_sel);
        ui.bt_sel = 0;                   /* (the device picked is now the first remembered one, the list shown from here) */
    } else
        bta_reconnect(ui.bt_sel);
}

static int fx_filter_release(void);

static void edit_param(int id, int32_t det)
{
    const ParamMeta *m = &g_param_meta[id];
    if (ui.fx_filter_active &&
        (id == P_FLT_CUT || id == P_FLT_MORPH || id == P_FLT_RES) &&
        !fx_filter_release())
        return;
    float cur = norm_of(id), nv;
    if (m->curve == CURVE_DISC) {
        int c = (int)m->hi, k = (int)(cur * (float)c);
        if (k >= c)
            k = c - 1;
        k = id == P_OCTAVES ? octs_step(k, det) : clamp(k + det, 0, c - 1);
        nv = ((float)k + 0.5f) / (float)c;
    } else if (id >= P_LFO1_RATE && id <= P_LFO6_SYNC &&
               (id - P_LFO1_RATE) % 3 == 0 && pint(&S, id + 2)) {
        int k = clamp((int)(cur * (float)LFO_N_SYNC) + det, 0, LFO_N_SYNC - 1);
        nv = ((float)k + 0.5f) / (float)LFO_N_SYNC;
    } else if (id == P_TEMPO) {          /* whole BPM: 1 a detent, 2 in a fast turn */
        float span = m->hi - m->lo, bpm = m->lo + cur * span;
        bpm = (float)(int32_t)(bpm + 0.5f) + (float)det * (det > 1 || det < -1 ? 2.0f : 1.0f);
        nv = fm_clampf((bpm - m->lo) / span, 0.0f, 1.0f);
    } else {
        float step = det > 1 || det < -1 ? 0.03f : 0.01f;   /* a fast turn goes further */
        nv = fm_clampf(cur + (float)det * step, 0.0f, 1.0f);
    }
    if (m->structural) {
        if (ui.pend_id >= 0 && ui.pend_id != id &&
            !flush_pending_structural())
            return;
        ui.pend_id = id;
        ui.pend_v = nv;
        ui.pend_t = plat_ms();
        song_runtime_claim_param((unsigned)id);
        if (ui.fill && id == P_G1_ENERGY) ui.fill_manual_mask |= 0x01u;
        if (ui.fill && id == P_G2_ENERGY) ui.fill_manual_mask |= 0x02u;
    } else if (cmd(C_PARAM, 0, (uint32_t)id, nv, 0)) {
        S.target[id] = nv;               /* (the render writes the same: the screen shows it at once) */
        song_runtime_claim_param((unsigned)id);
        if (ui.fill && id == P_G1_ENERGY) ui.fill_manual_mask |= 0x01u;
        if (ui.fill && id == P_G2_ENERGY) ui.fill_manual_mask |= 0x02u;
    }
    scene_cur = 0xFF;
}

static void perf_send(void)
{
    cmd(C_PERF, (uint32_t)set.drum_midi | (uint32_t)set.gen_still << 1 | (uint32_t)set.key_lock << 2, 0, 0.0f, 0);
    set_dirty = 1;
}

static int sample_edit_item(int it, int32_t det)
{
    unsigned index, lane_index, field;
    maths_sample_lane_config_t *lane;
    uint32_t value;
    int32_t step;
    if (it < V_SAMPLE_FIRST || it > V_SAMPLE_LAST) return 0;
    index = (unsigned)(it - V_SAMPLE_FIRST);
    lane_index = index / SAMPLE_UI_FIELDS;
    field = index % SAMPLE_UI_FIELDS;
    lane = &sample_config_ui.lane[lane_index];
    switch (field) {
    case SAMPLE_UI_SLOT: {
        int current = lane->slot == MATHS_SAMPLE_SLOT_NONE ? 32 : lane->slot;
        int next = (current + det) % 33;
        if (next < 0) next += 33;
        value = next == 32 ? MATHS_SAMPLE_SLOT_NONE : (uint32_t)next;
        break;
    }
    case SAMPLE_UI_LEVEL:
        value = (uint32_t)clamp((int)lane->level + det, 0, 127);
        break;
    case SAMPLE_UI_PITCH:
        value = (uint32_t)(int16_t)clamp((int)lane->pitch_cents + (int)det * (det > 1 || det < -1 ? 200 : 100), -2400, 2400);
        break;
    case SAMPLE_UI_LOW_CUT:
        value = (uint32_t)clamp((int)lane->low_cut + det, 0, 127);
        break;
    case SAMPLE_UI_HIGH_CUT:
        value = (uint32_t)clamp((int)lane->high_cut + det, 0, 127);
        break;
    case SAMPLE_UI_START:
        step = det * 655;
        value = (uint32_t)clamp((int)lane->start + step, 0, (int)lane->end - 1);
        break;
    case SAMPLE_UI_END:
        step = det * 655;
        value = (uint32_t)clamp((int)lane->end + step, (int)lane->start + 1, 65535);
        break;
    default: return 0;
    }
    if (!cmd(C_SAMPLE_CONFIG, lane_index, field, 0.f, value)) return 1;
    switch (field) {
    case SAMPLE_UI_SLOT: lane->slot = (uint8_t)value; break;
    case SAMPLE_UI_LEVEL: lane->level = (uint8_t)value; break;
    case SAMPLE_UI_PITCH: lane->pitch_cents = (int16_t)value; break;
    case SAMPLE_UI_LOW_CUT: lane->low_cut = (uint8_t)value; break;
    case SAMPLE_UI_HIGH_CUT: lane->high_cut = (uint8_t)value; break;
    case SAMPLE_UI_START: lane->start = (uint16_t)value; break;
    case SAMPLE_UI_END: lane->end = (uint16_t)value; break;
    }
    if (playback_mode == PLAY_MODE_SONG || selected_project >= 0)
        song_project_work.sample_config = sample_config_ui;
    scene_cur = 0xFF;
    return 1;
}

static void edit_item(int it, int32_t det)
{
    if (sample_edit_item(it, det)) { item_say(it); return; }
    int d = det > 0 ? 1 : -1;
    if (it < 0)
        return;
    if (it == P_RH_THREES && S.pulse_seed) {
        int next = (int)S.pulse_seed + (det > 0 ? 1 : -1);
        if (next < 1) next = 255;
        if (next > 255) next = 1;
        if (cmd(C_PULSES, (uint32_t)next, 0, 0.0f, 0)) {
            S.pulse_seed = (uint8_t)next;
            song_runtime_claim_pulse_seed();
            scene_cur = 0xFF;
            item_say(it);
        }
        return;
    }
    if (it < NUM_PARAMS) {
        edit_param(it, det);
        item_say(it);
        return;
    }
    switch (it) {
    case V_SPLIT_POINT:
        set.cap_uni = (uint8_t)clamp((int)set.cap_uni + d, 1, 26);
        set_dirty = 1;
        break;
    case V_SPLIT_LOWER:
        set.rv_full = (uint8_t)(set.rv_full ? 0 : 1);
        set_dirty = 1;
        break;
    case V_COLOR1:
        set.color1 = (uint8_t)((set.color1 + NUI_ACCENT_COLORS + d) % NUI_ACCENT_COLORS);
        theme_apply(set.color1, set.color2);
        set_dirty = 1;
        break;
    case V_COLOR2:
        set.color2 = (uint8_t)((set.color2 + NUI_ACCENT_COLORS + d) % NUI_ACCENT_COLORS);
        theme_apply(set.color1, set.color2);
        set_dirty = 1;
        break;
    case V_VEL: set.vel = (int8_t)clamp(set.vel + d, 0, 3); set_dirty = 1; break;
    case V_MIDI_CH: set.midi_ch = (uint8_t)clamp(set.midi_ch + d, 0, 16); set_dirty = 1; break;
    case V_CLK_IN: set.clk_in = (uint8_t)clamp(set.clk_in + d, 0, 1); set_dirty = 1; break;
    case V_MIDI_OUT: mo_settings_changed(); set.midi_out = (uint8_t)clamp(set.midi_out + d, 0, 2); set_dirty = 1; break;
    case V_MO_TUNE:
        if ((d > 0) != set.mo_mpe) {
            mo_settings_changed();
            set.mo_mpe = d > 0;
            mo_mode_set(set.mo_mpe);
            set_dirty = 1;
        }
        break;
    case V_MO_DRUMS: mo_settings_changed(); set.mo_drums = (uint8_t)clamp(set.mo_drums + d, 0, 2); set_dirty = 1; break;
    case V_MO_SYNC: set.mo_sync = (uint8_t)clamp(set.mo_sync + d, 0, 3); set_dirty = 1; break;
    case V_MO_FLOOR: set.mo_floor = (uint8_t)clamp(set.mo_floor + 3 * d, 12, 36); set_dirty = 1; break;
    case V_MO_RATE: set.mo_rate = (uint8_t)clamp(set.mo_rate + d, 0, 5); set_dirty = 1; break;
    case V_MO_LEVEL: set.mo_level = d > 0; set_dirty = 1; break;
    case V_MO_CH1: case V_MO_CH2: case V_MO_CHK: case V_MO_CHD:
        if (set.mo_mpe)
            break;
        mo_settings_changed();
        set.mo_ch[it - V_MO_CH1] = (uint8_t)clamp(set.mo_ch[it - V_MO_CH1] + d, 0, 15);
        set_dirty = 1;
        break;
    case V_MO_KIT1: case V_MO_KIT2: case V_MO_KIT3: case V_MO_KIT4:
        mo_settings_changed();
        set.mo_kit[it - V_MO_KIT1] = (uint8_t)clamp(set.mo_kit[it - V_MO_KIT1] + d, 0, 127);
        set_dirty = 1;
        break;
    case V_BT_ON: bt_power(d > 0); break;
    case V_BT_DEV: ui.bt_sel = clamp(ui.bt_sel + d, 0, bt_count() > 0 ? bt_count() - 1 : 0); break;
    case V_BT_LINK:
        if (d > 0)
            bt_connect();
        else
            bta_hangup();
        break;
    case V_BT_AUTO: set.bt_auto = d > 0; set_dirty = 1; break;
    case V_KEYS:
        set.keys_to = (uint8_t)clamp(set.keys_to + d, 0, 3);
        split_mode = (uint8_t)(set.keys_to == 2);
        cmd(C_KEYS, set.keys_to, 0, 0.0f, 0);
        set_dirty = 1;
        break;
    case V_DRUM_MIDI: set.drum_midi = d > 0; perf_send(); break;
    case V_GEN_STILL: set.gen_still = d > 0; perf_send(); break;
    case V_KEY_LOCK: set.key_lock = d > 0; perf_send(); break;
    case V_USB_RECORD:
        /* Recording mode is a USB-device function, not available while hosting a controller. */
        if (plat_usb_host_state() != USBH_OFF && d > 0)
            break;
        usb_recording_mode = (uint8_t)(d > 0);
        plat_usb_recording(usb_recording_mode);
        break;
    case V_USB_MODE:
        if (d > 0) {
            /* Stop six-channel capture before asking the port to become a USB host. */
            if (usb_recording_mode) {
                usb_recording_mode = 0;
                plat_usb_recording(0);
            }
            plat_usb_host(1);
        } else {
            plat_usb_host(0);
        }
        break;
    case V_MIDI_ENV: case V_MIDI_SEQ: case V_MIDI_ARP: case V_MIDI_LFO: {
        uint8_t bit = (uint8_t)(1u << (it - V_MIDI_ENV));
        if (d > 0) set.midi_perf_cc |= bit;
        else set.midi_perf_cc &= (uint8_t)~bit;
        set_dirty = 1;
        break;
    }
    case V_EQ_CUT: set.eq_cut = (uint8_t)clamp(set.eq_cut + d, 0, 4);
        S.eq_cut = set.eq_cut; voices_eq(&S); set_dirty = 1; break;
    case V_EQ_BASS: set.eq_bass = (int8_t)clamp(set.eq_bass + d, -9, 6);
        S.eq_bass = set.eq_bass; voices_eq(&S); set_dirty = 1; break;
    case V_EQ_MUD: set.eq_mud = (uint8_t)clamp(set.eq_mud + d, 0, 9);
        S.eq_mud = set.eq_mud; voices_eq(&S); set_dirty = 1; break;
    case V_EQ_AIR: set.eq_air = (int8_t)clamp(set.eq_air + d, -6, 9);
        S.eq_air = set.eq_air; voices_eq(&S); set_dirty = 1; break;
    case V_GOVERNOR:
        set.governor_depth = (uint8_t)((set.governor_depth + 3u + d) % 3u);
        voices_set_governor_depth(set.governor_depth);
        set_dirty = 1;
        break;
    case V_PEAK: ui.pf_peak_hold = 0; break;
    case V_MX_ROUTE: ui.mx_sel = clamp(ui.mx_sel + d, 0, MOD_SLOTS - 1); break;
    case V_MX_SRC: case V_MX_DST: case V_MX_DEPTH: mx_edit(it, det); break;
    case V_STYLE:
        set.style = (uint8_t)clamp(set.style + d, 0, NUM_STYLES - 1);
        cmd(C_STYLE, set.style, 0, 0.0f, 0);
        set_dirty = 1;
        break;
    }
    item_say(it);
}

/* ------------------------------------------------------------------ patches, scenes, undo --- */
static void fill_patch(patch_t *p)
{
    int l;
    memset(p, 0, sizeof *p);
    p->magic = PATCH_MAGIC;
    p->nparams = NUM_PARAMS;
    p->nslots = MOD_SLOTS;
    p->seed = S.seed;
    p->style = (uint8_t)S.style;
    p->pulse_seed = S.pulse_seed;
    p->rsv[0] = (uint8_t)(seq_formula_ui & 0x0Fu);
    p->rsv[1] = (uint8_t)(seq_voicing_ui & 0x03u);
    memcpy(p->p, S.target, sizeof p->p);    /* the values set (a glide in progress, at its end) */
    if (ui.pend_id >= 0)
        p->p[ui.pend_id] = ui.pend_v;
    memcpy(p->slot, S.slot, sizeof p->slot);
    memcpy(p->kpath, S.kpath, sizeof p->kpath);
    memcpy(p->macro, S.macro, sizeof p->macro);
    memcpy(p->locked, S.locked, sizeof p->locked);
    memcpy(p->scene, scene, sizeof p->scene);
    memcpy(p->scene_macro, scene_macro, sizeof p->scene_macro);
    p->scene_set = scene_set;
    for (l = 0; l < NUM_LAYERS; l++) {
        p->vocab_mask[l] = S.layer[l].vocab_mask;
        p->vocab_count[l] = S.layer[l].vocab_count;
        memcpy(p->vocab_notes[l], S.layer[l].vocab_notes, sizeof p->vocab_notes[l]);
    }
    p->sample_config = sample_config_ui;
}

static int load_from(const patch_t *src, int whole)
{
    if (pbuf_busy)
        return 0;
    if (src != &pbuf)
        memcpy(&pbuf, src, sizeof pbuf);
    pbuf_busy = 1;
    BARRIER();
    if (!cmd(C_LOAD, (uint32_t)whole, 0, 0.0f, 0)) {
        pbuf_busy = 0;
        return 0;
    }
    sample_config_ui = pbuf.sample_config;
    if (whole) {
        uint8_t formula = pbuf.rsv[0] & 0x0Fu;
        uint8_t voicing = pbuf.rsv[1] & 0x03u;
        seq_formula_ui = formula < NUM_SEQ_CHORDS ? formula : 0u;
        seq_voicing_ui = voicing < NUM_SEQ_VOICINGS ? voicing : 0u;
    }
    return 1;
}


static void song_project_u32_text(uint32_t v, char *b);

/* Independent style-to-activity default; deliberately separate from Planner profile. */
static uint8_t song_director_activity_for_style(uint8_t style)
{
    if (style == STYLE_AMBIENT || style == STYLE_COSMIC)
        return SONG_PROJECT_ACTIVITY_SPARSE;
    if (style == STYLE_GAMELAN ||
        (style >= STYLE_GAMELAN_GONG_CYCLES && style <= STYLE_GAMELAN_DANCE_PROCESSION) ||
        style == STYLE_IQA || (style >= STYLE_IQA_4_4 && style <= STYLE_IQA_GNAWA) ||
        style == STYLE_MINIMAL || style == STYLE_HIPHOP ||
        (style >= STYLE_BOOM_BAP && style <= STYLE_SOUTHERN))
        return SONG_PROJECT_ACTIVITY_MODERATE;
    return SONG_PROJECT_ACTIVITY_BUSY;
}

static uint8_t song_project_style_profile(uint8_t style)
{
    if (style == STYLE_AMBIENT || style == STYLE_COSMIC)
        return SONG_PLANNER_PROFILE_SPACIOUS;
    if (style == STYLE_GAMELAN ||
        (style >= STYLE_GAMELAN_GONG_CYCLES && style <= STYLE_GAMELAN_DANCE_PROCESSION) ||
        style == STYLE_IQA || (style >= STYLE_IQA_4_4 && style <= STYLE_IQA_GNAWA))
        return SONG_PLANNER_PROFILE_CYCLIC;
    if (style == STYLE_HOUSE || (style >= STYLE_CHICAGO_HOUSE && style <= STYLE_DISCO) ||
        style == STYLE_BREAKS || (style >= STYLE_CLASSIC_BREAKS && style <= STYLE_NUSKOOL_ELECTRO_BREAKS) ||
        style == STYLE_DNB || style == STYLE_LATIN ||
        (style >= STYLE_DUB && style <= STYLE_DUB_SOUND_SYSTEM) ||
        (style >= STYLE_AFROBEAT && style <= STYLE_AFRO_ELECTRONIC))
        return SONG_PLANNER_PROFILE_DANCE;
    return SONG_PLANNER_PROFILE_GROOVE;
}

static void song_editor_snapshot_page(void);

/* Stage 11A: generate an unsaved Blueprint from the exact stored source patch. */
static void song_editor_enter(void)
{
    song_planner_brief_t brief;
    uint32_t stored_fingerprint = 0u, live_fingerprint;
    unsigned i, scenes = 0u;
    int source = (int)set.last_patch;

    if (backup_hold || pbuf_busy) {
        app_say("Busy", "try again");
        return;
    }
    if (source < 0 || source >= (int)N_PATCH ||
        slot_inventory_classify(source) != SLOT_PATCH ||
        !patch_read(source, &pbuf, &stored_fingerprint)) {
        app_say("Save patch first.", "");
        return;
    }

    /* The current live patch must match the canonical packed storage image. */
    fill_patch(&pbuf);
    patch_pack(&pbuf);
    live_fingerprint = song_project_source_fingerprint(
        (const uint8_t *)&pbuf, sizeof(patch_disk_t));
    if (live_fingerprint != stored_fingerprint) {
        app_say("Save patch first.", "");
        return;
    }

    /* Reload stored data so generation consumes stored scene snapshots only. */
    if (!patch_read(source, &pbuf, &stored_fingerprint)) {
        app_say("Save patch first.", "");
        return;
    }
    for (i = 0; i < 4u; ++i)
        if (pbuf.scene_set & (1u << i))
            ++scenes;
    if (scenes < 2u) {
        app_say("Store 2–4 scenes first.", "");
        return;
    }

    memset(&brief, 0, sizeof brief);
    brief.source_slot = (uint8_t)source;
    brief.source_fingerprint = stored_fingerprint;
    brief.seed = pbuf.seed;
    brief.length_bars = SONG_PROJECT_MAX_BARS;
    brief.scene_mask = (uint8_t)(pbuf.scene_set & 0x0Fu);
    brief.archetype = SONG_PLANNER_ARCHETYPE_AUTO;
    brief.strategy_profile = song_project_style_profile(pbuf.style);
    brief.objectives = 0x55u;
    brief.parameter_count = NUM_PARAMS;
    brief.macro_count = NUM_MACRO;
    for (i = 0; i < 4u; ++i) {
        brief.scene_params[i] = pbuf.scene[i];
        brief.scene_macros[i] = pbuf.scene_macro[i];
    }

    /* Planner failure leaves song_project_work byte-for-byte unchanged. */
    if (!song_runtime_disarm()) {
        app_say("Project busy", "generation refused");
        return;
    }
    if (!song_planner_generate(&brief, &song_project_work)) {
        app_say("Blueprint failed", "project unchanged");
        return;
    }
    song_project_work.muted_families = 0u;
    song_project_work.mute_all = 0u;
    song_project_work.activity_level = song_director_activity_for_style(pbuf.style);
    song_project_work.sample_config = pbuf.sample_config;

    selected_project = -1;
    song_editor_source_slot = (uint8_t)source;
    song_editor_page = 0u;
    song_editor_selected = 0u;
    song_editor_prompt = SONG_EDITOR_PROMPT_NONE;
    song_editor_snapshot_page();
    song_editor_family = SONG_EDITOR_FAMILY_OFF;
    song_editor_event_id = 0u;
    song_editor_active = 1u;
    song_editor_structural_mode = 0u;
    song_editor_blueprint_dirty = 0u;
    song_editor_split_pending = 0u;
    song_editor_structural_op = 0u;
    selected_project_source_slot = (uint8_t)source;
    song_editor_source_slot = (uint8_t)source;
    playback_mode = PLAY_MODE_SONG;
    ui.map_view = 0u;
    ui.perf_mode = 0u;
    ui.redraw = 1u;
    app_say("Song Blueprint", "Page 1 / 24");
}

/* SAVE+HOME+key on Patches: create a 96-bar project in an empty slot.
 * The source is the currently loaded patch's saved slot (set.last_patch). */
static void song_project_create(int destination)
{
    song_planner_brief_t brief;
    uint32_t fingerprint;
    size_t written = 0u;
    uint8_t source_type, destination_type;
    char name[8], title[24], detail[48], number[12];
    unsigned i;

    if (destination < 0 || destination >= (int)N_PATCH) {
        app_say("Invalid slot", "project refused"); return;
    }
    if (backup_hold) { app_say("Backup busy", "try again"); return; }
    if (pbuf_busy) { app_say("Busy", "try again"); return; }
    if (set.last_patch < 0 || set.last_patch >= (int)N_PATCH) {
        app_say("Load a patch", "project source needed"); return;
    }
    source_type = slot_inventory_classify((int)set.last_patch);
    slot_inventory_set((int)set.last_patch, source_type);
    if (source_type != SLOT_PATCH ||
        !patch_read((int)set.last_patch, &pbuf, &fingerprint)) {
        app_say("Source unavailable", "load a saved patch"); return;
    }
    if (!(pbuf.scene_set & 0x0Fu)) {
        app_say("No saved scenes", "store a scene first"); return;
    }
    destination_type = slot_inventory_classify(destination);
    slot_inventory_set(destination, destination_type);
    if (destination_type != SLOT_EMPTY) {
        app_say(destination_type == SLOT_INVALID ? "Unknown data" :
                destination_type == SLOT_PATCH ? "Patch occupies slot" : "Project occupies slot",
                "choose an empty slot"); return;
    }

    memset(&brief, 0, sizeof brief);
    brief.source_slot = (uint8_t)set.last_patch;
    brief.source_fingerprint = fingerprint;
    brief.seed = pbuf.seed;
    brief.length_bars = SONG_PROJECT_MAX_BARS;
    brief.scene_mask = (uint8_t)(pbuf.scene_set & 0x0Fu);
    brief.archetype = SONG_PLANNER_ARCHETYPE_AUTO;
    brief.strategy_profile = song_project_style_profile(pbuf.style);
    brief.objectives = 0x55u; /* neutral Energy/Tension/Density/Motion baseline */
    brief.parameter_count = NUM_PARAMS;
    brief.macro_count = NUM_MACRO;
    for (i = 0; i < 4u; ++i) {
        brief.scene_params[i] = pbuf.scene[i];
        brief.scene_macros[i] = pbuf.scene_macro[i];
    }
    if (!song_runtime_disarm()) {
        app_say("Project busy", "generation refused"); return;
    }
    selected_project = -1;
    if (!song_planner_generate(&brief, &song_project_work)) {
        app_say("Project invalid", "creation refused"); return;
    }
    song_project_work.muted_families = 0u;
    song_project_work.mute_all = 0u;
    song_project_work.activity_level = song_director_activity_for_style(pbuf.style);
    song_project_work.sample_config = pbuf.sample_config;
    if (!song_project_validate(&song_project_work) ||
        !song_project_encode(&song_project_work, (uint8_t *)&pbuf,
                             sizeof pbuf, &written) ||
        written == 0u || written > SONG_PROJECT_STORAGE_MAX ||
        written > (size_t)SONG_PROJECT_MAX_SIZE) {
        app_say("Project invalid", "creation refused"); return;
    }
    /* Fresh status check immediately before the write. Do not call the full
     * classifier here: it uses pbuf as scratch and would destroy the wire image. */
    if (plat_store_status(patch_obj(destination)) != PLAT_STORE_EMPTY || backup_hold) {
        app_say(backup_hold ? "Backup busy" : "Slot changed", "save refused"); return;
    }
    if (plat_store_save(patch_obj(destination), &pbuf, (uint32_t)written) == 0) {
        slot_inventory_set(destination, SLOT_SONG_PROJECT);
        if (!song_runtime_activate(destination)) {
            selected_project = -1;
            app_say("Project saved", "runtime activation failed");
            return;
        }
        selected_project = (int8_t)destination;
        selected_project_source_slot = brief.source_slot;
        playback_mode = PLAY_MODE_SONG;
        slot_name(destination, name);
        title[0] = 0; text_cat(title, "Project "); text_cat(title, name); text_cat(title, " created");
        detail[0] = 0; text_cat(detail, "96 bars / seed ");
        song_project_u32_text(song_project_work.seed, number); text_cat(detail, number);
        ui.redraw = 1; app_say(title, detail);
    } else app_say("Project save failed", "write was rejected");
}


/* Compare the immutable identity of the selected project with the object still
 * stored in its slot. Current Blueprint sections and revisions may legitimately
 * differ because the user has edited the in-memory project. */
static int song_project_stored_identity_matches(const uint8_t *wire, size_t length,
                                                const song_project_t *work)
{
    uint8_t section[SONG_PROJECT_SECTION_SIZE];
    size_t i, offset;
    if (!wire || !work || !song_project_wire_valid(wire, length) ||
        wire[8] != work->source_slot ||
        song_project_get_u32(wire + 10u) != work->source_fingerprint ||
        song_project_get_u32(wire + 14u) != work->seed ||
        wire[32] != work->archetype || wire[33] != work->strategy ||
        wire[34] != work->generation_options ||
        wire[35] != work->generated_section_count ||
        song_project_get_u16(wire + 38u) != work->planner_version ||
        song_project_get_u32(wire + 40u) != work->generation_stream_seed ||
        song_project_get_u32(wire + 44u) != work->structural_stream_seed ||
        song_project_get_u32(wire + 48u) != work->gesture_stream_seed)
        return 0;
    if (song_project_get_u32(wire + 24u) > work->revision ||
        song_project_get_u32(wire + 52u) > work->blueprint_revision)
        return 0;
    offset = song_project_get_u16(wire + 6u);
    for (i = 0; i < work->generated_section_count; ++i) {
        song_project_write_section(section, &work->generated_sections[i]);
        if (offset + SONG_PROJECT_SECTION_SIZE > length ||
            !song_project_bytes_equal(wire + offset, section, sizeof section))
            return 0;
        offset += SONG_PROJECT_SECTION_SIZE;
    }
    return 1;
}

/* Update only the three settings bytes in the stored wire image. The working
 * Blueprint is never encoded or written by this path. */
static int song_project_save_director_settings(void)
{
    int n, got;
    uint8_t *wire = (uint8_t *)&pbuf;
    uint32_t expected_crc;
    if (selected_project < 0 || selected_project >= (int)N_PATCH ||
        backup_hold || pbuf_busy) return 0;
    n = plat_store_size(patch_obj((int)selected_project));
    if (plat_store_status(patch_obj((int)selected_project)) != PLAT_STORE_PRESENT ||
        n < (int)SONG_PROJECT_HEADER_SIZE_V3 || n > (int)SONG_PROJECT_MAX_SIZE ||
        n > (int)sizeof pbuf) return 0;
    got = plat_store_load(patch_obj((int)selected_project), &pbuf, (uint32_t)sizeof pbuf);
    if (got != n || !song_project_wire_valid(wire, (size_t)n) ||
        !song_project_stored_identity_matches(wire, (size_t)n, &song_project_work))
        return 0;
    if (!song_project_wire_update_director_settings(
            wire, (size_t)n, song_project_work.muted_families,
            song_project_work.mute_all, song_project_work.activity_level))
        return 0;
    expected_crc = song_project_get_u32(wire + 28u);
    if (backup_hold || plat_store_status(patch_obj((int)selected_project)) != PLAT_STORE_PRESENT ||
        plat_store_size(patch_obj((int)selected_project)) != n ||
        plat_store_save(patch_obj((int)selected_project), &pbuf, (uint32_t)n) != 0)
        return 0;
    got = plat_store_load(patch_obj((int)selected_project), &pbuf, (uint32_t)sizeof pbuf);
    if (got != n || !song_project_wire_valid(wire, (size_t)n) ||
        song_project_get_u32(wire + 28u) != expected_crc ||
        wire[56] != song_project_work.muted_families ||
        wire[57] != song_project_work.mute_all ||
        wire[58] != song_project_work.activity_level ||
        !song_project_stored_identity_matches(wire, (size_t)n, &song_project_work))
        return 0;
    return 1;
}

/* SAVE + key updates the selected Song Project only when the key names its slot.
 * It never changes set.last_patch or the loaded performance patch. */
static int song_project_save(int slot)
{
    int n, got, status;
    uint32_t expected_crc;
    size_t written = 0u;
    uint8_t *wire = (uint8_t *)&pbuf;
    char name[8], title[24], detail[48], number[12];

    if (slot < 0 || slot >= (int)N_PATCH || selected_project != slot) {
        app_say("No selected project", "save refused");
        return 0;
    }
    if (backup_hold) { app_say("Backup busy", "try again"); return 0; }
    if (pbuf_busy) { app_say("Busy", "try again"); return 0; }
    if (!song_blueprint_validate(&song_project_work) ||
        !song_project_validate(&song_project_work)) {
        app_say("Invalid Blueprint", "save refused");
        return 0;
    }

    /* Read the existing object into pbuf and prove that this is still the same
     * project. The working project remains safe in its separate .pool allocation. */
    status = plat_store_status(patch_obj(slot));
    n = plat_store_size(patch_obj(slot));
    if (status != PLAT_STORE_PRESENT ||
        n < (int)SONG_PROJECT_HEADER_SIZE_V3 ||
        n > (int)SONG_PROJECT_MAX_SIZE || n > (int)sizeof pbuf) {
        slot_inventory_set(slot, SLOT_INVALID);
        app_say("Project changed", "save refused");
        return 0;
    }
    got = plat_store_load(patch_obj(slot), &pbuf, (uint32_t)sizeof pbuf);
    if (got != n || !song_project_stored_identity_matches(
            wire, (size_t)(got > 0 ? got : 0), &song_project_work)) {
        slot_inventory_set(slot, SLOT_INVALID);
        app_say("Project mismatch", "save refused");
        return 0;
    }

    if (!song_project_encode(&song_project_work, wire, sizeof pbuf, &written) ||
        written == 0u || written > SONG_PROJECT_STORAGE_MAX ||
        written > (size_t)SONG_PROJECT_MAX_SIZE) {
        app_say("Project invalid", "encoding failed");
        return 0;
    }
    expected_crc = song_project_get_u32(wire + 28u);

    /* Recheck presence and original size immediately before the overwrite.
     * Do not run slot_inventory_classify here: it uses pbuf as scratch. */
    if (plat_store_status(patch_obj(slot)) != PLAT_STORE_PRESENT ||
        plat_store_size(patch_obj(slot)) != n || backup_hold) {
        app_say(backup_hold ? "Backup busy" : "Project changed", "save refused");
        return 0;
    }
    if (plat_store_save(patch_obj(slot), &pbuf, (uint32_t)written) != 0) {
        app_say("Project save failed", "write was rejected");
        return 0;
    }

    /* Read-back verification checks the complete wire object and its revision. */
    got = plat_store_load(patch_obj(slot), &pbuf, (uint32_t)sizeof pbuf);
    if (got != (int)written ||
        !song_project_wire_valid(wire, (size_t)(got > 0 ? got : 0)) ||
        song_project_get_u32(wire + 28u) != expected_crc ||
        song_project_get_u32(wire + 24u) != song_project_work.revision ||
        song_project_get_u32(wire + 52u) != song_project_work.blueprint_revision) {
        slot_inventory_set(slot, SLOT_INVALID);
        app_say("Save verify failed", "check project slot");
        return 0;
    }

    slot_inventory_set(slot, SLOT_SONG_PROJECT);
    song_director_settings_pending = 0u;
    slot_name(slot, name);
    title[0] = 0;
    text_cat(title, "Project ");
    text_cat(title, name);
    text_cat(title, " saved");
    detail[0] = 0;
    text_cat(detail, "Blueprint R");
    song_project_u32_text(song_project_work.blueprint_revision, number);
    text_cat(detail, number);
    ui.redraw = 1;
    app_say(title, detail);
    return 1;
}

static int song_editor_save(void);
static int song_editor_apply_pending_split(void);

static void song_editor_sync_cursor(void);

/* Snapshot only the visible page. The prompt prevents leaving a dirty page
 * without either saving the project or restoring exactly these 16 records. */
static void song_editor_snapshot_blueprint(void)
{
    song_editor_blueprint_snapshot.revision = song_project_work.revision;
    song_editor_blueprint_snapshot.blueprint_revision = song_project_work.blueprint_revision;
    song_editor_blueprint_snapshot.page_count = song_project_work.page_count;
    song_editor_blueprint_snapshot.section_count = song_project_work.section_count;
    memcpy(song_editor_blueprint_snapshot.sections, song_project_work.sections,
           sizeof song_editor_blueprint_snapshot.sections);
    memcpy(song_editor_blueprint_snapshot.pages, song_project_work.pages,
           sizeof song_editor_blueprint_snapshot.pages);
}

static void song_editor_restore_blueprint(void)
{
    song_project_work.revision = song_editor_blueprint_snapshot.revision;
    song_project_work.blueprint_revision = song_editor_blueprint_snapshot.blueprint_revision;
    song_project_work.page_count = song_editor_blueprint_snapshot.page_count;
    song_project_work.section_count = song_editor_blueprint_snapshot.section_count;
    memcpy(song_project_work.sections, song_editor_blueprint_snapshot.sections,
           sizeof song_editor_blueprint_snapshot.sections);
    memcpy(song_project_work.pages, song_editor_blueprint_snapshot.pages,
           sizeof song_editor_blueprint_snapshot.pages);
    song_editor_blueprint_dirty = 0u;
}

static void song_editor_snapshot_page(void)
{
    unsigned first = (unsigned)song_editor_page * SONG_PROJECT_EVENTS_PER_PAGE;
    memcpy(song_editor_page_snapshot, &song_project_work.events[first],
           sizeof song_editor_page_snapshot);
}

static int song_editor_page_dirty(void)
{
    unsigned first = (unsigned)song_editor_page * SONG_PROJECT_EVENTS_PER_PAGE;
    return memcmp(song_editor_page_snapshot, &song_project_work.events[first],
                  sizeof song_editor_page_snapshot) != 0;
}

static void song_editor_go_page(uint8_t page)
{
    if (page > 23u) page = 23u;
    song_editor_page = page;
    song_editor_sync_cursor();
    song_editor_snapshot_page();
    song_editor_prompt = SONG_EDITOR_PROMPT_NONE;
    ui.redraw = 1u;
}

/* Follow transport page boundaries without disturbing the transport.
 * Manual OCT navigation remains in effect until the next transport-page
 * boundary. A dirty page pauses following; once saved/discarded, following
 * catches up to the transport's current page. Only page identity is tracked. */
static void song_editor_follow_playback_page(void)
{
    static uint8_t tracking;
    static uint8_t last_transport_page;
    static uint8_t paused_for_dirty_page;
    song_clock_snapshot_t clock;
    uint32_t local_bar;
    uint32_t transport_page;
    uint8_t total_bars;

    if (!song_editor_active || !song_runtime_playback ||
        song_director_settings_active || song_editor_structural_mode) {
        tracking = 0u;
        paused_for_dirty_page = 0u;
        return;
    }

    song_clock_read(&clock);
    if (!clock.transport) {
        /* Keep the last displayed page when playback stops. */
        tracking = 0u;
        paused_for_dirty_page = 0u;
        return;
    }

    total_bars = song_project_total_bars(&song_project_work);
    if (!total_bars)
        return;

    local_bar = clock.bar - song_runtime_origin_bar;
    if (local_bar >= total_bars)
        transport_page = (uint32_t)(total_bars - 1u) /
                         SONG_PROJECT_BARS_PER_PAGE;
    else
        transport_page = local_bar / SONG_PROJECT_BARS_PER_PAGE;

    if (transport_page >= song_project_work.page_count)
        transport_page = song_project_work.page_count ?
                         (uint32_t)song_project_work.page_count - 1u : 0u;

    if (!tracking) {
        tracking = 1u;
        last_transport_page = (uint8_t)transport_page;
        if (song_editor_page_dirty() || song_editor_prompt)
            return;
        if (song_editor_page != (uint8_t)transport_page)
            song_editor_go_page((uint8_t)transport_page);
        return;
    }

    if (song_editor_page_dirty() || song_editor_prompt) {
        if (transport_page != last_transport_page)
            paused_for_dirty_page = 1u;
        last_transport_page = (uint8_t)transport_page;
        return;
    }

    if (paused_for_dirty_page) {
        paused_for_dirty_page = 0u;
        last_transport_page = (uint8_t)transport_page;
        if (song_editor_page != (uint8_t)transport_page)
            song_editor_go_page((uint8_t)transport_page);
        return;
    }

    if (transport_page != last_transport_page) {
        last_transport_page = (uint8_t)transport_page;
        if (song_editor_page != (uint8_t)transport_page)
            song_editor_go_page((uint8_t)transport_page);
    }
}

static void song_editor_exit(void)
{
    if (song_director_settings_pending) {
        if (!song_project_save_director_settings()) {
            app_say("Settings pending", "save failed; remain in editor");
            ui.redraw = 1u;
            return;
        }
        song_director_settings_pending = 0u;
    }
    /* A running page preview already owns the runtime; otherwise re-arm the
     * selected project so the next PLAY starts from the complete Blueprint. */
    if (selected_project >= 0 &&
        (!song_runtime_armed || song_runtime_slot != selected_project) &&
        !song_runtime_activate((int)selected_project)) {
        app_say("Project busy", "runtime not armed");
    }
    song_editor_active = 0u;
    song_director_settings_active = 0u;
    song_director_settings_open_pending = 0u;
    song_editor_structural_mode = 0u;
    song_editor_blueprint_dirty = 0u;
    song_editor_split_pending = 0u;
    song_editor_prompt = SONG_EDITOR_PROMPT_NONE;
    ui.page = PG_HOME;
    ui.map_view = 0u;
    ui.perf_mode = 0u;
    ui.redraw = 1u;
    app_say("Perform", "");
}

/* action: 1 SAVE, 2 HOME/discard, 3 SELECT/cancel. */
static void song_editor_prompt_action(unsigned action)
{
    uint8_t prompt = song_editor_prompt;
    if (!prompt) return;
    if (action == 3u) {
        song_editor_prompt = SONG_EDITOR_PROMPT_NONE;
        app_say("Cancelled", "still editing");
        ui.redraw = 1u;
        return;
    }
    if (prompt == SONG_EDITOR_PROMPT_G_EXIT) {
        if (action == 1u) {
            if (!song_editor_save()) return;
            song_editor_blueprint_dirty = 0u;
        } else {
            song_editor_split_pending = 0u;
            song_editor_restore_blueprint();
        }
        song_editor_structural_mode = 0u;
        song_editor_prompt = SONG_EDITOR_PROMPT_NONE;
        app_say(action == 1u ? "Project saved" : "Blueprint discarded",
                "event editor");
        ui.redraw = 1u;
        return;
    }
    if (prompt == SONG_EDITOR_PROMPT_PAGE) {
        if (action == 1u) {
            if (!song_editor_save()) return;
        } else {
            unsigned first = (unsigned)song_editor_page * SONG_PROJECT_EVENTS_PER_PAGE;
            memcpy(&song_project_work.events[first], song_editor_page_snapshot,
                   sizeof song_editor_page_snapshot);
        }
        song_editor_go_page(song_editor_pending_page);
        app_say(action == 1u ? "Project saved" : "Page discarded", "next page");
        return;
    }
    if (prompt == SONG_EDITOR_PROMPT_EXIT) {
        if (action == 1u && !song_editor_save()) return;
        /* HOME here discards the entire in-memory project; storage is untouched. */
        song_editor_exit();
    }
}

static void song_editor_request_page(uint8_t page)
{
    if (page == song_editor_page) return;
    if (song_editor_page_dirty()) {
        song_editor_pending_page = page;
        song_editor_prompt = SONG_EDITOR_PROMPT_PAGE;
        app_say("Save page changes?", "SAVE save / HOME discard / SELECT cancel");
        ui.redraw = 1u;
    } else {
        song_editor_go_page(page);
    }
}

static void patch_save(int slot)
{
    char t[24] = "Slot ", n[8];
    uint8_t existing_type;
    if (slot < 0 || slot >= (int)N_PATCH) {
        app_say("Invalid slot", "save refused");
        return;
    }
    if (backup_hold) {
        app_say("Backup busy", "try again");
        return;
    }
    if (pbuf_busy) {
        app_say("Busy", "try again");
        return;
    }
    /* Reclassify from storage, not just the cached inventory: an ordinary patch
     * save must not silently replace a Song Project or an unrecognised object. */
    existing_type = slot_inventory_classify(slot);
    slot_inventory_set(slot, existing_type);
    if (existing_type == SLOT_SONG_PROJECT) {
        app_say("Song Project", "save refused");
        return;
    }
    if (existing_type == SLOT_INVALID) {
        app_say("Unknown data", "save refused");
        return;
    }
    fill_patch(&pbuf);
    slot_name(slot, n);
    text_cat(t, n);
    patch_pack(&pbuf);
    if (plat_store_save(patch_obj(slot), &pbuf, sizeof(patch_disk_t)) == 0) {
        patch_here |= 1ull << slot;
        slot_inventory_set(slot, SLOT_PATCH);
        set.last_patch = (int8_t)slot;
        save_settings();
        app_say("Patch saved", t);
    } else {
        app_say("Save failed", t);
    }
}

static void song_project_u32_text(uint32_t v, char *b)
{
    char t[10];
    int n = 0;
    do {
        t[n++] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v && n < (int)sizeof t);
    while (n)
        *b++ = t[--n];
    *b = 0;
}

/* Stage 11E: persist the open editor project. A first save may use only the
 * first slot proven EMPTY by both type-aware inventory and storage status.
 * Once saved, subsequent saves update that same project through its identity check. */
static int song_editor_save(void)
{
    int slot, type, status, got;
    uint32_t expected_crc;
    size_t written = 0u;
    uint8_t *wire = (uint8_t *)&pbuf;
    char name[8], title[24], detail[48], number[12];

    if (backup_hold) { app_say("Backup busy", "try again"); return 0; }
    if (pbuf_busy) { app_say("Busy", "try again"); return 0; }
    /* SAVE is also the explicit confirmation for a staged G4 split. */
    if (!song_editor_apply_pending_split()) return 0;
    if (!song_blueprint_validate(&song_project_work) ||
        !song_project_validate(&song_project_work)) {
        app_say("Invalid Blueprint", "save refused"); return 0;
    }

    if (selected_project >= 0) {
        int saved = song_project_save((int)selected_project);
        if (saved) {
            song_editor_blueprint_dirty = 0u;
            song_editor_snapshot_blueprint();
            song_editor_snapshot_page();
        }
        return saved;
    }

    /* Inventory classification is authoritative only when it says EMPTY;
       independently require the platform status to agree. UNKNOWN fails closed. */
    for (slot = 0; slot < (int)N_PATCH; ++slot) {
        type = slot_inventory_classify(slot);
        slot_inventory_set(slot, (uint8_t)type);
        if (type == SLOT_EMPTY &&
            plat_store_status(patch_obj(slot)) == PLAT_STORE_EMPTY)
            break;
    }
    if (slot >= (int)N_PATCH) {
        app_say("No empty slots", "project not saved");
        return 0;
    }
    status = plat_store_status(patch_obj(slot));
    if (status != PLAT_STORE_EMPTY) {
        slot_inventory_set(slot, SLOT_INVALID);
        app_say("Slot changed", "save refused");
        return 0;
    }

    if (!song_project_encode(&song_project_work, wire, sizeof pbuf, &written) ||
        written == 0u || written > SONG_PROJECT_STORAGE_MAX ||
        written > (size_t)SONG_PROJECT_MAX_SIZE) {
        app_say("Project invalid", "encoding failed");
        return 0;
    }
    expected_crc = song_project_get_u32(wire + 28u);

    /* Recheck EMPTY immediately before writing; never overwrite PRESENT/UNKNOWN. */
    if (backup_hold || plat_store_status(patch_obj(slot)) != PLAT_STORE_EMPTY) {
        app_say(backup_hold ? "Backup busy" : "Slot changed", "save refused");
        return 0;
    }
    if (plat_store_save(patch_obj(slot), &pbuf, (uint32_t)written) != 0) {
        app_say("Project save failed", "write was rejected");
        return 0;
    }

    got = plat_store_load(patch_obj(slot), &pbuf, (uint32_t)sizeof pbuf);
    if (got != (int)written ||
        !song_project_wire_valid(wire, (size_t)(got > 0 ? got : 0)) ||
        song_project_get_u32(wire + 28u) != expected_crc ||
        song_project_get_u32(wire + 24u) != song_project_work.revision ||
        song_project_get_u32(wire + 52u) != song_project_work.blueprint_revision) {
        slot_inventory_set(slot, SLOT_INVALID);
        app_say("Save verify failed", "check project slot");
        return 0;
    }

    slot_inventory_set(slot, SLOT_SONG_PROJECT);
    selected_project = (int8_t)slot;
    /* Persistence is verified. Runtime activation is best-effort and must not
       turn a durable save into a reported failure or cause a duplicate first-save. */
    (void)song_runtime_activate(slot);
    slot_name(slot, name);
    title[0] = 0;
    text_cat(title, "Project ");
    text_cat(title, name);
    text_cat(title, " created");
    detail[0] = 0;
    text_cat(detail, "Blueprint R");
    song_project_u32_text(song_project_work.blueprint_revision, number);
    text_cat(detail, number);
    ui.redraw = 1u;
    app_say(title, detail);
    song_editor_blueprint_dirty = 0u;
    song_editor_snapshot_blueprint();
    song_editor_snapshot_page();
    return 1;
}

static void song_project_select(int slot)
{
    int n, got;
    uint8_t type, source_slot, page_count;
    uint32_t source_fp, seed, revision, current_fp = 0u;
    uint8_t *wire = (uint8_t *)&pbuf;
    char title[24], detail[64], name[8], number[12];

    if (pbuf_busy) {
        app_say("Busy", "try again");
        return;
    }
    type = slot_inventory_classify(slot);
    slot_inventory_set(slot, type);
    if (type != SLOT_SONG_PROJECT) {
        app_say(type == SLOT_EMPTY ? "Empty slot" :
                type == SLOT_INVALID ? "Unknown data" : "Not a project",
                "selection refused");
        return;
    }
    n = plat_store_size(patch_obj(slot));
    if (n < (int)SONG_PROJECT_HEADER_SIZE_V3 || n > (int)SONG_PROJECT_MAX_SIZE ||
        n > (int)sizeof pbuf) {
        slot_inventory_set(slot, SLOT_INVALID);
        app_say("Invalid project", "selection refused");
        return;
    }
    got = plat_store_load(patch_obj(slot), &pbuf, (uint32_t)sizeof pbuf);
    if (got != n || !song_project_wire_valid(wire, (size_t)got)) {
        slot_inventory_set(slot, SLOT_INVALID);
        app_say("Invalid project", "selection refused");
        return;
    }
    if (!song_project_decode(wire, (size_t)got, &song_project_work)) {
        slot_inventory_set(slot, SLOT_INVALID);
        app_say("Invalid project", "selection refused");
        return;
    }

    /* Preserve the project header before pbuf is reused for its source patch. */
    source_slot = wire[8];
    source_fp = song_project_get_u32(wire + 10u);
    seed = song_project_get_u32(wire + 14u);
    page_count = wire[18];
    revision = song_project_get_u32(wire + 24u);

    /* A project is loadable only with the exact source patch it was generated from. */
    if (source_slot >= N_PATCH ||
        !patch_read((int)source_slot, &pbuf, &current_fp) ||
        current_fp != source_fp) {
        app_say("Source unavailable", "project load refused");
        return;
    }

    /* Cancel/restore the previous project before changing the live patch identity. */
    if (!song_runtime_disarm()) {
        app_say("Project busy", "selection refused");
        return;
    }
    selected_project = -1;
    selected_project_source_slot = source_slot;

    /* Project sample settings are independent of its source patch. */
    pbuf.sample_config = song_project_work.sample_config;

    /* Load the verified source patch using the ordinary whole-patch path. */
    if (!load_from(&pbuf, 1)) {
        app_say("Patch load failed", "project not selected");
        return;
    }
    scenes_from(&pbuf);
    set.last_patch = (int8_t)source_slot;
    set_dirty = 1;

    if (!song_runtime_activate(slot)) {
        app_say("Project busy", "selection refused");
        return;
    }
    selected_project = (int8_t)slot;
    selected_project_source_slot = source_slot;
    playback_mode = PLAY_MODE_SONG;
    slot_name(slot, name);
    title[0] = 0;
    text_cat(title, "Project ");
    text_cat(title, name);
    text_cat(title, " selected");

    detail[0] = 0;
    text_cat(detail, "Patch ");
    slot_name((int)source_slot, name);
    text_cat(detail, name);
    text_cat(detail, " loaded ");
    song_project_u32_text((uint32_t)page_count, number);
    text_cat(detail, number);
    text_cat(detail, "p S");
    song_project_u32_text(seed, number);
    text_cat(detail, number);
    text_cat(detail, " R");
    song_project_u32_text(revision, number);
    text_cat(detail, number);
    ui.redraw = 1;
    app_say(title, detail);
}

static void patch_load(int slot)
{
    char t[24] = "Slot ", n[8];
    uint8_t type;
    slot_name(slot, n);
    text_cat(t, n);
    if (pbuf_busy) {
        app_say("Busy", "try again");
        return;
    }
    type = slot_inventory_classify(slot);
    slot_inventory_set(slot, type);
    if (type == SLOT_SONG_PROJECT) {
        selected_project = -1;
        selected_project_source_slot = 0xFFu;
        song_project_select(slot);
        if (selected_project == slot && song_runtime_disarm()) {
            song_editor_source_slot = selected_project_source_slot;
            song_editor_page = 0u;
            song_editor_selected = 0u;
            song_editor_prompt = SONG_EDITOR_PROMPT_NONE;
            song_editor_snapshot_page();
            song_editor_sync_cursor();
            song_editor_active = 1u;
            song_editor_structural_mode = 0u;
            song_editor_blueprint_dirty = 0u;
            song_editor_structural_op = 0u;
            song_editor_home_chord_latched = 1u;
            ui.map_view = 0u;
            ui.perf_mode = 0u;
            ui.redraw = 1u;
            app_say("Song Project", "Loaded in editor");
        } else if (selected_project == slot) {
            app_say("Project busy", "editor refused");
        }
        return;
    }
    if (type == SLOT_INVALID) {
        app_say("Unknown data", t);
        return;
    }
    if (type == SLOT_EMPTY || !patch_read(slot, &pbuf, 0)) {
        app_say("Empty", t);
        return;
    }
    /* A normal Patch load leaves Song Mode. Do not retain a stale project
     * identity or let its Director act on the newly loaded patch. */
    if (playback_mode == PLAY_MODE_SONG || selected_project >= 0 || song_runtime_armed) {
        if (!song_runtime_disarm()) {
            app_say("Project busy", "patch load refused");
            return;
        }
    }
    if (!load_from(&pbuf, 1))
        return;
    scenes_from(&pbuf);
    playback_mode = PLAY_MODE_PATCH;
    selected_project = -1;
    selected_project_source_slot = 0xFFu;
    set.last_patch = (int8_t)slot;
    set_dirty = 1;
    app_say("Patch loaded", t);
}

/* Delete only recognised Patch/Project records. The pooled store treats a
 * zero-length save as an erase of every copy belonging to that object. */
static void save_page_delete_slot(int slot)
{
    uint8_t type;
    int rc;
    char name[8], title[24];

    if (slot < 0 || slot >= (int)N_PATCH)
        return;
    if (backup_hold || pbuf_busy) {
        app_say("Delete busy", backup_hold ? "backup in progress" : "storage in use");
        return;
    }
    type = slot_inventory_classify(slot);
    slot_inventory_set(slot, type);
    if (type == SLOT_EMPTY) {
        app_say("Empty slot", "nothing to delete");
        return;
    }
    if (type != SLOT_PATCH && type != SLOT_SONG_PROJECT) {
        app_say("Unknown data", "delete refused");
        return;
    }
    if (selected_project == slot) {
        if (!song_runtime_disarm()) {
            app_say("Project busy", "delete refused");
            return;
        }
        selected_project = -1;
        selected_project_source_slot = 0xFFu;
        playback_mode = PLAY_MODE_PATCH;
    }
    rc = plat_store_save(patch_obj(slot), (const void *)0, 0u);
    if (rc != 0) {
        app_say("Delete failed", "storage refused");
        return;
    }
    slot_inventory_set(slot, SLOT_EMPTY);
    patch_here &= ~(1ull << (unsigned)slot);
    slot_name(slot, name);
    title[0] = 0;
    text_cat(title, type == SLOT_SONG_PROJECT ? "Project " : "Patch ");
    text_cat(title, name);
    app_say(title, "Deleted");
    ui.redraw = 1u;
}

static void undo_snapshot(void)
{
    fill_patch(&undo_buf);
    undo_ok = 1;
}

static void undo(void)
{
    patch_t *t = &pbuf;
    if (!undo_ok) {
        app_say("Nothing to undo", "");
        return;
    }
    if (pbuf_busy)
        return;
    {   /* swap: a second undo is a redo */
        static patch_t cur __attribute__((section(".pool")));
        fill_patch(&cur);
        memcpy(t, &undo_buf, sizeof *t);
        memcpy(&undo_buf, &cur, sizeof cur);
    }
    load_from(&pbuf, 0);
    app_say("Undo", "the patch before the last roll");
}

static void scene_store(int k)
{
    int i;
    char t[8];
    for (i = 0; i < NUM_PARAMS; i++)
        scene[k][i] = (uint16_t)(fm_clampf(S.target[i], 0.0f, 1.0f) * 65535.0f + 0.5f);
    for (i = 0; i < NUM_MACRO; i++)
        scene_macro[k][i] = (int8_t)(S.macro[i] * 127.0f);
    scene_set |= (uint8_t)(1u << k);
    scene_cur = (uint8_t)k;
    ui.scene_stored[k] = 1;
    int_text(k + 1, t);
    app_say("Scene stored", t);
}

static int song_runtime_scene_recall_apply(int scene_id, uint8_t manual, uint8_t announce)
{
    int i;
    char t[8];
    if (scene_id < 0 || scene_id >= NSCENE)
        return -1;
    int_text(scene_id + 1, t);
    if (!(scene_set >> scene_id & 1u))
        return -1;
    if (scene_busy)
        return 0;
    if (manual && song_runtime_playback && playback_mode == PLAY_MODE_SONG) {
        /* A manual scene is an explicit performer takeover. Cancel any
         * pending/active generated gesture and wait for its restore ack. */
        if (!song_runtime_cancel_pending()) {
            if ((song_runtime_gesture_pool_find_state(
                SONG_GESTURE_RUNTIME_ACTIVE) != (song_gesture_runtime_t *)0 ||
             song_runtime_gesture_pool_find_state(
                SONG_GESTURE_RUNTIME_HELD) != (song_gesture_runtime_t *)0))
                song_runtime_cancel_active_gestures();
            return 0;
        }
        if (!song_runtime_gesture_pool_all_idle())
            return 0;
    }
    for (i = 0; i < NUM_PARAMS; i++)
        scene_buf[i] = song_runtime_has_param((unsigned)i) ? S.target[i] :
                        (float)scene[scene_id][i] * (1.0f / 65535.0f);
    for (i = 0; i < NUM_MACRO; i++)
        scene_mbuf[i] = song_runtime_has_macro((unsigned)i) ? S.macro[i] :
                        (float)scene_macro[scene_id][i] * (1.0f / 127.0f);
    scene_busy = 1;
    BARRIER();
    if (!cmd(C_SCENE, 0, 0, 1.2f, 0)) {
        scene_busy = 0;
        return 0;
    }
    scene_redraw_pending = 1; /* wait for C_SCENE to apply the macros before refreshing either view */
    scene_cur = (uint8_t)scene_id;
    if (manual && song_runtime_playback && playback_mode == PLAY_MODE_SONG) {
        song_runtime_manual_scene = (uint8_t)scene_id;
        song_runtime_manual_scene_pending = 1u;
        /* A direct player choice supersedes an unstarted automatic recall. */
        song_runtime_scene_pending = 0u;
    }
    if (announce)
        app_say("Scene", t);
    return 1;
}

static void scene_recall(int k)
{
    int result = song_runtime_scene_recall_apply(k, 1u, 1u);
    if (result < 0) {
        app_say("Scene empty", "hold its key to store");
    } else if (result == 0 && song_runtime_playback &&
               playback_mode == PLAY_MODE_SONG) {
        /* Do not lose a manual override just because an automatic morph is busy. */
        song_runtime_manual_scene_request = (uint8_t)k;
        song_runtime_manual_scene_request_pending = 1u;
        song_runtime_scene_pending = 0u;
    }
}

static void roll(uint32_t mask, const char *what)
{
    uint32_t seed = rnd() % 100000u;
    float morph = S.style == STYLE_WILD ? 0.3f : 1.5f;
    char t[16] = "#";
    undo_snapshot();
    fill_end_for_roll();                /* keep Fill's current values; release only its temporary ownership */
    cmd(C_ROLL, 0, mask, morph, seed);
    rolls++;
    if ((mask & ROLL_SOUND) == ROLL_SOUND) {
        set.seed = seed;
        set.last_patch = -1;
        set_dirty = 1;
    }
    scene_cur = 0xFF;
    int_text((int32_t)seed, t + 1);
    app_say(what, t);
}

static void tap_tempo(void)
{
    uint32_t now = plat_ms();
    if (ui.ntap && now - ui.tap_t[(ui.ntap - 1) & 3] > 2000u)
        ui.ntap = 0;                     /* a pause starts a new count */
    ui.tap_t[ui.ntap & 3] = now;
    ui.ntap++;
    if (ui.ntap >= 2) {
        int n = ui.ntap > 4 ? 4 : ui.ntap;
        uint32_t span = now - ui.tap_t[(ui.ntap - n) & 3];
        float bpm = 60000.0f * (float)(n - 1) / (float)(span ? span : 1u);
        char t[16];
        {   const ParamMeta *tm = &g_param_meta[P_TEMPO];   /* (the tempo's own range) */
            bpm = fm_clampf(bpm, tm->lo, tm->hi);
            cmd(C_PARAM, 0, P_TEMPO, (bpm - tm->lo) / (tm->hi - tm->lo), 0);
            S.target[P_TEMPO] = (bpm - tm->lo) / (tm->hi - tm->lo);
        }
        int_text((int32_t)(bpm + 0.5f), t);
        text_cat(t, " BPM");
        app_say("Tap tempo", t);
    } else {
        app_say("Tap tempo", "keep tapping");
    }
}

static void fill_release_try(void)
{
    if (!ui.fill || !ui.fill_release_pending)
        return;
    if (ui.fill_manual_mask == 0u) {
        if (!cmd_param_pair(P_G1_ENERGY, ui.fill_dens,
                            P_G2_ENERGY, ui.fill_rat))
            return;
    } else if (ui.fill_manual_mask == 0x01u) {
        if (!cmd(C_PARAM, 0u, P_G2_ENERGY, ui.fill_rat, 0u))
            return;
    } else if (ui.fill_manual_mask == 0x02u) {
        if (!cmd(C_PARAM, 0u, P_G1_ENERGY, ui.fill_dens, 0u))
            return;
    }
    ui.fill = 0u;
    ui.fill_release_pending = 0u;
    if (!(ui.fill_manual_mask & 0x01u) && !ui.fill_owner_g1)
        song_runtime_ownership.param[P_G1_ENERGY >> 5] &=
            ~((uint32_t)1u << (P_G1_ENERGY & 31u));
    if (!(ui.fill_manual_mask & 0x02u) && !ui.fill_owner_g2)
        song_runtime_ownership.param[P_G2_ENERGY >> 5] &=
            ~((uint32_t)1u << (P_G2_ENERGY & 31u));
    ui.fill_manual_mask = 0u;
}

static void fill_end_for_roll(void)
{
    if (ui.fill) {
        if (!(ui.fill_manual_mask & 0x01u) && !ui.fill_owner_g1)
            song_runtime_ownership.param[P_G1_ENERGY >> 5] &=
                ~((uint32_t)1u << (P_G1_ENERGY & 31u));
        if (!(ui.fill_manual_mask & 0x02u) && !ui.fill_owner_g2)
            song_runtime_ownership.param[P_G2_ENERGY >> 5] &=
                ~((uint32_t)1u << (P_G2_ENERGY & 31u));
    }
    ui.fill = 0u;
    ui.fill_release_pending = 0u;
    ui.fill_owner_g1 = 0u;
    ui.fill_owner_g2 = 0u;
    ui.fill_manual_mask = 0u;
}

static void fill(int on)
{
    if (on && !ui.fill) {
        float g1 = fm_minf(1.0f, S.target[P_G1_ENERGY] + 0.4f);
        float g2 = fm_minf(1.0f, S.target[P_G2_ENERGY] + 0.3f);
        if (!cmd_param_pair(P_G1_ENERGY, g1, P_G2_ENERGY, g2)) {
            app_say("Fill", "Command queue busy");
            return;
        }
        ui.fill_dens = S.target[P_G1_ENERGY];
        ui.fill_rat = S.target[P_G2_ENERGY];
        ui.fill_owner_g1 = (uint8_t)song_runtime_has_param(P_G1_ENERGY);
        ui.fill_owner_g2 = (uint8_t)song_runtime_has_param(P_G2_ENERGY);
        ui.fill_manual_mask = 0u;
        ui.fill = 1u;
        song_runtime_claim_param(P_G1_ENERGY);
        song_runtime_claim_param(P_G2_ENERGY);
    } else if (!on && ui.fill) {
        ui.fill_release_pending = 1u;
        fill_release_try();
    }
}

static int fx_filter_release(void)
{
    if (!ui.fx_filter_active) return 1;
    if (!cmd_param_pair(P_FLT_MORPH, ui.fx_filter_saved_morph,
                        P_FLT_CUT, ui.fx_filter_saved_cut))
        return 0;
    S.target[P_FLT_MORPH] = ui.fx_filter_saved_morph;
    S.target[P_FLT_CUT] = ui.fx_filter_saved_cut;
    ui.fx_filter_active = 0u;
    return 1;
}

static void fx_filter_set(uint8_t mode)
{
    float morph = mode == 1u ? 0.0f : 1.0f;
    float cutoff = mode == 1u ? 0.28217f : 0.77542f;
    if (!ui.fx_filter_active) {
        ui.fx_filter_saved_morph = S.target[P_FLT_MORPH];
        ui.fx_filter_saved_cut = S.target[P_FLT_CUT];
    }
    if (cmd_param_pair(P_FLT_MORPH, morph, P_FLT_CUT, cutoff)) {
        S.target[P_FLT_MORPH] = morph;
        S.target[P_FLT_CUT] = cutoff;
        ui.fx_filter_active = mode;
    }
}

static void fx_perf_special_key(unsigned index, int down, uint32_t keys)
{
    if (index == 14u || index == 15u) {
        uint32_t other = 1u << WK[index == 14u ? 15u : 14u];
        if (down) {
            fx_filter_set(index == 14u ? 1u : 2u);
        } else if (keys & other) {
            fx_filter_set(index == 14u ? 2u : 1u);
        } else {
            (void)fx_filter_release();
        }
    }
}

static void perf_key(int pk, int down)
{
    if (pk >= PK_S1 && pk <= PK_S4) {
        int scene = pk - PK_S1;
        uint8_t bit = (uint8_t)(1u << scene);
        if (down) {
            ui.scene_down_t[scene] = plat_ms(); /* never bias a time used for elapsed-time subtraction */
            ui.scene_down_mask |= bit;
            ui.scene_stored[scene] = 0;
        } else {
            if ((ui.scene_down_mask & bit) && !ui.scene_stored[scene])
                scene_recall(scene);
            ui.scene_down_mask &= (uint8_t)~bit;
            ui.scene_down_t[scene] = 0;
        }
        return;
    }
    if (pk == PK_FILL) {
        fill(down);
        if (down && ui.fill)
            app_say("Fill", "while held");
        return;
    }
    if (pk == PK_LOCK) {
        if (!down) {
            int on = pint(&S, P_RH_ENGINE) != RH_LOCK;
            float nv = on ? 0.75f : 0.25f;
            if (cmd(C_PARAM, 0, P_RH_ENGINE, nv, 0)) {
                S.target[P_RH_ENGINE] = nv;
                song_runtime_claim_param(P_RH_ENGINE);
                scene_cur = 0xFF;
                app_say("Rhythm", rh_engine_name(on ? RH_LOCK : RH_THRESHOLD));
            } else {
                app_say("Rhythm", "Command queue busy");
            }
        }
        return;
    }
    if (!down)
        return;
    switch (pk) {
    case PK_TAP: tap_tempo(); break;
    case PK_FREEZE: {
        int on = S.target[P_RV_FREEZE] < 0.5f;
        float nv = on ? 0.75f : 0.25f;
        if (cmd(C_PARAM, 0, P_RV_FREEZE, nv, 0)) {
            S.target[P_RV_FREEZE] = nv;
            song_runtime_claim_param(P_RV_FREEZE);
            app_say("Freeze", on ? "On: the reverb holds" : "Off");
        } else {
            app_say("Freeze", "Command queue busy");
        }
        break;
    }
    case PK_LATCH: {
        uint32_t k;
        ui.latch = !ui.latch;
        if (!ui.latch)                   /* latch off: what it held lets go */
            for (k = 0; k < NKEYS; k++)
                if ((latched >> k & 1u) && key_node[k] >= 0) {
                    if (key_layer[k] && key_layer[k] != 4u)
                        cmd(C_KEY_NOTE, 0, (uint32_t)key_node[k], 0.0f, key_layer[k]);
                    mo_key((int)k, -1, 0, 0);
                    key_node[k] = -1;
                    key_layer[k] = 0;
                }
        latched = 0;
        app_say("Latch", ui.latch ? "On: keys hold" : "Off");
        break;
    }
    case PK_MBANK: case PK_MPAD: {
        unsigned layer = (unsigned)(pk - PK_MBANK);
        int muted = !ui.mute[layer];
        if (cmd(C_LAYER, layer, 0, muted ? 0.0f : 1.0f, 0)) {
            ui.mute[layer] = (uint8_t)muted;
            song_runtime_claim_layer(layer);
            app_say(pk == PK_MBANK ? "Layer 1" : "Layer 2", muted ? "Muted" : "On");
        }
        break;
    }
    case PK_MSEQ:
        ui.mute[2] = !ui.mute[2];
        cmd(C_MUTESEQ, ui.mute[2], 0, 0.0f, 0);
        app_say("Generators", ui.mute[2] ? "Muted (keys still play)" : "On");
        break;
    case PK_MDRUM: {                     /* the drums on and off (their parameter: the patch keeps it) */
        int on = !pint(&S, P_DR_ON);
        cmd(C_PARAM, 0, P_DR_ON, on ? 0.75f : 0.25f, 0);
        S.target[P_DR_ON] = on ? 0.75f : 0.25f;
        app_say("Drums", on ? "On" : "Off");
        break;
    }
    case PK_DKEYS:                       /* the keys play the drums, and back */
        if (set.keys_to == 3) set.keys_to = ui.keys_prev;
        else { ui.keys_prev = set.keys_to; set.keys_to = 3; }
        cmd(C_KEYS, set.keys_to, 0, 0.0f, 0);
        app_say("Keys", set.keys_to == 3 ? "Play the drums" : KEYS_N[set.keys_to]);
        break;
    case PK_UNDO: undo(); break;
    case PK_PANIC: cmd(C_PANIC, 0, 0, 0.0f, 0); latched = 0; mo_panic(); app_say("Panic", "all notes off"); break;
    }
}

static int perf_key_of(uint32_t k)       /* the eight PLAY-held performance keys */
{
    static const uint8_t PLAY_PK[8] = {
        PK_S1, PK_S2, PK_S3, PK_S4,
        PK_TAP, PK_DKEYS, PK_PANIC, PK_UNDO
    };
    int i;
    for (i = 0; i < 8; i++)
        if (WK[i] == k)
            return PLAY_PK[i];
    return PK_NONE;
}

static int fx_perf_key_index(uint32_t k)
{
    int i;
    for (i = 0; i < 16; ++i)
        if (WK[i] == k)
            return i;
    return -1;
}

static int fx_perf_key_of(uint32_t k)
{
    static const uint8_t FX_PK[8] = {
        PK_MBANK, PK_MPAD, PK_MDRUM, PK_MSEQ,
        PK_FILL, PK_LATCH, PK_FREEZE, PK_LOCK
    };
    int i = fx_perf_key_index(k);
    return i >= 0 && i < 8 ? FX_PK[i] : PK_NONE;
}

static int perf_key_active(int pk)
{
    if (pk >= PK_MBANK && pk <= PK_MPAD)
        return ui.mute[pk - PK_MBANK];
    if (pk == PK_MDRUM)
        return !pint(&S, P_DR_ON);
    if (pk == PK_MSEQ)
        return ui.mute[2];
    if (pk >= PK_S1 && pk <= PK_S4)
        return scene_cur == pk - PK_S1;
    if (pk == PK_FILL)
        return ui.fill;
    if (pk == PK_LATCH)
        return ui.latch;
    if (pk == PK_FREEZE)
        return S.target[P_RV_FREEZE] >= 0.5f;
    if (pk == PK_LOCK)
        return pint(&S, P_RH_ENGINE) == RH_LOCK;
    if (pk == PK_DKEYS)
        return set.keys_to == 3;
    return 0;
}

static int page_of_button(uint32_t b)
{
    int p;
    for (p = PG_SCALE; p <= PG_PAD; p++)
        if (PAGES[p].btn == (int)b)
            return p;
    return -1;
}

/* LFO uses PLAY's direct held-button/timestamp test; no separate pending or debounce state. */
static uint8_t map3d_gesture; /* LFO + map-camera knob turn */

static int lfo_overlay_shown(void)
{
    if (song_editor_active || ui.page != PG_HOME)
        return 0;
    /* The map no longer has a held-LFO route overlay; LFO routes are
     * available from the Home Perform LFO screen. */
    return !ui.map_view && ui.perf_mode == 4u;
}

static const uint8_t song_director_family_bits[7] = {
    SONG_PROJECT_FAMILY_FX, SONG_PROJECT_FAMILY_RHYTHM,
    SONG_PROJECT_FAMILY_DRUMS, SONG_PROJECT_FAMILY_GENERATORS,
    SONG_PROJECT_FAMILY_LFOS, SONG_PROJECT_FAMILY_VOICE1,
    SONG_PROJECT_FAMILY_VOICE2
};

static void song_director_settings_changed(void)
{
    song_director_settings_pending = (uint8_t)!song_project_save_director_settings();
    if (song_director_settings_pending)
        app_say("Settings pending", "project save failed");
    else
        app_say("Director settings", "saved to project");
    ui.redraw = 1u;
}

static void song_director_settings_key(uint32_t key)
{
    unsigned i;
    for (i = 0u; i < 8u; ++i)
        if (WK[i] == key) break;
    if (i >= 8u) return;
    if (i == 0u) song_project_work.mute_all ^= 1u;
    else song_project_work.muted_families ^= song_director_family_bits[i - 1u];
    song_director_settings_changed();
}

/* Stage 11D-5: white keys toggle existing events on the visible editor page. */
static void song_editor_toggle_key(uint32_t key)
{
    unsigned slot;
    unsigned event_index;
    song_project_event_t *event;

    for (slot = 0u; slot < 16u; ++slot)
        if (WK[slot] == key)
            break;
    if (slot >= 16u)
        return;

    event_index = (unsigned)song_editor_page * SONG_PROJECT_EVENTS_PER_PAGE + slot;
    if (event_index >= SONG_PROJECT_MAX_EVENTS)
        return;
    event = &song_project_work.events[event_index];
    if (event->type == 0u)
        return;
    if (song_editor_prompt) return;

    if (event->flags & SONG_PROJECT_EVENT_FLAG_DISABLED) {
        event->flags &= (uint8_t)~SONG_PROJECT_EVENT_FLAG_DISABLED;
        app_say("Event", "Enabled");
    } else {
        event->flags |= SONG_PROJECT_EVENT_FLAG_DISABLED;
        app_say("Event", "Disabled");
    }
    ui.redraw = 1u;
}

/* ------------------------------------------------------------------ input --- */
static void keys_in(uint32_t keys)
{
    uint32_t k, btn = ui.btn;
    int mod_save = (btn >> B_SAVE) & 1u, mod_home = (btn >> B_HOME) & 1u, mod_play = (btn >> B_PLAY) & 1u;
    int mod_sel = (btn >> B_SEL) & 1u;
    for (k = 0; k < NKEYS; k++) {
        uint32_t bit = 1u << k;
        if ((keys & bit) && !(ui.keys & bit)) {
            if (song_editor_active && song_director_settings_active) {
                song_director_settings_key(k);
                continue;
            }
            if (mod_play) {                         /* PLAY held: performance keys on every page */
                int pk = perf_key_of(k);
                ui.play_used = 1;
                if (pk < PK_NONE)
                    ui.play_perf_keys |= (uint16_t)(1u << pk);
                perf_key(pk, 1);
                continue;
            }
            if (ui.page == PG_HOME && ui.perf_mode == 5u) {
                int fx_index = fx_perf_key_index(k);
                if (fx_index >= 0) {
                    int pk = fx_perf_key_of(k);
                    if (pk < PK_NONE) {
                        ui.fx_perf_keys |= (uint16_t)(1u << pk);
                        perf_key(pk, 1);
                    }
                    if (fx_index == 14 || fx_index == 15)
                        fx_perf_special_key((unsigned)fx_index, 1, keys);
                    continue;
                }
            }
            /* The editor owns ordinary key-downs: white keys toggle slots; all other keys are ignored. */
            if (song_editor_active) {
                if (!song_editor_prompt && !song_editor_structural_mode)
                    song_editor_toggle_key(k);
                continue;
            }
            if (ui.glo_pending && (btn >> B_GLO & 1u)) {
                int i;
                for (i = 0; i < 10; i++)
                    if (WK[i] == k)
                        break;
                if (i < 10) {
                    ui.seed_entry = 1;
                    ui.redraw = 1;
                    if (ui.seed_count < 5u) {
                        ui.seed_value = ui.seed_value * 10u + (uint32_t)(i == 9 ? 0 : i + 1);
                        ui.seed_count++;
                    }
                }
                continue;                           /* GLO pending consumes keys; only digit keys enter seed mode */
            }
            if (ui.seed_entry)
                continue;                           /* ignore every further key until GLO is released */
            if (delete_mode) {
                if (!delete_prompt && ui.page == PG_PATCH && k < 16u) {
                    uint8_t type;
                    char name[8], title[24];
                    delete_slot = (int8_t)(bank * 16 + (int)k);
                    type = slot_inventory_classify((int)delete_slot);
                    slot_inventory_set((int)delete_slot, type);
                    if (type == SLOT_PATCH || type == SLOT_SONG_PROJECT) {
                        slot_name((int)delete_slot, name);
                        title[0] = 0;
                        text_cat(title, type == SLOT_SONG_PROJECT ? "Delete Project " : "Delete Patch ");
                        text_cat(title, name);
                        delete_prompt = 1u;
                        app_say(title, "OCT+ delete / HOME cancel");
                    } else if (type == SLOT_EMPTY) {
                        app_say("Empty slot", "choose another slot");
                    } else {
                        app_say("Unknown data", "delete protected");
                    }
                    ui.redraw = 1u;
                }
                continue;
            }
            if (lfo_overlay_shown()) {
                int route;
                for (route = 0; route < 8; route++)
                    if (WK[route] == k)
                        break;
                if (route < 8) {
                    if (!S.slot[route].src || S.slot[route].src >= NUM_SRC) {
                        app_say("Route", "Empty slot");
                    } else {
                        int bypass = !(S.mod_bypass & (1u << route));
                        if (cmd(C_MOD_BYPASS, (uint32_t)route, (uint32_t)bypass, 0.0f, 0)) {
                            song_runtime_claim_mod_bypass((unsigned)route);
                            app_say("Route", bypass ? "Bypassed" : "Enabled");
                        }
                    }
                    ui.redraw = 1;
                }
                /* The whole keyboard is reserved while the LFO route page is active. */
                continue;
            }
            if (mod_save && mod_home && ui.page == PG_PATCH && k < 16u) {
                ui.save_used = 1; ui.home_used = 1;
                song_project_create(bank * 16 + (int)k);
                continue;
            }
            if (mod_save && k < 16u) {             /* SAVE + key: project update or patch save */
                int slot = bank * 16 + (int)k;
                ui.save_used = 1;
                if (selected_project == slot)
                    song_project_save(slot);
                else
                    patch_save(slot);
                continue;
            }
            if (mod_home && !mod_save && k < 16u) {
                ui.home_used = 1;
                patch_load(bank * 16 + (int)k);
                continue;
            }
            if (mod_sel && (ui.sel_pending || ui.sel_used) && !mod_save && !mod_home) {
                int step = black_key_step(k);
                if (step) {
                    ui.sel_used = 1;
                    ui.sel_pending = 0;
                    transpose_root(step);
                    continue;
                }
            }
            if (ui.latch && (latched & bit) && key_node[k] >= 0) {   /* latched: a second press lets it go */
                if (key_layer[k] && key_layer[k] != 4u)
                    cmd(C_KEY_NOTE, 0, (uint32_t)key_node[k], 0.0f, key_layer[k]);
                mo_key((int)k, -1, 0, 0);
                key_node[k] = -1;
                key_layer[k] = 0;
                latched &= ~bit;
                continue;
            }
            {
                int nd = key_to_node(k);
                uint32_t v = vel_of(touch_vel(k));
                if (nd < 0 || S.build_req)
                    continue;
                {
                    float velocity = (float)(v ? v : 100u) * (1.0f / 127.0f);
                    uint8_t route;
                    if (set.keys_to == 3)
                        route = 4u;
                    else if (set.keys_to == 2 && split_mode) {
                        int lower_layer = set.rv_full ? 1 : 0;
                        int layer = ((int)k < (int)set.cap_uni) ? lower_layer : (1 - lower_layer);
                        route = (uint8_t)(1u << layer);
                    } else if (set.keys_to == 2)
                        route = 3u;
                    else
                        route = (uint8_t)(1u << set.keys_to);
                    key_node[k] = (int8_t)nd;
                    key_layer[k] = route;
                    if (cmd(C_KEY_NOTE, 1, (uint32_t)nd, velocity, route) && route != 4u)
                        vocab_note(nd, route);
                    mo_key((int)k, nd, (int)(v ? v : 100u), 1);
                }
                if (ui.latch)
                    latched |= bit;
            }
        } else if (!(keys & bit) && (ui.keys & bit)) {
            int pk = perf_key_of(k);
            if (pk < PK_NONE && (ui.play_perf_keys & (uint16_t)(1u << pk))) {
                ui.play_perf_keys &= (uint16_t)~(1u << pk);
                if (pk == PK_FILL || pk == PK_LOCK ||
                    (pk >= PK_S1 && pk <= PK_S4 &&
                     (ui.scene_down_mask & (1u << (pk - PK_S1)))))
                    perf_key(pk, 0);
            }
            {
                int fx_index = fx_perf_key_index(k);
                if (fx_index == 14 || fx_index == 15)
                    fx_perf_special_key((unsigned)fx_index, 0, keys);
            }
            if (ui.fx_perf_keys) {
                int fxpk = fx_perf_key_of(k);
                if (fxpk < PK_NONE &&
                    (ui.fx_perf_keys & (uint16_t)(1u << fxpk))) {
                    ui.fx_perf_keys &= (uint16_t)~(1u << fxpk);
                    if (fxpk == PK_FILL || fxpk == PK_LOCK)
                        perf_key(fxpk, 0);
                }
            }
            if (key_node[k] >= 0 && !(latched & bit)) {
                if (key_layer[k] && key_layer[k] != 4u)
                    cmd(C_KEY_NOTE, 0, (uint32_t)key_node[k], 0.0f, key_layer[k]);
                mo_key((int)k, -1, 0, 0);
                key_node[k] = -1;
                key_layer[k] = 0;
            }
        }
    }
    for (k = 0; k < NSCENE; k++)                 /* a scene key held a second: store */
        if ((ui.scene_down_mask & (1u << k)) && !ui.scene_stored[k] &&
            (uint32_t)(plat_ms() - ui.scene_down_t[k]) >= 1000u)
            scene_store((int)k);
    ui.keys = keys;
}

static const char *const BANK_N[N_BANK] = {"Bank A", "Bank B", "Bank C", "Bank D"};

static void go_page(int pg)
{
    if (pg != PG_HOME)
        ui.map_view = 0;
    else
        ui.perf_mode = 0;
    ui.page = pg;
    ui.redraw = 1;
    if (pg == PG_SETUP)
        ui.sub[PG_SETUP] = set.setup_sub % NS(SUB_SETUP);
    if (pg == PG_PATCH)
        app_say(PAGES[pg].name, "P patch  S project  ? unknown");
    else if (pg != PG_HOME && PAGES[pg].sub)
        app_say(PAGES[pg].name, PAGES[pg].sub[ui.sub[pg]].name);
    else
        app_say(PAGES[pg].name, "");
}

static void bank_step(int d)             /* OCT - / + or K1 on the Patches page */
{
    int b = clamp((int)bank + d, 0, N_BANK - 1);
    if (b != (int)bank) {
        bank = (uint8_t)b;
        ui.redraw = 1;
    }
    app_say(BANK_N[bank], "SAVE + key: save   /   HOME + key: load");
}

static void oct_step(int b)             /* a single OCT press, applied on release */
{
    char t[24];
    if (ui.page == PG_PATCH) { bank_step(b == B_OCTUP ? 1 : -1); return; }
    value_text(P_OCTAVES, norm_of(P_OCTAVES), t, sizeof t);
    if (set.keys_to == 2) {
        if (split_mode) {
            split_mode = 0;
            if (b == B_OCTUP)
                edit_param(P_OCTAVES, 1);
            value_text(P_OCTAVES, norm_of(P_OCTAVES), t, sizeof t);
            app_say("Keyboard mode", t);
            return;
        }
        if (b == B_OCTUP &&
            octs_is_keys_in_row((int)real_of(P_OCTAVES, norm_of(P_OCTAVES)))) {
            split_mode = 1;
            app_say("Keyboard mode", "Split");
            return;
        }
    }
    edit_param(P_OCTAVES, b == B_OCTUP ? 1 : -1);
    value_text(P_OCTAVES, norm_of(P_OCTAVES), t, sizeof t);
    app_say(set.keys_to == 2 ? "Keyboard mode" : "Octaves", t);
}

static void scale_step(int det)
{
    const ParamMeta *m = &g_param_meta[P_SCALE];
    int n = scale_count(), k;
    float nv;
    char t[40];
    if (n <= 0)
        return;
    k = (int)(norm_of(P_SCALE) * (float)n);
    if (k >= n) k = n - 1;
    k = (k + det + n) % n;
    nv = ((float)k + 0.5f) / (float)n;
    /* Match edit_param()'s normal queue/structural handling, but wrap the index. */
    if (m->structural) {
        if (ui.pend_id >= 0 && ui.pend_id != P_SCALE &&
            !flush_pending_structural())
            return;
        ui.pend_id = P_SCALE;
        ui.pend_v = nv;
        ui.pend_t = plat_ms();
    } else {
        cmd(C_PARAM, 0, P_SCALE, nv, 0);
        S.target[P_SCALE] = nv;
    }
    value_text(P_SCALE, norm_of(P_SCALE), t, sizeof t);
    app_say("Scale", t);
    if (ui.map_view) {
        text_cpy(ui.map_info_text, t, sizeof ui.map_info_text);
        ui.map_info_t = plat_ms();
        ui.map_info_show = 1;
        ui.redraw = 1;
    }
    ui.redraw = 1;
}

static void home_perf_mode(uint8_t mode)
{
    if (song_editor_active || ui.page != PG_HOME || ui.map_view || ui.rec_t || ui.save_t)
        return;
    ui.perf_mode = mode;
    ui.perf_moved = 0;
    ui.perf_flash_t = 0;
    if (mode == 1u) home_env_clear = 1;
    ui.redraw = 1;
    app_say(mode == 1u ? "Envelopes" : mode == 2u ? "Arpeggiator" :
            mode == 3u ? "Drum patterns" : mode == 4u ? "Modulation" :
            "FX Performance", "");
}

static void song_editor_sync_cursor(void);

static void buttons_in(uint32_t btn)
{
    uint32_t b, now = plat_ms() | 1u;
    uint32_t down = btn & ~ui.btn, up = ui.btn & ~btn;
    uint32_t oct_mask = (1u << B_OCTDN) | (1u << B_OCTUP);

    /* Director Settings admits only transport and its GLO close gesture. */
    if (song_editor_active && song_director_settings_active) {
        uint32_t allowed = (1u << B_GLO) | (1u << B_PLAY);
        btn &= allowed;
        down = btn & ~ui.btn;
        up = ui.btn & ~btn;
    }

    /* The editor owns REC: suppress tap, double-tap, hold, and REC combos. */
    if (song_editor_active) {
        uint32_t rec_mask = 1u << B_REC;
        btn &= ~rec_mask;
        down &= ~rec_mask;
        up &= ~rec_mask;
        ui.rec_t = 0;
        ui.rec_used = 0;
        ui.rec_tap = 0;
    }

    /* SEL + one OCT: scale navigation. The two-OCT Vocabulary gesture
       keeps priority when both OCT buttons are pressed together. */
    if (!song_editor_active && !ui.sel_oct_combo && !ui.oct_combo &&
        !ui.rec_t && !ui.save_t && !(btn & (1u << B_SAVE)) &&
        (btn & (1u << B_SEL)) &&
        ((btn & oct_mask) == (1u << B_OCTDN) ||
         (btn & oct_mask) == (1u << B_OCTUP)) &&
        ((down & oct_mask) || (ui.oct_pending && (down & (1u << B_SEL))))) {
        ui.sel_oct_combo = 1;
        ui.sel_used = 1;
        ui.sel_pending = 0;
        ui.oct_pending = (btn & (1u << B_OCTUP)) ? 2 : 1;
    }

    /* Recognise the pair before processing either individual button. */
    if (!song_editor_active && !ui.sel_oct_combo && !ui.oct_combo && !(btn & (1u << B_SAVE)) &&
        (btn & oct_mask) == oct_mask) {
        ui.oct_combo = 1;
        ui.oct_pending = 0;
        vocab_toggle();
    }

    ui.btn = btn;
    for (b = 0; b < NB; b++) {
        int pg;
        if (!(down >> b & 1u))
            continue;
        switch (b) {
        case B_REC: ui.rec_t = now; ui.rec_used = 0; break;
        case B_HOME:
            ui.home_t = now; ui.home_used = 0;
            if (ui.rec_t) { ui.rec_used = 1; ui.home_used = 1; roll(ROLL_KNOBS, "Roll the knobs"); }   /* REC + HOME: the knobs */
            else if (ui.save_t && ui.page != PG_PATCH && !song_editor_active) { /* SAVE + HOME: lock the knobs */
                int on = !S.locked[SEC_KNOBS];
                ui.save_used = 1; ui.home_used = 1;
                cmd(C_LOCK, SEC_KNOBS, on, 0.0f, 0);
                app_say("Knobs", on ? "Locked: rolls leave them" : "Unlocked");
            }
            break;
        case B_SAVE:
            ui.save_t = now; ui.save_used = 0;
            break;
        case B_PLAY:
            ui.play_t = now; ui.play_used = 0; ui.redraw = 1;
            break;
        case B_OCTDN: case B_OCTUP:
            if (delete_mode) break;
            if (ui.sel_oct_combo || ui.oct_combo) break;
            if (b == B_OCTDN && ui.page == PG_PATCH && !song_editor_active &&
                !(btn & ((1u << B_OCTUP) | (1u << B_SAVE)))) {
                delete_hold_t = now;
                ui.oct_pending = 0u;
                break;
            }
            if ((ui.save_t || (btn & (1u << B_SAVE))) && !song_editor_active) {
                ui.save_used = 1;
                if (b == B_OCTUP) keep_settings();
                break;
            }
            ui.oct_pending = b == B_OCTUP ? 2 : 1;
            break;
        default:
            /* FX is EDIT inside the Song Editor: toggle the structural mode
             * without leaving the current page or changing the selection. */
            if (song_editor_active && b == B_GLO) {
                if (!song_editor_structural_mode && selected_project >= 0 &&
                    !song_director_settings_active) {
                    song_director_settings_open_pending = 1u;
                    app_say("Director settings", "White keys / K1 activity");
                    ui.redraw = 1u;
                }
                break;
            }
            if (song_editor_active && song_director_settings_active)
                break;
            if (song_editor_active && b == B_EDIT) {
                if (song_editor_prompt)
                    break;
                if (song_editor_structural_mode) {
                    if (song_editor_blueprint_dirty || song_editor_split_pending) {
                        song_editor_prompt = SONG_EDITOR_PROMPT_G_EXIT;
                        app_say("Save Blueprint changes?",
                                "SAVE save / HOME discard / SELECT cancel");
                    } else {
                        song_editor_structural_mode = 0u;
                        app_say("Event Editor", "");
                    }
                } else {
                    song_editor_snapshot_blueprint();
                    song_editor_structural_op = 0u;
                    song_editor_split_pending = 0u;
                    song_editor_structural_mode = 1u;
                    app_say("Structural Editor", "K1 operation / K2 value");
                }
                ui.redraw = 1u;
                break;
            }
            if (song_editor_active)
                break;
            if (b == B_GLO && !ui.rec_t && !ui.save_t) {
                ui.glo_t = now;
                ui.glo_pending = 1;
                ui.seed_entry = 0;
                ui.seed_count = 0;
                ui.seed_value = 0;
                ui.redraw = 1;
                break;
            }
            if (ui.page == PG_HOME && !ui.map_view && !ui.rec_t && !ui.save_t &&
                !(btn & (1u << B_SAVE)) && b == B_FX) {
                home_perf_mode(5u);
                break;
            }
            if (ui.page == PG_HOME && !ui.map_view && !ui.rec_t && !ui.save_t &&
                !(btn & (1u << B_SAVE)) && b == B_EDIT) {
                if (selected_project >= 0 && selected_project < (int)N_PATCH &&
                    slot_inventory_get((int)selected_project) == SLOT_SONG_PROJECT) {
                    song_editor_active = 1u;
                    song_editor_prompt = SONG_EDITOR_PROMPT_NONE;
                    song_editor_structural_mode = 0u;
                    song_director_settings_active = 0u;
                    song_director_settings_open_pending = 0u;
                    ui.map_view = 0u;
                    ui.perf_mode = 0u;
                    ui.redraw = 1u;
                    app_say("Song Project", "Editor");
                } else {
                    song_editor_enter();
                }
                break;
            }
            if (ui.page == PG_HOME && !ui.map_view && !ui.rec_t && !ui.save_t &&
                !(btn & (1u << B_SAVE)) &&
                (b == B_ENV || b == B_ARP || b == B_LFO || b == B_SEQ)) {
                home_perf_mode(b == B_ENV ? 1u : b == B_ARP ? 2u :
                               b == B_SEQ ? 3u : 4u);
                break;
            }
            if (b == B_LFO && ui.page == PG_HOME && ui.map_view &&
                !(btn & ((1u << B_REC) | (1u << B_SAVE)))) {
                ui.lfo_t = now;
                ui.redraw = 1;
                break;
            }
            pg = page_of_button(b);
            if (pg < 0)
                break;
            if (b == B_SEL && ui.sel_oct_combo)
                break;                              /* consumed by SEL + OCT scale navigation */
            if (b == B_SEL && !ui.rec_t && !ui.save_t) {
                ui.sel_pending = 1;
                ui.sel_used = 0;
                break;
            }
            if (ui.rec_t) {                          /* REC + page: roll that page's sections; FX or LFO: motion and effects */
                ui.rec_used = 1;
                if (PAGES[pg].secs & ROLL_MOTION) roll(ROLL_MOTION, "Roll motion & effects");
                else roll(PAGES[pg].secs, PAGES[pg].name);
            } else if (ui.save_t) {                  /* SAVE + page: lock / unlock its sections */
                uint32_t s, on = !S.locked[__builtin_ctz(PAGES[pg].secs)];
                ui.save_used = 1;
                for (s = 0; s < NUM_SECTIONS; s++)
                    if (PAGES[pg].secs >> s & 1u)
                        cmd(C_LOCK, s, on, 0.0f, 0);
                app_say(PAGES[pg].name, on ? "Locked: rolls leave it" : "Unlocked");
            } else {
                go_page(pg);
            }
            break;
        }
    }
    if (!delete_mode && delete_hold_t && ui.page == PG_PATCH &&
        (btn & (1u << B_OCTDN)) && !(btn & (1u << B_OCTUP)) &&
        (uint32_t)(now - delete_hold_t) >= 700u) {
        delete_mode = 1u;
        delete_prompt = 0u;
        delete_slot = -1;
        ui.oct_pending = 0u;
        ui.redraw = 1u;
        app_say("Delete mode", "Choose a slot");
    }
    /* Map retains its original held-LFO route overlay. */
    if (ui.map_view && ui.lfo_t && (down & ~(1u << B_LFO))) {
        map3d_gesture = 0u;
        ui.lfo_t = 0;
        ui.redraw = 1;
    }
    if (ui.map_view && (up & (1u << B_LFO))) {
        if (ui.lfo_t && now - ui.lfo_t < 450u && !map3d_gesture)
            go_page(PG_LFO);
        map3d_gesture = 0u;
        ui.lfo_t = 0;
        ui.redraw = 1;
    }

    /* REC: a tap rolls everything; held 0.7 s, a mutation. */
    if (ui.rec_t && (btn >> B_REC & 1u) && !ui.rec_used && now - ui.rec_t >= 700u) {
        ui.rec_used = 1;
        undo_snapshot();
        cmd(C_MUTATE, 0, 0, 0.35f, 0);
        app_say("Mutate", "a nudge to everything");
    }
    if (up >> B_REC & 1u) {
        if (!ui.rec_used) {
            if (ui.rec_tap && now - ui.rec_tap < 400u) {   /* a double tap: everything */
                ui.rec_tap = 0;
                roll(ROLL_ALL, "Roll everything");
            } else ui.rec_tap = now ? now : 1u;           /* a tap: the sound, once no second tap follows */
        }
        ui.rec_t = 0;
    }
    if (up >> B_HOME & 1u) {                         /* HOME: Map -> Perform -> Setup -> Map */
        if (delete_mode) {
            delete_mode = 0u;
            delete_prompt = 0u;
            delete_slot = -1;
            app_say("Patches", "Delete cancelled");
            ui.redraw = 1u;
        } else if (song_editor_active && song_editor_home_chord_latched) {
            song_editor_home_chord_latched = 0u;
        } else if (song_editor_active) {
            if (song_editor_prompt) {
                song_editor_prompt_action(2u);
            } else if (song_editor_page_dirty() || song_editor_blueprint_dirty ||
                       song_editor_split_pending) {
                song_editor_prompt = SONG_EDITOR_PROMPT_EXIT;
                app_say("Save project changes?", "SAVE save / HOME discard all / SELECT cancel");
            } else {
                song_editor_exit();
            }
        } else if (!ui.home_used) {
            if (ui.page == PG_HOME) {
                if (ui.map_view) {
                    ui.map_view = 0;
                    ui.map_info_show = 0;
                    ui.redraw = 1;
                    app_say("Perform", "");
                } else if (ui.perf_mode) {
                    ui.perf_mode = 0;
                    ui.perf_moved = 0;
                    ui.redraw = 1;
                    app_say("Perform", "");
                } else {
                    ui.map_view = 1;
                    ui.redraw = 1;
                    app_say("Full Map", "");
                }
            } else if (ui.page == PG_SETUP) {
                go_page(PG_HOME);
                ui.map_view = 1;
                ui.redraw = 1;
                app_say("Full Map", "");
            } else
                go_page(PG_HOME);
        }
        ui.home_t = 0;
    }
    if (up >> B_GLO & 1u) {
        if (song_editor_active && song_director_settings_open_pending) {
            song_director_settings_open_pending = 0u;
            song_director_settings_active = 1u;
            ui.redraw = 1u;
            app_say("Director settings", "White keys / K1 activity");
        } else if (song_editor_active && song_director_settings_active) {
            song_director_settings_active = 0u;
            ui.redraw = 1u;
            app_say("Song Editor", "Director settings closed");
        } else if (ui.glo_pending) {
            if (ui.seed_count) {
                char t[12] = "#";
                undo_snapshot();
                fill_end_for_roll();
                ui.roll_pend = 0;
                cmd(C_ROLL, 0, SEC_ALL, 1.0f, ui.seed_value);
                rolls++;
                set.seed = ui.seed_value;
                set.last_patch = -1;
                set_dirty = 1;
                scene_cur = 0xFF;
                int_text((int32_t)ui.seed_value, t + 1);
                app_say("Seed", t);
            } else if (ui.glo_t && now - ui.glo_t >= 450u) {
                go_page(PG_SETUP);
            } else {
                go_page(PG_PAD);
            }
        }
        ui.glo_pending = 0;
        ui.glo_t = 0;
        ui.seed_entry = 0;
        ui.seed_count = 0;
        ui.seed_value = 0;
        ui.redraw = 1;
    }
    if (up >> B_SAVE & 1u) {                         /* a SAVE tap: the Patches page, and back */
        if (song_editor_active) {
            if (!ui.save_used) {
                if (song_editor_prompt)
                    song_editor_prompt_action(1u);
                else if (song_editor_save())
                    song_editor_snapshot_page();
            }
        } else if (!ui.save_used) {
            if (ui.page == PG_PATCH)
                go_page(ui.prev_page);
            else {
                ui.prev_page = ui.page;
                go_page(PG_PATCH);
            }
        }
        ui.save_t = 0;
    }
    if (up >> B_SEL & 1u) {
        if (song_editor_active && song_editor_prompt) {
            song_editor_prompt_action(3u);
        } else if (song_editor_active) {
            /* Slot navigation belongs to the SELECT encoder, not the SEL button. */
        } else if (ui.sel_pending && !ui.sel_used)
            go_page(PG_SCALE);
        ui.sel_pending = 0;
        ui.sel_used = 0;
    }
    if (up >> B_PLAY & 1u) {                         /* PLAY tap: Patch transport or Song Project playback */
        ui.scene_down_mask = 0;
        if (!ui.play_used && now - ui.play_t < 400u) {
            song_clock_snapshot_t play_clock;
            song_clock_read(&play_clock);
            if (play_clock.transport) {
                song_runtime_playback = 0u;
                if ((song_runtime_gesture_pool_find_state(
                SONG_GESTURE_RUNTIME_ACTIVE) != (song_gesture_runtime_t *)0 ||
             song_runtime_gesture_pool_find_state(
                SONG_GESTURE_RUNTIME_HELD) != (song_gesture_runtime_t *)0))
                    song_runtime_cancel_active_gestures();
                (void)song_runtime_cancel_pending();
                /* Processing the pending audio acknowledgement above can turn
                   QUEUED into ACTIVE after the first check. Catch that race
                   before leaving the stopped runtime for the Director tick. */
                if ((song_runtime_gesture_pool_find_state(
                SONG_GESTURE_RUNTIME_ACTIVE) != (song_gesture_runtime_t *)0 ||
             song_runtime_gesture_pool_find_state(
                SONG_GESTURE_RUNTIME_HELD) != (song_gesture_runtime_t *)0))
                    song_runtime_cancel_active_gestures();
                (void)cmd(C_TRANSPORT, 0u, 0u, 0.0f, 0);
                app_say("Sequencer", "Stopped");
            } else if (playback_mode == PLAY_MODE_SONG) {
                if (song_runtime_play_start(song_editor_active)) {
                    app_say(song_editor_active ? "Project preview" : "Song Project",
                            song_editor_active ? "Page start" : "From bar 1");
                } else {
                    app_say("Project", "cannot start here");
                }
            } else {
                (void)cmd(C_TRANSPORT, 1u, 0u, 0.0f, 0);
                app_say("Sequencer", "Running");
            }
        }
        ui.play_t = 0;
        ui.redraw = 1;
    }
    if (delete_mode && (up & (1u << B_OCTUP))) {
        if (delete_prompt && delete_slot >= 0)
            save_page_delete_slot((int)delete_slot);
        delete_mode = 0u;
        delete_prompt = 0u;
        delete_slot = -1;
        ui.oct_pending = 0u;
        ui.redraw = 1u;
    }
    if (up & (1u << B_OCTDN))
        delete_hold_t = 0u;
    /* SEL+OCT completes on OCT release; SEL may already have been released. */
    if (ui.sel_oct_combo && (up & oct_mask)) {
        int pending = ui.oct_pending;
        ui.oct_pending = 0;
        ui.sel_oct_combo = 0;
        if (pending)
            scale_step(pending == 2 ? 1 : -1);
    }
    /* A pair ends on the first release, but stays latched until both are up. */
    else if (ui.oct_combo && (up & oct_mask)) {
        if (!(btn & oct_mask)) ui.oct_combo = 0;
    } else if (!delete_mode && !ui.oct_combo && (up & oct_mask) && ui.oct_pending) {
        int pending = ui.oct_pending;
        ui.oct_pending = 0;
        if ((ui.save_t || (btn & (1u << B_SAVE))) && !song_editor_active) {
            ui.save_used = 1;
            if (pending == 2) keep_settings();
        } else if (song_editor_active) {
            if (!(ui.save_t || (btn & (1u << B_SAVE))) && !song_editor_prompt) {
                uint8_t target = song_editor_page;
                if (pending == 2) {
                    if (target < 23u) ++target;
                } else if (target > 0u) {
                    --target;
                }
                song_editor_request_page(target);
            }
        } else oct_step(pending == 2 ? B_OCTUP : B_OCTDN);
    }
}

static int strlen_(const char *s) { int n = 0; while (s[n]) n++; return n; }
/* what a knob moves: its part of the instrument, and how many parameters ride its path */
static void macro_targets(int m, char *b, int max)
{
    int i, n = 0;
    char u[8];
    for (i = 0; i < NUM_PARAMS; i++)
        if (knob_of(i) == m && (S.kpath[i][0] || S.kpath[i][1] || S.kpath[i][2] || S.kpath[i][3]))
            n++;
    text_cpy(b, knob_name(m), max);
    text_cat(b, ": ");
    int_text(n, u);
    text_cat(b, u);
    text_cat(b, " parameters");
}

static int perf_map_shown(void);

/* Select the first catalogue entry belonging to a family. */
static uint8_t song_editor_first_event(uint8_t family)
{
    unsigned i;
    for (i = 0u; i < SONG_EVENT_CATALOGUE_COUNT; ++i)
        if (SONG_EVENT_CATALOGUE[i].id != 0u &&
                SONG_EVENT_CATALOGUE[i].family == family)
            return SONG_EVENT_CATALOGUE[i].id;
    return 0u;
}

/* Keep the transient dictionary cursor aligned with the selected slot. */
static void song_editor_sync_cursor(void)
{
    unsigned event_index = (unsigned)song_editor_page *
        SONG_PROJECT_EVENTS_PER_PAGE + song_editor_selected;
    const song_project_event_t *event = &song_project_work.events[event_index];
    const song_event_definition_t *d = event->type ?
        song_event_definition(event->type) : 0;
    if (d) {
        song_editor_family = d->family;
        song_editor_event_id = event->type;
    } else {
        song_editor_family = SONG_EDITOR_FAMILY_OFF;
        song_editor_event_id = 0u;
    }
}

static void song_editor_step_family(int delta)
{
    unsigned event_index = (unsigned)song_editor_page *
        SONG_PROJECT_EVENTS_PER_PAGE + song_editor_selected;
    song_project_event_t *event = &song_project_work.events[event_index];
    int family_index = song_editor_family == SONG_EDITOR_FAMILY_OFF ? 0 :
                       (int)song_editor_family + 1;
    int steps = delta;

    while (steps > 0) {
        family_index = (family_index + 1) % 8;
        --steps;
    }
    while (steps < 0) {
        family_index = (family_index + 7) % 8;
        ++steps;
    }
    song_editor_family = family_index == 0 ? SONG_EDITOR_FAMILY_OFF :
                         (uint8_t)(family_index - 1);
    song_editor_event_id = song_editor_family == SONG_EDITOR_FAMILY_OFF ? 0u :
                           song_editor_first_event(song_editor_family);

    if (song_editor_event_id == 0u) {
        memset(event, 0, sizeof(*event));
        app_say("Family", "Off");
    } else if ((song_editor_event_id >= 48u && song_editor_event_id <= 54u)) {
        app_say("Pending", "Structural editor");
    } else {
        if (event->type == 0u) {
            event->flags = SONG_PROJECT_EVENT_FLAG_DISABLED;
            event->position = 0u;
            event->duration = 16u;
        }
        event->type = song_editor_event_id;
        /* Parameter edits are transient until SAVE; a new dictionary choice starts at zero. */
        event->param_a = 0u;
        event->param_b = 0u;
        app_say("Family", song_event_family_name(song_editor_family));
    }
    ui.redraw = 1u;
}

static void song_editor_step_event(int delta)
{
    int id = (int)song_editor_event_id;
    int steps = delta;
    unsigned event_index = (unsigned)song_editor_page *
        SONG_PROJECT_EVENTS_PER_PAGE + song_editor_selected;
    song_project_event_t *event = &song_project_work.events[event_index];

    if (song_editor_family == SONG_EDITOR_FAMILY_OFF ||
        song_editor_first_event(song_editor_family) == 0u) return;
    while (steps > 0) {
        int found = 0;
        int candidate;
        for (candidate = id + 1; candidate <= SONG_EVENT_CATALOGUE_COUNT; ++candidate) {
            const song_event_definition_t *d = song_event_definition((uint8_t)candidate);
            if (d && d->family == song_editor_family) {
                id = candidate;
                found = 1;
                break;
            }
        }
        if (!found) id = song_editor_first_event(song_editor_family);
        --steps;
    }
    while (steps < 0) {
        int found = 0;
        int candidate;
        for (candidate = id - 1; candidate >= 1; --candidate) {
            const song_event_definition_t *d = song_event_definition((uint8_t)candidate);
            if (d && d->family == song_editor_family) {
                id = candidate;
                found = 1;
                break;
            }
        }
        if (!found) {
            int candidate2;
            id = song_editor_first_event(song_editor_family);
            for (candidate2 = SONG_EVENT_CATALOGUE_COUNT; candidate2 >= 1; --candidate2) {
                const song_event_definition_t *d = song_event_definition((uint8_t)candidate2);
                if (d && d->family == song_editor_family) {
                    id = candidate2;
                    break;
                }
            }
        }
        ++steps;
    }
    song_editor_event_id = (uint8_t)id;
    if ((song_editor_event_id >= 48u && song_editor_event_id <= 54u)) {
        app_say("Pending", "Structural editor");
        ui.redraw = 1u;
        return;
    }
    {
        const song_event_definition_t *d = song_event_definition(song_editor_event_id);
        if (d) {
            if (event->type == 0u) {
                event->flags = SONG_PROJECT_EVENT_FLAG_DISABLED;
                event->position = 0u;
                event->duration = 16u;
            }
            event->type = song_editor_event_id;
            /* Parameter edits are transient until SAVE; a new dictionary choice starts at zero. */
            event->param_a = 0u;
            event->param_b = 0u;
            app_say("Event", d->name);
        }
    }
    ui.redraw = 1u;
}

static const char *song_editor_param_model_name(uint8_t model)
{
    static const char *const names[] = {
        "None", "Scalar", "Pair", "Grouped", "Latch", "Structural"
    };
    return model < (sizeof(names) / sizeof(names[0])) ? names[model] : "Unknown";
}

static const char *song_editor_boundary_name(uint8_t boundary)
{
    static const char *const names[] = {
        "Free", "Section", "Phrase", "Explicit release",
        "Live", "Blueprint", "Pattern cycle"
    };
    return boundary < (sizeof(names) / sizeof(names[0])) ? names[boundary] : "Unknown";
}

/* Stage 11D-4: editor-facing names and safe storage ranges for event parameters.
 * Continuous/choice values use a compact 0..127 editor range. Binary choices use
 * 0/1. This is an editor vocabulary; it does not imply a runtime executor. */
typedef struct {
    uint8_t id;
    const char *a_name;
    const char *b_name;
    uint8_t a_max;
    uint8_t b_max;
} song_editor_param_info_t;

/* Stage 12D-15: Events 20, 22 and 23 final contracts. */
static const song_editor_param_info_t song_editor_param_info[] = {
    { 1u, "L1 change", "L2 change", 127u, 127u },
    { 2u, "L1 points", "L2 points", 127u, 127u },
    { 3u, "Direction", "Strength", 1u, 127u },
    { 4u, "Layer", "Function", 1u, 11u },
    { 5u, "A", "B", 127u, 127u },
    {58u, "A", "B", 127u, 127u },
    { 6u, "G1 Rate", "G2 Rate", 127u, 127u },
    { 7u, "G1 Spread", "G2 Spread", 127u, 127u },
    { 8u, "G1 Energy", "G2 Energy", 127u, 127u },
    {55u, "G1 Reach", "G2 Reach", 127u, 127u },
    { 9u, "G1 Envelope", "G2 Envelope", 127u, 127u },
    {56u, "G1 Env Rate", "G2 Env Rate", 127u, 127u },
    {57u, "G1 Contour", "G2 Contour", 127u, 127u },
    {10u, "Direction", "Activity", 1u, 127u },
    {11u, "Evolve intensity", 0, 127u, 0u },
    {12u, "Character", "Intensity", 127u, 127u },
    {13u, "Motion", "Turn", 127u, 127u },
    {14u, "Engine", "Assignment", 1u, 1u },
    {16u, "Phrase", 0, 6u, 0u },
    {17u, "Fill", "Ghost", 127u, 127u },
    {18u, "Kick mute target", "Kick level", 5u, 127u },
    {20u, "Operation", "Value", 2u, 127u },
    {21u, "Hat Density", "Hat Decay", 127u, 127u },
    {22u, "Accent", "Shape", 127u, 2u },
    {23u, "Kick Density", "Snare Density", 127u, 127u },

    {25u, "Sample slot", 0, 31u, 0u },
    {26u, "Drum", "Pattern", 3u, 127u },
    {27u, "L1 On/Mute", "L2 On/Mute", 1u, 1u },
    {28u, "Layer level", "Drum level", 127u, 127u },
    {29u, "L1 Level", "L2 Level", 127u, 127u },
    {30u, "Layer", "Register", 1u, 2u },
    {31u, "Timbre position", 0, 127u, 0u },
    {32u, "L1 Balance", "L2 Balance", 127u, 127u },
    {33u, "L1 Partials", "L2 Clarity", 2u, 127u },
    {34u, "Density", 0, 127u, 0u },
    {35u, "Route", "On / Off", 7u, 1u },
    {36u, "LFO control", "Target value", 11u, 127u },
    {37u, "Groove", "Transition", 127u, 1u },
    {38u, "Motion", "Transition", 127u, 1u },
    {40u, "Family", "Destination", 4u, 20u },
    {42u, "Cutoff target", "Sweep range", 127u, 127u },
    { 59u, "Filter type", "Cutoff Hz", 4u, 127u},
    {43u, "Delay send", "Delay time", 127u, 127u },
    {44u, "Reverb send", "Decay", 127u, 127u },
    {45u, "Sustain", "Tone", 127u, 127u },
    {46u, "Freeze", 0, 1u, 0u }
};

static const song_editor_param_info_t *song_editor_get_param_info(uint8_t id)
{
    unsigned i;
    for (i = 0u; i < sizeof(song_editor_param_info) / sizeof(song_editor_param_info[0]); ++i)
        if (song_editor_param_info[i].id == id) return &song_editor_param_info[i];
    return 0;
}

static void song_editor_param_value_text(uint8_t event_id, int parameter_b,
                                         unsigned value, unsigned auxiliary, char *out)
{
    if (event_id == 59u && !parameter_b) {
        static const char *const types[5] = {
            "Low-pass", "LP > band", "Band-pass", "Band > HP", "High-pass"
        };
        text_cpy(out, types[value < 5u ? value : 0u], 32u);
    } else if (event_id == 59u && parameter_b) {
        float hz = 60.0f * fexp2(((float)value / 127.0f) * flog2(300.0f));
        int_text((int)(hz + 0.5f), out);
        text_cat(out, " Hz");
    } else if (event_id == 46u && !parameter_b) {
        text_cpy(out, value ? "On" : "Off", 32u);
    } else if (event_id == 16u && !parameter_b) {
        text_cpy(out, phrase_name((int)value), 32u);
    } else if (event_id == 21u) {
        int percent = ((int)value * 100 + 63) / 127;
        int_text(percent, out);
        text_cat(out, "%");
    } else if (event_id == 18u && !parameter_b) {
        text_cpy(out, pmute_name((int)value), 32u);
    } else if (event_id == 18u && parameter_b) {
        int_text((int)((value * 100u + 63u) / 127u), out);
        text_cat(out, "%");
    } else if (event_id == 26u && !parameter_b) {
        static const char *const drums[4] = {"Kick", "Snare", "Hat", "Tom"};
        text_cpy(out, drums[value & 3u], 32u);
    } else if (event_id == 26u && parameter_b) {
        if (!value) text_cpy(out, "Linear", 32u);
        else if (value == PAT_CNT[auxiliary & 3u]) text_cpy(out, "Silent", 32u);
        else {
            char total[8];
            int_text((int)value, out);
            int_text((int)PAT_CNT[auxiliary & 3u], total);
            text_cat(out, " / ");
            text_cat(out, total);
        }
    } else if (event_id == 20u && !parameter_b) {
        static const char *const operations[3] = {"Swing", "Global Density", "Pulse Character"};
        text_cpy(out, operations[value < 3u ? value : 0u], 32u);
    } else if ((event_id == 20u && parameter_b) ||
               (event_id == 22u && !parameter_b) || event_id == 23u) {
        int percent = ((int)value * 100 + 63) / 127;
        int_text(percent, out);
        text_cat(out, "%");
    } else if (event_id == 22u && parameter_b) {
        static const char *const shapes[3] = {"Off", "Layer 1", "Layer 2"};
        text_cpy(out, shapes[value < 3u ? value : 0u], 32u);
    } else if (event_id == 17u) {
        int percent = ((int)value * 100 + 63) / 127;
        int_text(percent, out);
        text_cat(out, "%");
    } else if (event_id == 25u && !parameter_b) {
        char slot_text[8];
        int_text((int)value + 1, slot_text);
        text_cpy(out, "Slot ", 32u);
        text_cat(out, slot_text);
    } else if (event_id == 36u && !parameter_b) {
        static const char *const targets[12] = {
            "LFO 1 Rate", "LFO 2 Rate", "LFO 3 Rate", "LFO 4 Rate", "LFO 5 Rate", "LFO 6 Rate",
            "LFO 1 Shape", "LFO 2 Shape", "LFO 3 Shape", "LFO 4 Shape", "LFO 5 Shape", "LFO 6 Shape"
        };
        text_cpy(out, targets[value < 12u ? value : 0u], 32u);
    } else if (event_id == 36u && parameter_b && auxiliary >= 6u) {
        text_cpy(out, PICK(LFO_N, value), 32u);
    } else if ((event_id == 37u || event_id == 38u) && !parameter_b) {
        int amount = ((int)value * 200 + 63) / 127 - 100;
        int_text(amount, out);
        text_cat(out, "%");
    } else if ((event_id == 37u || event_id == 38u) && parameter_b) {
        text_cpy(out, value ? "Ramp" : "Immediate", 32u);
    } else if (event_id == 40u && !parameter_b) {
        static const char *const families[5] = {"Voices", "Generators", "Drums", "Rhythm", "Effects"};
        text_cpy(out, families[value < 5u ? value : 0u], 32u);
    } else if (event_id == 40u && parameter_b) {
        int destination = song_event40_destination(auxiliary, value);
        if (destination >= 0) param_name(destination, out, 32);
        else text_cpy(out, "?", 32u);
    } else if (event_id == 35u && !parameter_b) {
        text_cpy(out, "Route ", 32u);
        int_text((int)value + 1, out + 6);
    } else if (event_id == 35u && parameter_b) {
        text_cpy(out, value ? "On" : "Off", 32u);
    } else if (event_id == 9u && !parameter_b) {
        static const char *const routes[4] = {
            "Plays own points", "Moves other layer",
            "Adds to other layer", "Multiplies other layer"
        };
        text_cpy(out, routes[value < 4u ? value : 0u], 32u);
    } else if (event_id == 29u || event_id == 34u ||
               (event_id == 33u && parameter_b)) {
        int_text((int)((value * 100u + 63u) / 127u), out);
        text_cat(out, "%");
    } else if (event_id == 30u) {
        static const char *const layers[2] = {"Layer 1", "Layer 2"};
        static const char *const registers[3] = {
            "Octave down", "As tuned", "Octave up"
        };
        if (parameter_b)
            text_cpy(out, registers[value < 3u ? value : 1u], 32u);
        else
            text_cpy(out, layers[value < 2u ? value : 0u], 32u);
    } else if (event_id == 31u) {
        int amount = ((int)value * 200 + 63) / 127 - 100;
        int_text(amount, out);
        text_cat(out, "%");
    } else if (event_id == 33u && !parameter_b) {
        static const char *const partials[3] = {"Natural", "Genus", "Wide"};
        text_cpy(out, partials[value < 3u ? value : 0u], 32u);
    } else {
        int_text((int)value, out);
    }
}

static void song_editor_step_param(int delta, int parameter_b)
{
    unsigned event_index = (unsigned)song_editor_page *
        SONG_PROJECT_EVENTS_PER_PAGE + song_editor_selected;
    song_project_event_t *event = &song_project_work.events[event_index];
    const song_editor_param_info_t *info;
    uint8_t *value;
    unsigned maximum;
    int next;

    /* K3/K4 may edit only the event currently selected in the dictionary. */
    if (event->type == 0u || (event->type >= 48u && event->type <= 54u) ||
        (song_editor_event_id >= 48u && song_editor_event_id <= 54u) ||
        event->type != song_editor_event_id) return;
    info = song_editor_get_param_info(event->type);
    if (!info) return;

    if (event->type == 26u) {
        unsigned drum = (unsigned)event->param_a & 3u;
        unsigned pattern = (((unsigned)event->param_a >> 2) << 7) |
                           (unsigned)event->param_b;
        if (!parameter_b) {
            next = (int)drum + delta;
            if (next < 0) next = 0;
            if (next >= NUM_DRUMS) next = NUM_DRUMS - 1;
            drum = (unsigned)next;
            if (pattern > PAT_CNT[drum]) pattern = PAT_CNT[drum];
            event->param_a = (uint8_t)(drum | ((pattern >> 7) << 2));
            event->param_b = (uint8_t)(pattern & 0x7Fu);
        } else {
            next = (int)pattern + delta;
            if (next < 0) next = 0;
            if (next > (int)PAT_CNT[drum]) next = (int)PAT_CNT[drum];
            pattern = (unsigned)next;
            event->param_a = (uint8_t)(drum | ((pattern >> 7) << 2));
            event->param_b = (uint8_t)(pattern & 0x7Fu);
        }
        ui.redraw = 1u;
        return;
    }

    if (event->type == SONG_EVENT_ID_05 || event->type == SONG_EVENT_ID_58) {
        unsigned layer = event->type == SONG_EVENT_ID_58 ? 1u : 0u;
        int function = ui_func((int)layer);
        if (function < 0 || function >= NUM_GENS || function == GEN_SEQUENCE ||
            !gen_ab_name(function, 0)[0] || !gen_ab_name(function, 1)[0])
            return;
        maximum = 127u;
    } else if (event->type == 35u && !parameter_b) {
        unsigned route_count = song_runtime_authored_route_count();
        if (!route_count) return;
        maximum = route_count - 1u;
    } else if (event->type == 36u) {
        maximum = parameter_b ? (event->param_a >= 6u ? 8u : 127u) : 11u;
    } else if (event->type == 40u) {
        unsigned choices = song_event40_destination_count(event->param_a);
        maximum = parameter_b ? (choices ? choices - 1u : 0u) : 4u;
    } else {
        maximum = parameter_b ? info->b_max : info->a_max;
    }
    if (maximum == 0u && !(event->type == 35u && !parameter_b &&
                           song_runtime_authored_route_count() == 1u)) return;
    value = parameter_b ? &event->param_b : &event->param_a;
    next = (int)*value + delta;
    if (next < 0) next = 0;
    if (next > (int)maximum) next = (int)maximum;
    *value = (uint8_t)next;
    if (!parameter_b && event->type == 36u && event->param_a >= 6u && event->param_b > 8u)
        event->param_b = 8u;
    if (!parameter_b && event->type == 40u) {
        unsigned choices = song_event40_destination_count(event->param_a);
        if (choices && event->param_b >= choices)
            event->param_b = (uint8_t)(choices - 1u);
    }
    ui.redraw = 1u;
}

static void song_editor_step_timing(int position_delta, int duration_delta)
{
    unsigned event_index = (unsigned)song_editor_page *
        SONG_PROJECT_EVENTS_PER_PAGE + song_editor_selected;
    song_project_event_t *event = &song_project_work.events[event_index];
    int position;
    uint32_t duration;

    if (event->type == 0u) return;

    if (position_delta) {
        position = (int)event->position + position_delta;
        if (position < 0) position = 0;
        if (position > 15) position = 15;
        event->position = (uint8_t)position;
    }

    if (duration_delta) {
        duration = event->duration;
        if (duration_delta > 0) {
            uint32_t step = (uint32_t)duration_delta;
            uint32_t remaining = (uint32_t)0xFFFFu - duration;
            duration = step >= remaining ?
                (uint32_t)0xFFFFu : duration + step;
        } else {
            uint32_t step = (uint32_t)(-(duration_delta + 1)) + 1u;
            duration = duration > step ? duration - step : 1u;
        }
        if (duration == 0u) duration = 1u;
        event->duration = (uint16_t)duration;
    }

    ui.redraw = 1u;
}

static void song_editor_structural_step(int delta);
static void song_editor_begin_split_preview(void);
static void song_editor_split_step(int delta);
static void song_editor_split_scene_step(int delta);
static void song_editor_split_role_step(int delta);

/* MATHS_FULL_MAP_3D_V1: lightweight screen-only surface projection.
 * It deliberately keeps the existing 120-sample trail history in draw_full_map().
 * The root node (Engine.root) is the camera's world-space origin, so transposition
 * recentres the view without changing any engine coordinates. */
static float map3d_yaw, map3d_pitch = 0.13f;
static float map3d_zoom = 1.0f;
/* Per-frame cached root and camera transform. Reused by all three screen strips. */
static float map3d_root_x, map3d_root_y, map3d_root_z;
static float map3d_yaw_s, map3d_yaw_c, map3d_pitch_s, map3d_pitch_c;

static void map3d_surface_point(int surf, float x, float y, float *p0, float *p1, float *p2);

static void map3d_prepare(void)
{
    float root[3];
    if (S.eng.n_nodes > 0) {
        uint32_t ri = S.eng.root < S.eng.n_nodes ? S.eng.root : 0u;
        const Node *rn = &S.eng.node[ri];
        map3d_surface_point(S.eng.surface, rn->x, rn->y,
                            &root[0], &root[1], &root[2]);
    } else {
        root[0] = root[1] = root[2] = 0.0f;
    }
    map3d_root_x = root[0];
    map3d_root_y = root[1];
    map3d_root_z = root[2];
    map3d_yaw_s = fsin(map3d_yaw);
    map3d_yaw_c = fsin(map3d_yaw + 0.25f);
    map3d_pitch_s = fsin(map3d_pitch);
    map3d_pitch_c = fsin(map3d_pitch + 0.25f);
}

static void map3d_surface_point(int surf, float x, float y, float *p0, float *p1, float *p2)
{
    float ca = fsin(x + 0.25f), sa = fsin(x);
    float b = surf == SURF_SPHERE ? (y - 0.5f) * 0.5f : y;
    float cb = fsin(b + 0.25f), sb = fsin(b);
    if (surf == SURF_SPHERE) {
        *p0 = cb * ca; *p1 = cb * sa; *p2 = sb;
    } else if (surf == SURF_TORUS) {
        float r = 0.66f + 0.32f * cb;
        *p0 = r * ca; *p1 = r * sa; *p2 = 0.32f * sb;
    } else {
        *p0 = (fm_clampf(x, 0.0f, 1.0f) - 0.5f) * 1.60f;
        *p1 = (0.5f - fm_clampf(y, 0.0f, 1.0f)) * 1.60f;
        *p2 = 0.0f;
    }
}

static void map3d_project(float x, float y, int32_t *sx, int32_t *sy, float *depth)
{
    float p[3], dx, dy, dz, xx, yy, up, dp, k;
    map3d_surface_point(S.eng.surface, x, y, &p[0], &p[1], &p[2]);
    dx = p[0] - map3d_root_x;
    dy = p[1] - map3d_root_y;
    dz = p[2] - map3d_root_z;
    xx = dx * map3d_yaw_c - dy * map3d_yaw_s;
    yy = dx * map3d_yaw_s + dy * map3d_yaw_c;
    up = dz * map3d_pitch_c + yy * map3d_pitch_s;
    dp = yy * map3d_pitch_c - dz * map3d_pitch_s;
    k = 1.0f / (1.0f + 0.18f * dp);
    *sx = (int32_t)(120.0f + xx * k * 91.0f * map3d_zoom + 0.5f);
    *sy = (int32_t)(112.0f - up * k * 91.0f * map3d_zoom + 0.5f);
    if (depth) *depth = dp;
}

static void map3d_line(float x0, float y0, float x1, float y1, int steps, int32_t band_y, uint16_t colour, int thickness)
{
    int i;
    int32_t px = 0, py = 0, lx = 0, ly = 0;
    for (i = 0; i <= steps; i++) {
        float t = (float)i / (float)steps;
        float x = x0 + (x1 - x0) * t;
        float y = y0 + (y1 - y0) * t;
        map3d_project(x, y, &px, &py, 0);
        if (i && !((py < band_y && ly < band_y) || (py >= band_y + 80 && ly >= band_y + 80))) {
            cv_line(lx, ly - band_y, px, py - band_y, colour);
            if (thickness > 1)
                cv_line(lx + 1, ly - band_y, px + 1, py - band_y, colour);
        }
        lx = px; ly = py;
    }
}

static void map3d_wire(int32_t band_y)
{
    int i;
    if (S.eng.surface == SURF_PLANE) {
        for (i = 0; i <= 8; i++) {
            float q = (float)i / 8.0f;
            map3d_line(q, 0.0f, q, 1.0f, 12, band_y, C_GRAY, 1);
            map3d_line(0.0f, q, 1.0f, q, 12, band_y, C_GRAY, 1);
        }
    } else if (S.eng.surface == SURF_TORUS) {
        for (i = 0; i < 12; i++) {
            float q = (float)i / 12.0f;
            map3d_line(0.0f, q, 1.0f, q, 48, band_y, C_GRAY, 1);
            map3d_line(q, 0.0f, q, 1.0f, 20, band_y, C_GRAY, 1);
        }
    } else {
        for (i = 1; i < 6; i++)
            map3d_line(0.0f, (float)i / 6.0f, 1.0f, (float)i / 6.0f, 40, band_y, C_GRAY, 1);
        for (i = 0; i < 8; i++)
            map3d_line((float)i / 8.0f, 0.0f, (float)i / 8.0f, 1.0f, 24, band_y, C_GRAY, 1);
    }
}

static void encoders_in(void)
{
    int32_t e[NE];
    uint32_t k;
    for (k = 0; k < NE; k++)
        e[k] = plat_enc((int)k);

    /* MATHS_FULL_MAP_3D_V1: hold LFO and turn K1/K2 to rotate the map camera. */
    if (ui.map_view && ui.lfo_t && (ui.btn & (1u << B_LFO))) {
        if (e[EN_K1]) {
            map3d_yaw += (float)e[EN_K1] * 0.018f;
            map3d_yaw -= fm_floorf(map3d_yaw);
            map3d_gesture = 1u;
            e[EN_K1] = 0;
            ui.redraw = 1;
        }
        if (e[EN_K2]) {
            map3d_pitch += (float)e[EN_K2] * 0.018f;
            map3d_pitch = fm_clampf(map3d_pitch, -0.42f, 0.42f);
            map3d_gesture = 1u;
            e[EN_K2] = 0;
            ui.redraw = 1;
        }
        if (e[EN_K3]) {
            map3d_zoom += (float)e[EN_K3] * 0.035f;
            map3d_zoom = fm_clampf(map3d_zoom, 0.55f, 2.40f);
            map3d_gesture = 1u;
            e[EN_K3] = 0;
            ui.redraw = 1;
        }
    }
    if (song_editor_active) {
        int next;
        if (song_director_settings_active) {
            if (e[EN_K1]) {
                int level = (int)song_project_work.activity_level + e[EN_K1];
                while (level < 0) level += 4;
                level %= 4;
                song_project_work.activity_level = (uint8_t)level;
                song_director_settings_changed();
            }
            return;
        }
        if (song_editor_prompt) return;
        /* SELECT browses slots vertically, then advances to the next column. */
        if (e[EN_SELECT]) {
            next = ((int)song_editor_selected + e[EN_SELECT]) % 16;
            if (next < 0) next += 16;
            song_editor_selected = (uint8_t)next;
            song_editor_sync_cursor();
            ui.redraw = 1u;
        }
        /* G3: K1 selects a Blueprint operation; K2 edits its value. */
        if (song_editor_structural_mode) {
            if (e[EN_K1]) {
                int op = ((int)song_editor_structural_op + e[EN_K1]) % 4;
                if (op < 0) op += 4;
                if (song_editor_structural_op == 2u)
                    song_editor_split_pending = 0u;
                song_editor_structural_op = (uint8_t)op;
                if (op == 2) song_editor_begin_split_preview();
                ui.redraw = 1u;
            }
            if (song_editor_structural_op == 2u) {
                if (e[EN_K2]) song_editor_split_step(e[EN_K2]);
                if (e[EN_K3]) song_editor_split_scene_step(e[EN_K3]);
                if (e[EN_K4]) song_editor_split_role_step(e[EN_K4]);
            } else if (e[EN_K2]) {
                song_editor_structural_step(e[EN_K2]);
            }
            return;
        }
        /* PRESET/ALGO edit timing; K1/K2 browse the dictionary; K3/K4 edit parameters. */
        if (e[EN_PRESET] || e[EN_ALGO])
            song_editor_step_timing(e[EN_PRESET], e[EN_ALGO]);
        if (e[EN_K1]) song_editor_step_family(e[EN_K1]);
        if (e[EN_K2]) song_editor_step_event(e[EN_K2]);
        if (e[EN_K3]) song_editor_step_param(e[EN_K3], 0);
        if (e[EN_K4]) song_editor_step_param(e[EN_K4], 1);
        return;
    }
    /* Home Perform: the three navigation encoders directly control performance routing.
       Leave SEL combinations to the existing Map/Home modifier handlers below. */
    if (ui.page == PG_HOME && !ui.map_view && !perf_map_shown() &&
        !ui.sel_pending && !ui.sel_used) {
        if (e[EN_SELECT]) {
            int next = ((int)set.keys_to + e[EN_SELECT]) % 4;
            if (next < 0) next += 4;
            set.keys_to = (uint8_t)next;
            cmd(C_KEYS, set.keys_to, 0, 0.0f, 0);
            set_dirty = 1;
            app_say("Keys", KEYS_SHORT_N[set.keys_to]);
            ui.redraw = 1;
            e[EN_SELECT] = 0;
        }
        if (e[EN_PRESET]) {
            edit_param(P_G1_POINTS, e[EN_PRESET]);
            item_say(P_G1_POINTS);
            e[EN_PRESET] = 0;
        }
        if (e[EN_ALGO]) {
            edit_param(P_G2_POINTS, e[EN_ALGO]);
            item_say(P_G2_POINTS);
            e[EN_ALGO] = 0;
        }
    }
    /* SEL + Select on Perform Home / full-screen Map: cycle the performance-key destination. */
    if (ui.page == PG_HOME && !perf_map_shown() &&
        (ui.sel_pending || ui.sel_used) && e[EN_SELECT]) {
        int next = ((int)set.keys_to + e[EN_SELECT]) % 4;
        if (next < 0) next += 4;
        set.keys_to = (uint8_t)next;
        cmd(C_KEYS, set.keys_to, 0, 0.0f, 0);
        set_dirty = 1;
        ui.sel_used = 1;
        ui.sel_pending = 0;
        app_say("Keys", KEYS_SHORT_N[set.keys_to]);
        ui.redraw = 1;
        e[EN_SELECT] = 0;
    }
    /* SEL + Presets / Algorithm: change the point count of each layer. */
    if (ui.page == PG_HOME && (ui.sel_pending || ui.sel_used)) {
        if (e[EN_PRESET]) {
            ui.sel_used = 1;
            ui.sel_pending = 0;
            edit_param(P_G1_POINTS, e[EN_PRESET]);
            item_say(P_G1_POINTS);
            e[EN_PRESET] = 0;
        }
        if (e[EN_ALGO]) {
            ui.sel_used = 1;
            ui.sel_pending = 0;
            edit_param(P_G2_POINTS, e[EN_ALGO]);
            item_say(P_G2_POINTS);
            e[EN_ALGO] = 0;
        }
    }
    /* SEL + performance knobs on Perform Home / Map: edit the Envelope page
       of the layer currently receiving keyboard input. Both / Drums safely consume
       the turn without changing either macros or envelope parameters. */
    if (ui.page == PG_HOME && (ui.sel_pending || ui.sel_used)) {
        int dest = (int)set.keys_to;
        int ids[4];
        ids[0] = dest == 0 ? P_G1_ENV : P_G2_ENV;
        ids[1] = dest == 0 ? P_G1_ERATE : P_G2_ERATE;
        ids[2] = dest == 0 ? P_G1_CONTOUR : P_G2_CONTOUR;
        ids[3] = dest == 0 ? P_G1_ROUTE : P_G2_ROUTE;
        for (k = 0; k < 4u; k++) {
            int32_t d = e[EN_K1 + k];
            if (d) {
                ui.sel_used = 1;
                ui.sel_pending = 0;
                if (dest == 0 || dest == 1) {
                    edit_param(ids[k], d);
                    item_say(ids[k]);
                }
                e[EN_K1 + k] = 0;
            }
        }
    }
    /* Persistent Home Perform modes own K1-K4 until another mode is selected.
       Both / Drums still consume ENV and ARP turns without changing either layer. */
    if (ui.page == PG_HOME && !ui.map_view &&
        (ui.perf_mode == 1u || ui.perf_mode == 2u || ui.perf_mode == 3u)) {
        int moved = 0;
        int dest = (int)set.keys_to;
        int ids[4];
        ids[0] = dest == 0 ? P_G1_ENV : P_G2_ENV;
        ids[1] = dest == 0 ? P_G1_ERATE : P_G2_ERATE;
        ids[2] = dest == 0 ? P_G1_CONTOUR : P_G2_CONTOUR;
        ids[3] = dest == 0 ? P_G1_ROUTE : P_G2_ROUTE;
        for (k = 0; k < 4u; k++) {
            int32_t d = e[EN_K1 + k];
            if (!d) continue;
            moved = 1;
            if (ui.perf_mode == 1u) {
                if (dest == 0 || dest == 1) {
                    edit_param(ids[k], d);
                    item_say(ids[k]);
                }
            } else if (ui.perf_mode == 2u) {
                if (dest == 0 || dest == 1) {
                    int layer = dest & 1;
                    int func_id = layer ? P_G2_FUNC : P_G1_FUNC;
                    int rate_id = layer ? P_G2_RATE : P_G1_RATE;
                    if (k == 0) {
                        int current_func = (int)real_of(func_id, norm_of(func_id));
                        int active = current_func == GEN_SEQUENCE;
                        int pos = active ? (int)seq_formula_ui : -1;
                        int next = pos + d;
                        if (next < 0) {
                            if (active) {
                                edit_param(func_id, GEN_CHORDS - current_func);
                                app_say("Sequence", "Off");
                            }
                        } else {
                            if (next >= NUM_SEQ_CHORDS) next = NUM_SEQ_CHORDS - 1;
                            if (cmd(C_SEQ_SETTING, 0, (uint32_t)next, 0.0f, 0u)) {
                                seq_formula_ui = (uint8_t)next;
                                song_runtime_claim_seq_setting(0u, 0u);
                                if (!active)
                                    edit_param(func_id, GEN_SEQUENCE - current_func);
                                app_say("Sequence chord", SEQ_CHORD_N[next]);
                            } else app_say("Sequence chord", "Queue busy");
                        }
                    } else if (k == 1) {
                        int next = ((int)seq_voicing_ui + d) % NUM_SEQ_VOICINGS;
                        if (next < 0) next += NUM_SEQ_VOICINGS;
                        if (cmd(C_SEQ_SETTING, 1, (uint32_t)next, 0.0f, 0u)) {
                            seq_voicing_ui = (uint8_t)next;
                            song_runtime_claim_seq_setting(1u, 0u);
                            app_say("Sequence voicing", SEQ_VOICING_N[next]);
                        } else app_say("Sequence voicing", "Queue busy");
                    } else if (k == 2) {
                        int next = ((int)seq_arp_ui[layer] + d) % 8;
                        if (next < 0) next += 8;
                        if (cmd(C_SEQ_SETTING, 2, (uint32_t)next, 0.0f, (uint32_t)layer)) {
                            seq_arp_ui[layer] = (uint8_t)next;
                            song_runtime_claim_seq_setting(2u, (unsigned)layer);
                            app_say("Sequence Arp", SEQ_ARP_N[next]);
                        } else app_say("Sequence Arp", "Queue busy");
                    } else {
                        edit_param(rate_id, d);
                        item_say(rate_id);
                    }
                }
            } else if (ui.perf_mode == 3u) {
                edit_item(P_D1_PAT + (int)k, d);
                ui.edit_t[k] = plat_ms();
            }
            e[EN_K1 + k] = 0;
        }
        if (moved && !ui.perf_moved) {
            ui.perf_moved = 1;
            ui.perf_flash_t = plat_ms();
            ui.redraw = 1;
        }
    }

    /* PRESET (the style) and ALGO (the seed) show their choice at once and roll once the knob rests: a fast turn
       through five seeds is one roll, not five rebuilds */
    if (e[EN_PRESET]) {
        set.style = (uint8_t)((set.style + NUM_STYLES + (e[EN_PRESET] > 0 ? 1 : -1)) % NUM_STYLES);
        set_dirty = 1;
        ui.roll_pend = 1;
        ui.roll_t = plat_ms();
        app_say("Style", STYLE_N[set.style]);
        if (ui.map_view) {
            text_cpy(ui.map_info_text, STYLE_N[set.style], sizeof ui.map_info_text);
            ui.map_info_t = plat_ms();
            ui.map_info_show = 1;
            ui.redraw = 1;
        }
    }
    if (e[EN_ALGO]) {
        char t[12] = "#";
        if (ui.roll_pend != 2)
            ui.seed_pend = S.seed;
        ui.seed_pend = (uint32_t)((int32_t)ui.seed_pend + e[EN_ALGO]);
        if (ui.roll_pend != 1)
            ui.roll_pend = 2;
        ui.roll_t = plat_ms();
        int_text((int32_t)ui.seed_pend, t + 1);
        app_say("Seed", t);
    }
    if (ui.page == PG_HOME) {
        for (k = 0; k < 4u; k++) {
            int32_t d = e[EN_K1 + k];
            if (d) {
                char t[48];
                float v = fm_clampf(S.macro[k] + (float)d * 0.03f, -1.0f, 1.0f);
                if (cmd(C_MACRO, k, 0, v, 0)) {
                    S.macro[k] = v;
                    song_runtime_claim_macro((unsigned)k);
                    mo.knob_dirty |= (uint8_t)(1u << k);   /* (MIDI out: a knob you turned) */
                    int_text((int32_t)(v * 100.0f), t);
                    text_cat(t, "  ");
                    macro_targets((int)k, t + strlen_(t), (int)sizeof t - (int)strlen_(t));
                    app_say(knob_name((int)k), t);
                    ui.edit_t[k] = plat_ms();
                }
            }
        }
        if (e[EN_SELECT]) {
            edit_param(P_TEMPO, e[EN_SELECT]);
            item_say(P_TEMPO);
            if (ui.map_view) {
                ui.map_tempo_t = plat_ms();
                ui.map_tempo_show = 1;
                ui.redraw = 1;
            }
        }
        return;
    }
    if (ui.page == PG_PATCH) {                       /* K1: the bank; K4 right: keep the settings */
        if (e[EN_K1]) {
            bank_step(e[EN_K1] > 0 ? 1 : -1);
            ui.edit_t[0] = plat_ms();
        }
        if (e[EN_K4] > 0) {
            keep_settings();
            ui.edit_t[3] = plat_ms();
            ui.redraw = 1;
        }
        return;
    }
    {
        const page_t *pg = &PAGES[ui.page];
        if (e[EN_SELECT]) {
            int s = clamp(ui.sub[ui.page] + e[EN_SELECT], 0, pg->nsub - 1);
            if (s != ui.sub[ui.page]) {
                ui.sub[ui.page] = s;
                if (ui.page == PG_SETUP) {
                    set.setup_sub = (uint8_t)s;
                    set_dirty = 1;
                }
                app_say(pg->name, pg->sub[s].name);
            }
        }
        for (k = 0; k < 4u; k++)
            if (e[EN_K1 + k]) {
                int it = sub_item(&pg->sub[ui.sub[ui.page]], k);
                if (it >= 0) edit_item(it, e[EN_K1 + k]);
                ui.edit_t[k] = plat_ms();
            }
    }
}

static void input(void)
{
    uint32_t keys, btn = plat_buttons();
    touch_poll();
    keys = touch_keys();
    buttons_in(btn);
    keys_in(keys);
    encoders_in();
    if (ui.rec_tap && plat_ms() - ui.rec_tap >= 400u) {   /* REC tapped once: roll the sound */
        ui.rec_tap = 0;
        roll(ROLL_SOUND, "Roll sound");
    }
    if (ui.roll_pend && plat_ms() - ui.roll_t > 350u) {
        if (ui.roll_pend == 1) {
            cmd(C_STYLE, set.style, 0, 0.0f, 0);
            S.style = set.style;             /* (the roll below reads it for its morph time) */
            roll(ROLL_ALL, STYLE_N[set.style]);
        } else {
            char t[12] = "#";
            undo_snapshot();
            fill_end_for_roll();
            cmd(C_ROLL, 0, SEC_ALL, 1.0f, ui.seed_pend);
            rolls++;
            set.seed = ui.seed_pend;
            set.last_patch = -1;
            set_dirty = 1;
            scene_cur = 0xFF;
            int_text((int32_t)ui.seed_pend, t + 1);
            app_say("Seed", t);
        }
        ui.roll_pend = 0;
    }
    if (ui.fill_release_pending)
        fill_release_try();
    if (ui.pend_id >= 0 && plat_ms() - ui.pend_t > 300u) {   /* retry until the structural edit is accepted */
        (void)flush_pending_structural();
    }
}

void app_input_only(void) { input(); }

/* ------------------------------------------------------------------ drawing --- */
static void clip_text(int32_t x, int32_t y, int32_t w, const felucca_font_t *f, const char *s, uint16_t c)
{
    char t[48];
    int n = 0;
    while (s[n] && n < 47) {
        t[n] = s[n];
        n++;
    }
    t[n] = 0;
    if (text_w(f, t) > w) {              /* too long: cut, with an ellipsis */
        while (n > 0 && text_w(f, t) + text_w(f, "...") > w)
            t[--n] = 0;
        text_cat(t, "...");
    }
    cv_text(x, y, f, t, c);
}

static void rtext(int32_t xr, int32_t y, const felucca_font_t *f, const char *s, uint16_t c)   /* right-aligned */
{
    cv_text(xr - text_w(f, s), y, f, s, c);
}

/* the battery beside the tempo (Perform): 0..3 bars in an outline, amber at one bar or none; on USB power, "USB" */
static void draw_battery(int32_t xr, int b)
{
    int32_t x0 = xr - 16, y = 12, i;
    uint16_t c = b <= 1 ? C_AMB : C_HI;
    if (b < 0)
        return;
    if (b > 3) {
        rtext(xr, 10, &FONT_T, "USB", C_GRAY);
        return;
    }
    cv_rect(x0, y, 14, 1, C_GRAY);
    cv_rect(x0, y + 8, 14, 1, C_GRAY);
    cv_rect(x0, y, 1, 9, C_GRAY);
    cv_rect(x0 + 13, y, 1, 9, C_GRAY);
    cv_rect(x0 + 14, y + 2, 2, 5, C_GRAY);
    for (i = 0; i < b; i++)
        cv_rect(x0 + 2 + i * 4, y + 2, 3, 5, c);
}

/* The timeline uses the stored role of the section active at each page's
 * first bar. Section boundaries may fall inside a four-bar page. */
static uint16_t song_editor_role_colour(uint8_t role)
{
    switch (role) {
    case SONG_PLANNER_ROLE_INTRO:
    case SONG_PLANNER_ROLE_OUTRO:
        return C_GRAY;

    case SONG_PLANNER_ROLE_ESTABLISHMENT:
    case SONG_PLANNER_ROLE_DEVELOPMENT:
    case SONG_PLANNER_ROLE_RESOLUTION:
        return C_AMB;

    case SONG_PLANNER_ROLE_BUILD:
    case SONG_PLANNER_ROLE_BREAKDOWN:
        return C_HI;

    case SONG_PLANNER_ROLE_PEAK:
        return C_WHITE;

    default:
        return C_GRAY;
    }
}

/* Return the Blueprint section containing an absolute zero-based bar. */
static int song_editor_section_for_bar(unsigned bar)
{
    unsigned i;
    for (i = 0u; i < song_project_work.section_count; ++i) {
        const song_project_section_t *section = &song_project_work.sections[i];
        unsigned end = (unsigned)section->start_bar + section->length_bars;
        if (bar >= section->start_bar && bar < end)
            return (int)i;
    }
    return -1;
}

static const char *song_editor_role_name(uint8_t role)
{
    static const char *const names[] = {
        "Intro", "Establish", "Develop", "Build",
        "Peak", "Breakdown", "Resolve", "Outro"
    };
    return role < (uint8_t)(sizeof names / sizeof names[0]) ? names[role] : "?";
}

static unsigned song_editor_selected_bar(void)
{
    return (unsigned)song_editor_page * SONG_PROJECT_BARS_PER_PAGE +
           (unsigned)song_editor_selected / 4u;
}

static int song_editor_selected_section(void)
{
    return song_editor_section_for_bar(song_editor_selected_bar());
}


static void song_editor_begin_split_preview(void)
{
    int section_index = song_editor_selected_section();
    const song_project_section_t *section;
    unsigned selected_bar, left;

    song_editor_split_pending = 0u;
    if (section_index < 0 ||
        song_project_work.section_count >= SONG_PROJECT_MAX_SECTIONS) {
        app_say("Split unavailable", section_index < 0 ? "No selected section" : "Section limit reached");
        return;
    }
    section = &song_project_work.sections[section_index];
    if (section->length_bars < 2u) {
        app_say("Split unavailable", "Section needs 2+ bars");
        return;
    }
    selected_bar = song_editor_selected_bar();
    left = selected_bar > section->start_bar ? selected_bar - section->start_bar : 1u;
    if (left >= section->length_bars) left = section->length_bars - 1u;

    song_editor_split_section = (uint8_t)section_index;
    song_editor_split_left_length = (uint8_t)left;
    song_editor_split_scene = section->scene;
    song_editor_split_role = section->role;
    song_editor_split_pending = 1u;
    app_say("Split preview", "SAVE confirms / K2-K4 adjust");
}

static void song_editor_split_step(int delta)
{
    const song_project_section_t *section;
    int value;
    if (!song_editor_split_pending || !delta) return;
    if (song_editor_split_section >= song_project_work.section_count) {
        song_editor_split_pending = 0u;
        app_say("Split unavailable", "Section changed");
        return;
    }
    section = &song_project_work.sections[song_editor_split_section];
    value = (int)song_editor_split_left_length + delta;
    if (value < 1) value = 1;
    if (value >= (int)section->length_bars) value = (int)section->length_bars - 1;
    if (value != (int)song_editor_split_left_length) {
        song_editor_split_left_length = (uint8_t)value;
        ui.redraw = 1u;
    }
}

static void song_editor_split_scene_step(int delta)
{
    int value;
    if (!song_editor_split_pending || !delta) return;
    value = ((int)song_editor_split_scene + delta) % 4;
    if (value < 0) value += 4;
    song_editor_split_scene = (uint8_t)value;
    ui.redraw = 1u;
}

static void song_editor_split_role_step(int delta)
{
    int value;
    if (!song_editor_split_pending || !delta) return;
    value = ((int)song_editor_split_role + delta) % 8;
    if (value < 0) value += 8;
    song_editor_split_role = (uint8_t)value;
    ui.redraw = 1u;
}

/* Called only by SAVE. On success the staged split becomes part of the
 * in-memory Blueprint; if storage then fails, it remains dirty and retryable. */
static int song_editor_apply_pending_split(void)
{
    const song_project_section_t *section;
    uint8_t objectives, target, left_length, scene, role;
    unsigned split_bar, slot_in_bar;
    if (!song_editor_split_pending) return 1;
    if (song_editor_split_section >= song_project_work.section_count) {
        app_say("Split refused", "Section no longer exists");
        return 0;
    }
    section = &song_project_work.sections[song_editor_split_section];
    objectives = section->objectives;
    target = song_editor_split_section;
    left_length = song_editor_split_left_length;
    scene = song_editor_split_scene;
    role = song_editor_split_role;
    if (!song_blueprint_split_section(&song_project_work, target, left_length,
                                      scene, role, objectives)) {
        app_say("Split refused", "Blueprint validation failed");
        return 0;
    }
    split_bar = (unsigned)section->start_bar + left_length;
    slot_in_bar = (unsigned)song_editor_selected % 4u;
    song_editor_split_pending = 0u;
    song_editor_blueprint_dirty = 1u;
    song_editor_page = (uint8_t)(split_bar / SONG_PROJECT_BARS_PER_PAGE);
    song_editor_selected = (uint8_t)((split_bar % SONG_PROJECT_BARS_PER_PAGE) * 4u + slot_in_bar);
    song_editor_sync_cursor();
    ui.redraw = 1u;
    app_say("Section split", "Saving complete project...");
    return 1;
}

static void song_editor_structural_step(int delta)
{
    int section_index;
    song_project_section_t *section;
    uint8_t scene;
    if (!delta) return;
    if (song_editor_structural_op == 3u) {
        song_project_work.playback_mode =
            song_project_work.playback_mode == SONG_PROJECT_PLAYBACK_LOOP ?
            SONG_PROJECT_PLAYBACK_ONCE : SONG_PROJECT_PLAYBACK_LOOP;
        song_editor_blueprint_dirty = 1u;
        ui.redraw = 1u;
        app_say("Playback", song_project_work.playback_mode == SONG_PROJECT_PLAYBACK_LOOP ?
                "Loop" : "Once");
        return;
    }
    section_index = song_editor_selected_section();
    if (section_index < 0) return;
    section = &song_project_work.sections[section_index];

    if (song_editor_structural_op == 1u) {
        int steps = delta > 0 ? delta : -delta;
        int direction = delta > 0 ? 1 : -1;
        int changed = 0;
        while (steps-- > 0) {
            int new_length = (int)song_project_work.sections[section_index].length_bars +
                             direction;
            if (new_length < 1) new_length = 1;
            if (new_length > (int)SONG_PROJECT_MAX_BARS)
                new_length = (int)SONG_PROJECT_MAX_BARS;
            if (new_length == (int)song_project_work.sections[section_index].length_bars)
                break;
            if (!song_blueprint_resize_section(&song_project_work,
                                               (uint8_t)section_index,
                                               (uint8_t)new_length)) {
                app_say("Section length", direction > 0 ? "96-bar limit" : "Minimum 1 bar");
                break;
            }
            changed = 1;
        }
        if (changed) {
            unsigned selected_bar;
            unsigned section_end;
            song_editor_blueprint_dirty = 1u;
            /* Keep the cursor inside this section after shortening. */
            selected_bar = song_editor_selected_bar();
            section_end = (unsigned)song_project_work.sections[section_index].start_bar +
                          song_project_work.sections[section_index].length_bars;
            if (selected_bar >= section_end) {
                unsigned last_bar = section_end - 1u;
                unsigned slot_in_bar = (unsigned)song_editor_selected % 4u;
                song_editor_page = (uint8_t)(last_bar / SONG_PROJECT_BARS_PER_PAGE);
                song_editor_selected = (uint8_t)((last_bar % SONG_PROJECT_BARS_PER_PAGE) *
                                                  4u + slot_in_bar);
                song_editor_sync_cursor();
            }
            ui.redraw = 1u;
            {
                char detail[24], number[8];
                int_text((int32_t)song_project_work.sections[section_index].length_bars, number);
                text_cpy(detail, number, sizeof detail);
                text_cat(detail, " bars");
                app_say(direction > 0 ? "Section lengthened" : "Section shortened", detail);
            }
        }
        return;
    }

    scene = section->scene;
    /* Family G Event 48 is implemented by this existing Structural Editor
     * Scene operation: a manual Blueprint assignment, never a playback cue. */
    if (song_editor_structural_op == 0u) {
        int value = ((int)scene + delta) % 4;
        if (value < 0) value += 4;
        scene = (uint8_t)value;
    } else {
        return; /* Length and Split are handled above. */
    }

    if (scene == section->scene) return;
    if (!song_blueprint_set_section(&song_project_work, (uint8_t)section_index,
                                    scene, section->role, section->objectives,
                                    section->flags)) {
        app_say("Blueprint edit refused", "validation failed");
        return;
    }
    song_editor_blueprint_dirty = 1u;
    ui.redraw = 1u;
    app_say("Section scene", scene == 0u ? "Scene 1" :
            scene == 1u ? "Scene 2" : scene == 2u ? "Scene 3" : "Scene 4");
}

static void draw_song_editor_timeline(void)
{
    unsigned page;

    /* 24 simple role blocks: 8 px each, with 2 px between blocks. */
    for (page = 0u; page < SONG_PROJECT_MAX_PAGES; ++page) {
        int x = 1 + (int)page * 10;
        uint16_t colour = song_editor_role_colour(
            song_project_work.pages[page].role);
        cv_rect(x, 28, 8, 6, colour);
    }

    /* The editor page is the sole timeline position indicator. */
    {
        int x = 1 + (int)song_editor_page * 10;
        uint16_t colour = song_editor_role_colour(
            song_project_work.pages[song_editor_page].role);
        uint16_t edge = colour == C_WHITE ? C_BLACK : C_WHITE;
        cv_rect(x - 1, 27, 10, 1, edge);
        cv_rect(x - 1, 34, 10, 1, edge);
        cv_rect(x - 1, 27, 1, 8, edge);
        cv_rect(x + 8, 27, 1, 8, edge);
    }
}

static void draw_header(void)
{
    uint32_t now = plat_ms();
    char t[24];
    int32_t x;
    cv_begin(240, 36, C_BLACK);
    if (song_editor_active) {
        char source_name[8], project_name[8], page_text[16];
        int_text((int32_t)song_editor_page + 1, page_text);
        slot_name(song_editor_source_slot, source_name);
        if (selected_project >= 0 &&
            slot_inventory_get((int)selected_project) == SLOT_SONG_PROJECT)
            slot_name((int)selected_project, project_name);
        else {
            project_name[0] = 'N';
            project_name[1] = 'E';
            project_name[2] = 'W';
            project_name[3] = 0;
        }
        x = cv_text(6, 7, &FONT_B, source_name, C_WHITE);
        x = cv_text(x + 7, 7, &FONT_B, project_name, C_HI);
        if (song_director_settings_active)
            clip_text(x + 8, 7, 90, &FONT_XS, "DIRECTOR SETTINGS", C_HI);
        else
            clip_text(x + 8, 7, 78, &FONT_T, STYLE_N[S.style % NUM_STYLES], C_GRAY);
        rtext(234, 7, &FONT_B, page_text, C_WHITE);
        if (!song_director_settings_active)
            draw_song_editor_timeline();
        value_text(P_TEMPO, norm_of(P_TEMPO), t, sizeof t);
        t[3] = 0;
        if (t[2] == ' ') t[2] = 0;
        rtext(180, 7, &FONT_B, t, C_WHITE);
        draw_battery(145, plat_battery());
        if (S.transport) {
            int32_t i;
            for (i = 0; i < 5; ++i)
                cv_rect(197 - 9 + i, 11 + i, 1, 11 - 2 * i, C_HI);
        } else {
            cv_rect(188, 11, 9, 9, C_DIM);
        }
    } else if (ui.seed_entry) {
        int32_t x;
        int_text((int32_t)ui.seed_value, t);
        x = cv_text(8, 7, &FONT_B, "Enter Seed:", C_WHITE);
        cv_text(x + 10, 7, &FONT_B, t, C_HI);
    } else if (now < ui.msg_until) {     /* what just changed, for a moment */
        x = cv_text(8, 7, &FONT_B, ui.msg[0], C_WHITE);
        clip_text(x + 8, 7, 232 - x - 8, &FONT_S, ui.msg[1], C_HI);
    } else {
        const page_t *pg = &PAGES[ui.page];
        if (ui.page == PG_HOME && playback_mode == PLAY_MODE_SONG) {
            char source_name[8], project_name[8];
            uint8_t source_slot = selected_project >= 0 ?
                selected_project_source_slot : song_editor_source_slot;
            if (source_slot < N_PATCH)
                slot_name((int)source_slot, source_name);
            else {
                source_name[0] = '?';
                source_name[1] = 0;
            }
            if (selected_project >= 0 &&
                slot_inventory_get((int)selected_project) == SLOT_SONG_PROJECT)
                slot_name((int)selected_project, project_name);
            else {
                project_name[0] = 'N';
                project_name[1] = 'E';
                project_name[2] = 'W';
                project_name[3] = 0;
            }
            x = cv_text(8, 7, &FONT_B, source_name, C_WHITE);
            cv_text(x + 8, 7, &FONT_B, project_name, C_HI);
        } else if (ui.page == PG_HOME) {
            char seed[12], surface[24];
            int_text((int32_t)S.seed, seed);
            x = cv_text(8, 7, &FONT_B, "#", C_WHITE);
            x = cv_text(x, 7, &FONT_B, seed, C_WHITE);
            value_text(P_SURFACE, S.base[P_SURFACE], surface, sizeof surface);
            x = cv_text(x + 8, 7, &FONT_B, surface, C_HI);
        } else {
            x = cv_text(8, 7, &FONT_B, pg->name, C_WHITE);
        }
        if (ui.page != PG_HOME && pg->sub)
            x = cv_text(x + 8, 7, &FONT_S, pg->sub[ui.sub[ui.page]].name, C_HI);
        if (ui.page == PG_PATCH)
            x = cv_text(x + 8, 7, &FONT_S, BANK_N[bank], C_HI);
        if (pg->secs && pg->secs != SEC_ALL && S.locked[__builtin_ctz(pg->secs)])
            cv_text(x + 8, 10, &FONT_T, "LOCKED", C_AMB);

        /* right: tempo, the transport, Bluetooth */
        value_text(P_TEMPO, norm_of(P_TEMPO), t, sizeof t);
        t[3] = 0;                        /* the number alone */
        if (t[2] == ' ')
            t[2] = 0;
        x = 232;
        if (bta_state() == PLAT_BTA_STREAMING) {
            rtext(x, 10, &FONT_T, "BT", C_HI);
            x -= 20;
        }
        if (S.transport) {               /* a play triangle */
            int32_t i;
            for (i = 0; i < 5; i++)
                cv_rect(x - 9 + i, 11 + i, 1, 11 - 2 * i, C_HI);
        } else {
            cv_rect(x - 9, 11, 9, 9, C_DIM);
        }
        rtext(x - 14, 7, &FONT_B, t, S.transport ? C_WHITE : C_GRAY);
        if (ui.page == PG_HOME) {
            int32_t bx = x - 14 - text_w(&FONT_B, t) - 8;
            draw_battery(bx, plat_battery());
            {
                const char *keys = KEYS_SHORT_N[set.keys_to & 3u];
                int32_t keys_right = bx - 20;
                int32_t keys_left = keys_right - text_w(&FONT_B, keys);
                rtext(keys_right, 7, &FONT_B, keys, C_WHITE);
                char cpu[8];
                int_text((int32_t)ui.pf_cpu, cpu);
                rtext(keys_left - 5, 7, &FONT_B, cpu, C_WHITE);
            }
        }
    }
    cv_blit(0, 0);
}

static void bar(int32_t x, int32_t y, int32_t w, float v, int bipolar, uint16_t c)
{
    cv_rect(x, y, w, 3, C_LINE);
    if (bipolar) {
        int32_t mid = x + w / 2, e = x + (int32_t)((v + 1.0f) * 0.5f * (float)w);
        if (e >= mid)
            cv_rect(mid, y, e - mid + 1, 3, c);
        else
            cv_rect(e, y, mid - e, 3, c);
        cv_rect(mid, y - 2, 1, 7, C_GRAY);
    } else {
        cv_rect(x, y, (int32_t)(fm_clampf(v, 0.0f, 1.0f) * (float)w), 3, c);
    }
}

/* four rows, one a knob: name and value, a bar under */
/* a pattern's steps under its item: a hit lit, a ghost dim, the beats' cells a little taller, the step playing now
   white (a two-bar line: both bars, the one playing brighter) */
static void pat_strip(int d, int32_t x, int32_t y, int hot)
{
    const PatLine *L = pat_line(&S, d);
    int len = pint(&S, P_D1_LEN + d), rot = pint(&S, P_D1_ROT + d), k, n;
    if (!L)
        return;
    len = len > 0 ? len + 1 : L->len;
    n = L->len;
    {
        int32_t cw = n == 32 ? 6 : 12, step = (int32_t)(S.meter.tau * 16.0f) & 15;
        uint32_t g = S.meter.bar * 16u + (uint32_t)step;
        int now = (int)(((int32_t)(g % 65536u) - rot) % len);
        if (now < 0) now += len;
        now %= n;
        for (k = 0; k < n; k++) {
            int32_t cx = x + k * cw + (n == 32 && k >= 16 ? 4 : 0), h = (k & 3) == 0 ? 8 : 6, cy = y + 8 - h;
            int on = (int)(L->hit >> k & 1u), gh = (int)(L->ghost >> k & 1u);
            uint16_t c = k == now && S.transport ? C_WHITE : on ? (gh ? C_GRAY : (hot ? C_HI : C_AMB)) : C_LINE;
            cv_rect(cx, on || k == now ? cy : y + 6, cw - 2, on || k == now ? h : 2, c);
        }
    }
}

#define SMALL_BAND 72
_Static_assert(240u * SMALL_BAND <= APP_CANVAS_PX, "a screen band must fit the canvas");

static void draw_items(const sub_t *sb)
{
    int k;
    char n[40], v[40];
    uint32_t now = plat_ms();
    for (int32_t band_ = 0; band_ < 144; band_ += SMALL_BAND) {
        cv_begin_local_band((uint32_t)band_, SMALL_BAND, C_BLACK);

        for (k = 0; k < 4; k++) {
            int it = sub_item(sb, k);
            int32_t y = k * 36 + 2;
            int hot = now - ui.edit_t[k] < 600u;
            float pos;
            char tag[3] = {'K', (char)('1' + k), 0};
            cv_rect(6, y + 3, 18, 13, hot ? C_HI : C_LINE);
            cv_text(9, y + 3, &FONT_T, tag, hot ? C_BLACK : C_GRAY);
            if (it < 0) {
                cv_text(32, y + 1, &FONT_XS, "-", C_DIM);
                continue;
            }
            item_name(it, n, sizeof n);
            pos = item_value(it, v, sizeof v);
            clip_text(32, y + 1, 96, &FONT_XS, n, hot ? C_WHITE : C_GRAY);
            {
                int dl = -1;                  /* the drum this item belongs to: its hit, a light that fades */
                if (it >= P_D1_DENS && it <= P_D4_SNAP && ((it - P_D1_DENS) % DR_STRIDE == 0 || (it - P_D1_DENS) % DR_STRIDE == P_D1_SRC - P_D1_DENS ||
                                                         (it - P_D1_DENS) % DR_STRIDE == P_D1_LEVEL - P_D1_DENS))
                    dl = (it - P_D1_DENS) / DR_STRIDE;
                else if (it >= P_D1_PAT && it <= P_D4_MUTE)
                    dl = (it - P_D1_PAT) % NUM_DRUMS;
                else if (it >= P_D1_OE && it <= P_D4_HPLUCK)
                    dl = (it - P_D1_OE) % NUM_DRUMS;
                else if (it == P_SN_FBAM || it == P_HH_FBAM)
                    dl = it == P_SN_FBAM ? 1 : 2;
                if (dl >= 0) {
                    float fl = S.dr.flash[dl];
                    if (fl > 0.15f) cv_rect(32 + text_w(&FONT_XS, n) + 6, y + 6, 6, 6, fl > 0.6f ? C_HI : C_AMB);
                }
            }
            if (it == V_COLOR1 || it == V_COLOR2) {
                uint16_t swatch = UI_ACCENT_COLORS[it == V_COLOR1 ? set.color1 : set.color2];
                cv_rect(190, y + 1, 44, 20, C_WHITE);
                cv_rect(191, y + 2, 42, 18, swatch);
            } else {
                int32_t w = text_w(&FONT_B, v), x = 234 - w;
                if (x < 132) {
                    clip_text(132, y + 1, 102, &FONT_S, v, hot ? C_WHITE : C_HI);
                } else {
                    cv_text(x, y, &FONT_B, v, hot ? C_WHITE : C_HI);
                }
            }
            if (it >= P_D1_PAT && it <= P_D4_PAT && pint(&S, it) > 0)
                pat_strip(it - P_D1_PAT, 32, y + 20, hot);
            else if (pos >= 0.0f)
                bar(32, y + 22, 202, it == V_MX_DEPTH ? pos * 2.0f - 1.0f : pos, it == V_MX_DEPTH, hot ? C_HI : C_AMB);
            else
                cv_rect(32, y + 23, 202, 1, C_LINE);
        }

        cv_blit_local_band(0, (uint32_t)(36 + band_));
    }
}

/* the Patches page: the banks (K1), the active bank's 16 slots on their keys, the settings (K4) */
static void draw_patches(void)
{
    uint32_t now = plat_ms();
    int i, hot1 = now - ui.edit_t[0] < 600u, hot4 = now - ui.edit_t[3] < 600u;
    char t[16];
    for (int32_t band_ = 0; band_ < 144; band_ += SMALL_BAND) {
        cv_begin_local_band((uint32_t)band_, SMALL_BAND, C_BLACK);

        cv_rect(6, 5, 18, 13, hot1 ? C_HI : C_LINE);
        cv_text(9, 5, &FONT_T, "K1", hot1 ? C_BLACK : C_GRAY);
        cv_text(32, 3, &FONT_XS, "Bank", hot1 ? C_WHITE : C_GRAY);
        for (i = 0; i < N_BANK; i++) {                   /* A..D, count all recognised and protected objects */
            int j, n = 0;
            int32_t x = 92 + i * 36;
            int on = i == (int)bank;
            for (j = 0; j < 16; ++j)
                if (slot_inventory_get(i * 16 + j) != SLOT_EMPTY)
                    ++n;
            if (on)
                cv_rect(x, 2, 34, 20, C_HI);
            else {
                cv_rect(x, 2, 34, 1, C_LINE); cv_rect(x, 21, 34, 1, C_LINE);
                cv_rect(x, 2, 1, 20, C_LINE); cv_rect(x + 33, 2, 1, 20, C_LINE);
            }
            t[0] = (char)('A' + i);
            t[1] = 0;
            cv_text(x + 5, 3, &FONT_XS, t, on ? C_BLACK : C_GRAY);
            int_text(n, t);
            rtext(x + 30, 7, &FONT_T, t, on ? C_BLACK : C_DIM);
        }
        for (i = 0; i < 16; i++) {                       /* P=patch, S=Song Project, ?=unknown */
            int slot = bank * 16 + i;
            int type = slot_inventory_get(slot);
            int cur = slot == set.last_patch;
            int selected = slot == selected_project;
            int32_t x = 4 + (i & 3) * 59, y = 28 + (i >> 2) * 23;
            uint16_t edge = selected ? C_AMB : C_LINE;
            uint16_t bg = cur ? C_HI : (type == SLOT_PATCH ? C_LINE : C_BLACK);
            uint16_t fg = cur ? C_BLACK :
                          type == SLOT_PATCH ? C_HI :
                          type == SLOT_SONG_PROJECT ? C_AMB : C_DIM;
            const char *mark = type == SLOT_PATCH ? "P" :
                               type == SLOT_SONG_PROJECT ? "S" :
                               type == SLOT_INVALID ? "?" : "";
            cv_rect(x, y, 56, 20, bg);
            cv_rect(x, y, 56, 1, edge); cv_rect(x, y + 19, 56, 1, edge);
            cv_rect(x, y, 1, 20, edge); cv_rect(x + 55, y, 1, 20, edge);
            slot_name(slot, t);
            cv_text(x + 6, y + 1, &FONT_XS, t, fg);
            if (mark[0])
                rtext(x + 50, y + 1, &FONT_XS, mark, fg);
        }
        cv_rect(6, 126, 18, 13, hot4 ? C_HI : C_LINE);
        cv_text(9, 126, &FONT_T, "K4", hot4 ? C_BLACK : C_GRAY);
        cv_text(32, 124, &FONT_XS, "Keep settings", hot4 ? C_WHITE : C_GRAY);
        rtext(234, 124, &FONT_XS, set_dirty ? "unsaved: turn right" : "kept", set_dirty ? C_AMB : C_DIM);

        cv_blit_local_band(0, (uint32_t)(36 + band_));
    }
}

/*
 * Home performance control: bipolar rotary knob.
 * Zero is at 12 o'clock; positive moves clockwise, negative counter-clockwise.
 * The outer ring shows the macro value; a separate white marker shows kmod.
 */
static void draw_macro_knob(int32_t cx, float value, float mod,
                            int hot, const char *label)
{
    static const int8_t rx[17] = {
         0,  3,  6,  9, 11, 13, 15, 16, 16,
        16, 15, 13, 11,  9,  6,  3,  0
    };
    static const int8_t ry[17] = {
       -16,-16,-15,-13,-11, -9, -6, -3,  0,
         3,  6,  9, 11, 13, 15, 16, 16
    };
    const int32_t cy = 20;
    const uint16_t active = hot ? C_HI : C_AMB;
    int side, j, steps, marker_step;
    int32_t dx, dy, px, py;
    float magnitude;

    value = fm_clampf(value, -1.0f, 1.0f);
    mod = fm_clampf(mod, -1.0f, 1.0f);
    magnitude = value < 0.0f ? -value : value;
    steps = (int)(magnitude * 16.0f + 0.5f);

    /* Segmented outer ring: both halves remain visible as a reference. */
    for (side = 0; side < 2; side++) {
        for (j = 0; j <= 16; j++) {
            int lit = (steps > 0) &&
                  (side == (value < 0.0f)) && (j <= steps);
            int32_t x = cx + (side ? -rx[j] : rx[j]);
            uint16_t colour = lit ? active : C_LINE;
            cv_rect(x - 1, cy + ry[j] - 1, 3, 3, colour);
        }
    }

    /* Tall, narrow triangular pointer follows the actual macro value. */
    dx = (value < 0.0f ? -rx[steps] : rx[steps]);
    dy = ry[steps];
    px = cx + (dx * 11) / 16;
    py = cy + (dy * 11) / 16;
    {
        int32_t bx = cx + (dx * 5) / 16;
        int32_t by = cy + (dy * 5) / 16;
        int32_t ox = (-dy * 2) / 16;
        int32_t oy = ( dx * 2) / 16;
        int32_t lx = bx + ox;
        int32_t ly = by + oy;
        int32_t rxp = bx - ox;
        int32_t ryp = by - oy;

        cv_line(px, py, lx, ly, active);
        cv_line(px, py, rxp, ryp, active);
        cv_line(lx, ly, rxp, ryp, active);
    }

    /* Independent white modulation marker on the outer ring. */
    if (mod - value > 0.01f || value - mod > 0.01f) {
        float mm = mod < 0.0f ? -mod : mod;
        marker_step = (int)(mm * 16.0f + 0.5f);
        dx = (mod < 0.0f ? -rx[marker_step] : rx[marker_step]);
        dy = ry[marker_step];
        cv_rect(cx + dx - 2, cy + dy - 2, 5, 5, C_WHITE);
    }

    /* Small, centred uppercase label. */
    cv_text(cx - text_w(&FONT_T, label) / 2, 43,
            &FONT_T, label, C_WHITE);
}

/* Perform's rotating information slot: 0 Style, 1 Motions. */
static uint8_t home_info_index;

/* HOME_ENVELOPE_TRACES_V1: UI-only history of the per-point envelope outputs. */
#define HOME_ENV_SAMPLES 120
#define HOME_ENV_INTERVAL_MS 10u
#define HOME_ENV_WIDTH 56
#define HOME_ENV_HEIGHT 22

static uint8_t home_env_hist[NUM_LAYERS][MAX_PTS][HOME_ENV_SAMPLES];
static uint8_t home_env_head[NUM_LAYERS];
static uint8_t home_env_count[NUM_LAYERS];
static uint8_t home_env_npts[NUM_LAYERS] = { 0xFFu, 0xFFu };
static uint32_t home_env_last_sample_ms;
static uint32_t home_env_last_visible_ms;
static uint32_t home_env_last_signal_ms;

static void home_env_reset_layer(int l)
{
    int j, k;
    for (j = 0; j < MAX_PTS; j++)
        for (k = 0; k < HOME_ENV_SAMPLES; k++)
            home_env_hist[l][j][k] = 0;
    home_env_head[l] = 0;
    home_env_count[l] = 0;
}

static int home_env_active(void)
{
    uint32_t now = plat_ms();
    int l, j;
    for (l = 0; l < NUM_LAYERS; l++) {
        const GenSt *g = &S.layer[l].g;
        int n = g->npts;
        if (n > MAX_PTS) n = MAX_PTS;
        for (j = 0; j < n; j++) {
            if (g->e[j] > 0.003f || g->em[j] > 0.003f) {
                home_env_last_signal_ms = now;
                return 1;
            }
        }
    }

    /* Let the 1.2-second history scroll out after the live signal ends. */
    return home_env_last_signal_ms &&
           (uint32_t)(now - home_env_last_signal_ms) < 1200u;
}

static void home_env_sample(int live)
{
    uint32_t now = plat_ms();
    uint32_t interval = live ? HOME_ENV_INTERVAL_MS : 100u;
    int l, j;
    int mi;

    /* A long absence from Home starts a fresh, clean history. */
    if (home_env_clear || !home_env_last_visible_ms || now - home_env_last_visible_ms > 300u) {
        for (l = 0; l < NUM_LAYERS; l++) {
            home_env_reset_layer(l);
            home_env_npts[l] = 0xFFu;
        }
        home_env_last_sample_ms = now - interval;
        home_env_clear = 0;
    }
    home_env_last_visible_ms = now;

    /* Clear a layer's history if its active point count changes. */
    for (l = 0; l < NUM_LAYERS; l++) {
        int n = S.layer[l].g.npts;
        if (n > MAX_PTS) n = MAX_PTS;
        if (home_env_npts[l] != (uint8_t)n) {
            home_env_reset_layer(l);
            home_env_npts[l] = (uint8_t)n;
        }
    }

    /* Keep the original 100 Hz live sampling cadence even though the screen is drawn at 10 Hz. */
    if ((uint32_t)(now - home_env_last_sample_ms) < interval)
        return;
    mi = gen_modulator(&S);
    for (l = 0; l < NUM_LAYERS; l++) {
        const GenSt *g = &S.layer[l].g;
        int n = g->npts;
        if (n > MAX_PTS) n = MAX_PTS;
        for (j = 0; j < n; j++) {
            float v = mi == l ? g->em[j] : g->e[j];
            int q;
            if (v < 0.0f) v = 0.0f;
            if (v > 1.0f) v = 1.0f;
            q = (int)(v * 255.0f + 0.5f);
            home_env_hist[l][j][home_env_head[l]] = (uint8_t)q;
        }
        home_env_head[l] = (uint8_t)((home_env_head[l] + 1u) % HOME_ENV_SAMPLES);
        if (home_env_count[l] < HOME_ENV_SAMPLES)
            home_env_count[l]++;
    }
    home_env_last_sample_ms = now;
}

static void draw_home_envelope_traces(int32_t top, int32_t height)
{
    int l, j, k;
    int mi = gen_modulator(&S);

    /*
     * Four rows of four wide traces:
     * L1 points 1-4, L1 points 5-8, L2 points 1-4, L2 points 5-8.
     * Each display column shows the peak of its corresponding history samples.
     */
    for (l = 0; l < NUM_LAYERS; l++) {
        const GenSt *g = &S.layer[l].g;
        int n = g->npts;
        int count = home_env_count[l];
        int first = (home_env_head[l] + HOME_ENV_SAMPLES - count) % HOME_ENV_SAMPLES;
        uint16_t colour = mi == l ? C_WHITE : (l == 0 ? C_HI : C_AMB);
        if (n > MAX_PTS) n = MAX_PTS;

        for (j = 0; j < n; j++) {
            int col = j & 3;
            int row = l * 2 + (j >> 2);
            int32_t x0 = 3 + col * 59;
            int32_t row_y = 1 + row * 24;
            int pixels = (count * HOME_ENV_WIDTH + HOME_ENV_SAMPLES - 1) /
                         HOME_ENV_SAMPLES;

            if (row_y + HOME_ENV_HEIGHT <= top || row_y >= top + height)
                continue;
            for (k = 0; k < pixels; k++) {
                int a = (k * count) / pixels;
                int b = ((k + 1) * count) / pixels;
                int s, peak = 0;
                if (b <= a) b = a + 1;
                for (s = a; s < b; s++) {
                    int index = (first + s) % HOME_ENV_SAMPLES;
                    int v = home_env_hist[l][j][index];
                    if (v > peak) peak = v;
                }
                {
                    int32_t y = row_y + HOME_ENV_HEIGHT - 1 -
                        ((peak * (HOME_ENV_HEIGHT - 1) + 127) / 255);
                    cv_rect(x0 + k, y, 1, 1, colour);
                }
            }
        }
    }
}

static void draw_home_sequences(int32_t top, int32_t height)
{
    static const int32_t ROW_Y[4] = { 12, 34, 54, 76 };
    uint32_t now = plat_ms();
    int l, row, i;
    for (l = 0; l < NUM_LAYERS; l++) {
        const Layer *L = &S.layer[l];
        const GenSt *g = &L->g;
        uint16_t base = l == 0 ? C_HI : C_AMB;
        for (row = 0; row < 2; row++) {
            int first = row * 8;
            int count = (int)L->vocab_count - first;
            int32_t y = ROW_Y[l * 2 + row];
            int32_t x = 26;
            if (y < top || y >= top + height)
                continue;
            if (count < 0) count = 0;
            if (count > 8) count = 8;
            if (row == 0)
                cv_text(3, y, &FONT_T, l == 0 ? "L1" : "L2", base);
            else
                cv_text(3, y, &FONT_T, "  ", base);
            for (i = 0; i < count; i++) {
                int node = (int)L->vocab_notes[first + i];
                int pc = 0;
                char note[8];
                uint16_t colour = base;
                if (node >= 0 && node < S.eng.n_nodes && node < MAX_NODES) {
                    int root = (int)(real_of(P_ROOT, norm_of(P_ROOT)) + 0.5f);
                    int semi = (int)(S.eng.node[node].lre * 12.0f + 0.5f);
                    pc = ((root + semi) % 12 + 12) % 12;
                    if (pint(&S, l == 0 ? P_G1_FUNC : P_G2_FUNC) == GEN_SEQUENCE &&
                        g->a[node] > 0.003f && ((now / 180u) & 1u))
                        colour = C_WHITE;
                }
                text_cpy(note, SEQ_NOTE_N[pc], sizeof note);
                cv_text(x, y, &FONT_B, note, colour);
                x += 26;
            }
        }
    }
}

static void draw_home_chips(void)
{
    int i;
    /* Nine uniform slots; the scene indicator occupies the centre position. */
    {
        static const char *const CH[] = {
            "L1", "L2", "DRM", "GEN", "SCN", "FILL", "LAT", "FRZ", "LOCK"
        };
        int32_t x = 4;
        for (i = 0; i < 9; i++) {
            int off = 0;
            int recording = 0;
            int constrained = 0;
            float fl = 0.0f;
            uint16_t colour;
            const char *label = CH[i];

            if (i == 0) off = ui.mute[0];
            else if (i == 1) off = ui.mute[1];
            else if (i == 2) {
                int d;
                off = !pint(&S, P_DR_ON);
                for (d = 0; d < NUM_DRUMS; d++)
                    if (S.dr.flash[d] > fl) fl = S.dr.flash[d];
            } else if (i == 3) off = ui.mute[2];
            else if (i == 4) off = scene_cur >= NSCENE;
            else if (i == 5) off = !ui.fill;
            else if (i == 6) off = !ui.latch;
            else if (i == 7) off = S.target[P_RV_FREEZE] < 0.5f;
            else off = pint(&S, P_RH_ENGINE) != RH_LOCK;

            if (i < NUM_LAYERS) {
                int m = i;
                recording = ui.vocab_recording &&
                            (ui.vocab_targets & (1u << m));
                constrained = !recording && S.layer[m].vocab_on;
            }

            if (i == 4 && scene_cur < NSCENE) {
                static char scene_label[5];
                scene_label[0] = 'S';
                scene_label[1] = 'C';
                scene_label[2] = 'N';
                scene_label[3] = (char)('1' + scene_cur);
                scene_label[4] = 0;
                label = scene_label;
            }

            colour = recording ? ((plat_ms() / 250u) & 1u ? C_WHITE : C_HI) :
                     constrained ? C_WHITE :
                     fl > 0.5f ? C_HI :
                     i <= 3 ? C_AMB : C_HI;

            if (off) {
                /* Inactive: black interior, inset grey outline, grey text. */
                cv_rect(x, 120, 24, 14, C_BLACK);
                cv_rect(x, 120, 24, 1, C_LINE);
                cv_rect(x, 133, 24, 1, C_LINE);
                cv_rect(x, 120, 1, 14, C_LINE);
                cv_rect(x + 23, 120, 1, 14, C_LINE);
                cv_text(x + (24 - text_w(&FONT_T, label)) / 2, 121,
                        &FONT_T, label, C_GRAY);
            } else {
                cv_rect(x, 120, 24, 14, colour);
                cv_text(x + (24 - text_w(&FONT_T, label)) / 2, 121,
                        &FONT_T, label, C_BLACK);
            }
            x += 26;
        }
    }
}

/* Static navigation guide shown only on the initial Home Perform screen. */
static void draw_home_nav_guide(int32_t top, int32_t height)
{
    static const char *const KEY[6] = { "FX", "ENV", "ARP", "LFO", "SEQ", "EDIT" };
    static const char *const DEST[6] = {
        "Performance FX", "Envelopes", "Vocabulary",
        "Modulation", "Drum patterns", "Song Editor"
    };
    int i;
    for (i = 0; i < 6; i++) {
        int32_t x = (i % 3) * 80;
        int32_t y = (i / 3) * 46 + 3;
        int32_t ix = x + 49;
        int32_t iy = y + 5;
        if (y + 44 <= top || y >= top + height)
            continue;
        cv_rect(x, y, 78, 44, C_HI);
        cv_text(x + 4, y + 3, &FONT_B, KEY[i], C_BLACK);
        clip_text(x + 4, y + 29, 70, &FONT_T, DEST[i], C_BLACK);

        /* Compact black line-art icons, kept consistent across all six tiles. */
        if (i == 0) {                 /* FX: three performance sliders */
            int k;
            for (k = 0; k < 3; k++) {
                int32_t sy = iy + k * 6;
                cv_line(ix, sy, ix + 22, sy, C_BLACK);
                cv_rect(ix + (k == 0 ? 5 : k == 1 ? 14 : 9), sy - 2, 3, 5, C_BLACK);
            }
        } else if (i == 1) {          /* ENV: ADSR envelope */
            cv_line(ix, iy + 17, ix + 3, iy + 17, C_BLACK);
            cv_line(ix + 3, iy + 17, ix + 8, iy + 1, C_BLACK);
            cv_line(ix + 8, iy + 1, ix + 14, iy + 7, C_BLACK);
            cv_line(ix + 14, iy + 7, ix + 19, iy + 7, C_BLACK);
            cv_line(ix + 19, iy + 7, ix + 23, iy + 17, C_BLACK);
            cv_line(ix, iy + 18, ix + 23, iy + 18, C_BLACK);
        } else if (i == 2) {          /* ARP: ascending/descending ladder */
            cv_rect(ix, iy + 12, 4, 6, C_BLACK);
            cv_rect(ix + 5, iy + 8, 4, 10, C_BLACK);
            cv_rect(ix + 10, iy + 4, 4, 14, C_BLACK);
            cv_rect(ix + 15, iy + 8, 4, 10, C_BLACK);
            cv_rect(ix + 20, iy + 12, 4, 6, C_BLACK);
        } else if (i == 3) {          /* LFO: sine wave and left-to-right arrow */
            cv_line(ix, iy + 9, ix + 3, iy + 5, C_BLACK);
            cv_line(ix + 3, iy + 5, ix + 6, iy + 3, C_BLACK);
            cv_line(ix + 6, iy + 3, ix + 9, iy + 5, C_BLACK);
            cv_line(ix + 9, iy + 5, ix + 12, iy + 9, C_BLACK);
            cv_line(ix + 12, iy + 9, ix + 15, iy + 13, C_BLACK);
            cv_line(ix + 15, iy + 13, ix + 18, iy + 15, C_BLACK);
            cv_line(ix + 18, iy + 15, ix + 21, iy + 13, C_BLACK);
            cv_line(ix + 2, iy + 20, ix + 22, iy + 20, C_BLACK);
            cv_line(ix + 18, iy + 17, ix + 22, iy + 20, C_BLACK);
            cv_line(ix + 18, iy + 23, ix + 22, iy + 20, C_BLACK);
        } else if (i == 4) {          /* SEQ: 3 x 4 step grid */
            int r, c;
            static const uint8_t HIT[3][4] = {
                { 1, 0, 1, 0 }, { 0, 1, 0, 1 }, { 1, 0, 0, 1 }
            };
            for (r = 0; r < 3; r++)
                for (c = 0; c < 4; c++)
                    cv_rect(ix + c * 6, iy + r * 6, 4, 4,
                            HIT[r][c] ? C_BLACK : C_HI);
        } else {                      /* EDIT: page with pencil */
            cv_rect(ix + 2, iy + 1, 14, 18, C_BLACK);
            cv_rect(ix + 4, iy + 3, 10, 14, C_HI);
            cv_line(ix + 5, iy + 7, ix + 12, iy + 7, C_BLACK);
            cv_line(ix + 5, iy + 11, ix + 10, iy + 11, C_BLACK);
            cv_line(ix + 14, iy + 16, ix + 23, iy + 7, C_BLACK);
            cv_line(ix + 22, iy + 6, ix + 24, iy + 8, C_BLACK);
        }
    }
}

static void draw_home(void)
{
    char t[48];
    if (ui.perf_mode == 3u) {
        draw_items(&SUB_METER[0]);
        return;
    }
    for (int32_t band_ = 0; band_ < 144; band_ += SMALL_BAND) {
        cv_begin_local_band((uint32_t)band_, SMALL_BAND, C_BLACK);

        if (ui.perf_mode == 1u)
            draw_home_envelope_traces(band_, SMALL_BAND);
        else if (ui.perf_mode == 2u)
            draw_home_sequences(band_, SMALL_BAND);
        else if (ui.perf_mode == 0u)
            draw_home_nav_guide(band_, SMALL_BAND);

        /* Rotating information stripe, centred above the performance-key chips. */
        if (home_info_index == 0) {
            home_style_text(S.style, t, sizeof t);
        } else {
            /* Both playing: "Orbit / Drift"; routed: carrier and modulator relationship. */
            int mi = gen_modulator(&S);
            if (mi < 0) {
                text_cpy(t, gen_name(pint(&S, P_G1_FUNC)), sizeof t);
                text_cat(t, " / ");
                text_cat(t, gen_name(pint(&S, P_G2_FUNC)));
            } else {
                int ro = pint(&S, LP(mi, P_G1_ROUTE));
                text_cpy(t, gen_name(pint(&S, LP(1 - mi, P_G1_FUNC))), sizeof t);
                text_cat(t, ro == ROUTE_MOVE ? " on " : ro == ROUTE_ADD ? " + " : " x ");
                text_cat(t, ro == ROUTE_MOVE ? gen_name(pint(&S, LP(mi, P_G1_FUNC))) : env_name(pint(&S, LP(mi, P_G1_ENV))));
            }
        }
        {
            int32_t tw = text_w(&FONT_B, t);
            int32_t tx = (240 - tw) / 2;
            if (tx < 0) tx = 0;
            clip_text(tx, 101, 240 - tx, &FONT_B, t,
                      home_info_index == 0 ? C_GRAY :
                      (ui.mute[2] ? C_DIM : C_AMB));
        }

        draw_home_chips();

        cv_blit_local_band(0, (uint32_t)(36 + band_));
    }
}

/* Redraw only the moving parts of Home Perform. The envelope/sequence field occupies
 * y=0..95; the information stripe at y=101 and chips at y=120 remain untouched. */
static int draw_home_anim(void)
{
    if (ui.perf_mode == 3u || ui.perf_mode == 4u || ui.perf_mode == 5u)
        return 0;                       /* meter, LFO overlay and FX Performance use their full renderers */

    if (ui.perf_mode == 1u || ui.perf_mode == 2u) {
        cv_begin_local_band(0u, 72u, C_BLACK);
        if (ui.perf_mode == 1u)
            draw_home_envelope_traces(0, 72);
        else
            draw_home_sequences(0, 72);
        cv_blit_local_band(0u, 36u);

        cv_begin_local_band(72u, 29u, C_BLACK);
        if (ui.perf_mode == 1u)
            draw_home_envelope_traces(72, 29);
        else
            draw_home_sequences(72, 29);
        cv_blit_local_band(0u, 108u);
    }

    /* Drum flashes and other performance-key states are the only moving Home
     * elements in the ordinary Perform view. */
    cv_begin_local_band(120u, 14u, C_BLACK);
    draw_home_chips();
    cv_blit_local_band(0u, 156u);
    return 1;
}

static void draw_full_map(void)          /* full-screen map, rendered in three RAM-safe strips */
{
    int band, i;
    const int32_t X0 = 8, Y0 = 8, W = 224, H = 208;

    /* FULL_MAP_TRAILS_V1: static history of actual generator positions. */
    static uint8_t trail_x[NUM_LAYERS][MAX_PTS][120];
    static uint8_t trail_y[NUM_LAYERS][MAX_PTS][120];
    static uint8_t trail_count[NUM_LAYERS][MAX_PTS];
    static uint8_t trail_head[NUM_LAYERS][MAX_PTS];
    static uint8_t trail_npts[NUM_LAYERS];
    static uint32_t trail_last_ms;
    static uint8_t trail_started;
    uint32_t trail_now = plat_ms();
    int sample_trail = 0;
    int map_info_active;
    ui.pf_cpu = plat_cpu_pct();
    map_info_active = ui.map_info_show &&
        (uint32_t)(trail_now - ui.map_info_t) < 1500u;

    /* If the full-screen map was hidden, start with a clean history. */
    if (!trail_started || (uint32_t)(trail_now - trail_last_ms) > 300u) {
        int l, j;
        for (l = 0; l < NUM_LAYERS; l++) {
            trail_npts[l] = 0;
            for (j = 0; j < MAX_PTS; j++) {
                trail_count[l][j] = 0;
                trail_head[l][j] = 0;
            }
        }
        trail_started = 1;
        sample_trail = 1;
    } else if ((uint32_t)(trail_now - trail_last_ms) >= 20u) {
        sample_trail = 1;
    }

    /* Sample once per 20 ms, not once per strip or incidental redraw. */
    if (sample_trail) {
        int l, j;
        for (l = 0; l < NUM_LAYERS; l++) {
            const GenSt *g = &S.layer[l].g;
            int npts = g->npts;
            if (npts < 0) npts = 0;
            if (npts > MAX_PTS) npts = MAX_PTS;

            /* A point-count change invalidates that layer's old trail. */
            if (trail_npts[l] != (uint8_t)npts) {
                for (j = 0; j < MAX_PTS; j++) {
                    trail_count[l][j] = 0;
                    trail_head[l][j] = 0;
                }
                trail_npts[l] = (uint8_t)npts;
            }

            for (j = 0; j < npts; j++) {
                uint8_t head = trail_head[l][j];
                trail_x[l][j][head] = (uint8_t)(X0 +
                    (int32_t)(fm_clampf(g->qx[j], 0.0f, 1.0f) * (float)(W - 1)));
                trail_y[l][j][head] = (uint8_t)(Y0 +
                    (int32_t)(fm_clampf(g->qy[j], 0.0f, 1.0f) * (float)(H - 1)));
                trail_head[l][j] = (uint8_t)((head + 1u) % 120u);
                if (trail_count[l][j] < 120u)
                    trail_count[l][j]++;
            }
        }
        trail_last_ms = trail_now;
    }

    /* MATHS_FULL_MAP_3D_PERF_V1: cache invariant projection data once per frame.
     * The three 80px strips still draw one shared map; they reuse this transform. */
    map3d_prepare();

    for (band = 0; band < 3; band++) {
        int32_t y0 = band * 80;

        /* cv_begin clears only this 240 x 80 strip; cv_rect clips to it. */
        cv_begin(240, 80, C_BLACK);

        /* MATHS_FULL_MAP_3D_V1: stationary gray surface wireframe. */
        map3d_wire(y0);

        /* Octave path: project consecutive root-octave nodes onto the same surface. */
        if (!S.scale.series) {
            int p;
            for (p = 0; p + 1 < S.eng.n_nodes && p + 1 < MAX_NODES; p++) {
                const Node *a = &S.eng.node[p];
                const Node *b = &S.eng.node[p + 1];
                float bx = b->x, by = b->y, dx = bx - a->x, dy = by - a->y;
                if (a->oct != 0 || b->oct != 0) continue;
                if (S.eng.surface != SURF_PLANE) {
                    if (dx > 0.5f) dx -= 1.0f; else if (dx < -0.5f) dx += 1.0f;
                    if (S.eng.surface == SURF_TORUS) {
                        if (dy > 0.5f) dy -= 1.0f; else if (dy < -0.5f) dy += 1.0f;
                    }
                }
                bx = a->x + dx; by = a->y + dy;
                map3d_line(a->x, a->y, bx, by, 8, y0, C_WHITE, 2);
            }
        }

        /* FULL_MAP_TRAILS_V1: render history as 1x1 pixels behind the points. */
        {
            int l, j, k;
            for (l = 0; l < NUM_LAYERS; l++) {
                for (j = 0; j < trail_npts[l]; j++) {
                    int count = trail_count[l][j];
                    int first = (trail_head[l][j] + 120 - count) % 120;
                    uint16_t colour = l == 0 ? C_HI : C_AMB;
                    for (k = 0; k < count; k++) {
                        int index = (first + k) % 120;
                        int32_t px, py;
                        float nx = ((float)trail_x[l][j][index] - (float)X0) / (float)(W - 1);
                        float ny = ((float)trail_y[l][j][index] - (float)Y0) / (float)(H - 1);
                        map3d_project(nx, ny, &px, &py, 0);
                        if (py >= y0 && py < y0 + 80)
                            cv_rect(px, py - y0, 1, 1, colour);
                    }
                }
            }
        }

        /* Nodes retain their existing level- and held-note brightness. */
        for (i = 0; i < S.eng.n_nodes && i < MAX_NODES; i++) {
            const Node *nd = &S.eng.node[i];
            int32_t x, y;
            map3d_project(nd->x, nd->y, &x, &y, 0);
            y -= y0;
            float lv = nd->active ? fm_sqrtf(nd->level) * 40.0f : 0.0f;
            uint16_t c = S.held[i] ? C_WHITE : lv > 0.5f ? C_HI :
                         lv > 0.12f ? C_AMB : lv > 0.02f ? C_GRAY : C_DIM;
            cv_rect(x - 2, y - 2, 5, 5, c);
            if (i == S.eng.root) {
                cv_line(x - 4, y - 4, x + 4, y - 4, C_WHITE);
                cv_line(x - 4, y + 4, x + 4, y + 4, C_WHITE);
                cv_line(x - 4, y - 3, x - 4, y + 3, C_WHITE);
                cv_line(x + 4, y - 3, x + 4, y + 3, C_WHITE);
            }
        }

        /* Generator points retain their existing envelope-driven brightness. */
        {
            int l, j;
            for (l = 0; l < NUM_LAYERS; l++)
                for (j = 0; j < S.layer[l].g.npts && j < MAX_PTS; j++) {
                    const GenSt *g = &S.layer[l].g;
                    int32_t x, y;
                    map3d_project(fm_clampf(g->qx[j], 0.0f, 1.0f),
                                  fm_clampf(g->qy[j], 0.0f, 1.0f), &x, &y, 0);
                    y -= y0;
                    uint16_t c = g->e[j] > 0.3f ? C_WHITE : g->e[j] > 0.05f ? C_HI : C_GRAY;

                    if (l == 0) {
                        /* Layer 1: filled 7-row diamond, 1-3-5-7-5-3-1 pixels. */
                        cv_rect(x,     y - 3, 1, 1, c);
                        cv_rect(x - 1, y - 2, 3, 1, c);
                        cv_rect(x - 2, y - 1, 5, 1, c);
                        cv_rect(x - 3, y,     7, 1, c);
                        cv_rect(x - 2, y + 1, 5, 1, c);
                        cv_rect(x - 1, y + 2, 3, 1, c);
                        cv_rect(x,     y + 3, 1, 1, c);
                    } else {
                        /* Layer 2: 8x8 cross, with 2-pixel arms/stem. */
                        cv_rect(x - 1, y - 4, 2, 1, c);
                        cv_rect(x - 1, y - 3, 2, 1, c);
                        cv_rect(x - 1, y - 2, 2, 1, c);
                        cv_rect(x - 4, y - 1, 8, 1, c);
                        cv_rect(x - 4, y,     8, 1, c);
                        cv_rect(x - 1, y + 1, 2, 1, c);
                        cv_rect(x - 1, y + 2, 2, 1, c);
                        cv_rect(x - 1, y + 3, 2, 1, c);
                    }
                }
        }

        /* A temporary style/scale name replaces the complete chromatic strip. */
        if (band == 2 && map_info_active) {
            int tw = text_w(&FONT_B, ui.map_info_text);
            int32_t tx = (240 - tw) / 2;
            cv_rect(0, 56, 240, 24, C_BLACK);
            if (tx < 4)
                clip_text(4, 60, 232, &FONT_B, ui.map_info_text, C_WHITE);
            else
                cv_text(tx, 60, &FONT_B, ui.map_info_text, C_WHITE);
        }

        /* Chromatic reference: scale, selected vocabulary, sounding notes. */
        if (band == 2 && !map_info_active) {
            static const char * const note_name[12] = {
                "C", "Db", "D", "Eb", "E", "F",
                "Gb", "G", "Ab", "A", "Bb", "B"
            };
            uint16_t scale_mask = 0, vocab_mask = 0, active_mask = 0;
            int32_t x, total_w = 0;
            int root = (int)(real_of(P_ROOT, norm_of(P_ROOT)) + 0.5f);
            int root_pc = ((root % 12) + 12) % 12;
            int l;

            cv_rect(0, 56, 240, 24, C_BLACK);

            /* Convert engine-node indices into octave-independent pitch classes. */
            for (i = 0; i < S.eng.n_nodes && i < MAX_NODES; i++) {
                const Node *nd = &S.eng.node[i];
                int semitone = (int)(nd->lre * 12.0f + 0.5f);
                int pc = ((root_pc + semitone) % 12 + 12) % 12;
                uint32_t bit = 1u << i;
                uint16_t pc_bit = (uint16_t)(1u << pc);

                scale_mask |= pc_bit;
                if (nd->active) active_mask |= pc_bit;

                /* Show only the vocabulary for the current key destination. */
                for (l = 0; l < NUM_LAYERS; l++) {
                    if ((S.keys_to == 2 || S.keys_to == l) &&
                        S.layer[l].vocab_on && (S.layer[l].vocab_mask & bit))
                        vocab_mask |= pc_bit;
                }
            }

            /* Centre the twelve bold note labels with a consistent 2-pixel gap. */
            for (i = 0; i < 12; i++) {
                int pc = (root_pc + i) % 12;
                total_w += text_w(&FONT_B, note_name[pc]);
            }
            total_w += 22; /* eleven gaps of two pixels */
            x = (240 - total_w) / 2;

            /* Draw all twelve notes from the active root; sounding notes have highest priority. */
            for (i = 0; i < 12; i++) {
                int pc = (root_pc + i) % 12;
                uint16_t bit = (uint16_t)(1u << pc);
                uint16_t c = (active_mask & bit) ? C_WHITE :
                             (vocab_mask & bit) ? C_HI :
                             (scale_mask & bit) ? C_AMB : C_BLACK;
                cv_text(x, Y0 + H + 4 - y0, &FONT_B, note_name[pc], c);
                x += text_w(&FONT_B, note_name[pc]) + 2;
            }
        }

        /* Stage 2B: four live knob values above the chromatic strip. */
        if (band == 2) {
            int k;
            const int32_t row_y = 38;
            const int32_t slot_centre[4] = {60, 100, 140, 180};

            /* Brief knob readouts, triggered by their corresponding drum pattern steps. */
            for (k = 0; k < 4; k++) {
                if (S.meter.pattern_flash[k] > .15f || S.meter.cycle_flash > .15f) {
                    char value[8];
                    uint16_t colour = S.meter.pattern_flash[k] > .15f ? C_AMB : C_GRAY;
                    int_text((int32_t)(S.macro[k] * 100.0f), value);
                    cv_text(slot_centre[k] - text_w(&FONT_B, value) / 2,
                            row_y, &FONT_B, value, colour);
                }
            }

            /* Permanent side readouts, aligned with the chromatic note row. */
            {
                char points[16], part[8];
                int32_t chromatic_y = Y0 + H + 4 - y0;

                if (!map_info_active) {
                    int_text(S.layer[0].g.npts, points);
                    text_cat(points, "/");
                    int_text(S.layer[1].g.npts, part);
                    text_cat(points, part);
                    cv_text(2, chromatic_y, &FONT_S, points, C_WHITE);
                }

                /* Temporary Map tempo readout, styled like the CPU value on the right. */
                if (ui.map_tempo_show) {
                    uint32_t age = (uint32_t)(trail_now - ui.map_tempo_t);
                    if (age < 750u) {
                        char tempo[24];
                        value_text(P_TEMPO, norm_of(P_TEMPO), tempo, sizeof tempo);
                        tempo[3] = 0;
                        if (tempo[2] == ' ')
                            tempo[2] = 0;
                        cv_text(2, chromatic_y - 17, &FONT_B, tempo, C_WHITE);
                    } else {
                        ui.map_tempo_show = 0;
                    }
                }

                /* Current performance-key destination, aligned with the chromatic note row. */
                if (!map_info_active)
                    cv_text(238 - text_w(&FONT_S, KEYS_SHORT_N[S.keys_to]),
                            chromatic_y, &FONT_S, KEYS_SHORT_N[S.keys_to], C_WHITE);

                /* CPU load appears above the key destination only when it is high. */
                if (ui.pf_cpu >= 75u) {
                    char cpu[8];
                    int_text((int32_t)ui.pf_cpu, cpu);
                    cv_text(238 - text_w(&FONT_B, cpu), chromatic_y - 17,
                            &FONT_B, cpu, C_WHITE);
                }
            }
        }

        cv_blit(0, (uint32_t)y0);
    }
}

static void draw_fx_perf_map(void)
{
    static const char *const FX_N[16] = {
        "Mute Layer 1", "Mute Layer 2", "Mute Drums", "Mute Generators",
        "Fill", "Latch", "Freeze", "Lock",
        "", "", "", "",
        "", "", "Low pass", "Hi pass"
    };
    static const uint8_t FX_PK[8] = {
        PK_MBANK, PK_MPAD, PK_MDRUM, PK_MSEQ,
        PK_FILL, PK_LATCH, PK_FREEZE, PK_LOCK
    };
    int i;
    for (int32_t band_ = 0; band_ < 144; band_ += SMALL_BAND) {
        cv_begin_local_band((uint32_t)band_, SMALL_BAND, C_BLACK);
        for (i = 0; i < 16; ++i) {
            int32_t x = 2 + (i % 4) * 60, y = (i / 4) * 36;
            int on = i < 8 ? perf_key_active(FX_PK[i]) : 0;
            char k[4];
            cv_rect(x, y, 56, 33, on ? C_HI : C_LINE);
            int_text(i + 1, k);
            cv_text(x + 4, y + 2, &FONT_T, k, on ? C_BLACK : C_DIM);
            if (FX_N[i][0])
                clip_text(x + 4, y + 14, 50, &FONT_XS, FX_N[i],
                          on ? C_BLACK : C_WHITE);
        }
        cv_blit_local_band(0, (uint32_t)(36 + band_));
    }
}

static void draw_perf_map(void)          /* PLAY held: the eight retained performance keys */
{
    static const uint8_t PLAY_PK[8] = {
        PK_S1, PK_S2, PK_S3, PK_S4,
        PK_TAP, PK_DKEYS, PK_PANIC, PK_UNDO
    };
    int i;
    for (int32_t band_ = 0; band_ < 144; band_ += SMALL_BAND) {
        cv_begin_local_band((uint32_t)band_, SMALL_BAND, C_BLACK);

        for (i = 0; i < 8; i++) {
            int pk = PLAY_PK[i];
            int32_t x = 2 + (i % 4) * 60, y = (i / 4) * 36;
            int on = perf_key_active(pk);
            char k[4];
            cv_rect(x, y, 56, 33, on ? C_HI : C_LINE);
            int_text(i + 1, k);
            cv_text(x + 4, y + 2, &FONT_T, k, on ? C_BLACK : C_DIM);
            clip_text(x + 4, y + 14, 50, &FONT_XS, PK_N[pk], on ? C_BLACK : C_WHITE);
            if (pk >= PK_S1 && pk <= PK_S4 &&
                (scene_set >> (pk - PK_S1) & 1u))
                rtext(x + 52, y + 2, &FONT_T, "SET", on ? C_BLACK : C_HI);
        }

        cv_blit_local_band(0, (uint32_t)(36 + band_));
    }
}

static void prof_refresh(void)
{
    uint32_t i, now = plat_ms(), blocks = S.prof_blocks, db;
    if (now - ui.pf_t < 500u)
        return;
    ui.pf_t = now;
    db = blocks - ui.pf_blocks_last;
    ui.pf_blocks_last = blocks;
    for (i = 0; i < PROF_N; i++) {
        uint32_t v = S.prof[i], d = v - ui.pf_last[i];
        ui.pf_last[i] = v;
        ui.pf_us[i] = db ? d / db / PLAT_TICKS_PER_US : 0u;
    }
    ui.pf_peak_us = S.prof_peak / PLAT_TICKS_PER_US;
    S.prof_peak = 0;
    if (ui.pf_peak_us > ui.pf_peak_hold)
        ui.pf_peak_hold = ui.pf_peak_us;
    ui.pf_cpu = plat_cpu_pct();
    ui.redraw = 1;
}

static void draw_load(void)              /* the profiler: where each block's time goes */
{
    /* (Generators is a part of Control, not beside it: rhythm, motions, harmony, drum triggers, timed inside the tick;
       the drums' sound is timed with the effects) */
    static const char *const ROW_N[] = {" of it, gens", "Control", "Layer 2 wait", "Layer 1", "Drums + FX", "Total", "Layer 2"};
    static const uint8_t ROW_ORDER[] = {PROF_CTRL, PROF_SEQ, PROF_BANK, PROF_PADWORK, PROF_PAD, PROF_FX, PROF_TOTAL};
    char t[48], n[12];
    uint32_t i, tot = ui.pf_us[PROF_TOTAL] * 100u / BUDGET_US, plat = ui.pf_cpu > tot ? ui.pf_cpu - tot : 0u;
    int32_t y = 0;
    for (int32_t band_ = 0; band_ < 144; band_ += SMALL_BAND) {
        cv_begin_local_band((uint32_t)band_, SMALL_BAND, C_BLACK);
        y = 0;

        for (i = 0; i < sizeof ROW_ORDER; i++, y += 15) {
            uint32_t id = ROW_ORDER[i], us = ui.pf_us[id], w = us * 100u / BUDGET_US;
            int total = id == PROF_TOTAL;
            const char *nm = id == PROF_PADWORK && S.par_on ? "Layer 2 (core 2)" : ROW_N[id];
            cv_text(6, y, &FONT_XS, nm, total ? C_WHITE : C_GRAY);
            cv_rect(84, y + 6, 100, 4, C_LINE);
            cv_rect(84, y + 6, (int32_t)(w > 100u ? 100u : w), 4, w > 85u ? C_WHITE : total ? C_HI : C_AMB);
            int_text((int32_t)w, t);
            text_cat(t, "%");
            rtext(234, y, &FONT_XS, t, total ? C_WHITE : C_HI);
        }
        y += 3;
        cv_rect(0, y - 2, 240, 1, C_LINE);
        t[0] = 0;
        text_cat(t, "Peak ");
        int_text((int32_t)(ui.pf_peak_hold * 100u / BUDGET_US), n);
        text_cat(t, n);
        text_cat(t, "%   Platform (USB, BT) ");
        int_text((int32_t)plat, n);
        text_cat(t, n);
        text_cat(t, "%");
        cv_text(6, y, &FONT_XS, t, ui.pf_peak_hold * 100u / BUDGET_US > 90u ? C_WHITE : C_AMB);
        t[0] = 0;
        text_cat(t, "Xruns ");
        int_text((int32_t)plat_xruns(), n);
        text_cat(t, n);
        text_cat(t, "   over 90% ");
        int_text((int32_t)overloads, n);
        text_cat(t, n);
        text_cat(t, "   voices ");
        int_text(S.eng.n_active, n);
        text_cat(t, n);
        text_cat(t, "/");
        int_text(S.cap_nodes, n);
        text_cat(t, n);
        cv_text(6, y + 15, &FONT_XS, t, C_GRAY);

        cv_blit_local_band(0, (uint32_t)(36 + band_));
    }
}

static void draw_footer(void)
{
    cv_begin(240, 60, C_BLACK);
    if (song_editor_active && song_editor_prompt) {
        cv_text(4, 3, &FONT_B, "SAVE CHANGES?", C_WHITE);
        if (song_editor_prompt == SONG_EDITOR_PROMPT_PAGE) {
            cv_text(4, 17, &FONT_XS, "SAVE  Save project + move", C_HI);
            cv_text(4, 31, &FONT_XS, "HOME  Discard this page + move", C_WHITE);
        } else if (song_editor_prompt == SONG_EDITOR_PROMPT_G_EXIT) {
            cv_text(4, 17, &FONT_XS, "SAVE  Save project + return", C_HI);
            cv_text(4, 31, &FONT_XS, "HOME  Discard Blueprint + return", C_WHITE);
        } else {
            cv_text(4, 17, &FONT_XS, "SAVE  Save project + exit", C_HI);
            cv_text(4, 31, &FONT_XS, "HOME  Discard all + exit", C_WHITE);
        }
        cv_text(4, 46, &FONT_XS, "SELECT  Cancel", C_GRAY);
        cv_blit(0, 180);
        return;
    }
    if (song_editor_active && song_director_settings_active) {
        static const char *const activity_names[4] = {"Sparse", "Moderate", "Busy", "Dense"};
        cv_text(4, 3, &FONT_B, "DIRECTOR ACTIVITY", C_WHITE);
        cv_text(4, 20, &FONT_XS, "K1", C_DIM);
        clip_text(28, 18, 180, &FONT_S,
                  activity_names[song_project_work.activity_level], C_HI);
        cv_text(4, 38, &FONT_XS, song_director_settings_pending ? "Settings not saved" : "Saved per project",
                song_director_settings_pending ? C_AMB : C_GRAY);
        cv_blit(0, 180);
        return;
    }
    if (song_editor_active && song_editor_structural_mode) {
        int section_index = song_editor_selected_section();
        char value[40], number[8];
        cv_text(4, 2, &FONT_B, "STRUCTURAL EDITOR", C_WHITE);
        if (song_editor_structural_op == 3u) {
            text_cpy(value, "Playback: ", sizeof value);
            text_cat(value, song_project_work.playback_mode == SONG_PROJECT_PLAYBACK_LOOP ?
                     "Loop" : "Once");
            clip_text(4, 15, 232, &FONT_XS, "K1 Operation: Playback", C_WHITE);
            clip_text(4, 28, 232, &FONT_XS, value, C_HI);
        } else if (section_index >= 0) {
            const song_project_section_t *section =
                &song_project_work.sections[section_index];
            if (song_editor_structural_op == 0u) {
                text_cpy(value, "Scene ", sizeof value);
                int_text((int32_t)section->scene + 1, number);
                text_cat(value, number);
            } else if (song_editor_structural_op == 2u) {
                if (song_editor_split_pending) {
                    text_cpy(value, "Left: ", sizeof value);
                    int_text((int32_t)song_editor_split_left_length, number);
                    text_cat(value, number);
                    text_cat(value, " bars");
                } else {
                    text_cpy(value, "Split unavailable", sizeof value);
                }
            } else {
                text_cpy(value, "Length: ", sizeof value);
                int_text((int32_t)section->length_bars, number);
                text_cat(value, number);
                text_cat(value, " bars");
            }
            clip_text(4, 15, 232, &FONT_XS,
                      song_editor_structural_op == 0u ? "K1 Operation: Scene" :
                      song_editor_structural_op == 1u ? "K1 Operation: Section Length" :
                      "K1 Operation: Split", C_WHITE);
            clip_text(4, 28, 232, &FONT_XS, value, C_HI);
            if (song_editor_structural_op == 2u && song_editor_split_pending) {
                char scene_text[8], role_text[20];
                int_text((int32_t)song_editor_split_scene + 1, scene_text);
                text_cpy(role_text, song_editor_role_name(song_editor_split_role), sizeof role_text);
                cv_text(4, 39, &FONT_XS, "K3 Scene", C_GRAY);
                cv_text(62, 39, &FONT_XS, scene_text, C_HI);
                cv_text(92, 39, &FONT_XS, "K4 Role", C_GRAY);
                clip_text(145, 39, 90, &FONT_XS, role_text, C_HI);
            }
        } else {
            cv_text(4, 15, &FONT_XS, "No section at selected bar", C_AMB);
        }
        cv_blit(0, 180);
        return;
    }
    if (song_editor_active) {
        const song_event_definition_t *d = song_event_definition(song_editor_event_id);
        const char *family_name = song_editor_family == SONG_EDITOR_FAMILY_OFF ?
                                  "Off" : song_event_family_name(song_editor_family);
        const song_editor_param_info_t *info = d ? song_editor_get_param_info(d->id) : 0;
        char line[64], value_text[32];
        text_cpy(line, family_name ? family_name : "?", sizeof line);
        text_cat(line, " / ");
        text_cat(line, d ? d->name : "No event");
        clip_text(4, 2, 232, &FONT_XS, line, C_WHITE);
        if (d && (d->id >= 48u && d->id <= 54u)) {
            cv_text(4, 19, &FONT_XS, "K3/K4", C_DIM);
            clip_text(42, 19, 190, &FONT_XS, "Pending structural editor", C_GRAY);
        } else if (d && info &&
                   (d->id == SONG_EVENT_ID_05 || d->id == SONG_EVENT_ID_58)) {
            unsigned layer = d->id == SONG_EVENT_ID_58 ? 1u : 0u;
            int function = ui_func((int)layer);
            const song_project_event_t *event = &song_project_work.events[
                (unsigned)song_editor_page * SONG_PROJECT_EVENTS_PER_PAGE +
                song_editor_selected];
            if (function >= 0 && function < NUM_GENS &&
                function != GEN_SEQUENCE &&
                gen_ab_name(function, 0)[0] && gen_ab_name(function, 1)[0]) {
                cv_text(4, 19, &FONT_XS, "K3", C_DIM);
                clip_text(28, 19, 132, &FONT_XS, gen_ab_name(function, 0), C_WHITE);
                gen_ab_text(function, 0, (float)event->param_a * (1.0f / 127.0f),
                            value_text, sizeof value_text);
                rtext(234, 19, &FONT_XS, value_text, C_HI);
                cv_text(4, 36, &FONT_XS, "K4", C_DIM);
                clip_text(28, 36, 132, &FONT_XS, gen_ab_name(function, 1), C_WHITE);
                gen_ab_text(function, 1, (float)event->param_b * (1.0f / 127.0f),
                            value_text, sizeof value_text);
                rtext(234, 36, &FONT_XS, value_text, C_HI);
            } else {
                cv_text(4, 19, &FONT_XS, "K3/K4", C_DIM);
                clip_text(42, 19, 190, &FONT_XS, "Not used by Sequence", C_GRAY);
            }
        } else if (d && info) {
            const song_project_event_t *event = &song_project_work.events[
                (unsigned)song_editor_page * SONG_PROJECT_EVENTS_PER_PAGE +
                song_editor_selected];
            cv_text(4, 19, &FONT_XS, "K3", C_DIM);
            clip_text(28, 19, 132, &FONT_XS, info->a_name, C_WHITE);
            song_editor_param_value_text(d->id, 0, event->param_a,
                (d->id == 40u || d->id == 36u) ? (unsigned)event->param_a : ((unsigned)event->param_a & 3u), value_text);
            rtext(234, 19, &FONT_XS, value_text, C_HI);
            cv_text(4, 36, &FONT_XS, "K4", C_DIM);
            if (info->b_name) {
                clip_text(28, 36, 132, &FONT_XS, info->b_name, C_WHITE);
                song_editor_param_value_text(d->id, 1,
                    d->id == 26u ? ((((unsigned)event->param_a >> 2) << 7) | event->param_b) : event->param_b,
                    (d->id == 40u || d->id == 36u) ? (unsigned)event->param_a : ((unsigned)event->param_a & 3u), value_text);
                rtext(234, 36, &FONT_XS, value_text, C_HI);
            } else {
                cv_text(28, 36, &FONT_XS, "Not used", C_GRAY);
            }
        } else {
            cv_text(4, 19, &FONT_XS, "K3/K4", C_DIM);
            cv_text(42, 19, &FONT_XS, "Select an event", C_GRAY);
        }
        cv_blit(0, 180);
        return;
    }
    if (ui.page == PG_SETUP && ui.sub[PG_SETUP] == SS_LOAD) {
        /* the cuts, compact: each on its knob */
        const sub_t *sb = &SUB_SETUP[ui.sub[PG_SETUP]];
        int k;
        for (k = 0; k < 4; k++) {
            char n[40], v[40];
            int32_t x = 4 + (k & 1) * 118, y = 4 + (k >> 1) * 26;
            char tag[3] = {'K', (char)('1' + k), 0};
            if (sb->it[k] < 0)
                continue;
            item_name(sb->it[k], n, sizeof n);
            item_value(sb->it[k], v, sizeof v);
            cv_text(x, y, &FONT_T, tag, C_DIM);
            clip_text(x + 18, y - 2, 96, &FONT_XS, n, C_GRAY);
            clip_text(x + 18, y + 10, 96, &FONT_XS, v, C_HI);
        }
        cv_blit(0, 180);
        return;
    }
    if (ui.page == PG_PATCH) {
        char t[48] = "SAVE + key:  save to ";
        text_cat(t, BANK_N[bank]);
        cv_text(6, 4, &FONT_XS, t, C_GRAY);
        text_cpy(t, "HOME + key:  load from ", sizeof t);
        text_cat(t, BANK_N[bank]);
        cv_text(6, 20, &FONT_XS, t, C_GRAY);
        cv_text(6, 36, &FONT_XS, "OCT - / +: bank   /   SAVE + OCT+: settings", C_DIM);
        cv_blit(0, 180);
        return;
    }
    if (ui.page == PG_HOME) {
        int i;
        for (i = 0; i < 4; i++) {
            int hot = plat_ms() - ui.edit_t[i] < 600u;
            float value = S.macro[i];
            float mod = S.kmod[i];
            const char *name = knob_name(i);
            if (ui.perf_mode == 3u) {
                value = norm_of(P_D1_PAT + i) * 2.0f - 1.0f;
                mod = 0.0f;
                name = i == 0 ? "Kick" : i == 1 ? "Snare" : i == 2 ? "Hat" : "Tom";
            }
            draw_macro_knob(30 + i * 60, value, mod, hot, name);
        }
        if (ui.perf_mode == 1u || ui.perf_mode == 2u || ui.perf_mode == 3u) {
            static const char *const ENV_LABELS[4] = {
                "Envelope", "Rate", "Contour", "Route"
            };
            static const char *const ARP_LABELS[4] = {
                "Chord", "Voicing", "Arp", "Rate"
            };
            static const char *const DRUM_LABELS[4] = {
                "Kick", "Snare", "Hat", "Tom"
            };
            const char *const *labels = ui.perf_mode == 1u ? ENV_LABELS :
                                       ui.perf_mode == 2u ? ARP_LABELS : DRUM_LABELS;
            int flash = ui.perf_moved &&
                        (uint32_t)(plat_ms() - ui.perf_flash_t) < 120u;
            for (i = 0; i < 4; i++) {
                int32_t x = 5 + i * 60;
                uint16_t bg = ui.perf_mode == 3u ? C_WHITE : flash ? C_WHITE :
                              (set.keys_to == 0u ? C_HI :
                               set.keys_to == 1u ? C_AMB :
                               (i == 0 ? C_HI : C_DIM));
                cv_rect(x, 40, 50, 14, bg);
                cv_text(x + (50 - text_w(&FONT_T, labels[i])) / 2,
                        41, &FONT_T, labels[i], C_BLACK);
            }
        }
    } else {
        /* the sub-pages as tabs; the one shown lit */
        const page_t *pg = &PAGES[ui.page];
        int s, cur = ui.sub[ui.page], first = cur > 1 ? cur - 1 : 0;
        int32_t x = 6;
        if (first > 0)
            x = cv_text(x, 4, &FONT_XS, "< ", C_DIM);
        for (s = first; s < pg->nsub && x < 230; s++) {
            int32_t w = text_w(&FONT_XS, pg->sub[s].name);
            if (x + w > 232) {
                cv_text(x, 4, &FONT_XS, ">", C_DIM);
                break;
            }
            cv_text(x, 4, &FONT_XS, pg->sub[s].name, s == cur ? C_HI : C_DIM);
            if (s == cur)
                cv_rect(x, 20, w, 2, C_HI);
            x += w + 12;
        }
        if (ui.page == PG_SETUP)
            cv_text(6, 30, &FONT_XS, "SELECT: pages   /   SAVE + OCT+: keep settings", C_DIM);
        else if (ui.page == PG_LFO && ui.sub[PG_LFO] == 0)
            cv_text(6, 30, &FONT_XS, "None clears   /   SAVE + LFO keeps routes", C_DIM);
        else
            cv_text(6, 30, &FONT_XS, "REC + button: roll   /   SAVE + button: lock", C_DIM);
    }
    cv_blit(0, 180);
}

static uint16_t lfo_route_text(int i, char *line, int max)
{
    const ModSlot *m = &S.slot[i];
    int empty = !m->src || m->src >= NUM_SRC;
    int off = !empty && (S.mod_bypass & (1u << i));
    char n[4], dst[40];
    int_text(i + 1, n);
    text_cpy(line, n, max);
    text_cat(line, ". ");
    if (empty) {
        text_cat(line, "Empty");
    } else {
        text_cat(line, MXS_N[m->src]);
        text_cat(line, " > ");
        mx_dst_name(m->dst, dst, sizeof dst);
        text_cat(line, dst);
    }
    return empty || off ? C_GRAY : C_WHITE;
}

static void draw_lfo_routes(void)       /* the eight performance routes, one per white key */
{
    int i;
    for (int32_t band_ = 0; band_ < 144; band_ += SMALL_BAND) {
        cv_begin_local_band((uint32_t)band_, SMALL_BAND, C_BLACK);

        for (i = 0; i < 8; i++) {
            char line[80];
            uint16_t color = lfo_route_text(i, line, sizeof line);
            clip_text(6, 4 + i * 17, 228, &FONT_B, line, color);
        }

        cv_blit_local_band(0, (uint32_t)(36 + band_));
    }
}

static void draw_lfo_routes_map(void)  /* same list over the full-height map area */
{
    int band, i;

    /* The map is drawn in three 80-pixel strips to stay within the display buffer. */
    for (band = 0; band < 3; band++) {
        int32_t y0 = band * 80;
        cv_begin(240, 80, C_BLACK);
        for (i = 0; i < 8; i++) {
            int32_t y = 4 + i * 26;
            if (y >= y0 && y < y0 + 80) {
                char line[80];
                uint16_t color = lfo_route_text(i, line, sizeof line);
                clip_text(6, y - y0, 228, &FONT_B, line, color);
            }
        }
        cv_blit(0, (uint32_t)(y0 + 36));
    }
}

static int perf_map_shown(void)
{
    return (ui.btn >> B_PLAY & 1u) && ui.play_t && plat_ms() - ui.play_t > 150u;
}

static void draw_song_editor_structure_main(void)
{
    int32_t band_;
    unsigned local_bar;
    unsigned page_first = (unsigned)song_editor_page * SONG_PROJECT_BARS_PER_PAGE;
    unsigned selected_bar = song_editor_selected_bar();
    int selected_section = song_editor_section_for_bar(selected_bar);

    for (band_ = 0; band_ < 144; band_ += SMALL_BAND) {
        cv_begin_local_band((uint32_t)band_, SMALL_BAND, C_BLACK);
        cv_text(6, 4, &FONT_B, "FOUR-BAR SECTION VIEW", C_WHITE);
        for (local_bar = 0u; local_bar < SONG_PROJECT_BARS_PER_PAGE; ++local_bar) {
            unsigned absolute_bar = page_first + local_bar;
            int section_index = song_editor_section_for_bar(absolute_bar);
            int x = 5 + (int)local_bar * 58;
            int selected = section_index >= 0 && section_index == selected_section;
            char number[8];

            int_text((int32_t)absolute_bar + 1, number);
            cv_text(x + 2, 25, &FONT_XS, "BAR", C_GRAY);
            cv_text(x + 24, 25, &FONT_XS, number, C_WHITE);

            if (section_index >= 0) {
                const song_project_section_t *section =
                    &song_project_work.sections[section_index];
                uint16_t colour = song_editor_role_colour(section->role);
                cv_rect(x, 42, 54, 18, colour);
                cv_text(x + 3, 47, &FONT_XS, "SC", C_BLACK);
                {
                    char scene_text[8];
                    int_text((int32_t)section->scene + 1, scene_text);
                    cv_text(x + 20, 47, &FONT_XS, scene_text, C_BLACK);
                }
                clip_text(x + 1, 68, 52, &FONT_XS,
                          song_editor_role_name(section->role), C_WHITE);
                if (selected) {
                    uint16_t edge = colour == C_WHITE ? C_HI : C_WHITE;
                    cv_rect(x - 1, 40, 56, 1, edge);
                    cv_rect(x - 1, 60, 56, 1, edge);
                    cv_rect(x - 1, 40, 1, 21, edge);
                    cv_rect(x + 54, 40, 1, 21, edge);
                }
            } else {
                cv_rect(x, 42, 54, 18, C_DIM);
                cv_text(x + 5, 47, &FONT_XS, "EMPTY", C_GRAY);
            }

            /* A section boundary is the start of a new section, not merely
             * a four-bar page edge. Draw it at the corresponding bar line. */
            if (local_bar > 0u && section_index >= 0 &&
                section_index != song_editor_section_for_bar(absolute_bar - 1u)) {
                int boundary_x = x - 3;
                cv_rect(boundary_x, 37, 2, 40, C_WHITE);
            }

            /* G4 previews the boundary after the chosen number of left bars. */
            if (song_editor_structural_mode && song_editor_structural_op == 2u &&
                song_editor_split_pending &&
                absolute_bar == (unsigned)song_project_work.sections[song_editor_split_section].start_bar +
                                song_editor_split_left_length) {
                int marker_x = x;
                cv_line(marker_x, 88, marker_x - 4, 95, C_HI);
                cv_line(marker_x, 88, marker_x + 4, 95, C_HI);
                cv_line(marker_x - 4, 95, marker_x + 4, 95, C_HI);
                cv_text(x + 5, 88, &FONT_XS, "SPLIT PREVIEW", C_HI);
            } else if (absolute_bar == selected_bar &&
                       !(song_editor_structural_mode && song_editor_structural_op == 2u)) {
                int marker_x = x;
                cv_line(marker_x, 88, marker_x - 4, 95, C_HI);
                cv_line(marker_x, 88, marker_x + 4, 95, C_HI);
                cv_line(marker_x - 4, 95, marker_x + 4, 95, C_HI);
                cv_text(x + 5, 88, &FONT_XS, "SELECTED BAR", C_HI);
            }
        }
        cv_blit_local_band(0, (uint32_t)(36 + band_));
    }
}

static void draw_song_director_settings_main(void)
{
    static const char *const labels[8] = {
        "MUTE ALL", "FX", "RHYTHM", "DRUMS", "GENERATORS", "LFOs", "VOICE 1", "VOICE 2"
    };
    int32_t band_;
    for (band_ = 0; band_ < 144; band_ += SMALL_BAND) {
        unsigned i;
        cv_begin_local_band((uint32_t)band_, SMALL_BAND, C_BLACK);
        for (i = 0u; i < 8u; ++i) {
            int col = (int)(i & 3u), row = (int)(i >> 2);
            int x = col * 60, y = row * 72;
            int muted = i == 0u ? song_project_work.mute_all :
                ((song_project_work.muted_families & song_director_family_bits[i - 1u]) != 0u);
            int active = !song_project_work.mute_all && !muted;
            uint16_t colour = active ? C_HI : C_GRAY;
            if (y + 72 <= (int)band_ || y >= (int)band_ + SMALL_BAND) continue;
            cv_rect(x + 2, y + 3, 56, 66, colour);
            cv_text(x + 5, y + 24, &FONT_XS, labels[i], C_BLACK);
            cv_text(x + 5, y + 43, &FONT_XS, active ? "ACTIVE" : "MUTED", C_BLACK);
        }
        for (i = 1u; i < 4u; ++i)
            cv_rect((int)i * 60 - 1, (int)band_, 2, SMALL_BAND, C_BLACK);
        cv_blit_local_band(0, (uint32_t)(36 + band_));
    }
}

static void draw_song_editor_main(void)
{
    int col, row;
    int32_t band_;
    int playhead_x = -1;
    song_clock_snapshot_t playhead_clock;

    if (song_director_settings_active) {
        draw_song_director_settings_main();
        return;
    }
    if (song_editor_structural_mode) {
        draw_song_editor_structure_main();
        return;
    }

    /* The project clock is global; subtract the playback origin to obtain
     * the Blueprint-local bar, then position the marker within this page. */
    if (song_runtime_playback) {
        song_clock_read(&playhead_clock);
        if (playhead_clock.transport) {
            uint32_t local_bar = playhead_clock.bar - song_runtime_origin_bar;
            uint32_t page_bar = (uint32_t)song_editor_page *
                                SONG_PROJECT_BARS_PER_PAGE;
            if (local_bar >= page_bar &&
                local_bar < page_bar + SONG_PROJECT_BARS_PER_PAGE) {
                float tau = playhead_clock.tau;
                unsigned within_bar;
                if (!(tau >= 0.0f)) tau = 0.0f;
                if (tau >= 1.0f) tau = 0.99999994f;
                within_bar = (unsigned)(tau * 60.0f);
                playhead_x = (int)((local_bar - page_bar) * 60u +
                                   within_bar);
                if (playhead_x > 238) playhead_x = 238;
            }
        }
    }

    for (band_ = 0; band_ < 144; band_ += SMALL_BAND) {
        cv_begin_local_band((uint32_t)band_, SMALL_BAND, C_BLACK);
        for (col = 0; col < 4; ++col) {
            /* Each column is one bar; all four slots inherit that bar's Blueprint scene. */
            int section_index = song_editor_section_for_bar(
                (unsigned)song_editor_page * SONG_PROJECT_BARS_PER_PAGE + (unsigned)col);
            int scene_id = section_index >= 0 ?
                (int)song_project_work.sections[section_index].scene : -1;

            for (row = 0; row < 4; ++row) {
                int index = col * 4 + row;
                int event_index = (int)song_editor_page * SONG_PROJECT_EVENTS_PER_PAGE + index;
                int x = col * 60, y = row * 36;
                const song_project_event_t *event = &song_project_work.events[event_index];
                int selected = index == song_editor_selected;

                if (event->type != 0u) {
                    uint16_t bg = selected ? C_WHITE :
                        ((event->flags & 0x01u) ? C_GRAY : C_AMB);
                    char position[8], duration[12];
                    int bars, sixteenths;
                    cv_rect(x + 2, y + 2, 56, 32, bg);
                    int_text((int32_t)event->position, position);
                    if (event->duration < 16u) {
                        int_text((int32_t)event->duration, duration);
                    } else {
                        bars = (int)(event->duration / 16u);
                        sixteenths = (int)(event->duration % 16u);
                        int_text(bars, duration);
                        text_cat(duration, "|");
                        {
                            char remainder[8];
                            int_text(sixteenths, remainder);
                            text_cat(duration, remainder);
                        }
                    }
                    cv_text(x + 5, y + 9, &FONT_B, position, C_BLACK);
                    rtext(x + 55, y + 9, &FONT_B, duration, C_BLACK);
                } else if (selected) {
                    cv_rect(x + 2, y + 2, 56, 32, C_WHITE);
                }

                /* Scene labels are derived from the Blueprint, never stored in event records.
                 * Draw them for populated and empty slots alike. */
                if (scene_id >= 0 && scene_id < NSCENE) {
                    char scene_text[3] = { 'S', (char)('1' + scene_id), 0 };
                    uint16_t scene_colour = (event->type != 0u || selected) ? C_BLACK : C_GRAY;
                    cv_text(x + 5, y + 23, &FONT_XS, scene_text, scene_colour);
                }
            }
        }
        for (col = 1; col < 4; ++col)
            cv_rect(col * 60 - 1, (int)band_, 2, SMALL_BAND, C_BLACK);
        for (row = 1; row < 4; ++row) {
            int separator_y = row * 36;
            if (separator_y >= (int)band_ &&
                separator_y < (int)band_ + SMALL_BAND)
                cv_rect(0, separator_y - 1, 240, 2, C_BLACK);
        }
        if (playhead_x >= 0)
            cv_rect(playhead_x, (int)band_, 2, SMALL_BAND, C_HI);
        cv_blit_local_band(0, (uint32_t)(36 + band_));
    }
}

static void draw_main(void)
{
    if (perf_map_shown())
        draw_perf_map();
    else if (ui.page == PG_HOME && ui.perf_mode == 5u)
        draw_fx_perf_map();
    else if (song_editor_active)
        draw_song_editor_main();
    else if (lfo_overlay_shown() && !ui.map_view)
        draw_lfo_routes();
    else if (ui.page == PG_HOME)
        draw_home();
    else if (ui.page == PG_SETUP && ui.sub[PG_SETUP] == SS_LOAD)
        draw_load();
    else if (ui.page == PG_PATCH)
        draw_patches();
    else
        draw_items(&PAGES[ui.page].sub[ui.sub[ui.page]]);
}

static void draw(void)
{
    if (ui.page == PG_HOME && ui.map_view && !perf_map_shown()) {
        if (lfo_overlay_shown())
            draw_lfo_routes_map();
        else
            draw_full_map();
    } else {
        draw_header();
        draw_main();
        draw_footer();
    }
}

static void lights(void)
{
    uint32_t b = 0, k, keys = ui.keys;
    uint32_t dimb = ((1u << NB) - 1u) & ~(1u << B_PLAY);
    uint32_t dimk = (1u << NKEYS) - 1u;
    uint32_t midb = 0;
    uint32_t midk = (1u << 0) | (1u << 7) | (1u << 14);

    {
        int p, s, locked;
        uint32_t mask;
        for (p = PG_SCALE; p <= PG_PAD; p++) {
            mask = PAGES[p].secs;
            locked = mask != 0u;
            for (s = 0; s < NUM_SECTIONS; s++)
                if ((mask & (1u << s)) && !S.locked[s])
                    locked = 0;
            if (locked)
                b |= 1u << PAGES[p].btn;
        }
        if (S.locked[SEC_KNOBS])
            b |= 1u << B_HOME;
    }
    if (S.transport)
        b |= 1u << B_PLAY;
    else
        midb |= (1u << B_PLAY) | LED_PLAY_GREEN;
    if (ui.rec_t)
        b |= 1u << B_REC;
    if (set_dirty)
        b |= 1u << B_SAVE;
    if (song_editor_active && song_director_settings_active) {
        keys = 0u;
        for (k = 0u; k < 8u; ++k) {
            int active = k == 0u ? !song_project_work.mute_all :
                (!song_project_work.mute_all &&
                 !(song_project_work.muted_families & song_director_family_bits[k - 1u]));
            if (active) keys |= 1u << WK[k];
        }
    } else if (song_editor_active) {
        /* Ignore physically held-key bits; only enabled events drive editor LEDs. */
        keys = 0u;
        for (k = 0u; k < 16u; ++k) {
            unsigned event_index = (unsigned)song_editor_page *
                SONG_PROJECT_EVENTS_PER_PAGE + k;
            if (event_index < SONG_PROJECT_MAX_EVENTS) {
                const song_project_event_t *event = &song_project_work.events[event_index];
                if (event->type != 0u &&
                    !(event->flags & SONG_PROJECT_EVENT_FLAG_DISABLED))
                    keys |= 1u << WK[k];
            }
        }
    } else if (ui.glo_pending) {
        keys = 0;                         /* do not let currently held non-digit keys override the dim mask */
        for (k = 0; k < 10u; k++)
            keys |= 1u << WK[k];
    } else if (lfo_overlay_shown() && !ui.map_view) {
        for (k = 0; k < 8u; k++)
            keys |= 1u << WK[k];
        for (k = 8u; k < NKEYS; k++)
            dimk |= 1u << WK[k];
    } else if (ui.btn >> B_PLAY & 1u) {  /* the performance keys: the ones that do something, the ones on */
        for (k = 0; k < PK_NONE; k++) {
            int on = perf_key_active((int)k);
            if (on)
                keys |= 1u << WK[k];
            else
                dimk |= 1u << WK[k];
        }
    } else if (ui.btn >> B_SAVE & 1u || ui.btn >> B_HOME & 1u || ui.page == PG_PATCH) {
        keys |= (uint32_t)(patch_here >> (bank * 16) & 0xFFFFu);   /* the active bank's slots that hold a patch */
        if (ui.btn >> B_SAVE & 1u || ui.btn >> B_HOME & 1u) {
            /* Project slots are distinct from saved patches: show them at mid brightness on SAVE and HOME. */
            for (k = 0u; k < 16u; ++k)
                if (slot_inventory_get((int)bank * 16 + (int)k) == SLOT_SONG_PROJECT)
                    midk |= 1u << k;
        }
    } else {
        for (k = 0; k < NKEYS; k++) {
            int nd = key_to_node(k);
            if (nd >= 0 && S.eng.node[nd].active && S.eng.node[nd].level > 2e-4f)
                keys |= 1u << k;
        }
        keys |= latched;
    }
    plat_lights(b, keys, dimb, dimk, 1);
    plat_lights_mid(midb, midk);
}

void app_ui_init(void)
{
    theme_apply(set.color1, set.color2);
    touch_on(1);
    lcd_fill(0, 0, 240, 240, C_BLACK);
    ui.pend_id = -1;
    ui.page = PG_HOME;
    ui.map_view = 1;
    ui.redraw = 1;
    rng_ui ^= plat_ticks24();
    if (set.bt_on) {                     /* Bluetooth audio: on as it was left, the last device called again */
        bta_on(1);
        if (set.bt_auto)
            bta_reconnect(0);
    }
}

void app_frame(void)
{
    {
        /* the load governor's way back up */
        static uint32_t gov_step;
        uint32_t t = plat_ms();
        if (t - gov_last_ms > 4000u && t - gov_step > 4000u && plat_cpu_pct() < 75u) {
            if (S.cap_nodes < (int)set.cap_nodes) { S.cap_nodes++; gov_step = t; }
            else if (S.cap_pad_voices < (int)set.cap_pad) { S.cap_pad_voices++; gov_step = t; }
        }
    }
    static uint32_t last_draw, last_bt, last_full;
    static uint32_t home_info_t;
    static uint8_t header_pending;
    static uint8_t home_info_active;
    uint32_t now = plat_ms();
    uint8_t home_info_changed = 0;
    uint8_t home_env_live = 0;
    if (slot_inventory_pending && !pbuf_busy)
        slot_inventory_rebuild();
    {
        uint8_t mode = midi_perf_pending;
        if (mode) {
            if (midi_perf_pending == mode)
                midi_perf_pending = 0;
            home_perf_mode(mode);          /* ignored unless Home Perform is the active screen */
        }
    }
    if (ui.page == PG_HOME && !ui.map_view && !perf_map_shown() &&
        !song_editor_active) {
        if (!home_info_active) {
            home_info_active = 1;
            home_info_index = 0;
            home_info_t = now;
        } else if ((uint32_t)(now - home_info_t) >= 1500u) {
            home_info_t = now;
            home_info_index = (uint8_t)((home_info_index + 1u) % 2u);
            home_info_changed = 1;
        }
    } else {
        home_info_active = 0;
    }
    static uint32_t vocab_seen;
    if (vocab_seen != S.vocab_generation) {
        vocab_seen = S.vocab_generation;
        memset(vocab_count, 0, sizeof vocab_count);
        ui.vocab_recording = 0;
        ui.vocab_targets = 0;
        ui.vocab_full = 0;
    }
    if (S.build_req) {                   /* the render is waiting: the rebuild, here */
        synth_build_now(&S);
        builds++;
    }
    if (builds != built_seen) {
        built_seen = builds;
        sort_nodes();
    }
    if (!S.build_req)
        mo_pitches();                    /* (MIDI out: the notes' pitches, when they change) */
    mo_knobs();
    bta_sim_tick();
    {   /* the battery's bars: the header shows them */
        static int last_batt = -2;
        int b = plat_battery();
        if (b != last_batt) {
            last_batt = b;
            ui.redraw = 1;
        }
    }
    if ((uint32_t)bta_state() != last_bt) {
        last_bt = (uint32_t)bta_state();
        if (last_bt == PLAT_BTA_STREAMING)
            app_say("Bluetooth audio", "streaming (the speaker is muted)");
        ui.redraw = 1;
    }
    {
        uint8_t pending = song_runtime_take_midi_macro_claims();
        unsigned macro;
        if (song_runtime_armed)
            for (macro = 0u; macro < NUM_MACRO; ++macro)
                if (pending & (uint8_t)(1u << macro))
                    song_runtime_claim_macro(macro);
    }
    input();
    song_runtime_director_tick();
    song_editor_follow_playback_page();
    ann_tick(now);
    if (ui.page == PG_HOME && !ui.map_view && !perf_map_shown() &&
        !song_editor_active && ui.perf_mode == 1u) {
        home_env_live = (uint8_t)home_env_active();
        if (home_env_live || S.transport)
            home_env_sample(home_env_live); /* retain live/transport sampling cadence at 10/100 ms */
    }
    /* C_SCENE changes S.macro on the audio thread; redraw only after that update is complete. */
    if (scene_redraw_pending && !scene_busy) {
        scene_redraw_pending = 0;
        ui.redraw = 1;
    }
    if (ui.page == PG_HOME && !ui.map_view && !song_editor_active) {
        static uint32_t cpu_display_t;
        if ((uint32_t)(now - cpu_display_t) >= 250u) {
            uint32_t cpu = plat_cpu_pct();
            cpu_display_t = now;
            if (cpu != ui.pf_cpu) {
                ui.pf_cpu = cpu;
                header_pending = 1;
            }
        }
    }
    if (ui.page == PG_SETUP)
        prof_refresh();
    if (ui.msg_until && now >= ui.msg_until) {
        ui.msg_until = 0;
        ui.redraw = 1;
    }
    {   /* A multi-part roll finishes over several blocks; redraw its final values. */
        static uint32_t rolls_seen;
        uint32_t rd = synth_rolls_done();
        if (rd != rolls_seen) {
            rolls_seen = rd;
            ui.redraw = 1;
        }
    }
    /* The screen: full redraws on changes; between them, Home redraws only its moving graph/sequence and chips,
       with a complete Home-main refresh at least once a second. Other animated pages retain their existing renderer. */
    {
        static uint8_t map_was, lfo_was;
        uint32_t k, hot = 0;
        uint8_t map = (uint8_t)perf_map_shown();
        uint8_t lfo = (uint8_t)lfo_overlay_shown();
        for (k = 0; k < 4u; k++)
            if (ui.edit_t[k] && now - ui.edit_t[k] >= 600u && now - ui.edit_t[k] < 700u)
                hot = 1;
        if (map != map_was) {
            map_was = map;
            ui.redraw = 1;
        }
        if (lfo != lfo_was) {
            lfo_was = lfo;
            ui.redraw = 1;
        }
        /* while a Bluetooth link is being made, the screen goes out a part at a time (header, middle, footer: one a
           frame) and the surface 4 times a second, so the main loop is never long between its Bluetooth polls: a reply
           the device sends meanwhile waits in the radio's queue (BTI_RING), and a full queue would lose it */
        static uint8_t parts;
        int slow = bt_busy() && bta_state() != PLAT_BTA_STREAMING;
        if (ui.redraw) {
            ui.redraw = 0;
            last_draw = now;
            last_full = now;
            header_pending = 0;
            if (slow && !ui.map_view)
                parts = 7;
            else {
                parts = 0;
                draw();
            }
        } else if (home_info_changed) {
            draw_main();                  /* the rotating information stripe changed */
            last_draw = now;
            last_full = now;
        } else if (parts && !ui.map_view) {
            if (parts & 1u) draw_header();
            else if (parts & 2u) draw_main();
            else draw_footer();
            parts &= (uint8_t)(parts - 1u);
        } else if (header_pending) {
            draw_header();                /* CPU readout: update the 36-pixel header only */
            header_pending = 0;
        } else if ((lfo_overlay_shown() && now - last_draw >= (slow ? 250u : 100u)) ||
                   (ui.page == PG_HOME && !ui.map_view && !map &&
                    ui.perf_mode == 1u && home_env_live &&
                    now - last_draw >= (slow ? 250u : 100u)) ||
                   (ui.page == PG_HOME && !ui.map_view && !map &&
                    (ui.perf_mode == 2u || ui.perf_mode == 3u) && S.transport &&
                    now - last_draw >= (slow ? 250u : 100u)) ||
                   (ui.page == PG_HOME && ui.map_view && now - last_draw >= (slow ? 250u : 100u)) ||
                   (ui.page == PG_HOME && !ui.map_view && !map && S.transport && now - last_draw >= (slow ? 250u : 100u)) ||
                   (song_editor_active && song_runtime_playback && S.transport &&
                    !song_director_settings_active && !song_editor_structural_mode &&
                    now - last_draw >= (slow ? 250u : 100u)) ||
                   (ui.page == PG_SEQ && ui.sub[PG_SEQ] == 0 && S.transport && now - last_draw >= (slow ? 250u : 100u)) ||
                   (hot && now - last_draw >= 100u)) {
            int home_partial;
            last_draw = now;
            home_partial = ui.page == PG_HOME && !ui.map_view && !map &&
                           !perf_map_shown() && !song_editor_active && !hot && !slow;
            if (home_partial && now - last_full < 1000u && draw_home_anim()) {
                /* Only the animated graph/sequence and performance chips were blitted. */
            } else {
                if (lfo_overlay_shown() ||
                    (ui.page == PG_HOME && ui.map_view && !perf_map_shown()))
                    draw();
                else
                    draw_main();
                last_full = now;
            }
        }
    }
    lights();
}

/* fm1-base USB backup hooks. The backup contains all 64 shared MATHS slot objects. */
int app_backup_playing(void)
{
    return S.transport != 0 || pbuf_busy != 0 ||
           !song_runtime_gesture_pool_all_idle() ||
           song_scheduler_pool_pending_count(&song_runtime_scheduler_pool);
}

void app_backup_flush(void)
{
    /* Storage writes are synchronous; this backup contains the 64 slots, not settings. */
}

void app_backup_hold(int on)
{
    /* All persistent app writes, including future Song Project writes, must honour this hold. */
    backup_hold = (uint8_t)(on != 0);
}

void app_backup_restored(void)
{
    uint32_t i;
    /* Rebuild the UI's 64-bit availability map from the restored flash objects. */
    patch_here = 0;
    for (i = 0; i < N_PATCH; i++) {
        uint32_t magic;
        if (plat_store_head(patch_obj((int)i), &magic, 4) == 4 && magic == PATCH_DISK_MAGIC)
            patch_here |= 1ull << i;
    }
    /* A restore may replace the selected project in-place; discard runtime identity. */
    (void)song_runtime_disarm();
    selected_project = -1; /* no project remains selected after a restore */
    selected_project_source_slot = 0xFFu;
    playback_mode = PLAY_MODE_PATCH;
    slot_inventory_rebuild();
    scene_cur = 0xFF;
    ui.redraw = 1;
}

#ifdef PLAT_HOST
#include <stdio.h>
static uint32_t dr_last;
static float g_kept[NUM_PARAMS];
/* (the tests'): this sound saved in an older layout of NP parameters in slot n: the parameters past NP dropped (and
   routes to them), with a route from LFO 1 to the Groove knob in its last matrix slot and, past FIRST, one from LFO 1
   to parameter FIRST (a withdrawn one) in its first, at that layout's numbering */
#define MAKE_OLD(FN, T, NP, MAGIC, FIRST) \
static int FN(int sl) \
{ \
    static T o; \
    int i, k; \
    fill_patch(&pbuf); \
    memset(&o, 0, sizeof o); \
    o.magic = MAGIC; o.nparams = (NP); o.nslots = MOD_SLOTS; o.seed = pbuf.seed; o.style = pbuf.style; \
    o.scene_set = pbuf.scene_set; \
    for (i = 0; i < (FIRST); i++) { \
        o.p[i] = pbuf.p[i]; \
        for (k = 0; k < KNOB_WP; k++) o.kpath[i][k] = pbuf.kpath[i][k]; \
        for (k = 0; k < NSCENE; k++) o.scene[k][i] = pbuf.scene[k][i]; \
    } \
    memcpy(o.slot, pbuf.slot, sizeof o.slot); \
    for (k = 0; k < MOD_SLOTS; k++) \
        if (o.slot[k].dst >= NUM_PARAMS) o.slot[k].dst = (uint8_t)(o.slot[k].dst - NUM_PARAMS + (NP)); \
        else if (o.slot[k].dst >= (FIRST)) o.slot[k].src = 0; \
    if ((FIRST) < (NP)) { o.slot[0].src = SRC_LFO1; o.slot[0].dst = (uint8_t)(FIRST); o.slot[0].depth = .5f; } \
    o.slot[MOD_SLOTS - 1].src = SRC_LFO1; o.slot[MOD_SLOTS - 1].dst = (uint8_t)((NP) + 1); o.slot[MOD_SLOTS - 1].depth = .5f; \
    memcpy(o.macro, pbuf.macro, sizeof o.macro); memcpy(o.locked, pbuf.locked, sizeof o.locked); \
    memcpy(o.scene_macro, pbuf.scene_macro, sizeof o.scene_macro); \
    if (backup_hold || plat_store_save(patch_obj(sl), &o, sizeof o) != 0) return 0; \
    patch_here |= 1ull << sl; \
    slot_inventory_set(sl, SLOT_PATCH); \
    return 1; \
}
MAKE_OLD(make_old9, patch9_t, NUM_PARAMS_9, PATCH_MAGIC_9, NUM_PARAMS_9)
MAKE_OLD(make_oldA, patchA_t, NUM_PARAMS_A, PATCH_MAGIC_A, NUM_PARAMS_A)
MAKE_OLD(make_oldB, patchB_t, NUM_PARAMS_B, PATCH_MAGIC_B, NUM_PARAMS_A)
MAKE_OLD(make_oldC, patchC_t, NUM_PARAMS_C, PATCH_MAGIC_C, NUM_PARAMS_C)
MAKE_OLD(make_oldD, patchD_t, NUM_PARAMS_D, PATCH_MAGIC_D, NUM_PARAMS_D)
MAKE_OLD(make_oldE, patchE_t, NUM_PARAMS_E, PATCH_MAGIC_E, NUM_PARAMS_E)
MAKE_OLD(make_oldF, patchF_t, NUM_PARAMS_F, PATCH_MAGIC_F, NUM_PARAMS_F)
#undef MAKE_OLD
int app_expect(const char *what, int *got)
{
    if (!strcmp(what, "page"))
        *got = ui.page;
    else if (!strcmp(what, "sub"))
        *got = ui.sub[ui.page];
    else if (!strcmp(what, "transport"))
        *got = S.transport;
    else if (!strcmp(what, "mo_ons"))               /* MIDI out (1.0.6): note-ons and note-offs sent, notes out now */
        *got = (int)mo.ons;
    else if (!strcmp(what, "mo_offs"))
        *got = (int)mo.offs;
    else if (!strcmp(what, "mo_open")) {
        int i, c = 0;
        for (i = 0; i < MO_V; i++)
            c += mo_v[i].used && mo_v[i].dests;
        *got = c;
    } else if (!strcmp(what, "mo_ons_min"))         /* (at least so many note-ons: 4 when so) */
        *got = (int)mo.ons >= 4 ? 4 : (int)mo.ons;
    else if (!strcmp(what, "mo_open_max")) {         /* (notes out but the drums') */
        int i, c = 0;
        for (i = 0; i < MO_V; i++)
            c += mo_v[i].used && mo_v[i].dests && mo_v[i].src != MS_DRUM;
        *got = c;
    } else if (!strcmp(what, "mo_up_usb"))
        *got = mo.up[0];
    else if (!strcmp(what, "mo_up_ble"))
        *got = mo.up[1];
    else if (!strcmp(what, "mo_notes"))
        *got = set.midi_out;
    else if (!strcmp(what, "mo_ccs"))               /* knob CCs sent */
        *got = (int)mo.ccs;
    else if (!strcmp(what, "mo_clk_run"))           /* the clock runs to USB */
        *got = mo.clk_run[0];
    else if (!strcmp(what, "mo_mpe"))
        *got = set.mo_mpe;
    else if (!strcmp(what, "mo_panic"))
        { mo_panic(); *got = 1; }
    else if (!strcmp(what, "mo_chans_ok")) {        /* MPE: every note out on its own member channel (2..15) */
        int i, j, ok = 1;
        for (i = 0; i < MO_V; i++)
            if (mo_v[i].used && mo_v[i].dests && mo_v[i].src != MS_DRUM) {
                if (set.mo_mpe && (mo_v[i].ch < 1 || mo_v[i].ch > 14))
                    ok = 0;
                for (j = i + 1; j < MO_V; j++)
                    if (set.mo_mpe && mo_v[j].used && mo_v[j].dests && mo_v[j].ch == mo_v[i].ch)
                        ok = 0;
            }
        *got = ok;
    }
    else if (!strcmp(what, "nodes"))
        *got = S.eng.n_nodes;
#ifdef PLAT_HOST
    else if (!strcmp(what, "midi_owners") || !strcmp(what, "midi_owners_usb") ||
             !strcmp(what, "midi_owners_trs")) {
        int p, c, n, count = 0;
        for (p = 0; p < (int)MIDI_IN_SOURCES; p++)
            for (c = 0; c < 16; c++)
                for (n = 0; n < 128; n++)
                    if (midi_node[p][c][n] &&
                        (!strcmp(what, "midi_owners") ||
                         (!strcmp(what, "midi_owners_usb") && p == 0) ||
                         (!strcmp(what, "midi_owners_trs") && p == 1)))
                        count++;
        *got = count;
    } else if (!strcmp(what, "midi_nodes_held")) {
        int n, count = 0;
        for (n = 0; n < MAX_NODES; n++)
            count += midi_node_refs[n] != 0;
        *got = count;
    }
#endif
    else if (!strncmp(what, "keep_", 5))            /* (the tests') remember a parameter's value now */
        { g_kept[atoi(what + 5) % NUM_PARAMS] = S.base[atoi(what + 5) % NUM_PARAMS]; *got = 1; }
    else if (!strncmp(what, "same_", 5))            /* ... and whether it is that again (within a glide's end) */
        { int id = atoi(what + 5) % NUM_PARAMS; float d = S.base[id] - g_kept[id]; *got = d < .01f && d > -.01f; }
    else if (!strncmp(what, "onknob_", 7))          /* a parameter is on a performance knob's path */
        { int id = atoi(what + 7) % NUM_PARAMS, k, on = 0; for (k = 0; k < KNOB_WP; k++) on |= S.kpath[id][k] != 0; *got = on; }
    else if (!strcmp(what, "seed"))
        *got = (int)S.seed;
    else if (!strcmp(what, "style"))
        *got = S.style;
    else if (!strcmp(what, "builds"))
        *got = (int)builds;
    else if (!strcmp(what, "patches"))               /* the active bank's slots (bit = key) */
        *got = (int)(patch_here >> (bank * 16) & 0xFFFFu);
    else if (!strncmp(what, "pat", 3) && what[3] >= '0' && what[3] <= '3' && !what[4])   /* a drum's pattern (0 linear) */
        *got = pint(&S, P_D1_PAT + (what[3] - '0'));
    else if (!strncmp(what, "mute", 4) && what[4] >= '0' && what[4] <= '3' && !what[5])
        *got = pint(&S, P_D1_MUTE + (what[4] - '0'));
    else if (!strcmp(what, "cpu2_used"))             /* layer 2 on the second core (where there is one) */
        *got = S.par_on == plat_cpu2_on();
    else if (!strcmp(what, "kick_pat_on"))
        *got = pint(&S, P_D1_PAT) > 0;
    else if (!strncmp(what, "makeB_", 6)) {          /* (a test's): this sound saved as a withdrawn build's MNPB patch in
                                                        slot n, a route to its first drum-hit parameter in slot 0, one from
                                                        LFO 1 to the Groove knob in the last (at MNPB's numbering) */
        *got = make_oldB(atoi(what + 6));
    } else if (!strcmp(what, "first_route"))       /* the first matrix slot's source (0: cleared) */
        *got = S.slot[0].src;
    else if (!strcmp(what, "bal1"))                  /* layer 1's Balance, 0 (dark) .. 100 (bright) */
        *got = (int)(S.base[P_G1_BAL] * 100.0f + 0.5f);
    else if (!strcmp(what, "drnotes"))              /* (1.0.6) the drums' notes: 0 Follow, 1 Fixed */
        *got = (int)(S.target[P_DR_NOTES] * 100.0f + .5f);
    else if (!strncmp(what, "drhz_", 5)) {           /* drum n's last note, Hz */
        int d = atoi(what + 5) & 3; const DrumV *v = &S.dr.v[d];
        *got = v->node >= 0 ? (int)(S.eng.node[v->node].freq * fm_exp2f((float)(pint(&S, v->layer ? P_V2_REG : P_V1_REG) - 1)) + .5f) : -1;
    } else if (!strcmp(what, "dry"))                  /* (1.0.6) the patch is Dry */
        *got = pint(&S, P_DRY);
    else if (!strcmp(what, "fxw"))                  /* the effects' share now, % */
        *got = (int)(S.fx.fxw * 100.f + .5f);
    else if (!strncmp(what, "knobdry_", 8))          /* the knob a parameter rides on a Dry patch */
        *got = knob_of_dry(atoi(what + 8), 1);
    else if (!strcmp(what, "keys_pull"))
        *got = pint(&S, P_KEY_PULL);
    else if (!strcmp(what, "swlev"))
        *got = pint(&S, P_RH_SWLEV);
    else if (!strncmp(what, "make9_", 6))           /* (a test's): this sound saved as a 1.0.4 patch (MNP9) in slot n, */
        *got = make_old9(atoi(what + 6));            /* with a route from LFO 1 to the Groove knob in its last matrix slot */
    else if (!strncmp(what, "makeA_", 6))           /* the same as an earlier 1.0.5 test build's (MNPA) */
        *got = make_oldA(atoi(what + 6));
    else if (!strncmp(what, "makeC_", 6))           /* and a later one's (MNPC) */
        *got = make_oldC(atoi(what + 6));
    else if (!strncmp(what, "makeD_", 6))           /* and the one before the undertones (MNPD) */
        *got = make_oldD(atoi(what + 6));
    else if (!strncmp(what, "makeF_", 6))           /* and 1.0.5's (MNPF) */
        *got = make_oldF(atoi(what + 6));
    else if (!strncmp(what, "makeE_", 6))           /* and the one before Balance (MNPE) */
        *got = make_oldE(atoi(what + 6));
    else if (!strncmp(what, "pmask_", 6))           /* layer 1's Clarity mask on note n */
        *got = S.layer[0].pmask[atoi(what + 6)];
    else if (!strcmp(what, "nodes"))                 /* how many notes */
        *got = S.eng.n_nodes;
    else if (!strcmp(what, "hitcolour"))             /* the hits' colour at its defaults (odd/even in the middle, no pluck) */
    {
        int d, ok = 1;
        for (d = 0; d < NUM_DRUMS; d++)
            if (S.base[P_D1_OE + d] < .49f || S.base[P_D1_OE + d] > .51f || S.base[P_D1_HPLUCK + d] > .005f) ok = 0;
        *got = ok;
    } else if (!strncmp(what, "dstname_", 8)) {     /* a matrix destination's name starts with a drum's (1) or "?" (0) */
        char nb[40];
        mx_dst_name(atoi(what + 8), nb, sizeof nb);
        *got = nb[0] != '?' && nb[0] != '-';
    } else if (!strncmp(what, "knobof_", 7))         /* the performance knob a parameter is on (-1 none) */
        *got = knob_of(atoi(what + 7));
    else if (!strcmp(what, "colour"))                /* the voices' colour at its defaults (odd/even in the middle, no pluck) */
        *got = S.base[P_V1_ODDEVEN] > .49f && S.base[P_V1_ODDEVEN] < .51f && S.base[P_V2_ODDEVEN] > .49f && S.base[P_V2_ODDEVEN] < .51f
               && S.base[P_V1_PLUCK] < .005f && S.base[P_V2_PLUCK] < .005f;
    else if (!strcmp(what, "last_route"))           /* the last matrix slot's destination */
        *got = S.slot[MOD_SLOTS - 1].src ? S.slot[MOD_SLOTS - 1].dst : -1;
    else if (!strcmp(what, "patches_all"))           /* how many of the 64 hold a patch */
        *got = __builtin_popcountll(patch_here);
    else if (!strncmp(what, "slot_type_", 10)) { /* host diagnostics: 0 empty, 1 patch, 2 project, 3 invalid */
        int slot = atoi(what + 10);
        *got = (slot >= 0 && slot < (int)N_PATCH) ? slot_inventory_get(slot) : -1;
    }
    else if (!strcmp(what, "bank"))
        *got = bank;
    else if (!strcmp(what, "cap_pad"))
        *got = S.cap_pad_voices;
    else if (!strcmp(what, "cap_uni"))
        *got = 64;
    else if (!strcmp(what, "ws_os"))
        *got = 0;
    else if (!strcmp(what, "cap_harm"))
        *got = S.cap_harm;
    else if (!strcmp(what, "cap_nodes"))
        *got = S.cap_nodes;
    else if (!strcmp(what, "locked_fx"))
        *got = S.locked[SEC_FX];
    else if (!strcmp(what, "octs"))
        *got = pint(&S, P_OCTAVES) + 1;
    else if (!strcmp(what, "vel"))
        *got = set.vel;
    else if (!strcmp(what, "theme"))
        *got = set.color1;
    else if (!strcmp(what, "dirty"))
        *got = set_dirty;
    else if (!strcmp(what, "build_req"))
        *got = S.build_req;
    else if (!strcmp(what, "scenes"))
        *got = scene_set;
    else if (!strcmp(what, "scene"))
        *got = scene_cur == 0xFF ? -1 : scene_cur;
    else if (!strcmp(what, "freeze"))
        *got = S.ival[P_RV_FREEZE];
    else if (!strcmp(what, "latch"))
        *got = ui.latch;
    else if (!strcmp(what, "mute_bank"))
        *got = S.lay_t[0] == 0.0f;
    else if (!strcmp(what, "mute_seq"))
        *got = S.mute_seq;
    else if (!strcmp(what, "gen1"))
        *got = (int)(S.target[P_G1_FUNC] * (float)NUM_GENS);
    else if (!strcmp(what, "gen2"))
        *got = (int)(S.target[P_G2_FUNC] * (float)NUM_GENS);
    else if (!strcmp(what, "drums_on"))
        *got = pint(&S, P_DR_ON);
    else if (!strcmp(what, "drum_hits"))            /* the drums hit since the last ask: 1 if any */
        { *got = S.dr.hits != dr_last; dr_last = S.dr.hits; }
    else if (!strcmp(what, "drum_clear"))           /* forget the hits so far (always 0) */
        { *got = 0; dr_last = S.dr.hits; }
    else if (!strcmp(what, "drum_layer"))
        *got = pint(&S, P_DR_LAYER);
    else if (!strcmp(what, "drum_shape"))
        *got = pint(&S, P_DR_SHAPE);
    else if (!strcmp(what, "keys_drums"))
        *got = S.keys_to == 3;
    else if (!strcmp(what, "env2"))
        *got = (int)(S.target[P_G2_ENV] * (float)NUM_ENVS);
    else if (!strcmp(what, "route2"))
        *got = (int)(S.target[P_G2_ROUTE] * (float)NUM_ROUTES);
    else if (!strcmp(what, "modulator"))           /* the layer that modulates (1, 2), or 0 */
        *got = gen_modulator(&S) + 1;
    else if (!strcmp(what, "rh_engine"))
        *got = pint(&S, P_RH_ENGINE);
    else if (!strcmp(what, "rh_events"))             /* the stream made events since the last ask: 1 if any */
        { static uint32_t last; *got = S.meter.nev != last; last = S.meter.nev; }
    else if (!strcmp(what, "knob_params"))           /* parameters riding the four knobs' paths */
        { int i, c = 0; for (i = 0; i < NUM_PARAMS; i++) if (S.kpath[i][0] || S.kpath[i][3]) c++; *got = c; }
    else if (!strcmp(what, "oscillators"))           /* oscillators layer 1 rendered in its last block */
        *got = S.layer[0].n_osc;
    else if (!strcmp(what, "scales"))
        *got = scale_count();
    else if (!strcmp(what, "keys_to"))
        *got = S.keys_to;
    else if (!strcmp(what, "root"))                  /* the ding's MIDI note */
        *got = (int)(real_of(P_ROOT, S.target[P_ROOT]) + 0.5f);
    else if (!strcmp(what, "hexany")) {               /* 1: the scale is the 1-3-5-9 hexany, unrotated */
        scale_get(pint(&S, P_SCALE), &scale_tmp);
        *got = name_is(scale_tmp.name, "Hexany 1-3-5-9") && pint(&S, P_ROTATE) == 0;
    } else if (!strcmp(what, "battery"))
        *got = plat_battery();
    else if (!strcmp(what, "dump_params")) {        /* (docs) every page's rows: name, range, defaults, choices -> params.tsv */
        FILE *f = fopen("params.tsv", "w");
        int pg, sb, r, k;
        char nm[48], v0[48], v1[48], vd[48];
        for (pg = 1; f && pg < NPG; pg++)
            for (sb = 0; sb < PAGES[pg].nsub; sb++)
                for (r = 0; r < 4; r++) {
                    int id = PAGES[pg].sub[sb].it[r];
                    if (id < 0 || id >= NUM_PARAMS) {
                        if (id >= 0) { item_name(id, nm, sizeof nm); fprintf(f, "%s\t%s\t%d\tV\t%s\n", PAGES[pg].name, PAGES[pg].sub[sb].name, r + 1, nm); }
                        continue;
                    }
                    const ParamMeta *m = &g_param_meta[id];
                    param_name(id, nm, sizeof nm);
                    value_text(id, 0.0f, v0, sizeof v0);
                    value_text(id, 1.0f, v1, sizeof v1);
                    value_text(id, m->def, vd, sizeof vd);
                    fprintf(f, "%s\t%s\t%d\t%d\t%s\t%s\t%s\t%s\t%s\tmod=%d", PAGES[pg].name, PAGES[pg].sub[sb].name, r + 1, id,
                            nm, m->name, v0, vd, v1, m->moddable);
                    if (m->curve == CURVE_DISC && (int)m->hi <= 40)
                        for (k = 0; k < (int)m->hi; k++) { value_text(id, ((float)k + 0.5f) / m->hi, v0, sizeof v0); fprintf(f, "\t[%s]", v0); }
                    fprintf(f, "\n");
                }
        if (f) fclose(f);
        *got = 1;
    }
#if !(FM1B_BT_AUDIO && !defined(PLAT_HOST))
    else if (!strcmp(what, "bt_pages"))              /* (the simulator's stand-in) the pages started: one a connect */
        *got = sim.pages;
#endif
    else if (!strcmp(what, "bt_sel"))
        *got = ui.bt_sel;
    else if (!strcmp(what, "mx_route"))              /* the matrix page: the route shown (1..24), its source, destination, depth % */
        *got = ui.mx_sel + 1;
    else if (!strcmp(what, "mx_src"))
        *got = S.slot[ui.mx_sel].src;
    else if (!strcmp(what, "mx_dst"))
        *got = S.slot[ui.mx_sel].dst;
    else if (!strcmp(what, "mx_depth"))
        *got = (int)(S.slot[ui.mx_sel].depth * 100.0f + (S.slot[ui.mx_sel].depth < 0.0f ? -0.5f : 0.5f));
    else if (!strncmp(what, "knob_moved", 10))      /* how far the matrix moves a knob from the hand (x 1000) */
        { float v = S.kmod[(what[10] - '0') & 3] - S.macro[(what[10] - '0') & 3]; *got = (int)((v < 0.0f ? -v : v) * 1000.0f); }
    else if (!strcmp(what, "rises"))                /* the generators made rises since the last ask: 1 if any */
        { static uint32_t last; *got = S.n_rises != last; last = S.n_rises; }
    else if (!strcmp(what, "clips"))                /* samples the safety clip touched so far */
        *got = (int)S.fx.clips;
    else if (!strcmp(what, "tempo"))
        *got = (int)(real_of(P_TEMPO, S.target[P_TEMPO]) + 0.5f);
    else if (!strcmp(what, "rolls"))
        *got = (int)rolls;
    else if (!strcmp(what, "changed_scale") || !strcmp(what, "changed_sound") || !strcmp(what, "changed_motion") ||
             !strcmp(what, "changed_knobs")) {         /* 1 if that group changed since the last ask of the same */
        static uint32_t last[4];
        uint32_t h = 2166136261u; int g, i, k;
        g = what[8] == 's' && what[9] == 'c' ? 0 : what[8] == 's' ? 1 : what[8] == 'm' ? 2 : 3;
        if (g == 0) { for (i = 0; i < NUM_PARAMS; i++) if (g_param_meta[i].section == SEC_SCALE) h = (h ^ (uint32_t)(S.target[i] * 1e6f)) * 16777619u; }
        else if (g == 1) { for (i = 0; i < NUM_PARAMS; i++) if (ROLL_SOUND >> g_param_meta[i].section & 1u) h = (h ^ (uint32_t)(S.target[i] * 1e6f)) * 16777619u; }
        else if (g == 2) { for (i = 0; i < NUM_PARAMS; i++) if (ROLL_MOTION >> g_param_meta[i].section & 1u) h = (h ^ (uint32_t)(S.target[i] * 1e6f)) * 16777619u;
                           for (k = 0; k < MOD_SLOTS; k++) h = (h ^ (uint32_t)(S.slot[k].dst * 977 + S.slot[k].src)) * 16777619u; }
        else for (i = 0; i < NUM_PARAMS; i++) for (k = 0; k < KNOB_WP; k++) h = (h ^ (uint32_t)(uint8_t)S.kpath[i][k]) * 16777619u;
        *got = h != last[g]; last[g] = h;
    }
    else if (!strcmp(what, "bt"))
        *got = bta_state();
    else if (!strncmp(what, "param", 5))
        *got = (int)(S.target[atoi(what + 5) % NUM_PARAMS] * 1000.0f + 0.5f);
    else
        return 0;
    return 1;
}
#endif
