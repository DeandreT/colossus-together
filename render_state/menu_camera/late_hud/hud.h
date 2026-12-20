#ifndef SOL_HUD_H
#define SOL_HUD_H
#include <stdint.h>
#include <stddef.h>
typedef struct { float hp, hp_max, grip, grip_max; } HudVitals;
/* snapshot must validate actor/bank lifetime and return zero on failure. No
 * implicit global-player fallback. Floats must be finite; invalid values hide HUD. */
typedef struct {
    int (*snapshot)(uint32_t actor, HudVitals *out);
    int (*get_layer)(void);
    void (*set_layer)(int);
    void (*chain_dc)(uint32_t dc);
    void (*begin)(void);
    void (*reg)(uint64_t reg, uint64_t value);
    void (*end)(void);
} HudCallbacks;
/* EE EABI: a0 = callbacks, a1 = render state. Returns 1 drawn, 0 skipped.
 * Run after per-view finish but before its drain, with no builder open.
 * State/DC/actor must be resident for the entire call. */
int coop_draw_hud(const HudCallbacks *, const void *state);
#endif
