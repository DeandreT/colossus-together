/* SPDX-License-Identifier: MIT */
#ifndef HUD_EXTRA_RESTORE_H
#define HUD_EXTRA_RESTORE_H

#include <stdint.h>

enum { HUD_EXTRA_RESTORE_QWORDS = 6 };

/* Complete legal pre-HUD numerical shadow. context names the TEST/ALPHA
 * pair. effective_prim is the full effective word, including attributes
 * accepted from PRMODE under AC=0, not necessarily the last PRIM write.
 * Its CTXT may differ from context. rgbaq is the effective A+D vertex
 * latch; its binary32 Q must be finite and nonzero. */
typedef struct {
    uint64_t test, alpha, prmodecont, colclamp, effective_prim, rgbaq;
    unsigned context;
} HudExtraShadow;

/* Encode six little-endian A+D payload QWs, without a tag. Returns six on
 * success; zero leaves storage untouched. Supply NULL shadow if unproved.
 *
 * The caller independently attests the chosen HUD context and a current
 * shadow of that context and the global words, without inferring missing
 * attributes. Keep one stable serialized owner, with no interleaved writers,
 * no primitive in progress, and a safe boundary before later draws. Storage
 * is aligned, writable, private, and disjoint from the shadow and all live
 * group data through last use.
 *
 * Call only for a positive, once-taken HUD packet. Keep the proven HUD AC=1
 * through the effective PRIM write; restore saved AC last. No PRMODE or kick
 * is emitted. Use a fresh nonempty GIFtag for subsequent work; this does not
 * preserve unpacker's temporary packed Q or reconstruct hidden state.
 * This neither packages the restore nor attests targets or issue authority. */
unsigned hud_extra_restore(void *storage, unsigned capacity_qw, unsigned hud_context,
                           const HudExtraShadow *shadow);

#endif
