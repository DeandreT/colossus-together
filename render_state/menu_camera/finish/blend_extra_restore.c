/* SPDX-License-Identifier: MIT */
#include "blend_extra_restore.h"

enum {
    GS_PRIM = 0x00, GS_RGBAQ = 0x01, GS_TEX0_1 = 0x06, GS_CLAMP_1 = 0x08,
    GS_TEX1_1 = 0x14, GS_PRMODECONT = 0x1a, GS_SCANMSK = 0x22, GS_ALPHA_1 = 0x42,
    GS_DTHE = 0x45, GS_COLCLAMP = 0x46, GS_TEST_1 = 0x47, GS_PABE = 0x49, GS_FBA_1 = 0x4a
};

static uint8_t *put_ad(uint8_t *bytes, uint64_t word, unsigned reg)
{
    for (unsigned i = 0; i < 8; ++i, word >>= 8) bytes[i] = (uint8_t)word;
    bytes[8] = (uint8_t)reg;
    for (unsigned i = 9; i < 16; ++i) bytes[i] = 0;
    return bytes + 16;
}

unsigned blend_extra_restore(void *storage, unsigned capacity_qw, unsigned blend_context,
                             const BlendExtraShadow *shadow)
{
    if (!storage || ((uintptr_t)storage & 15u) || capacity_qw < BLEND_EXTRA_RESTORE_QWORDS ||
        !shadow || (blend_context != 1 && blend_context != 2))
        return 0;

    const uintptr_t dst = (uintptr_t)storage, src = (uintptr_t)shadow;
    if (dst <= src ? src - dst < 16u * BLEND_EXTRA_RESTORE_QWORDS : dst - src < sizeof *shadow)
        return 0;

    const uint64_t tex0 = shadow->effective_tex0;
    const uint32_t q = (uint32_t)(shadow->rgbaq >> 32) & UINT32_C(0x7fffffff);
    /* PSMCT32 and CLD=0; preserve all the other effective TEX0 bits. */
    if (shadow->context != blend_context || ((tex0 >> 20) & 63u) || (tex0 >> 61) ||
        !q || q >= UINT32_C(0x7f800000))
        return 0;

    const unsigned bank = blend_context - 1u;
    /* Keep blend MTBA=0 for TEX0; TEX1 alone does not regenerate mip bases. */
    uint8_t *p = put_ad(storage, tex0, GS_TEX0_1 + bank);
    p = put_ad(p, shadow->tex1, GS_TEX1_1 + bank);
    p = put_ad(p, shadow->clamp, GS_CLAMP_1 + bank);
    p = put_ad(p, shadow->fba, GS_FBA_1 + bank);
    p = put_ad(p, shadow->pabe, GS_PABE);
    p = put_ad(p, shadow->dthe, GS_DTHE);
    p = put_ad(p, shadow->scanmsk, GS_SCANMSK);
    p = put_ad(p, shadow->test, GS_TEST_1 + bank);
    p = put_ad(p, shadow->alpha, GS_ALPHA_1 + bank);
    p = put_ad(p, shadow->colclamp, GS_COLCLAMP);
    p = put_ad(p, shadow->effective_prim, GS_PRIM);
    p = put_ad(p, shadow->rgbaq, GS_RGBAQ);
    put_ad(p, shadow->prmodecont, GS_PRMODECONT);
    return BLEND_EXTRA_RESTORE_QWORDS;
}
