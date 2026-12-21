#include "menu_split_bank.h"

rb_result menu_split_bank_before_draw(rb_bank *bank, uint32_t view)
{
    if (view == 0u) return rb_begin_frame(bank);
    if (view != 1u) return RB_ARGUMENT;

    const rb_result result = rb_capture_p1(bank);
    return result == RB_OK ? rb_restore_base(bank) : result;
}

rb_result menu_split_bank_before_late(rb_bank *bank, MchBuildMode build)
{
    if (build == MCH_BUILD_FULLSCREEN || build == MCH_BUILD_SKIPPED) return RB_OK;
    if (build != MCH_BUILD_SPLIT) return RB_ARGUMENT;

    const rb_result result = rb_restore_p1(bank);
    return result == RB_OK ? rb_end_frame(bank) : result;
}
