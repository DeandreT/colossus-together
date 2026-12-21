#include "hud.h"
#if defined(__mips__)
_Static_assert(sizeof(void *) == 4 && sizeof(HudCallbacks) == 28, "EE long32 required");
#endif
/* Pin the R5900 quiet-LT encoding (function 0x34), not generic MIPS 0x3c.
 * No hidden condition-state dependency crosses this asm block. */
static int quiet_lt(float a, float b) {
#if defined(__mips__)
    int r;
    __asm__ volatile (".set push\n.set noreorder\n"
        "c.lt.s %1,%2\n"
        "bc1f 1f\n"
        "move %0,$0\n"
        "addiu %0,$0,1\n"
        "1:\n.set pop\n" : "=&r"(r) : "f"(a), "f"(b));
    return r;
#else
    return a < b;
#endif
}
static uint32_t word(const void *p, unsigned off) {
    return *(const uint32_t *)((const unsigned char *)p + off);
}
static int finite_value(float x) {
    union { float f; uint32_t u; } v;
    v.f = x;
    return (v.u & 0x7f800000u) != 0x7f800000u;
}
static int extent(float value, float maximum) {
    if (!finite_value(value) || !finite_value(maximum) || !quiet_lt(0.0f, maximum)) return -1;
    if (!quiet_lt(0.0f, value)) return 0;
    if (!quiet_lt(value, maximum)) return 120;
    return (int)((value / maximum) * 120.0f);
}
static uint64_t xy(unsigned x, unsigned y, uint32_t ox, uint32_t oy) {
    return (uint64_t)((ox + x * 16) & 65535) |
        ((uint64_t)((oy + y * 16) & 65535) << 16);
}
static void rect(const HudCallbacks *c, uint32_t ox, uint32_t oy,
                 unsigned x, unsigned y, unsigned w, unsigned h, uint32_t color) {
    if (!w) return;
    c->reg(1, ((uint64_t)0x3f800000 << 32) | color); /* RGBAQ, Q=1 */
    c->reg(5, xy(x,y,ox,oy));
    c->reg(5, xy(x+w,y+h,ox,oy));
}
int coop_draw_hud_recording(const HudCallbacks *c, const void *state, HudSnapshotResult *result) {
    HudVitals local;
    HudVitals *v = result ? &result->vitals : &local;
    uint32_t view, actor, dc, height, width, ox, oy, y;
    int hp, grip, layer;
    if (!c || !state || !c->snapshot || !c->get_layer || !c->set_layer ||
        !c->chain_dc || !c->begin || !c->reg || !c->end) return 0;
    view = word(state,0x14c);
    if (view > 1) return 0;
    actor = word(state,0x140 + view*4);
    dc = word(state,0xe4);
    width = word(state,0x14);
    height = word(state,0x18)/2;
    if (!actor || !dc || (dc & 15) || width < 144 || width > 2048 ||
        height < 32 || height > 1024) return 0;
    const int available = c->snapshot(actor, v);
    if (result) {
        result->returned = available;
        result->outcome = available ? HUD_SNAPSHOT_INVALID : HUD_SNAPSHOT_UNAVAILABLE;
    }
    if (!available) return 0;
    hp = extent(v->hp,v->hp_max);
    grip = extent(v->grip,v->grip_max);
    if (hp < 0 || grip < 0) return 0;
    if (result) {
        result->fills = (HudFillWidths){(unsigned)hp, (unsigned)grip};
        result->outcome = HUD_SNAPSHOT_DRAW;
    }
    /* DC stores a packed XYOFFSET GS value at +0x60. */
    ox = word((const void *)(uintptr_t)dc,0x60) & 65535;
    oy = word((const void *)(uintptr_t)dc,0x64) & 65535;
    y = height - 24 + (word(state,0xe0) ? 0 : view * height);
    layer = c->get_layer();
    c->set_layer(31);
    c->chain_dc(dc); /* FRAME/ZBUF/SCISSOR/XYOFFSET from active view */
    c->begin();
    c->reg(0x47,0); /* TEST_1: no alpha/date/z test */
    c->reg(0x1a,1); /* PRMODECONT: use PRIM */
    c->reg(0x46,1); /* COLCLAMP */
    c->reg(0x42,0x44); /* ALPHA: (Cs-Cd)*As/128+Cd */
    c->reg(0,0x46); /* SPRITE, flat, untextured, ABE=1, context 1 */
    rect(c,ox,oy,16,y,120,7,0x40181818);
    rect(c,ox,oy,16,y+10,120,7,0x40181818);
    rect(c,ox,oy,16,y,(unsigned)hp,7,0x8030cf40);
    rect(c,ox,oy,16,y+10,(unsigned)grip,7,0x802090ff);
    /* One/two white player ticks, outside the bars. */
    rect(c,ox,oy,7,y,3,17,0x80ffffff);
    if (view) rect(c,ox,oy,12,y,2,17,0x80ffffff);
    c->end();
    c->chain_dc(dc); /* restore cached ordinary render state after custom packet */
    c->set_layer(layer);
    return 1;
}

int coop_draw_hud(const HudCallbacks *c, const void *state) {
    return coop_draw_hud_recording(c, state, NULL);
}
