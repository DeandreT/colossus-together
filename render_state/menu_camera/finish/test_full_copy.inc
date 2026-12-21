typedef struct {
    Fixture finish;
    MenuFinishSlots slots;
    CopyFullSurface full;
    CopySurface split;
    MchDisplayWindow window;
    CopyFullDestination authorized;
    CopyRoute copied;
    unsigned mismatch;
} FullCopyFixture;

typedef struct {
    unsigned char before[16];
    CopyFullPacket packet;
    unsigned char after[16];
} FullCopyCanary;

static CopyFullImage full_image(uint32_t page)
{
    return (CopyFullImage){COPY_FULL_FORMAT_CT32, page, 512, 448, 512};
}

static void assert_full_bytes(const FullCopyCanary *out)
{
    /* Independent sparse little-endian literal: DMA END, GIF tag, then
     * BITBLTBUF, TRXPOS, TRXREG and TRXDIR, for 224 -> 0 at 512x448. */
    static const unsigned char expected[96] = {
        [0] = 5, [3] = 0x70, [16] = 4, [17] = 0x80, [23] = 0x10, [24] = 0x0e,
        [33] = 0x1c, [34] = 8, [38] = 8, [40] = 0x50, [56] = 0x51,
        [65] = 2, [68] = 0xc0, [69] = 1, [72] = 0x52, [80] = 2, [88] = 0x53
    };
    assert(memcmp(out->packet.bytes, expected, sizeof expected) == 0);
    for (unsigned i = 0; i < 16; ++i) assert(out->before[i] == 0xa5 && out->after[i] == 0xa5);
}

static void reject_full_copy(const MchState *handoff, const MchSourceLease *lease,
                             const CopyFullSurface *surface, const MchDisplayWindow *window,
                             const CopyFullDestination *authorized)
{
    FullCopyCanary out, before;
    memset(&out, 0xa5, sizeof out);
    memcpy(&before, &out, sizeof before);
    assert(copy_full_packet_build(handoff, lease, surface, window, authorized, &out.packet) ==
           COPY_ROUTE_REJECTED);
    assert(memcmp(&out, &before, sizeof out) == 0);
}

static void full_copy_rejections(const FullCopyFixture *f, const MchSourceLease *lease)
{
    enum { NOT_ISSUED, LEASE, WRONG_FRAME, WRONG_IDENTITY, WRONG_SOURCE, WRONG_FORMAT,
           WRONG_MODE, UNKNOWN_BUILD, EXPIRED_TARGET, WRONG_WINDOW, WRONG_DESTINATION,
           SHORT_PITCH, PADDING, INVALID_SIZE, OUTSIDE_SOURCE, OUTSIDE_TARGET, OVERLAP };
    for (unsigned fault = NOT_ISSUED; fault <= OVERLAP; ++fault) {
        MchState state = f->finish.state.handoff;
        MchSourceLease retained = *lease;
        CopyFullSurface surface = f->full;
        CopyFullDestination authorized = f->authorized;
        switch (fault) {
        case NOT_ISSUED: state.phase = MCH_PENDING_COPY; break;
        case LEASE: ++retained.lease_id; break;
        case WRONG_FRAME: --surface.submitted.frame_id; break;
        case WRONG_IDENTITY: ++surface.submitted.identity_gen; break;
        case WRONG_SOURCE: ++surface.submitted.copy.source_generation; break;
        case WRONG_FORMAT: surface.source.format = COPY_FULL_FORMAT_UNKNOWN; break;
        case WRONG_MODE:
            state.record.copy.mode = retained.copy.mode = surface.submitted.copy.mode = (McdEffectiveMode)77;
            break;
        case UNKNOWN_BUILD: state.record.build = surface.submitted.build = MCH_BUILD_UNKNOWN; break;
        case EXPIRED_TARGET: --authorized.lease_id; break;
        case WRONG_WINDOW: ++authorized.window.incarnation; break;
        case WRONG_DESTINATION: ++authorized.image.page; break;
        case SHORT_PITCH: surface.source.pitch -= 64; break;
        case PADDING: surface.destination.pitch = authorized.image.pitch = 576; break;
        case INVALID_SIZE: surface.source.height = surface.destination.height = authorized.image.height = 447; break;
        case OUTSIDE_SOURCE: surface.source.page = 401; break;
        case OUTSIDE_TARGET: surface.destination.page = authorized.image.page = UINT32_MAX; break;
        case OVERLAP: surface.destination.page = authorized.image.page = 223; break;
        }
        reject_full_copy(&state, &retained, &surface, &f->window, &authorized);
    }
}

static void reject_checked_split(const MchState *handoff, const MchSourceLease *lease,
                                 const CopySurface *surface, const MchDisplayWindow *window,
                                 const CopyFullDestination *authorized)
{
    struct {
        unsigned char before[16];
        CopyPacket packet;
        unsigned char after[16];
    } out, untouched;
    MchState issued;
    memcpy(&issued, handoff, sizeof issued);
    memset(&out, 0xa5, sizeof out);
    memcpy(&untouched, &out, sizeof untouched);
    assert(copy_split_packet_build_checked(handoff, lease, surface, window, authorized,
                                           &out.packet) == COPY_ROUTE_REJECTED);
    assert(memcmp(&out, &untouched, sizeof out) == 0);
    assert(memcmp(handoff, &issued, sizeof issued) == 0);
}

static void checked_split_rejections(const FullCopyFixture *f, const MchSourceLease *lease,
                                     const MchDisplayWindow *window)
{
    const MchState *handoff = &f->finish.state.handoff;
    const CopyFullDestination *authorized = &f->authorized;
    reject_checked_split(handoff, lease, &f->split, NULL, authorized);
    reject_checked_split(handoff, lease, &f->split, window, NULL);
    assert(copy_split_packet_build_checked(handoff, lease, &f->split, window, authorized,
                                           NULL) == COPY_ROUTE_REJECTED);

    enum { BINDING, INCARNATION, WINDOW, NO_WINDOW, LEASE, SUBMISSION, FORMAT,
           PITCH, WIDTH, HEIGHT };
    for (unsigned fault = BINDING; fault <= HEIGHT; ++fault) {
        CopyFullDestination bad = *authorized;
        MchDisplayWindow current = *window;
        switch (fault) {
        case BINDING: ++bad.window.binding_id; break;
        case INCARNATION: ++bad.window.incarnation; break;
        case WINDOW: ++bad.window.window_id; break;
        case NO_WINDOW: bad.window.window_id = current.window_id = 0; break;
        case LEASE: ++bad.lease_id; break;
        case SUBMISSION: ++bad.submission_id; break;
        case FORMAT: bad.image.format = COPY_FULL_FORMAT_UNKNOWN; break;
        case PITCH: bad.image.pitch += 64; break;
        case WIDTH: bad.image.width -= 64; break;
        case HEIGHT: bad.image.height /= 2; break;
        }
        reject_checked_split(handoff, lease, &f->split, &current, &bad);
    }
}

static uint32_t format_prior_copy(FullCopyFixture *f, const MchSubmission *prior,
                                  const MchSourceLease *lease, const MchDisplayWindow *window)
{
    const MchState *handoff = &f->finish.state.handoff;
    CopyPacket split_packet, untouched;
    memset(&split_packet, 0xa5, sizeof split_packet);
    memcpy(&untouched, &split_packet, sizeof untouched);
    if (prior->build == MCH_BUILD_SPLIT) {
        f->copied = copy_packet_build(handoff, lease, &f->split, &split_packet);
        assert(f->copied == COPY_ROUTE_SPLIT);
        assert(split_packet.bytes[0] == 9 && split_packet.bytes[16] == 8 &&
               split_packet.bytes[88] == 0x53 && split_packet.bytes[152] == 0x53);
        if (f->mismatch) {
            /* The legacy layout is valid, but the live window authorizes page 112. */
            assert(f->split.destination_page == 0 && f->authorized.image.page == 112);
            reject_checked_split(handoff, lease, &f->split, window, &f->authorized);
            return 0;
        }
        CopyPacket checked;
        assert(copy_split_packet_build_checked(handoff, lease, &f->split, window,
                                               &f->authorized, &checked) == COPY_ROUTE_SPLIT);
        assert(memcmp(&checked, &split_packet, sizeof checked) == 0);
        checked_split_rejections(f, lease, window);
        const CopyFullSurface incompatible = {*prior, full_image(224), full_image(0)};
        reject_full_copy(handoff, lease, &incompatible, window, &f->authorized);
    } else {
        const CopyRoute expected = prior->build == MCH_BUILD_FULLSCREEN ? COPY_ROUTE_FULLSCREEN : COPY_ROUTE_FADE_ONLY;
        assert(copy_packet_build(handoff, lease, &f->split, &split_packet) == expected);
        assert(memcmp(&untouched, &split_packet, sizeof untouched) == 0);
        reject_checked_split(handoff, lease, &f->split, window, &f->authorized);
        FullCopyCanary out, before;
        memset(&out, 0xa5, sizeof out);
        memcpy(&before, &out, sizeof before);
        f->copied = copy_full_packet_build(handoff, lease, &f->full, window, &f->authorized, &out.packet);
        if (f->mismatch) {
            assert(f->copied == COPY_ROUTE_REJECTED && memcmp(&out, &before, sizeof out) == 0);
            return 0;
        }
        assert(f->copied == expected);
        assert_full_bytes(&out);
        if (expected == COPY_ROUTE_FULLSCREEN) full_copy_rejections(f, lease);
    }
    return copy(&f->finish, prior, lease); /* Synthetic completion only. */
}

static uint32_t full_ordinary_copy(void *user, const MchSubmission *prior, const MchSourceLease *lease)
{
    FullCopyFixture *f = user;
    return format_prior_copy(f, prior, lease, &f->window);
}

static int full_early_verify(void *user, const MchEarlyCopyGrant *grant, MchEarlyCopyCheck *out)
{
    FullCopyFixture *f = user;
    assert(grant->completed_submission_id == f->finish.submitted.submission_id && !f->finish.used);
    *out = (MchEarlyCopyCheck){f->window, 1, 1, 1};
    event(&f->finish, PROOF);
    return 1;
}

static uint32_t full_early_copy(void *user, const MchSubmission *prior, const MchSourceLease *lease,
                               const MchDisplayWindow *window)
{
    return format_prior_copy(user, prior, lease, window);
}

static int full_copy_owns(void *user, const LateHudFrame *frame, MchBuildMode build, MenuFinishSlot step)
{
    FullCopyFixture *f = user;
    assert(frame->frame_id == f->finish.evidence.frame_id && build == f->slots.build && step <= MENU_SLOT_SUBMIT);
    return 1;
}

static int full_copy_late(void *user, const LateHudFrame *frame, MchBuildMode build)
{
    Fixture *f = user;
    assert(frame->frame_id == f->evidence.frame_id && f->words[0x14c / 4] == UINT32_MAX);
    f->late_build = build;
    event(f, LATE);
    return 1;
}

static int full_copy_outer(void *user, const LateHudFrame *frame, MchBuildMode build)
{
    Fixture *f = user;
    assert(frame->lifecycle_published == 1 && build != MCH_BUILD_SPLIT && f->events[f->used - 1] == LATE);
    event(f, OUTER);
    return 1;
}

static MchSubmitResult full_copy_submit(void *user, const MchSubmission *attempt, MchSubmission *actual)
{
    Fixture *f = user;
    assert(f->state.handoff.phase == MCH_AWAIT_SUBMIT);
    f->submitted = *actual = *attempt;
    event(f, SUBMIT);
    return MCH_SUBMITTED;
}

static void full_copy_flow(int early, uint64_t mismatch_frame)
{
    FullCopyFixture f = {0};
    Fixture *s = &f.finish;
    MenuFinishCallbacks calls = setup(s);
    calls.copy = full_ordinary_copy;
    calls.late_packets = full_copy_late;
    calls.finish_outer = full_copy_outer;
    calls.submit = full_copy_submit;
    s->verified_bank_mask = 3;
    const CopyRoute prior_route[] = {COPY_ROUTE_REJECTED, COPY_ROUTE_SPLIT,
                                    COPY_ROUTE_FULLSCREEN, COPY_ROUTE_FADE_ONLY};
    for (uint64_t frame = 1; frame <= 4; ++frame) {
        const int fade = frame == 3;
        s->evidence.pause_flags = frame == 2;
        s->evidence.frame_id = frame;
        f.window = (MchDisplayWindow){70, 71, frame};
        f.authorized = (CopyFullDestination){s->submitted.submission_id, s->submitted.submission_id + 600,
                                             f.window, full_image(0)};
        f.mismatch = frame == mismatch_frame;
        if (f.mismatch) f.authorized.image.page = frame == 2 ? 112 : 8;
        const MchEarlyCopyGrant grant = {frame, s->evidence.identity_gen, s->submitted.submission_id,
            {s->submitted.submission_id, f.authorized.lease_id, s->submitted.copy}, f.window, 1};
        const MenuEarlyCopy early_copy = {frame > 1 ? &grant : NULL, full_early_verify, full_early_copy};
        const MenuFinishStatus start = menu_finish_slots_begin(&f.slots, &s->state, frame,
            fade ? 0 : camera, (uint32_t)fade, &calls, early ? &early_copy : NULL, full_copy_owns);
        if (early && f.mismatch) {
            assert(start == MENU_FINISH_COPY_FAILED);
            TRACE(s, PROOF); /* No copy and no scene. */
        } else {
            assert(start == MENU_FINISH_MORE);
            if (early && frame > 1) {
                if (fade) TRACE(s, PROOF, COPY);
                else if (frame == 2) TRACE(s, PROOF, COPY, SHADOW_DRAIN, RESTORE, DRAW_FULL);
                else TRACE(s, PROOF, COPY, SPLIT_EVENTS);
            } else if (fade) assert(!s->used);
            else if (frame == 2) TRACE(s, SHADOW_DRAIN, RESTORE, DRAW_FULL);
            else TRACE(s, SPLIT_EVENTS);
            assert(menu_finish_slots_next(&f.slots, frame, MENU_SLOT_LATE) == MENU_FINISH_MORE);
            if (frame == 2 || fade) TRACE(s, LATE, OUTER);
            else TRACE(s, LATE);
            assert(menu_finish_slots_next(&f.slots, frame, MENU_SLOT_COPY) ==
                   (f.mismatch ? MENU_FINISH_COPY_FAILED : MENU_FINISH_MORE));
            if (!early && frame > 1) {
                if (f.mismatch) TRACE(s, PROOF);
                else TRACE(s, PROOF, COPY);
            } else assert(!s->used);
        }
        if (f.mismatch) {
            assert(s->state.handoff.phase == MCH_AWAIT_COPY && s->submitted.frame_id == frame - 1);
            expect_next_held(s, &calls);
            return;
        }
        assert(f.copied == prior_route[frame - 1]);
        assert(menu_finish_slots_next(&f.slots, frame, MENU_SLOT_SUBMIT) == MENU_FINISH_OK);
        TRACE(s, SUBMIT);
        /* Freeze only after exact acknowledgment. The fixture independently
         * knows which full scenes/fades own the complete single surface. */
        CopySurface separate = {s->submitted, COPY_LAYOUT_SEPARATE, 0, 0, {0, 0}, 0};
        if (s->submitted.build == MCH_BUILD_SPLIT) {
            f.split = (CopySurface){s->submitted, COPY_LAYOUT_SPLIT_CT32, 512, 448, {224, 280}, 0};
        } else {
            f.split = separate;
            f.full = (CopyFullSurface){s->submitted, full_image(224), full_image(0)};
        }
    }
}

static void full_copy_cases(void)
{
    for (int early = 0; early <= 1; ++early) {
        full_copy_flow(early, 0);
        full_copy_flow(early, 2);
        full_copy_flow(early, 3);
    }
}
