/* SPDX-License-Identifier: MIT */
#include "hud_extra_restore.h"

static void put64(uint8_t *bytes, uint64_t value)
{
    for (unsigned i = 0; i < 8; ++i, value >>= 8) bytes[i] = (uint8_t)value;
}

static void ad(uint8_t *bytes, uint64_t reg, uint64_t value)
{
    put64(bytes, value);
    put64(bytes + 8, reg);
}

unsigned hud_extra_restore(void *storage, unsigned capacity_qw, unsigned hud_context,
                           const HudExtraShadow *shadow)
{
    if (!storage || ((uintptr_t)storage & 15u) || capacity_qw < HUD_EXTRA_RESTORE_QWORDS ||
        !shadow || (hud_context != 1u && hud_context != 2u) || shadow->context != hud_context)
        return 0;

    const uintptr_t dst = (uintptr_t)storage, src = (uintptr_t)shadow;
    if (dst <= src ? src - dst < 16u * HUD_EXTRA_RESTORE_QWORDS : dst - src < sizeof(*shadow))
        return 0;

    const uint32_t q = (uint32_t)(shadow->rgbaq >> 32) & UINT32_C(0x7fffffff);
    if (!q || q >= UINT32_C(0x7f800000)) return 0;

    uint8_t *bytes = storage;
    const unsigned bank = hud_context - 1u;
    ad(bytes, 0x47u + bank, shadow->test);
    ad(bytes + 16, 0x42u + bank, shadow->alpha);
    ad(bytes + 32, 0x46, shadow->colclamp);
    ad(bytes + 48, 0x00, shadow->effective_prim);
    ad(bytes + 64, 0x01, shadow->rgbaq);
    ad(bytes + 80, 0x1a, shadow->prmodecont);
    return HUD_EXTRA_RESTORE_QWORDS;
}
