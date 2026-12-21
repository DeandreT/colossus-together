/* SPDX-License-Identifier: MIT */
#include "hud_packet.h"

enum { IDLE, WRITING, CLOSED, FAILED, TAKEN };

static void put64(uint8_t *bytes, uint64_t value)
{
    for (unsigned i = 0; i < 8; ++i, value >>= 8) bytes[i] = (uint8_t)value;
}

static uint64_t get64(const uint8_t *bytes)
{
    uint64_t value = 0;
    for (unsigned i = 8; i > 0; --i) value = (value << 8) | bytes[i - 1];
    return value;
}

void hud_packet_prepare(HudPacketWriter *w, void *storage, unsigned capacity_qw,
                        unsigned view, uint16_t offset_x, uint16_t offset_y)
{
    w->bytes = storage && capacity_qw && !((uintptr_t)storage & 15u) ? storage : 0;
    w->capacity_qw = capacity_qw;
    w->writes = 0;
    w->view = view;
    w->phase = IDLE;
    w->offset_x = offset_x;
    w->offset_y = offset_y;
    if (w->bytes) {
        put64(w->bytes, 0);
        put64(w->bytes + 8, 0);
    }
}

void hud_packet_begin(HudPacketWriter *w)
{
    w->phase = w->phase == IDLE && w->bytes && w->view <= 1 ? WRITING : FAILED;
}

void hud_packet_reg(HudPacketWriter *w, uint64_t reg, uint64_t value)
{
    if (w->phase != WRITING || w->writes + 1 >= w->capacity_qw ||
        w->writes + 1 >= HUD_PACKET_MAX_QWORDS) {
        w->phase = FAILED;
        return;
    }
    uint8_t *entry = w->bytes + HUD_PACKET_QWORD_BYTES * ++w->writes;
    put64(entry, value);
    put64(entry + 8, reg);
}

void hud_packet_end(HudPacketWriter *w)
{
    w->phase = w->phase == WRITING ? CLOSED : FAILED;
}

static int entry_is(const uint8_t *entry, uint64_t reg, uint64_t value)
{
    return get64(entry + 8) == reg && get64(entry) == value;
}

static uint32_t xy(const HudPacketWriter *w, unsigned x, unsigned y)
{
    return (uint16_t)(w->offset_x + 16u * x) |
           (uint32_t)(uint16_t)(w->offset_y + 16u * y) << 16;
}

static int rectangle(const HudPacketWriter *w, const uint8_t **next, const uint8_t *end,
                     unsigned x, unsigned y, unsigned width, unsigned height, uint64_t rgbaq)
{
    const uint8_t *p = *next;
    const uint32_t start = xy(w, x, y);
    if (end - p < 48 || !entry_is(p, 1, rgbaq) || !entry_is(p + 16, 5, start)) return 0;
    if (!width) {
        /* A present fill has a positive integer width. XYOFFSET may wrap. */
        const uint16_t pixels_16 = (uint16_t)(get64(p + 32) - start);
        if (!pixels_16 || pixels_16 > 120 * 16 || (pixels_16 & 15u)) return 0;
        width = pixels_16 / 16;
    }
    if (!entry_is(p + 32, 5, xy(w, x + width, y + height))) return 0;
    *next = p + 48;
    return 1;
}

static int fill(const HudPacketWriter *w, const uint8_t **p, const uint8_t *end,
                unsigned y, uint64_t rgbaq, const unsigned *width)
{
    const int present = *p < end && entry_is(*p, 1, rgbaq);
    if (width && (*width > 120 || present != (*width != 0))) return 0;
    return !present || rectangle(w, p, end, 16, y, width ? *width : 0, 7, rgbaq);
}

static int complete(const HudPacketWriter *w, const HudFillWidths *fills)
{
    const uint8_t *p = w->bytes + 16;
    const uint8_t *end = p + w->writes * 16;
    if (w->writes < 14u + 3u * w->view ||
        !entry_is(p, 0x47, 0) || !entry_is(p + 16, 0x1a, 1) ||
        !entry_is(p + 32, 0x46, 1) || !entry_is(p + 48, 0x42, 0x44) ||
        !entry_is(p + 64, 0, 0x46)) return 0;
    p += 80;
    if (!rectangle(w, &p, end, 16, 200, 120, 7, UINT64_C(0x3f80000040181818)) ||
        !rectangle(w, &p, end, 16, 210, 120, 7, UINT64_C(0x3f80000040181818))) return 0;
    if (!fill(w, &p, end, 200, UINT64_C(0x3f8000008030cf40), fills ? &fills->hp : 0) ||
        !fill(w, &p, end, 210, UINT64_C(0x3f800000802090ff), fills ? &fills->grip : 0)) return 0;
    if (!rectangle(w, &p, end, 7, 200, 3, 17, UINT64_C(0x3f80000080ffffff))) return 0;
    if (w->view &&
        !rectangle(w, &p, end, 12, 200, 2, 17, UINT64_C(0x3f80000080ffffff))) return 0;
    return p == end;
}

int hud_packet_take_matching(HudPacketWriter *w, unsigned context, const HudFillWidths *fills)
{
    const unsigned phase = w->phase;
    w->phase = TAKEN;
    if (phase == IDLE) return fills ? -1 : 0;
    if (phase != CLOSED || (context != 1u && context != 2u) || !complete(w, fills)) return -1;

    if (context == 2u) {
        /* complete() proved the original TEST_1, ALPHA_1 and PRIM entries. */
        put64(w->bytes + 1 * HUD_PACKET_QWORD_BYTES + 8, 0x48); /* TEST_2 */
        put64(w->bytes + 4 * HUD_PACKET_QWORD_BYTES + 8, 0x43); /* ALPHA_2 */
        put64(w->bytes + 5 * HUD_PACKET_QWORD_BYTES, 0x46u | (1u << 9)); /* PRIM.CTXT */
    }
    /* One PACKED A+D register, EOP=1, NLOOP excludes the tag. */
    put64(w->bytes + 8, 0x0e);
    put64(w->bytes, UINT64_C(0x1000000000008000) | w->writes);
    return (int)w->writes + 1;
}

int hud_packet_take_for_context(HudPacketWriter *w, unsigned context)
{
    return hud_packet_take_matching(w, context, NULL);
}

int hud_packet_take(HudPacketWriter *w)
{
    return hud_packet_take_for_context(w, 1u);
}
