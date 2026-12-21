#include "shadow_geometry.h"

enum { VIEWPORT_LIMIT = 2048 };
#define SCISSOR_FIELDS UINT64_C(0x07ff07ff07ff07ff)

static int valid_dimensions(uint32_t width, uint32_t height)
{
    return width != 0u && width <= VIEWPORT_LIMIT && height != 0u && height <= VIEWPORT_LIMIT;
}

static void full_origin(uint32_t width, uint32_t height, uint64_t *xyoffset, uint64_t *scissor)
{
    /* Zero minima, inclusive maxima; center at 2048 in 12.4 coordinates. */
    *scissor = ((uint64_t)(width - 1u) << 16) | ((uint64_t)(height - 1u) << 48);
    *xyoffset = ((uint64_t)(VIEWPORT_LIMIT - width / 2u) << 4) |
                 ((uint64_t)(VIEWPORT_LIMIT - height / 2u) << 36);
}

static int stamp_matches(const McdShadowStamp *stamp, const McdEvidence *ev,
                         uint64_t binding_id)
{
    return stamp->frame_id == ev->frame_id &&
           stamp->evidence_seq == ev->evidence_seq &&
           stamp->identity_gen == ev->identity_gen &&
           stamp->binding_id == binding_id;
}

static int word_is(const McdShadowWord *word, McdShadowRegister reg, uint32_t context)
{
    return word->reg == reg && word->context == context;
}

static int bank_matches(const McdEvidence *ev, const McdShadowBankExpectation *expected,
                        const McdShadowBankRead *observed)
{
    const uint32_t width = expected->width, height = expected->height;
    if (!stamp_matches(&observed->stamp, ev, expected->binding_id) ||
        !valid_dimensions(width, height) ||
        observed->width != width || observed->height != height ||
        observed->fbp != expected->fbp || observed->zbp != expected->zbp) return 0;

    uint64_t xyoffset, scissor;
    full_origin(width, height, &xyoffset, &scissor);
    for (uint32_t i = 0; i < MCD_SHADOW_CONTEXTS; ++i) {
        const McdShadowContextRead *ctx = &observed->context[i];
        const McdShadowTargets *target = &expected->context[i];
        const uint32_t context = i + 1u;
        if (!stamp_matches(&ctx->stamp, ev, expected->binding_id) ||
            !word_is(&ctx->frame, MCD_SHADOW_FRAME, context) ||
            !word_is(&ctx->zbuf, MCD_SHADOW_ZBUF, context) ||
            !word_is(&ctx->xyoffset, MCD_SHADOW_XYOFFSET, context) ||
            !word_is(&ctx->scissor, MCD_SHADOW_SCISSOR, context) ||
            ctx->frame.data != target->frame || ctx->zbuf.data != target->zbuf ||
            ctx->xyoffset.data != xyoffset ||
            (ctx->scissor.data & SCISSOR_FIELDS) != scissor) return 0;
    }
    return 1;
}

static int distinct_bindings(const McdShadowExpectation *expected)
{
    return expected && expected->bank[0].binding_id != 0u && expected->bank[1].binding_id != 0u &&
           expected->bank[0].binding_id != expected->bank[1].binding_id;
}

static int healthy_geometry_evidence(const McdEvidence *ev, uint32_t fade_flag)
{
    const uint32_t required = MCD_EV_FRAME_VALID | MCD_EV_IDENTITY_VALID |
                              MCD_EV_LIFECYCLE_VALID | MCD_EV_RENDER_STATE_OK;
    return ev && (ev->flags & required) == required &&
           (ev->flags & ~MCD_EV_ALL_KNOWN_FLAGS) == 0u && (ev->flags & MCD_EV_FADE_SKIPPED) == fade_flag &&
           ev->frame_id != 0u && ev->evidence_seq != 0u && ev->identity_gen != 0u &&
           ev->lifecycle_published <= 1u && ev->active_view_outside == 1u && ev->drain_error == 0u;
}

static int rebuild_geometry(const McdEvidence *post_drain, uint32_t fade_flag,
                            const McdShadowExpectation *expected, uint32_t expected_bank_mask,
                            const McdShadowRead *observed, McdShadowRebuild *out)
{
    if (!healthy_geometry_evidence(post_drain, fade_flag) || !distinct_bindings(expected) ||
        !observed || !out || post_drain->shadow_local_dirty != 1u ||
        expected_bank_mask != MCD_SHADOW_ALL_BANKS_MASK) return 0;

    for (unsigned i = 0; i < MCD_SHADOW_BANKS; ++i) {
        const McdShadowBankExpectation *want = &expected->bank[i];
        const McdShadowBankRead *read = &observed->bank[i];
        if (!stamp_matches(&read->stamp, post_drain, want->binding_id) ||
            !valid_dimensions(want->width, want->height) ||
            !valid_dimensions(read->width, read->height)) return 0;
        for (uint32_t j = 0; j < MCD_SHADOW_CONTEXTS; ++j) {
            const McdShadowContextRead *ctx = &read->context[j];
            const uint32_t context = j + 1u;
            if (!stamp_matches(&ctx->stamp, post_drain, want->binding_id) ||
                !word_is(&ctx->frame, MCD_SHADOW_FRAME, context) ||
                !word_is(&ctx->zbuf, MCD_SHADOW_ZBUF, context) ||
                !word_is(&ctx->xyoffset, MCD_SHADOW_XYOFFSET, context) ||
                !word_is(&ctx->scissor, MCD_SHADOW_SCISSOR, context)) return 0;
        }
    }

    for (unsigned i = 0; i < MCD_SHADOW_BANKS; ++i) {
        const McdShadowBankExpectation *want = &expected->bank[i];
        const McdShadowBankRead *read = &observed->bank[i];
        McdShadowBankValues *bank = &out->bank[i];
        uint64_t xyoffset, scissor;
        full_origin(want->width, want->height, &xyoffset, &scissor);
        bank->fbp = want->fbp;
        bank->zbp = want->zbp;
        bank->width = want->width;
        bank->height = want->height;
        for (unsigned j = 0; j < MCD_SHADOW_CONTEXTS; ++j) {
            bank->context[j].targets = want->context[j];
            bank->context[j].xyoffset = xyoffset;
            bank->context[j].scissor = (read->context[j].scissor.data & ~SCISSOR_FIELDS) | scissor;
        }
    }
    return 1;
}

int mcd_rebuild_fullscreen_geometry(const McdEvidence *post_drain,
                                    const McdShadowExpectation *expected,
                                    uint32_t expected_bank_mask,
                                    const McdShadowRead *observed, McdShadowRebuild *out)
{
    return rebuild_geometry(post_drain, 0u, expected, expected_bank_mask, observed, out);
}

int mcd_rebuild_fade_geometry(const McdEvidence *post_drain, const McdShadowExpectation *expected,
                             uint32_t expected_bank_mask, const McdShadowRead *observed,
                             McdShadowRebuild *out)
{
    return rebuild_geometry(post_drain, MCD_EV_FADE_SKIPPED, expected, expected_bank_mask, observed, out);
}

static int geometry_matches(const McdEvidence *ev, const McdShadowExpectation *expected,
                            const McdShadowRead *observed)
{
    if (!distinct_bindings(expected) || !observed) return 0;
    for (unsigned i = 0; i < MCD_SHADOW_BANKS; ++i) {
        if (!bank_matches(ev, &expected->bank[i], &observed->bank[i])) return 0;
    }
    return 1;
}

int mcd_confirm_fullscreen_geometry(McdEvidence *ev,
                                    const McdShadowExpectation *expected,
                                    const McdShadowRead *observed)
{
    if (!ev) return 0;
    ev->fullscreen_bank_seq[0] = 0u;
    ev->fullscreen_bank_seq[1] = 0u;
    const uint32_t required = MCD_EV_FRAME_VALID | MCD_EV_IDENTITY_VALID | MCD_EV_RENDER_STATE_OK;
    if ((ev->flags & required) != required ||
        (ev->flags & MCD_EV_FADE_SKIPPED) != 0u || ev->shadow_local_dirty != 0u ||
        ev->frame_id == 0u || ev->evidence_seq == 0u || ev->identity_gen == 0u ||
        !geometry_matches(ev, expected, observed)) return 0;
    ev->fullscreen_bank_seq[0] = ev->evidence_seq;
    ev->fullscreen_bank_seq[1] = ev->evidence_seq;
    return 1;
}

int mcd_check_fade_geometry(const McdEvidence *ev, uint64_t after_evidence_seq,
                           const McdShadowExpectation *expected, uint32_t expected_bank_mask,
                           const McdShadowRead *observed)
{
    return healthy_geometry_evidence(ev, MCD_EV_FADE_SKIPPED) && ev->shadow_local_dirty <= 1u &&
           ev->evidence_seq > after_evidence_seq && expected_bank_mask == MCD_SHADOW_ALL_BANKS_MASK &&
           geometry_matches(ev, expected, observed);
}
