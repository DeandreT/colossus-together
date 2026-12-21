#include "shadow_geometry.h"

enum { VIEWPORT_LIMIT = 2048 };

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
        width == 0u || width > VIEWPORT_LIMIT || height == 0u || height > VIEWPORT_LIMIT ||
        observed->width != width || observed->height != height ||
        observed->fbp != expected->fbp || observed->zbp != expected->zbp) return 0;

    /* Full-origin scissor has zero minima and inclusive maxima. XYOFFSET
     * centers the full viewport at 2048 in 12.4 fixed-point coordinates. */
    const uint64_t scissor = ((uint64_t)(width - 1u) << 16) |
                             ((uint64_t)(height - 1u) << 48);
    const uint64_t xyoffset = ((uint64_t)(VIEWPORT_LIMIT - width / 2u) << 4) |
                              ((uint64_t)(VIEWPORT_LIMIT - height / 2u) << 36);
    const uint64_t scissor_fields = UINT64_C(0x07ff07ff07ff07ff);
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
            (ctx->scissor.data & scissor_fields) != scissor) return 0;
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
    if (!expected || !observed || (ev->flags & required) != required ||
        (ev->flags & MCD_EV_FADE_SKIPPED) != 0u || ev->shadow_local_dirty != 0u ||
        ev->frame_id == 0u || ev->evidence_seq == 0u || ev->identity_gen == 0u ||
        expected->bank[0].binding_id == 0u || expected->bank[1].binding_id == 0u ||
        expected->bank[0].binding_id == expected->bank[1].binding_id) return 0;

    for (unsigned i = 0; i < MCD_SHADOW_BANKS; ++i) {
        if (!bank_matches(ev, &expected->bank[i], &observed->bank[i])) return 0;
    }
    ev->fullscreen_bank_seq[0] = ev->evidence_seq;
    ev->fullscreen_bank_seq[1] = ev->evidence_seq;
    return 1;
}
