#include "copied_split.h"

static int same_submission(const MchSubmission *a, const MchSubmission *b)
{
    return a->frame_id == b->frame_id && a->identity_gen == b->identity_gen &&
           a->submission_id == b->submission_id && a->build == b->build &&
           a->copy.layout_id == b->copy.layout_id && a->copy.source_id == b->copy.source_id &&
           a->copy.source_generation == b->copy.source_generation && a->copy.mode == b->copy.mode;
}

int copied_split_capture(CopiedSplit *out, const ViewHistory *history, const MenuFinishSlots *slots,
                         const MchSubmission *issued, const MchSourceLease *lease,
                         const CopySurface *surface, const MchDisplayWindow *window,
                         const CsCompleted *completed)
{
    if (!out || !history || !slots || !issued || !lease || !surface || !window || !completed ||
        !history->finish || slots->state != history->finish || !history->in_call || history->slots ||
        history->interrupted || history->begun || !issued->frame_id || !history->frame_id ||
        history->frame_id - 1u != issued->frame_id) return 0;

    const MenuFinishState *owner = history->finish;
    CopySplitPlan plan;
    if (owner->decision.phase != MCD_PHASE_BEGUN || owner->decision.frame_id != history->frame_id ||
        owner->handoff.last_submitted_frame != issued->frame_id ||
        !same_submission(issued, &owner->handoff.record) ||
        copy_layout_plan(&owner->handoff, lease, surface, &plan) != COPY_ROUTE_SPLIT) return 0;

    const CsImage *image = &completed->image;
    if (completed->complete != 1u || completed->copy.submission_id != issued->submission_id ||
        completed->copy.lease_id != lease->lease_id || !window->window_id ||
        completed->copy.window_id != window->window_id || !window->binding_id || !window->incarnation ||
        image->binding_id != window->binding_id || image->incarnation != window->incarnation ||
        !image->content_id || image->ct32 != 1u || image->page != plan.view[0].destination_page ||
        image->width != plan.view[0].width || image->height != 2u * plan.view[0].height ||
        image->pitch != image->width) return 0;

    *out = (CopiedSplit){owner, history, slots, *issued, completed->copy, *image};
    return 1;
}

static int same_binding(const VhBinding *a, const VhBinding *b)
{
    return a->actor == b->actor && a->actor_incarnation == b->actor_incarnation &&
           a->camera_incarnation == b->camera_incarnation && a->continuity == b->continuity;
}

static int live_previous(const ViewHistory *h, const LateHudFrame *frame, const LateHudView *view,
                         unsigned previous, const CsReadProof *live)
{
    const LateHudView *active = &h->active;
    const unsigned v = view->view;
    if (v >= VH_VIEWS || previous >= 2u || previous != h->slot || !(h->begun & (1u << v)) ||
        (h->ready & (1u << v)) ||
        h->committed_frame != frame->frame_id - 1u || h->committed_identity != frame->identity_gen ||
        view->frame_id != frame->frame_id || view->identity_gen != frame->identity_gen ||
        active->frame_id != view->frame_id || active->identity_gen != view->identity_gen ||
        active->view != v || active->actor != view->actor || active->dc != view->dc ||
        active->render_state != view->render_state || active->render_state_bytes != view->render_state_bytes ||
        active->origin != view->origin || view->finish_window_open ||
        live->frame.frame_id != frame->frame_id || live->frame.identity_gen != frame->identity_gen ||
        live->frame.lifecycle_published != frame->lifecycle_published || live->view != v ||
        live->dc != view->dc || live->binding.actor != view->actor) return 0;

    return same_binding(&live->binding, &h->staged[v]) && same_binding(&live->binding, &h->committed[v]);
}

static int same_output(const CopiedSplit *candidate, const CsReadProof *live)
{
    const CsImage *a = &candidate->image, *b = &live->image;
    return live->rights == CS_READ_READY && candidate->copy.submission_id == live->copy.submission_id &&
           candidate->copy.lease_id == live->copy.lease_id && candidate->copy.window_id == live->copy.window_id &&
           a->binding_id == b->binding_id && a->incarnation == b->incarnation && a->content_id == b->content_id &&
           a->ct32 == b->ct32 && a->page == b->page && a->width == b->width &&
           a->height == b->height && a->pitch == b->pitch;
}

int copied_split_view(const CopiedSplit *candidate, const ViewHistory *h, const LateHudFrame *frame,
                      const LateHudView *view, unsigned previous, const CsReadProof *live,
                      const CsFootprint *footprint, CsRegion *out)
{
    if (!candidate || !h || !frame || !view || !live || !footprint || !out ||
        candidate->history != h || !h->finish || candidate->owner != h->finish ||
        !h->in_call || h->slots ||
        h->interrupted || !frame->frame_id || h->frame_id != frame->frame_id ||
        candidate->prior.frame_id != frame->frame_id - 1u || candidate->prior.identity_gen != frame->identity_gen)
        return 0;

    const MenuFinishState *owner = h->finish;
    if (!candidate->slots || candidate->slots->state != owner || owner->handoff.phase != MCH_EMPTY ||
        owner->handoff.issued_lease_id || owner->handoff.last_submitted_frame != candidate->prior.frame_id ||
        owner->handoff.last_attempt_id != candidate->prior.submission_id ||
        !same_submission(&candidate->prior, &owner->handoff.record) ||
        owner->decision.phase != MCD_PHASE_RENDERING ||
        mch_build_mode(&owner->decision, frame->frame_id, frame->lifecycle_published,
                       frame->identity_gen) != MCH_BUILD_SPLIT ||
        !live_previous(h, frame, view, previous, live) || !same_output(candidate, live)) return 0;

    const uint32_t half = candidate->image.height / 2u, y = view->view * half;
    if (footprint->x0 >= footprint->x1 || footprint->x1 > candidate->image.width ||
        footprint->y0 >= footprint->y1 || footprint->y0 < y || footprint->y1 > y + half) return 0;

    *out = (CsRegion){candidate->image.page, candidate->image.pitch, candidate->image.width, half, y,
                      {footprint->x0, footprint->y0 - y, footprint->x1, footprint->y1 - y}};
    return 1;
}
