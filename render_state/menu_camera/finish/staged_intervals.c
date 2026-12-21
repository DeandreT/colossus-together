/* SPDX-License-Identifier: MIT */
#include "staged_intervals.h"

static uint64_t stamp(MstRecord *r)
{
    uint64_t tick;
    if (r->clock == MST_CLOCK_OK) {
        if (r->read(r->clock_user, &tick) != 1) r->clock = MST_READ_FAILED;
        else if (tick < r->last_tick) r->clock = MST_CLOCK_REGRESSED;
        else r->last_tick = tick;
    }
    return r->last_tick;
}

void mst_start(MstRecord *r, uint64_t frame, MstCopy expected,
               MstReadTicks read, void *clock_user)
{
    if (!r) return;
    r->frame_id = frame;
    r->copy_frame_id = r->copy_submission_id = 0;
    for (unsigned i = 0; i < MST_SPAN_COUNT; ++i) {
        r->spans[i].begin = r->spans[i].end = 0;
    }
    r->entered = r->closed = r->copy_result = 0;
    r->finish_status = MENU_FINISH_REFUSED;
    r->copy = MST_NO_COPY;
    r->expected_copy = expected;
    r->clock = read ? MST_CLOCK_OK : MST_NO_CLOCK;
    r->outcome = MST_OPEN;
    r->build = MCH_BUILD_UNKNOWN;
    r->torn = r->saw_refusal = 0;
    r->read = read;
    r->clock_user = clock_user;
    r->last_tick = r->call_start = r->call_frame = 0;
    r->calling = r->call = r->next = r->children_at_entry = 0;
    r->child = MST_SPAN_COUNT;
}

void mst_call_begin(MstRecord *r, uint64_t frame, MstInterval call)
{
    if (!r || r->outcome != MST_OPEN) return;
    if (r->calling) { r->torn = 1; return; }
    r->calling = 1;
    r->call = (unsigned)call;
    r->call_frame = frame;
    r->children_at_entry = r->entered;
    r->call_start = stamp(r);
}

void mst_call_end(MstRecord *r, MenuFinishStatus status, MchBuildMode build)
{
    if (!r || r->outcome != MST_OPEN || !r->calling) return;
    const uint64_t end = stamp(r);
    r->calling = 0;
    if (r->child != MST_SPAN_COUNT) {
        r->torn = 1;
        r->child = MST_SPAN_COUNT;
    }
    if (status == MENU_FINISH_REFUSED && r->next != MST_SCENE) {
        if (r->entered != r->children_at_entry) r->torn = 1;
        r->saw_refusal = 1;
        return;
    }

    r->finish_status = status;
    if (r->call != r->next || r->call >= MST_CALL_COUNT || r->call_frame != r->frame_id) {
        r->torn = 1;
        r->outcome = MST_FAILED;
        return;
    }
    r->spans[r->call] = (MstSpan){r->call_start, end};
    r->entered |= 1u << r->call;
    r->closed |= 1u << r->call;
    if (status == MENU_FINISH_MORE && r->call < MST_SUBMIT) {
        if (r->call == MST_SCENE) r->build = build;
        ++r->next;
    } else if (status == MENU_FINISH_OK && r->call == MST_SUBMIT) {
        r->outcome = MST_COMPLETED;
    } else if (status == MENU_FINISH_NOT_READY && r->call == MST_SCENE) {
        r->outcome = MST_NOT_READY;
    } else if (status == MENU_FINISH_REFUSED) {
        r->outcome = MST_REFUSED;
    } else {
        r->outcome = MST_FAILED;
    }
}

void mst_abandon(MstRecord *r, uint64_t frame, int abandoned)
{
    if (!r || r->outcome != MST_OPEN || abandoned != 1) return;
    if (r->calling || r->next == MST_SCENE || r->frame_id != frame) r->torn = 1;
    else r->outcome = MST_ABANDONED;
}

static int child_mark(MstRecord *r, unsigned parent)
{
    if (!r || r->outcome != MST_OPEN) return 0;
    if (!r->calling || r->call != parent || r->call_frame != r->frame_id) {
        r->torn = 1;
        return 0;
    }
    return 1;
}

static void open_child(MstRecord *r, unsigned kind, uint64_t tick)
{
    r->entered |= 1u << kind;
    r->spans[kind].begin = tick;
    r->child = kind;
}

static void close_child(MstRecord *r, unsigned kind, uint64_t tick)
{
    r->closed |= 1u << kind;
    r->spans[kind].end = tick;
    r->child = MST_SPAN_COUNT;
}

void mst_view_begin(MstRecord *r, unsigned view)
{
    if (!child_mark(r, MST_SCENE)) return;
    const unsigned work = view == 0 ? MST_P1_WORK : MST_P2_WORK;
    if (view > 1 || r->child != MST_SPAN_COUNT || (r->entered & (1u << work)) ||
        (view == 1 && !(r->closed & (1u << MST_P1_DRAIN)))) {
        r->torn = 1;
        return;
    }
    open_child(r, work, stamp(r));
}

void mst_drain_begin(MstRecord *r, unsigned view)
{
    if (!child_mark(r, MST_SCENE)) return;
    const unsigned work = view == 0 ? MST_P1_WORK : MST_P2_WORK;
    if (view > 1 || r->child != work) { r->torn = 1; return; }
    const uint64_t now = stamp(r);
    close_child(r, work, now);
    open_child(r, work + 1, now);
}

void mst_drain_end(MstRecord *r, unsigned view)
{
    if (!child_mark(r, MST_SCENE)) return;
    const unsigned drain = view == 0 ? MST_P1_DRAIN : MST_P2_DRAIN;
    if (view > 1 || r->child != drain) { r->torn = 1; return; }
    close_child(r, drain, stamp(r));
}

void mst_copy_begin(MstRecord *r, uint64_t frame, uint64_t submission)
{
    if (!r || !child_mark(r, r->call == MST_SCENE ? MST_SCENE : MST_COPY_SLOT)) return;
    if (r->child != MST_SPAN_COUNT || (r->entered & (1u << MST_PRIOR_COPY)) ||
        (r->call == MST_SCENE && (r->entered & (1u << MST_P1_WORK)))) {
        r->torn = 1;
        return;
    }
    r->copy = r->call == MST_SCENE ? MST_EARLY_COPY : MST_ORDINARY_COPY;
    r->copy_frame_id = frame;
    r->copy_submission_id = submission;
    open_child(r, MST_PRIOR_COPY, stamp(r));
}

void mst_copy_end(MstRecord *r, uint32_t result)
{
    if (!r || !child_mark(r, r->call == MST_SCENE ? MST_SCENE : MST_COPY_SLOT)) return;
    if (r->child != MST_PRIOR_COPY) { r->torn = 1; return; }
    r->copy_result = result;
    close_child(r, MST_PRIOR_COPY, stamp(r));
}

static uint64_t duration(const MstRecord *r, unsigned kind)
{
    return r->spans[kind].end - r->spans[kind].begin;
}

int mst_totals(const MstRecord *r, MstTotals *out)
{
    if (!r || !out || r->clock != MST_CLOCK_OK || r->outcome != MST_COMPLETED ||
        r->torn || r->copy != r->expected_copy) return 0;
    unsigned expected = (1u << MST_CALL_COUNT) - 1;
    if (r->build == MCH_BUILD_SPLIT) {
        expected |= (1u << MST_P1_WORK) | (1u << MST_P1_DRAIN) |
                    (1u << MST_P2_WORK) | (1u << MST_P2_DRAIN);
    } else if (r->build != MCH_BUILD_FULLSCREEN && r->build != MCH_BUILD_SKIPPED) return 0;
    if (r->copy != MST_NO_COPY) {
        if (!r->frame_id || r->copy_frame_id != r->frame_id - 1 ||
            !r->copy_frame_id || !r->copy_submission_id || r->copy_result != 1) return 0;
        expected |= 1u << MST_PRIOR_COPY;
    }
    if (r->entered != expected || r->closed != expected) return 0;
    out->elapsed = r->spans[MST_SUBMIT].end - r->spans[MST_SCENE].begin;
    out->gap_elapsed = 0;
    for (unsigned i = 0; i < MST_CALL_COUNT - 1; ++i) {
        out->gaps[i] = r->spans[i + 1].begin - r->spans[i].end;
        out->gap_elapsed += out->gaps[i];
    }
    out->scheduler_elapsed = out->elapsed - out->gap_elapsed;
    out->scene_other = duration(r, MST_SCENE);
    out->copy_slot_other = duration(r, MST_COPY_SLOT);
    if (r->build == MCH_BUILD_SPLIT)
        for (unsigned i = MST_P1_WORK; i <= MST_P2_DRAIN; ++i)
            out->scene_other -= duration(r, i);
    if (r->copy == MST_EARLY_COPY) out->scene_other -= duration(r, MST_PRIOR_COPY);
    if (r->copy == MST_ORDINARY_COPY) out->copy_slot_other -= duration(r, MST_PRIOR_COPY);
    return 1;
}
