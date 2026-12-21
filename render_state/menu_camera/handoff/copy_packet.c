#include "copy_packet.h"

enum {
    GIF_AD = 0x0e,
    GS_BITBLTBUF = 0x50,
    GS_TRXPOS = 0x51,
    GS_TRXREG = 0x52,
    GS_TRXDIR = 0x53,
    GS_LOCAL_TO_LOCAL = 2
};

static void put_le64(uint8_t *out, uint64_t value)
{
    for (unsigned i = 0; i < 8; ++i) {
        out[i] = (uint8_t)value;
        value >>= 8;
    }
}

static void put_quadword(uint8_t *out, uint64_t low, uint64_t high)
{
    put_le64(out, low);
    put_le64(out + 8, high);
}

CopyRoute copy_packet_build(const MchState *handoff, const MchSourceLease *lease,
                            const CopySurface *surface, CopyPacket *out)
{
    if (!out) return COPY_ROUTE_REJECTED;

    CopySplitPlan plan;
    const CopyRoute route = copy_layout_plan(handoff, lease, surface, &plan);
    if (route != COPY_ROUTE_SPLIT) return route;

    /* DMA END with nine quadwords: one GIF tag and eight A+D writes. */
    uint8_t *packet = out->bytes;
    put_quadword(packet, UINT64_C(0x70000009), 0);
    put_quadword(packet + 16, UINT64_C(0x1000000000008008), GIF_AD);
    packet += 32;
    for (unsigned i = 0; i < 2; ++i, packet += 64) {
        const CopyRectangle *view = &plan.view[i];
        const uint64_t pitch = view->width / 64u;
        const uint64_t source_tbp = view->source_page * 32u;
        const uint64_t destination_tbp = view->destination_page * 32u;
        const uint64_t buffer = source_tbp | (pitch << 16) |
                                (destination_tbp << 32) | (pitch << 48);

        put_quadword(packet, buffer, GS_BITBLTBUF);
        put_quadword(packet + 16, (uint64_t)view->destination_y << 48, GS_TRXPOS);
        put_quadword(packet + 32, ((uint64_t)view->height << 32) | view->width, GS_TRXREG);
        put_quadword(packet + 48, GS_LOCAL_TO_LOCAL, GS_TRXDIR);
    }
    return route;
}
