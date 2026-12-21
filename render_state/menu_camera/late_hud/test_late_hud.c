#if defined(__linux__) && !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE
#endif

#include "late_hud.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#if defined(__linux__)
#include <sys/mman.h>
#endif

enum { SNAPSHOT, GET_LAYER, SET_LAYER, CHAIN, BEGIN, REG, END };
typedef struct { int kind; uint64_t a, b; } Event;
typedef struct { uint32_t actor, ready; uint64_t generation; HudVitals vitals; } Bank;

static uint32_t (*dc_words)[0x70 / 4];
static uint32_t render_state[0x150 / 4];
static Event events[40];
static size_t event_count;
static int layer, builder_open, dc_dirty;
static LateHudState hud;
static LateHudFrame current;
static McdState decision;
static McdEvidence evidence;
static unsigned verified_bank_mask;
static Bank banks[2];

static int map_test_dcs(void) {
#if defined(__linux__) && (defined(MAP_32BIT) || UINTPTR_MAX <= UINT32_MAX)
    const size_t bytes = 2 * sizeof *dc_words;
    int flags = MAP_PRIVATE | MAP_ANONYMOUS;
#ifdef MAP_32BIT
    flags |= MAP_32BIT;
#endif
    /* Use a new mapping; never try to place it over an existing mapping. */
    void *storage = mmap(NULL, bytes, PROT_READ | PROT_WRITE, flags, -1, 0);
    if (storage == MAP_FAILED) {
        perror("test DC mmap");
        return 1;
    }
    if ((uintptr_t)storage > UINT32_MAX - (bytes - 1u)) {
        if (munmap(storage, bytes) != 0) {
            perror("test DC munmap");
            return 1;
        }
        fputs("unsupported test host: DC mapping is outside the 32-bit address range\n", stderr);
        return 77;
    }
    dc_words = storage;
    return 0;
#else
    fputs("unsupported test host: requires 32-bit Linux or Linux with MAP_32BIT\n", stderr);
    return 77;
#endif
}

static uint32_t dc_address(uint32_t view) {
    uintptr_t address = (uintptr_t)dc_words[view];
    assert(address <= UINT32_MAX);
    return (uint32_t)address;
}

static void record(int kind, uint64_t a, uint64_t b) {
    assert(event_count < sizeof events / sizeof events[0]);
    events[event_count++] = (Event){kind, a, b};
}
static int snapshot(uint32_t actor, HudVitals *out) {
    const Bank *bank = &banks[render_state[0x14c / 4]];
    assert(!builder_open);
    record(SNAPSHOT, actor, 0);
    if (actor != bank->actor || bank->ready != 1u ||
        bank->generation != current.identity_gen) return 0;
    *out = bank->vitals;
    return 1;
}
static int get_layer(void) {
    assert(!builder_open);
    record(GET_LAYER, 0, 0);
    return layer;
}
static void set_layer(int value) {
    assert(!builder_open && !dc_dirty);
    record(SET_LAYER, (uint64_t)value, 0);
    layer = value;
}
static void chain(uint32_t dc) {
    assert(!builder_open && layer == 31);
    record(CHAIN, dc, 0);
    dc_dirty = 0;
}
static void begin(void) {
    assert(!builder_open && !dc_dirty && layer == 31);
    record(BEGIN, 0, 0);
    builder_open = 1;
}
static void reg(uint64_t id, uint64_t value) {
    assert(builder_open && layer == 31);
    record(REG, id, value);
    dc_dirty = 1;
}
static void end(void) {
    assert(builder_open);
    record(END, 0, 0);
    builder_open = 0;
}
static const HudCallbacks callbacks = {snapshot, get_layer, set_layer, chain, begin, reg, end};

static int read_evidence(void *user, uint32_t camera, McdEvidence *out) {
    (void)user;
    assert(camera == evidence.attested_camera);
    ++evidence.evidence_seq;
    *out = evidence;
    for (unsigned bank = 0; bank < 2; ++bank) {
        if (verified_bank_mask & (1u << bank))
            out->fullscreen_bank_seq[bank] = out->evidence_seq;
    }
    return 1;
}
static int unexpected_drain(void *user) {
    (void)user;
    assert(0);
    return -1;
}
static int unexpected_restore(void *user, uint32_t fenced) {
    (void)user;
    (void)fenced;
    assert(0);
    return -1;
}
static const McdCallbacks camera_callbacks = {
    NULL, read_evidence, unexpected_drain, unexpected_restore
};

static void setup(void) {
    const McdBounds bounds = {0x1000, 0xf000, 16, 64, 16, 96, 1};
    const McdPolicy policy = {
        .expected_camera_type = 17, .expected_target_group = 0x2000,
        .gameplay_owner_mode = 1, .gameplay_camera_state = 1,
        .min_gameplay_cam_mode = 1, .max_gameplay_cam_mode = 6,
        .fixed_point_cam_mode = 7, .cutout_cam_mode = 6, .cutout_active_value = 1
    };
    assert(mcd_init(&decision, &bounds, &policy) == MCD_OK);
    memset(&hud, 0, sizeof hud);
    memset(render_state, 0, sizeof render_state);
    render_state[0x14 / 4] = 640;
    render_state[0x18 / 4] = 448;
    render_state[0xe0 / 4] = 1;
    banks[0] = (Bank){0x9000, 1, 4, {50, 100, 25, 100}};
    banks[1] = (Bank){0xa000, 1, 4, {25, 100, 75, 100}};
    render_state[0x140 / 4] = banks[0].actor;
    render_state[0x144 / 4] = banks[1].actor;
    dc_words[0][0x60 / 4] = 0x7020;
    dc_words[0][0x64 / 4] = 0x6120;
    dc_words[1][0x60 / 4] = 0x6030;
    dc_words[1][0x64 / 4] = 0x5230;
    current = (LateHudFrame){1, 4, 1};
    verified_bank_mask = 0;
    evidence = (McdEvidence){
        .flags = MCD_EV_FRAME_VALID | MCD_EV_LIFECYCLE_VALID | MCD_EV_PAUSE_VALID |
                 MCD_EV_MANAGER_VALID | MCD_EV_OWNER_VALID | MCD_EV_CAMERA_ID_VALID |
                 MCD_EV_INIT_CAM_VALID | MCD_EV_RENDER_STATE_OK | MCD_EV_IDENTITY_VALID,
        .active_view_outside = 1, .attested_camera = 0x3000, .camera_alive = 1,
        .camera_type = 17, .camera_raw = 0x4000, .owner_ptr = 0x5000,
        .authoritative_camera = 0x3000, .initial_main_camera = 0x3000,
        .owner_mode = 1, .owner_target_group = 0x2000, .camera_state = 1, .camera_mode = 1
    };
    event_count = 0;
    layer = 7;
    builder_open = dc_dirty = 0;
}

static LateHudView select_view(uint32_t view) {
    render_state[0x14c / 4] = view;
    render_state[0xe4 / 4] = dc_address(view);
    return (LateHudView){current.frame_id, current.identity_gen, render_state,
                        sizeof render_state, view, banks[view].actor, dc_address(view), 1,
                        LATE_HUD_ORIGIN_LOCAL};
}
static void prepare(void) {
    evidence.frame_id = current.frame_id;
    evidence.identity_gen = current.identity_gen;
    evidence.lifecycle_published = current.lifecycle_published;
    assert(mcd_prepare_render(&decision, current.frame_id, evidence.attested_camera,
                              &camera_callbacks) == MCD_OK);
}
static void consume(McdRenderAction expected) {
    McdRenderAction action = MCD_RENDER_REJECT;
    assert(mcd_consume_render(&decision, current.frame_id, evidence.attested_camera,
                              current.lifecycle_published, current.identity_gen, &action) == MCD_OK);
    assert(action == expected);
}
static int draw(const LateHudView *view) {
    return late_hud_draw(&hud, &decision, &current, view, &callbacks);
}
static void expect_event(size_t *i, int kind, uint64_t a, uint64_t b) {
    assert(*i < event_count);
    Event event = events[(*i)++];
    assert(event.kind == kind && event.a == a && event.b == b);
}
static uint64_t xy(uint32_t view, uint32_t x, uint32_t y) {
    return ((uint64_t)(dc_words[view][0x64 / 4] + y * 16) << 16) |
        (dc_words[view][0x60 / 4] + x * 16);
}
static void expect_rect(size_t *i, uint32_t view, uint32_t x, uint32_t y,
                        uint32_t w, uint32_t h, uint64_t color) {
    expect_event(i, REG, 1, UINT64_C(0x3f80000000000000) | color);
    expect_event(i, REG, 5, xy(view, x, y));
    expect_event(i, REG, 5, xy(view, x + w, y + h));
}
static void expect_draw(uint32_t view, uint32_t y) {
    size_t i = 0;
    expect_event(&i, SNAPSHOT, banks[view].actor, 0);
    expect_event(&i, GET_LAYER, 0, 0);
    expect_event(&i, SET_LAYER, 31, 0);
    expect_event(&i, CHAIN, dc_address(view), 0);
    expect_event(&i, BEGIN, 0, 0);
    expect_event(&i, REG, 0x47, 0);
    expect_event(&i, REG, 0x1a, 1);
    expect_event(&i, REG, 0x46, 1);
    expect_event(&i, REG, 0x42, 0x44);
    expect_event(&i, REG, 0, 0x46);
    expect_rect(&i, view, 16, y, 120, 7, 0x40181818);
    expect_rect(&i, view, 16, y + 10, 120, 7, 0x40181818);
    expect_rect(&i, view, 16, y, view ? 30 : 60, 7, 0x8030cf40);
    expect_rect(&i, view, 16, y + 10, view ? 90 : 30, 7, 0x802090ff);
    expect_rect(&i, view, 7, y, 3, 17, 0x80ffffff);
    if (view) expect_rect(&i, view, 12, y, 2, 17, 0x80ffffff);
    expect_event(&i, END, 0, 0);
    expect_event(&i, CHAIN, dc_address(view), 0);
    expect_event(&i, SET_LAYER, 7, 0);
    assert(i == event_count && layer == 7 && !builder_open && !dc_dirty);
    event_count = 0;
}

static void fullscreen_regression(void) {
    setup();
    evidence.pause_flags = 1;
    verified_bank_mask = 3;
    prepare();
    consume(MCD_RENDER_FULLSCREEN_ORIGINAL);
    LateHudView view = select_view(0);
    assert(coop_draw_hud(&callbacks, render_state) == 1);
    assert(event_count == 28);
    expect_draw(0, 200);
    assert(draw(&view) == 0 && !event_count && !hud.attempted_views);
}

static void split_lifetime(void) {
    uint32_t saved[sizeof render_state / sizeof render_state[0]];
    setup();
    prepare();
    LateHudView p1 = select_view(0);
    assert(!draw(&p1) && !event_count); /* prepared, never consumed */
    consume(MCD_RENDER_SPLIT);
    LateHudView bad = p1;
    bad.finish_window_open = 0;
    assert(!draw(&bad) && !event_count); /* before finish or already draining */
    bad = p1;
    bad.actor = banks[1].actor;
    assert(!draw(&bad) && !event_count);
    bad = p1;
    bad.dc = dc_address(1);
    assert(!draw(&bad) && !event_count);
    bad = p1;
    bad.render_state_bytes = sizeof render_state - 1;
    assert(!draw(&bad) && !event_count && !hud.attempted_views);

    memcpy(saved, render_state, sizeof saved);
    assert(draw(&p1) == 1);
    expect_draw(0, 200);
    assert(!memcmp(saved, render_state, sizeof saved));
    assert(!draw(&p1) && !event_count);

    LateHudView p2 = select_view(1);
    const LateHudView old_p2 = p2;
    assert(!draw(&p1) && !event_count);
    memcpy(saved, render_state, sizeof saved);
    assert(draw(&p2) == 1);
    expect_draw(1, 200);
    assert(!memcmp(saved, render_state, sizeof saved));
    assert(!draw(&p2) && !event_count);
    assert(mcd_finish_render(&decision, 1, 4, 1) == MCD_OK);
    assert(mcd_query_effective_mode(&decision, 1, 1, 4) == MCD_MODE_SPLIT);
    LateHudState untapped = {0}; /* Isolate closure from duplicate prevention. */
    assert(!late_hud_draw(&untapped, &decision, &current, &p2, &callbacks) && !event_count);

    current.frame_id = 2;
    assert(!draw(&old_p2) && !event_count); /* current advanced, decision has not */
    prepare();
    consume(MCD_RENDER_SPLIT);
    assert(!draw(&old_p2) && !event_count);
    p2 = select_view(1);
    assert(draw(&p2) == 1);
    expect_draw(1, 200);
    assert(!draw(&old_p2) && hud.attempted_frame == 2 && hud.attempted_views == 2);
    p1 = select_view(0);
    assert(draw(&p1) == 1);
    expect_draw(0, 200);
}

static void expect_origin_rejected(const LateHudView *view) {
    const LateHudState before = hud;
    const uint32_t origin_word = render_state[0xe0 / 4];
    assert(event_count == 0 && draw(view) == 0 && event_count == 0);
    assert(hud.attempted_frame == before.attempted_frame &&
           hud.attempted_views == before.attempted_views);
    assert(render_state[0xe0 / 4] == origin_word);
}

static uint64_t first_bar_xy(void) {
    assert(event_count > 11 && events[11].kind == REG && events[11].a == 5);
    return events[11].b;
}

static void origin_pairing(void) {
    setup();
    prepare();
    consume(MCD_RENDER_SPLIT);
    LateHudView p2 = select_view(1);
    const uint32_t half_height = render_state[0x18 / 4] / 2;
    const uint32_t local_y = half_height - 24;
    const uint64_t local_xy = xy(1, 16, local_y);

    render_state[0xe0 / 4] = 0; /* Stale legacy flag, current local DC. */
    const uint64_t half_frame_offset = (uint64_t)half_height * 16 << 16;
    assert(coop_draw_hud(&callbacks, render_state) == 1);
    assert(first_bar_xy() == local_xy + half_frame_offset);
    expect_draw(1, local_y + half_height);
    expect_origin_rejected(&p2);

    render_state[0xe0 / 4] = 1;
    LateHudView unknown = p2;
    unknown.origin = LATE_HUD_ORIGIN_UNKNOWN;
    expect_origin_rejected(&unknown);
    assert(draw(&p2) == 1); /* Correct evidence can still draw this same frame. */
    assert(first_bar_xy() == local_xy);
    expect_draw(1, local_y);
    assert(mcd_finish_render(&decision, current.frame_id, current.identity_gen, 1) == MCD_OK);

    ++current.frame_id;
    prepare();
    consume(MCD_RENDER_SPLIT);
    /* Legacy coordinates include the lower half; shift the DC origin to match. */
    dc_words[1][0x64 / 4] -= half_height * 16;
    p2 = select_view(1);
    p2.origin = LATE_HUD_ORIGIN_LEGACY;
    assert(coop_draw_hud(&callbacks, render_state) == 1);
    assert(first_bar_xy() == local_xy - half_frame_offset);
    expect_draw(1, local_y);
    expect_origin_rejected(&p2); /* Inverse mismatch: local flag, legacy DC. */
    render_state[0xe0 / 4] = 0;
    assert(draw(&p2) == 1); /* Still eligible in the same frame. */
    assert(first_bar_xy() == local_xy);
    expect_draw(1, local_y + half_height);
}

static void invalidated_or_fullscreen(void) {
    setup();
    evidence.camera_mode = 6;
    evidence.cutout = 1;
    verified_bank_mask = 3;
    prepare();
    consume(MCD_RENDER_FULLSCREEN_ORIGINAL);
    LateHudView view = select_view(1);
    assert(!draw(&view) && !event_count);

    current.frame_id = 2;
    assert(mcd_note_render_skipped(&decision, 2) == MCD_OK);
    view = select_view(1);
    assert(!draw(&view) && !event_count);

    current.frame_id = 3;
    evidence.camera_mode = 1;
    evidence.cutout = 0;
    verified_bank_mask = 0;
    prepare();
    consume(MCD_RENDER_SPLIT);
    view = select_view(1);
    current.lifecycle_published = 0;
    assert(!draw(&view) && !event_count); /* published view words unchanged */
    current.lifecycle_published = 1;
    assert(mcd_invalidate_frame(&decision, 3, MCD_REASON_NATIVE_PAUSE) == MCD_OK);
    assert(!draw(&view) && !event_count && !hud.attempted_views);
}

static void replacement_and_bad_banks(void) {
    setup();
    prepare();
    consume(MCD_RENDER_SPLIT);
    const LateHudView old = select_view(1);
    ++current.identity_gen; /* Same addresses, different publication. */
    assert(!draw(&old) && !event_count);
    LateHudView view = select_view(1);
    assert(!draw(&view) && !event_count); /* Decision still holds old generation. */
    ++current.frame_id;
    prepare();
    consume(MCD_RENDER_SPLIT);
    assert(!draw(&old) && !event_count);
    view = select_view(1);
    assert(!draw(&view)); /* Old-generation bank returned no evidence. */
    assert(event_count == 1 && events[0].kind == SNAPSHOT);
    assert(!draw(&view) && event_count == 1);
    event_count = 0;
    banks[0].generation = current.identity_gen;
    view = select_view(0);
    assert(draw(&view) == 1);
    expect_draw(0, 200);

    ++current.frame_id;
    prepare();
    consume(MCD_RENDER_SPLIT);
    banks[1].generation = current.identity_gen;
    banks[1].ready = 0;
    view = select_view(1);
    assert(!draw(&view) && event_count == 1 && events[0].kind == SNAPSHOT);
    event_count = 0;
    banks[0].vitals.grip = NAN;
    view = select_view(0);
    assert(!draw(&view) && event_count == 1 && events[0].kind == SNAPSHOT);
    assert(layer == 7 && !builder_open && !dc_dirty);
}

int main(void) {
    const int status = map_test_dcs();
    if (status != 0) return status;
    fullscreen_regression();
    split_lifetime();
    origin_pairing();
    invalidated_or_fullscreen();
    replacement_and_bad_banks();
#if defined(__linux__)
    if (munmap(dc_words, 2 * sizeof *dc_words) != 0) {
        perror("test DC munmap");
        return 1;
    }
#endif
    return 0;
}
