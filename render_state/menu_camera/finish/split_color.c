/* SPDX-License-Identifier: MIT */
#include "split_color.h"

enum { SCENE_0, HUD_0, SCENE_1, HUD_1, FREEZE, CLOSED, Z24_PASS = 8 };

static int consume(SplitColorPass *pass, unsigned wanted)
{
    if (!pass) return 0;
    const unsigned step = pass->step;
    pass->step = CLOSED;
    return step == wanted;
}

static int check_scene(SplitColorPass *pass, const McdState *decision, const LateHudFrame *frame,
                        uint32_t requested, const LateHudView *active,
                        const SplitSetupExpectation *expectation, const void *bytes, size_t length,
                        unsigned mode)
{
    if (!consume(pass, requested ? (SCENE_1 | mode) : SCENE_0)) return 0;
    const int checked = mode ?
        split_setup_packet_check_z24(decision, frame, requested, active, expectation, bytes, length) :
        split_setup_packet_check(decision, frame, requested, active, expectation, bytes, length);
    if (!checked) return 0;

    if (!requested) {
        pass->color_page[0] = (uint16_t)expectation->color[0].page;
        pass->color_page[1] = (uint16_t)expectation->color[1].page;
    } else if (pass->drawn[0].frame_id != active->frame_id ||
               pass->drawn[0].identity_gen != active->identity_gen ||
               pass->color_page[0] != expectation->color[0].page ||
               pass->color_page[1] != expectation->color[1].page) {
        return 0;
    }
    pass->drawn[requested] = (LateHudBinding){active->frame_id, active->identity_gen,
                                             requested, active->actor, active->dc};
    pass->step = (requested ? HUD_1 : HUD_0) | mode;
    return 1;
}

int split_color_check_scene(SplitColorPass *pass, const McdState *decision, const LateHudFrame *frame,
                            uint32_t requested, const LateHudView *active,
                            const SplitSetupExpectation *expectation, const void *bytes, size_t length)
{
    return check_scene(pass, decision, frame, requested, active, expectation, bytes, length, 0);
}

int split_color_check_scene_z24(SplitColorPass *pass, const McdState *decision, const LateHudFrame *frame,
                                uint32_t requested, const LateHudView *active,
                                const SplitSetupExpectation *expectation, const void *bytes, size_t length)
{
    return check_scene(pass, decision, frame, requested, active, expectation, bytes, length, Z24_PASS);
}

static int same_view(const LateHudBinding *drawn, const LateHudView *finished)
{
    return drawn->frame_id == finished->frame_id && drawn->identity_gen == finished->identity_gen &&
           drawn->view == finished->view && drawn->actor == finished->actor && drawn->dc == finished->dc;
}

int split_color_matches_blend(const SplitColorPass *pass, const LateHudFrame *frame,
                              const LateHudView *view, SplitColorDepth depth,
                              uint32_t color0, uint32_t color1)
{
    if (!pass || !frame || !view || view->view >= 2u ||
        (depth != SPLIT_COLOR_Z32 && depth != SPLIT_COLOR_Z24)) return 0;
    const unsigned wanted = (view->view ? HUD_1 : HUD_0) | (depth == SPLIT_COLOR_Z24 ? Z24_PASS : 0);
    return pass->step == wanted && frame->lifecycle_published == 1u &&
           frame->frame_id == view->frame_id && frame->identity_gen == view->identity_gen &&
           view->origin == LATE_HUD_ORIGIN_LOCAL && !view->finish_window_open &&
           same_view(&pass->drawn[view->view], view) &&
           pass->color_page[0] == color0 && pass->color_page[1] == color1;
}

static int take_hud(SplitColorPass *pass, HudTargetGroup *group, const LateHudView *finished,
                    const HudTargetProof *proof, const HudSavedTargets *saved,
                    const LateHudAttempt *attempt, unsigned mode)
{
    const unsigned view = finished ? finished->view : 2;
    if (!consume(pass, (view ? HUD_1 : HUD_0) | mode) || view >= 2 ||
        !same_view(&pass->drawn[view], finished)) {
        (void)hud_target_group_take_checked(group, NULL, NULL, NULL, NULL);
        return -1;
    }
    /* No target proof can authorize a stream aimed at another color span.
     * The real take still decides whether a missing proof is a proven skip. */
    if (proof && proof->color_page[view] != pass->color_page[view]) proof = NULL;
    const int count = mode ? hud_target_group_take_checked_z24(group, finished, proof, saved, attempt) :
                             hud_target_group_take_checked(group, finished, proof, saved, attempt);
    if (count >= 0) pass->step = view ? FREEZE : (SCENE_1 | mode);
    return count;
}

int split_color_take_hud(SplitColorPass *pass, HudTargetGroup *group, const LateHudView *finished,
                        const HudTargetProof *proof, const HudSavedTargets *saved,
                        const LateHudAttempt *attempt)
{
    return take_hud(pass, group, finished, proof, saved, attempt, 0);
}

int split_color_take_hud_z24(SplitColorPass *pass, HudTargetGroup *group, const LateHudView *finished,
                            const HudTargetProof *proof, const HudSavedTargets *saved,
                            const LateHudAttempt *attempt)
{
    return take_hud(pass, group, finished, proof, saved, attempt, Z24_PASS);
}

static int same_submission(const MchSubmission *a, const MchSubmission *b)
{
    return a->frame_id == b->frame_id && a->identity_gen == b->identity_gen &&
           a->submission_id == b->submission_id && a->build == b->build &&
           a->copy.layout_id == b->copy.layout_id && a->copy.source_id == b->copy.source_id &&
           a->copy.source_generation == b->copy.source_generation && a->copy.mode == b->copy.mode;
}

int split_color_freeze(SplitColorPass *pass, const LateHudFrame *frame, const CopySurface *final,
                       const MchSubmission *candidate, CopySurface *provisional)
{
    if (!consume(pass, FREEZE) || !frame || !final || !candidate || !provisional ||
        frame->lifecycle_published != 1u || frame->frame_id != pass->drawn[0].frame_id ||
        frame->identity_gen != pass->drawn[0].identity_gen ||
        candidate->frame_id != frame->frame_id || candidate->identity_gen != frame->identity_gen ||
        candidate->build != MCH_BUILD_SPLIT || candidate->copy.mode != MCD_MODE_SPLIT ||
        !same_submission(&final->submitted, candidate) || final->layout != COPY_LAYOUT_SPLIT_CT32 ||
        final->width != 512u || final->height != 448u ||
        final->source_page[0] != pass->color_page[0] || final->source_page[1] != pass->color_page[1])
        return 0;
    *provisional = *final;
    return 1;
}
