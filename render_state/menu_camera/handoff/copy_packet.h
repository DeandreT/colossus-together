#ifndef COPY_PACKET_H
#define COPY_PACKET_H

#include "copy_layout.h"

enum { COPY_PACKET_BYTES = 160 };

typedef struct {
    _Alignas(16) uint8_t bytes[COPY_PACKET_BYTES];
} CopyPacket;

_Static_assert(sizeof(CopyPacket) == COPY_PACKET_BYTES, "copy packet size");
_Static_assert(_Alignof(CopyPacket) >= 16, "copy packet alignment");

/* Build from an issued handoff, its exact lease, and the frozen surface.
 * Supply a writable, correctly aligned CopyPacket that does not overlap
 * those immutable inputs. NULL output is rejected. Only COPY_ROUTE_SPLIT
 * writes the packet, in little-endian byte order. The caller owns the
 * storage, source retention, destination authorization, and copy lifetime.
 * This encodes data only; it does not submit or acknowledge the copy. */
CopyRoute copy_packet_build(const MchState *handoff, const MchSourceLease *lease,
                            const CopySurface *surface, CopyPacket *out);

enum { COPY_FULL_PACKET_BYTES = 96 };

typedef struct {
    _Alignas(16) uint8_t bytes[COPY_FULL_PACKET_BYTES];
} CopyFullPacket;

_Static_assert(sizeof(CopyFullPacket) == COPY_FULL_PACKET_BYTES, "full copy packet size");
_Static_assert(_Alignof(CopyFullPacket) >= 16, "full copy packet alignment");

/* Separate single-surface encoder; never a fallback from split. Only
 * FULLSCREEN or FADE_ONLY writes the aligned, non-overlapping output in
 * little-endian order. The exact issued lease and verified live destination
 * must match the frozen surface and window. This formats data only. */
CopyRoute copy_full_packet_build(const MchState *, const MchSourceLease *, const CopyFullSurface *,
                                 const MchDisplayWindow *window, const CopyFullDestination *,
                                 CopyFullPacket *out);

/* Opt-in split-only check. The independently verified window and destination
 * must name the exact issued submission and retained lease, and the full
 * CT32 destination (both halves) must match the frozen surface, with pitch
 * equal to width. All refusals return REJECTED without writing.
 * As above, supply separate aligned writable storage and coherent immutable
 * inputs. The caller owns exclusive access, scanout safety, suppression and
 * retention through completion. This establishes no rights and neither
 * issues nor acknowledges a copy. */
CopyRoute copy_split_packet_build_checked(const MchState *, const MchSourceLease *,
                                          const CopySurface *, const MchDisplayWindow *,
                                          const CopyFullDestination *, CopyPacket *out);

#endif
