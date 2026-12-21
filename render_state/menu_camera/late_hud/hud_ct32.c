/* SPDX-License-Identifier: MIT */
#include "hud_ct32.h"

enum { QW = HUD_PACKET_QWORD_BYTES, SCANMSK = 0x22, PABE = 0x49 };

static void put64(uint8_t *bytes, uint64_t value)
{
    for (unsigned i = 0; i < 8; ++i, value >>= 8) bytes[i] = (uint8_t)value;
}

static void ad(uint8_t *bytes, unsigned reg, uint64_t value)
{
    put64(bytes, value);
    put64(bytes + 8, reg);
}

int hud_ct32_take_matching(HudPacketWriter *writer, const HudCt32Proof *proof,
                           const HudFillWidths *fills)
{
    if (!writer) return -1;
    unsigned context = 0;
    if (proof && proof->shadow && proof->offset_x == writer->offset_x &&
        proof->offset_y == writer->offset_y && proof->pabe <= 1u &&
        (proof->scanmsk == 0u || proof->scanmsk == 2u || proof->scanmsk == 3u))
        context = proof->context;

    const int taken = hud_packet_take_matching(writer, context, fills);
    if (taken <= 0) return taken;

    const unsigned words = (unsigned)taken;
    uint8_t *const bytes = writer->bytes;
    /* Only a positive first take can have installed a private legacy tag. */
    ad(bytes, 0, 0);
    if (writer->capacity_qw < words + HUD_CT32_EXTRA_QWORDS ||
        hud_extra_restore(bytes + (words + 4u) * QW, HUD_EXTRA_RESTORE_QWORDS,
                          context, proof->shadow) != HUD_EXTRA_RESTORE_QWORDS)
        return -1;

    /* Open two QWs in front of the validated payload without touching its
     * context-specific words or the restore tail. */
    for (unsigned i = words * QW; i > QW;) {
        --i;
        bytes[i + 2u * QW] = bytes[i];
    }
    ad(bytes + QW, PABE, 0);
    ad(bytes + 2u * QW, SCANMSK, 0);
    ad(bytes + (words + 2u) * QW, PABE, proof->pabe);
    ad(bytes + (words + 3u) * QW, SCANMSK, proof->scanmsk);
    const unsigned total = words + HUD_CT32_EXTRA_QWORDS;
    ad(bytes, 0x0e, UINT64_C(0x1000000000008000) | (total - 1u));
    return (int)total;
}

int hud_ct32_take(HudPacketWriter *writer, const HudCt32Proof *proof)
{
    return hud_ct32_take_matching(writer, proof, NULL);
}
