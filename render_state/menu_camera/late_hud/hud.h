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

typedef struct { unsigned hp, grip; } HudFillWidths;
typedef enum {
    HUD_SNAPSHOT_MISSING = 0, HUD_SNAPSHOT_UNAVAILABLE, HUD_SNAPSHOT_INVALID, HUD_SNAPSHOT_DRAW
} HudSnapshotOutcome;
typedef struct {
    HudVitals vitals;
    int returned; /* Exact snapshot return. Vitals are authoritative only if nonzero. */
    HudFillWidths fills;
    HudSnapshotOutcome outcome;
} HudSnapshotResult;

/* Late-HUD plumbing: record the actual snapshot and its draw widths in
 * caller-owned storage, disjoint from the stream. Start with a zero record. */
int coop_draw_hud_recording(const HudCallbacks *, const void *state, HudSnapshotResult *);
#endif
