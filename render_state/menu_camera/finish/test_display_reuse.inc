/* SPDX-License-Identifier: MIT */

enum { REUSE_HALF = 56, REUSE_DISPLAY = 112, REUSE_COLOR = 224, REUSE_DEPTH = 336 };
enum ReuseCase { REUSE_EARLY, REUSE_UNKNOWN, REUSE_ORDINARY, REUSE_WRONG_DESTINATION };

typedef struct {
    Fixture finish;
    CopySurface prepared, retained;
    unsigned pages[512], scanout, draws, packets, prior_reads;
    unsigned observed_destination;
    uint64_t copied_frame, copied_layout_id;
    enum ReuseCase test;
} DisplayReuse;

static unsigned reuse_marker(uint64_t frame, unsigned view, unsigned page)
{
    return (unsigned)frame * REUSE_DISPLAY + view * REUSE_HALF + page;
}

static int reuse_draw(void *user, const LateHudFrame *frame, uint32_t incoming,
                      uint32_t view, LateHudView *out)
{
    DisplayReuse *r = user;
    Fixture *f = &r->finish;
    const MchSubmission *prior = f->submitted.frame_id ? &r->retained.submitted : NULL;
    if (!mch_split_draw_copy_clear(&f->state.handoff, &f->state.decision,
                                   frame->frame_id, frame->lifecycle_published,
                                   frame->identity_gen, prior)) return 0;
    if (prior) {
        assert(r->copied_frame == prior->frame_id &&
               r->copied_layout_id == prior->copy.layout_id &&
               r->copied_frame + 1 == frame->frame_id &&
               r->prior_reads == REUSE_DISPLAY);
        if (view == 0) r->scanout = REUSE_DISPLAY - r->scanout;
    }
    assert(draw_view(user, frame, incoming, view, out));
    const SplitSetupExpectation plan = {
        .frame = *frame, .view = view, .actor = out->actor, .dc = out->dc,
        .context = view + 1, .origin = LATE_HUD_ORIGIN_LOCAL, .ready = 1,
        .color = {{REUSE_COLOR, REUSE_HALF}, {REUSE_COLOR + REUSE_HALF, REUSE_HALF}},
        .depth = {{REUSE_DEPTH, REUSE_HALF}, {REUSE_DEPTH + REUSE_HALF, REUSE_HALF}},
        .alpha = SPLIT_SETUP_WRITES_ALLOWED, .z = SPLIT_SETUP_WRITES_ALLOWED,
        .prim = view ? 0x206 : 6,
    };
    SplitSetupPacket packet;
    assert(split_setup_packet_build(&f->state.decision, frame, view, out, &plan, &packet));
    LateHudFrame now;
    assert(current(user, &now));
    SplitSetupExpectation fresh = plan;
    fresh.frame = now;
    assert(split_setup_packet_check(&f->state.decision, &now, view, out, &fresh,
                                    &packet, sizeof packet));
    /* Independent FRAME and ZBUF words: CT32/Z32, writable, context 1 or 2. */
    depth_word(packet.bytes, 2, 0x4c + view, view ? 0x80118 : 0x800e0);
    depth_word(packet.bytes, 3, 0x4e + view, view ? 392 : 336);
    /* Model scene writes only after exact bytes and reuse eligibility are checked. */
    for (unsigned page = 0; page < REUSE_HALF; ++page) {
        r->pages[REUSE_COLOR + view * REUSE_HALF + page] = reuse_marker(now.frame_id, view, page);
        r->pages[REUSE_DEPTH + view * REUSE_HALF + page] = reuse_marker(now.frame_id, view, page);
    }
    ++r->draws;
    return 1;
}

static int reuse_late(void *user, const LateHudFrame *frame, MchBuildMode build)
{
    Fixture *f = user;
    assert(frame->frame_id == f->evidence.frame_id && build == MCH_BUILD_SPLIT);
    f->late_build = build;
    event(f, LATE);
    return 1;
}

static int reuse_binding(void *user, const LateHudFrame *frame, MchBuildMode build,
                         MchSubmission *candidate)
{
    DisplayReuse *r = user;
    if (!copy_binding(user, frame, build, candidate)) return 0;
    /* The fixed display schedule belongs to the submitting frame, not to a
     * later scanout observation. Freeze finalized geometry at reservation. */
    const unsigned destination = frame->frame_id % 2 ? REUSE_DISPLAY : 0;
    r->prepared = geometry(512, 448, REUSE_COLOR, REUSE_COLOR + REUSE_HALF, destination);
    r->prepared.submitted = *candidate;
    return 1;
}

static MchSubmitResult reuse_submit(void *user, const MchSubmission *attempt, MchSubmission *actual)
{
    DisplayReuse *r = user;
    Fixture *f = &r->finish;
    assert(f->state.handoff.phase == MCH_AWAIT_SUBMIT && f->events[f->used - 1] == LATE);
    assert(r->prepared.submitted.submission_id == attempt->submission_id &&
           r->prepared.submitted.copy.layout_id == attempt->copy.layout_id);
    event(f, SUBMIT);
    f->submitted = *actual = *attempt;
    return MCH_SUBMITTED;
}

static MchDisplayWindow reuse_window(const DisplayReuse *r)
{
    const unsigned destination = REUSE_DISPLAY - r->scanout;
    return (MchDisplayWindow){1 + destination, 20, r->finish.evidence.frame_id};
}

static int reuse_verify(void *user, const MchEarlyCopyGrant *grant, MchEarlyCopyCheck *out)
{
    DisplayReuse *r = user;
    assert(r->finish.state.handoff.phase == MCH_PENDING_COPY && !r->prior_reads);
    assert(grant->completed_submission_id == r->finish.submitted.submission_id);
    *out = (MchEarlyCopyCheck){reuse_window(r), 1, 1, 1};
    return 1;
}

static uint32_t reuse_copy(void *user, const MchSubmission *prior, const MchSourceLease *lease,
                           const MchDisplayWindow *window)
{
    DisplayReuse *r = user;
    const MchState *handoff = &r->finish.state.handoff;
    assert(handoff->phase == MCH_AWAIT_COPY && handoff->issued_lease_id == lease->lease_id);
    const McdEvidence *ev = &r->finish.evidence;
    assert(!mch_split_draw_copy_clear(handoff, &r->finish.state.decision,
                                     ev->frame_id, ev->lifecycle_published,
                                     ev->identity_gen, &r->retained.submitted));
    assert(prior->submission_id == r->finish.submitted.submission_id && !r->prior_reads);
    const unsigned destination = r->observed_destination;
    const CopyFullDestination observed = {
        prior->submission_id, lease->lease_id, reuse_window(r),
        {COPY_FULL_FORMAT_CT32, destination, 512, 448, 512},
    };
    unsigned before[512];
    memcpy(before, r->pages, sizeof before);
    CopyPacket packet;
    const CopyRoute route = copy_split_packet_build_checked(handoff, lease, &r->retained,
                                                            window, &observed, &packet);
    assert(!memcmp(before, r->pages, sizeof before)); /* CPU preparation only. */
    if (r->test == REUSE_WRONG_DESTINATION) {
        assert(destination != r->retained.destination_page && route == COPY_ROUTE_REJECTED);
        return 0;
    }
    assert(route == COPY_ROUTE_SPLIT && destination == REUSE_DISPLAY - r->scanout);
    ++r->packets;

    /* Independent geometry oracle for the issued bytes. Only after matching it
     * may the page model simulate those two local-to-local transfers. */
    depth_word(packet.bytes, 0, 0, UINT64_C(0x70000009));
    depth_word(packet.bytes, 1, 14, UINT64_C(0x1000000000008008));
    for (unsigned view = 0; view < 2; ++view) {
        const unsigned qword = 2 + 4 * view;
        const unsigned source = REUSE_COLOR + view * REUSE_HALF;
        depth_word(packet.bytes, qword, 0x50, UINT64_C(0x0008000000080000) |
                   (uint64_t)(32 * destination) << 32 | 32 * source);
        depth_word(packet.bytes, qword + 1, 0x51, (uint64_t)(224 * view) << 48);
        depth_word(packet.bytes, qword + 2, 0x52, UINT64_C(0x000000e000000200));
        depth_word(packet.bytes, qword + 3, 0x53, 2);
        for (unsigned page = 0; page < REUSE_HALF; ++page)
            assert(before[source + page] == reuse_marker(prior->frame_id, view, page));
    }
    if (r->test == REUSE_UNKNOWN) return 0; /* No verified issue or completed read. */
    for (unsigned page = 0; page < REUSE_DISPLAY; ++page) {
        r->pages[destination + page] = r->pages[REUSE_COLOR + page];
        ++r->prior_reads;
    }
    for (unsigned page = 0; page < 512; ++page) {
        const unsigned expected = page >= destination && page < destination + REUSE_DISPLAY
            ? before[REUSE_COLOR + page - destination] : before[page];
        assert(r->pages[page] == expected); /* Includes the entire still-scanned surface. */
    }
    r->copied_frame = prior->frame_id;
    r->copied_layout_id = prior->copy.layout_id;
    return 1; /* The finish caller now has to ACK the exact lease. */
}

static void retain_submission(DisplayReuse *r, unsigned destination)
{
    const Fixture *f = &r->finish;
    assert(f->state.handoff.phase == MCH_PENDING_COPY &&
           f->state.handoff.record.submission_id == f->submitted.submission_id &&
           f->state.handoff.record.frame_id == f->submitted.frame_id &&
           f->state.handoff.record.copy.layout_id == f->submitted.copy.layout_id &&
           r->prepared.submitted.submission_id == f->submitted.submission_id &&
           r->prepared.submitted.copy.layout_id == f->submitted.copy.layout_id &&
           r->prepared.destination_page == destination);
    r->retained = r->prepared; /* Only after the provider accepts the exact submission. */
}

static void display_reuse_cases(void)
{
    for (enum ReuseCase test = REUSE_EARLY; test <= REUSE_WRONG_DESTINATION; ++test) {
        DisplayReuse r = {.test = test};
        Fixture *f = &r.finish;
        MenuFinishCallbacks calls = setup(f);
        f->words[0x14 / 4] = 512;
        f->verified_bank_mask = 3;
        calls.draw_view = reuse_draw;
        calls.late_packets = reuse_late;
        calls.submission = reuse_binding;
        calls.submit = reuse_submit;
        for (unsigned page = 0; page < 512; ++page) r.pages[page] = 1000 + page;
        assert(run(f, &calls, 1, 0) == MENU_FINISH_OK && r.draws == 2);
        retain_submission(&r, REUSE_DISPLAY);

        for (uint64_t frame = 2; frame <= 3; ++frame) {
            f->evidence.frame_id = frame;
            f->used = 0;
            r.prior_reads = 0;
            r.observed_destination = REUSE_DISPLAY - r.scanout;
            if (test == REUSE_WRONG_DESTINATION) r.observed_destination = r.scanout;
            unsigned before[512];
            memcpy(before, r.pages, sizeof before);
            const MchSubmission prior = f->submitted;
            const MchEarlyCopyGrant grant = {
                frame, f->evidence.identity_gen, prior.submission_id,
                {prior.submission_id, 700 + prior.submission_id, prior.copy},
                reuse_window(&r), f->evidence.lifecycle_published,
            };
            const MenuEarlyCopy early = {&grant, reuse_verify, reuse_copy};
            const MenuFinishStatus result = test == REUSE_ORDINARY ? run(f, &calls, frame, 0) :
                menu_finish_frame_early_copy(&f->state, frame, camera, 0, &calls, &early);
            if (test != REUSE_EARLY) {
                assert(result == (test == REUSE_ORDINARY ? MENU_FINISH_BUILD_FAILED : MENU_FINISH_COPY_FAILED));
                assert(f->state.handoff.phase == (test == REUSE_ORDINARY ? MCH_PENDING_COPY : MCH_AWAIT_COPY));
                assert(f->submitted.submission_id == prior.submission_id &&
                       f->state.handoff.last_attempt_id == prior.submission_id &&
                       f->state.handoff.record.submission_id == prior.submission_id &&
                       r.retained.submitted.copy.layout_id == prior.copy.layout_id &&
                       r.retained.destination_page == REUSE_DISPLAY &&
                       r.draws == 2 && r.packets == (test == REUSE_UNKNOWN) && !r.prior_reads);
                assert(!memcmp(before, r.pages, sizeof before));
                break;
            }
            assert(result == MENU_FINISH_OK && f->submitted.frame_id == frame);
            assert(r.copied_layout_id == prior.copy.layout_id &&
                   f->submitted.copy.layout_id > prior.copy.layout_id &&
                   r.retained.destination_page == (frame == 2 ? REUSE_DISPLAY : 0));
            retain_submission(&r, frame == 2 ? 0 : REUSE_DISPLAY);
            assert(r.packets == frame - 1 && r.draws == 2 * frame && r.prior_reads == REUSE_DISPLAY);
            assert(r.scanout == (frame == 2 ? REUSE_DISPLAY : 0));
            for (unsigned page = 0; page < REUSE_DISPLAY; ++page) {
                assert(r.pages[r.scanout + page] ==
                       reuse_marker(frame - 1, page / REUSE_HALF, page % REUSE_HALF));
                assert(r.pages[REUSE_DISPLAY - r.scanout + page] ==
                       before[REUSE_DISPLAY - r.scanout + page]);
            }
        }
    }
}
