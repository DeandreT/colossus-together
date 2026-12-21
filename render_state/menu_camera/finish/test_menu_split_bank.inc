/* Bank cases use the finish fixture's callbacks, image bindings and DC storage. */
#include "menu_split_bank.h"

enum { TARGET = 0x60000, FENCE_BASE = 100, READ = 110, WRITE };
static const uint32_t base_values[] = {11, 17, 23};
static const uint32_t result_values[][3] = {{29, 31, 37}, {41, 43, 47}};

typedef struct {
    EarlyFixture prior;
    rb_bank bank;
    rb_workspace workspace;
    uint32_t values[3];
    unsigned char base[sizeof base_values], p1[sizeof base_values];
    unsigned fences, deny_fence, lose_owner, partial_write, bindings;
    int (*forward_late)(void *, const LateHudFrame *, MchBuildMode);
    int (*forward_binding)(void *, const LateHudFrame *, MchBuildMode, MchSubmission *);
} SplitBankFixture;

static int live_range(void *user, const rb_range *range)
{
    SplitBankFixture *f = user;
    assert(range->size == 8 && range->owner_id == 1 && range->generation == 2);
    assert(range->address == TARGET || range->address == TARGET + 4u);
    return range->address == TARGET || f->lose_owner != 2;
}

static int bank_fence(void *user)
{
    SplitBankFixture *f = user;
    event(&f->prior.finish, FENCE_BASE + (int)++f->fences);
    return f->fences != f->deny_fence;
}

static int read_values(void *user, uint32_t address, unsigned char *buffer, uint32_t size)
{
    SplitBankFixture *f = user;
    assert(address == TARGET && size == sizeof f->values);
    event(&f->prior.finish, READ);
    memcpy(buffer, f->values, size);
    return 1;
}

static int write_values(void *user, uint32_t address, const unsigned char *buffer, uint32_t size)
{
    SplitBankFixture *f = user;
    assert(address == TARGET && size == sizeof f->values);
    event(&f->prior.finish, WRITE);
    if (f->partial_write && f->fences == 4) {
        memcpy(f->values, buffer, sizeof f->values[0]);
        return 0;
    }
    memcpy(f->values, buffer, size);
    return 1;
}

static int split_draw(void *user, const LateHudFrame *frame, uint32_t base_camera,
                      uint32_t view, LateHudView *out)
{
    SplitBankFixture *f = user;
    if (menu_split_bank_before_draw(&f->bank, view) != RB_OK) return 0;
    assert(memcmp(f->values, base_values, sizeof f->values) == 0);
    assert(frame->frame_id == f->prior.finish.evidence.frame_id);
    const int drawn = draw_view(user, frame, base_camera, view, out);
    if (drawn == 1) {
        memcpy(f->values, result_values[view], sizeof f->values);
        if (view == 0 && f->lose_owner == 1) f->lose_owner = 2;
    }
    return drawn;
}

static int split_late(void *user, const LateHudFrame *frame, MchBuildMode build)
{
    SplitBankFixture *f = user;
    if (menu_split_bank_before_late(&f->bank, build) != RB_OK) return 0;
    if (build == MCH_BUILD_SPLIT) {
        assert(f->bank.phase == RB_IDLE && f->bank.fault == RB_OK);
        assert(memcmp(f->values, result_values[0], sizeof f->values) == 0);
    }
    return f->forward_late(user, frame, build);
}

static int split_binding(void *user, const LateHudFrame *frame, MchBuildMode build,
                         MchSubmission *out)
{
    SplitBankFixture *f = user;
    ++f->bindings;
    return f->forward_binding(user, frame, build, out);
}

static void install_adapters(SplitBankFixture *f)
{
    MenuFinishCallbacks *calls = &f->prior.calls;
    const rb_config config = {
        .context = f, .alive = live_range, .fence = bank_fence,
        .read = read_values, .write = write_values,
        .base = f->base, .p1 = f->p1, .capacity = sizeof f->base, .max_bytes = sizeof f->base,
        .base_storage = {0x70000, sizeof f->base},
        .p1_storage = {0x71000, sizeof f->p1},
        .metadata_storage = {0x80000, 0x10000},
    };
    const rb_range ranges[] = {{TARGET + 4u, 8, 1, 2}, {TARGET, 8, 1, 2}};
    assert(rb_init(&f->bank, &f->workspace, &config, ranges, 2) == RB_OK);
    assert(f->bank.union_count == 1 && f->bank.bytes == sizeof f->values);
    memcpy(f->values, base_values, sizeof f->values);
    assert(calls->user == (void *)f);
    f->forward_late = calls->late_packets;
    f->forward_binding = calls->submission;
    calls->draw_view = split_draw;
    calls->late_packets = split_late;
    calls->submission = split_binding;
}

#define P1_ATTEMPT(hud_event) FENCE_BASE + 1, READ, DRAW_0, FINISH_0, hud_event, DRAIN_0
#define P2_DONE FENCE_BASE + 2, READ, FENCE_BASE + 3, WRITE, DRAW_1, FINISH_1, HUD_1, DRAIN_1
#define P1_RESTORED FENCE_BASE + 4, WRITE, FENCE_BASE + 5

static void ordinary_bank(void)
{
    SplitBankFixture f = {0};
    Fixture *s = &f.prior.finish;
    f.prior.calls = setup_copy(s);
    install_adapters(&f);
    next_surface = geometry(512, 448, 224, 280, 0);
    s->words[0x14 / 4] = 512;
    assert(run(s, &f.prior.calls, 1, 0) == MENU_FINISH_OK);
    TRACE(s, P1_ATTEMPT(HUD_0), P2_DONE, P1_RESTORED, LATE, SUBMIT);

    s->evidence.pause_flags = 1;
    s->verified_bank_mask = 3;
    next_surface = geometry(640, 448, 320, 390, 0);
    assert(run(s, &f.prior.calls, 2, 0) == MENU_FINISH_OK);
    TRACE(s, SHADOW_DRAIN, RESTORE, DRAW_FULL, LATE, OUTER, PROOF, COPY, SUBMIT);
    assert(route == COPY_ROUTE_SPLIT && s->submitted.build == MCH_BUILD_FULLSCREEN);
    assert(observed.view[0].source_page == 224 && observed.view[1].source_page == 280);
    assert(observed.view[1].width == 512);

    assert(run(s, &f.prior.calls, 3, 1) == MENU_FINISH_OK);
    TRACE(s, LATE, OUTER, PROOF, COPY, SUBMIT);
    assert(route == COPY_ROUTE_FULLSCREEN && s->submitted.build == MCH_BUILD_SKIPPED);
    assert(f.fences == 5 && f.bindings == 3);
    assert(memcmp(f.values, result_values[0], sizeof f.values) == 0);

    s->evidence.pause_flags = 0;
    s->fault = MISSING_BANK; /* ordinary vitals failure, not HUD binding refusal */
    memcpy(f.values, base_values, sizeof f.values); /* next post-maintenance base */
    assert(run(s, &f.prior.calls, 4, 0) == MENU_FINISH_OK);
    TRACE(s, FENCE_BASE + 6, READ, DRAW_0, FINISH_0, BANK_MISSING, DRAIN_0,
          FENCE_BASE + 7, READ, FENCE_BASE + 8, WRITE, DRAW_1, FINISH_1, HUD_1, DRAIN_1,
          FENCE_BASE + 9, WRITE, FENCE_BASE + 10, LATE, PROOF, COPY, SUBMIT);
    assert(route == COPY_ROUTE_FADE_ONLY && f.fences == 10 && f.bindings == 4);
}

static void early_bank(void)
{
    SplitBankFixture f = {0};
    Fixture *s = &f.prior.finish;
    seed_early(&f.prior, MCH_BUILD_SPLIT);
    install_adapters(&f);
    assert(run_early(&f.prior, 1, 0) == MENU_FINISH_OK);
    TRACE(s, EARLY_VERIFY, COPY, P1_ATTEMPT(HUD_0), P2_DONE, P1_RESTORED, LATE, SUBMIT);
    assert(s->submitted.frame_id == 2 && f.prior.copies == 1 && f.bindings == 1);
    for (unsigned i = 0; i < IMAGE_PAGES; ++i) {
        assert(f.prior.presented[i] == 1);
        assert(f.prior.pages[i] == (i < HALF_PAGES ? 2u : 1u));
    }
    refused_without_read(s, &f.prior.calls, 2);

    f = (SplitBankFixture){0};
    seed_early(&f.prior, MCH_BUILD_SPLIT);
    install_adapters(&f);
    f.deny_fence = 4;
    assert(run_early(&f.prior, 1, 0) == MENU_FINISH_BUILD_FAILED);
    TRACE(s, EARLY_VERIFY, COPY, P1_ATTEMPT(HUD_0), P2_DONE, FENCE_BASE + 4);
    assert(f.prior.copies == 1 && s->state.handoff.phase == MCH_EMPTY);
    assert(s->submitted.frame_id == 1 && f.bindings == 0);
    assert(f.bank.phase == RB_P2_BASE_RESTORED && f.bank.fault == RB_FENCE);
    assert(memcmp(f.values, result_values[1], sizeof f.values) == 0);
    assert(memcmp(f.p1, result_values[0], sizeof f.p1) == 0);
    expect_next_held(s, &f.prior.calls);
}

static void failed_bank(void)
{
    enum { UNINITIALIZED, NONIDLE, DEAD_RANGE, PARTIAL_WRITE, HUD_BINDING, CURRENT_LOST };
    for (int failure = UNINITIALIZED; failure <= CURRENT_LOST; ++failure) {
        SplitBankFixture f = {0};
        Fixture *s = &f.prior.finish;
        f.prior.calls = setup(s);
        install_adapters(&f);
        if (failure == UNINITIALIZED) f.bank = (rb_bank){0};
        if (failure == NONIDLE) {
            assert(rb_begin_frame(&f.bank) == RB_OK);
            TRACE(s, FENCE_BASE + 1, READ);
        }
        f.lose_owner = failure == DEAD_RANGE;
        f.partial_write = failure == PARTIAL_WRITE;
        if (failure == HUD_BINDING) s->fault = UNKNOWN_ORIGIN;
        if (failure == CURRENT_LOST) s->fault = LOST_IDENTITY;
        assert(run(s, &f.prior.calls, 1, 0) == MENU_FINISH_BUILD_FAILED);
        assert(f.bindings == 0 && s->state.handoff.phase == MCH_EMPTY);
        switch (failure) {
        case UNINITIALIZED:
        case NONIDLE:
            assert(s->used == 0 && f.fences == (unsigned)(failure == NONIDLE));
            assert(f.bank.fault == (failure == NONIDLE ? RB_ORDER : RB_ARGUMENT));
            assert(memcmp(f.values, base_values, sizeof f.values) == 0);
            break;
        case DEAD_RANGE:
            TRACE(s, P1_ATTEMPT(HUD_0), FENCE_BASE + 2);
            assert(f.bank.phase == RB_BASE_CAPTURED && f.bank.fault == RB_OWNER);
            assert(memcmp(f.values, result_values[0], sizeof f.values) == 0);
            break;
        case PARTIAL_WRITE:
            TRACE(s, P1_ATTEMPT(HUD_0), P2_DONE, FENCE_BASE + 4, WRITE);
            assert(f.bank.phase == RB_P2_BASE_RESTORED && f.bank.fault == RB_INDETERMINATE);
            assert(f.values[0] == result_values[0][0] && f.values[1] == result_values[1][1] &&
                   f.values[2] == result_values[1][2]);
            assert(memcmp(f.p1, result_values[0], sizeof f.p1) == 0);
            break;
        case HUD_BINDING:
        case CURRENT_LOST:
            if (failure == HUD_BINDING) TRACE(s, FENCE_BASE + 1, READ, DRAW_0, FINISH_0, DRAIN_0);
            else TRACE(s, FENCE_BASE + 1, READ, DRAW_0, FINISH_0);
            assert(f.bank.phase == RB_BASE_CAPTURED && f.bank.fault == RB_OK);
            assert(memcmp(f.values, result_values[0], sizeof f.values) == 0);
            break;
        }
        expect_next_held(s, &f.prior.calls);
    }
}

static void split_bank_cases(void)
{
    ordinary_bank();
    early_bank();
    failed_bank();
}
