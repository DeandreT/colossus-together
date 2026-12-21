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

static void put_copy_header(uint8_t *packet, uint64_t writes)
{
    /* DMA END counts the GIF tag and its A+D writes. */
    put_quadword(packet, UINT64_C(0x70000001) + writes, 0);
    put_quadword(packet + 16, UINT64_C(0x1000000000008000) | writes, GIF_AD);
}

static void put_rectangle(uint8_t *packet, const CopyRectangle *view)
{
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

CopyRoute copy_packet_build(const MchState *handoff, const MchSourceLease *lease,
                            const CopySurface *surface, CopyPacket *out)
{
    if (!out) return COPY_ROUTE_REJECTED;

    CopySplitPlan plan;
    const CopyRoute route = copy_layout_plan(handoff, lease, surface, &plan);
    if (route != COPY_ROUTE_SPLIT) return route;

    put_copy_header(out->bytes, 8);
    for (unsigned i = 0; i < 2; ++i) put_rectangle(out->bytes + 32 + 64 * i, &plan.view[i]);
    return route;
}

CopyRoute copy_full_packet_build(const MchState *handoff, const MchSourceLease *lease,
                                 const CopyFullSurface *surface, const MchDisplayWindow *window,
                                 const CopyFullDestination *destination, CopyFullPacket *out)
{
    if (!out) return COPY_ROUTE_REJECTED;

    CopyRectangle rectangle;
    const CopyRoute route = copy_full_layout_plan(handoff, lease, surface, window, destination, &rectangle);
    if (route != COPY_ROUTE_FULLSCREEN && route != COPY_ROUTE_FADE_ONLY) return COPY_ROUTE_REJECTED;

    put_copy_header(out->bytes, 4);
    put_rectangle(out->bytes + 32, &rectangle);
    return route;
}
