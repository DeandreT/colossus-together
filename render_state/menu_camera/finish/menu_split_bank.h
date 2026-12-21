#ifndef MENU_SPLIT_BANK_H
#define MENU_SPLIT_BANK_H

#include "../../bank.h"
#include "menu_finish.h"

/* Call only at the corresponding menu_finish draw_view slot, before forwarding
 * the draw. View 0 requires a live bank whose rb_init succeeded and which is
 * idle after once-only maintenance. View 1 requires the same bank, after the
 * caller's first finish, HUD, drain and current checks. */
rb_result menu_split_bank_before_draw(rb_bank *bank, uint32_t view);

/* Call at late_packets before forwarding, or once after a staged split's
 * successful scene return and before any independent UI touches the ranges.
 * In the latter case verify current ownership and the bank's fence contract,
 * and abandon the continuation on failure. Do not call it again at late.
 * Use the same bank for split;
 * fullscreen and fade skip do not use it. A non-RB_OK result at either slot
 * must return failure to menu_finish without forwarding or attempting repair.
 * See the finish README for the caller's storage and fence obligations. */
rb_result menu_split_bank_before_late(rb_bank *bank, MchBuildMode build);

#endif
