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

#endif
