/* SPDX-License-Identifier: MIT */
#ifndef BLEND_EXTRA_RESTORE_H
#define BLEND_EXTRA_RESTORE_H

#include <stdint.h>

enum { BLEND_EXTRA_RESTORE_QWORDS = 13 };

/* Independently current and fully defined legal pre-blend values.
 * context names the six banked words. effective_tex0 includes the effective
 * masked CPSM after any TEX2 write; only PSMCT32 with CLD=0 is supported.
 * effective_prim includes attributes accepted under AC=0 and may select
 * either bank. rgbaq is the A+D vertex latch with finite, nonzero Q. */
typedef struct {
    uint64_t effective_tex0, tex1, clamp, fba, test, alpha;
    uint64_t pabe, dthe, scanmsk, colclamp, effective_prim, rgbaq, prmodecont;
    unsigned context;
} BlendExtraShadow;

/* Encode 13 little-endian A+D payload QWs, no tag. Zero leaves output alone.
 * Supply NULL for missing or unproved shadow. Storage is 16-byte aligned,
 * writable, private and disjoint from the shadow and live group data.
 *
 * Use only after a positive blend packet for the actual verified context,
 * with MTBA=0 in that context and global AC=1 still in force. The caller
 * independently owns source and destination rights and the full setup and
 * restore, including FRAME, ZBUF, XYOFFSET and SCISSOR. Serialize this
 * group at an empty primitive boundary with no intervening register writes.
 * Keep it private until complete. Skip an unproved effect before issue;
 * hold uncertain work without reissue. This encoder cannot prove ownership,
 * order, hidden state or cache state and issues nothing.
 *
 * Start subsequent work with a fresh nonempty GIFtag and freshly provide
 * all position, UV or STQ, and other vertex attributes for that work. */
unsigned blend_extra_restore(void *storage, unsigned capacity_qw, unsigned blend_context,
                             const BlendExtraShadow *shadow);

#endif
