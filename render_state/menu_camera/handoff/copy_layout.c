#include "copy_layout.h"

enum {
    CT32_PAGE_WIDTH = 64,
    CT32_PAGE_HEIGHT = 32,
    VRAM_PAGES = 512,
    MAX_DIMENSION = 2048
};

static int same_binding(const MchCopyBinding *a, const MchCopyBinding *b)
{
    return a->layout_id == b->layout_id && a->source_id == b->source_id &&
           a->source_generation == b->source_generation && a->mode == b->mode;
}

CopyRoute copy_layout_plan(const MchState *handoff, const MchSourceLease *lease,
                           const CopySurface *surface, CopySplitPlan *out)
{
    if (!handoff || !lease || !surface || !out || handoff->phase != MCH_AWAIT_COPY ||
        !lease->lease_id || lease->lease_id != handoff->issued_lease_id) {
        return COPY_ROUTE_REJECTED;
    }

    const MchSubmission *prior = &handoff->record;
    const MchSubmission *frozen = &surface->submitted;
    if (frozen->frame_id != prior->frame_id || frozen->identity_gen != prior->identity_gen ||
        frozen->submission_id != prior->submission_id || frozen->build != prior->build ||
        lease->submission_id != prior->submission_id ||
        !same_binding(&frozen->copy, &prior->copy) || !same_binding(&lease->copy, &prior->copy)) {
        return COPY_ROUTE_REJECTED;
    }

    if (surface->layout == COPY_LAYOUT_SEPARATE && prior->copy.mode == MCD_MODE_FULLSCREEN) {
        if (prior->build == MCH_BUILD_FULLSCREEN) return COPY_ROUTE_FULLSCREEN;
        if (prior->build == MCH_BUILD_SKIPPED) return COPY_ROUTE_FADE_ONLY;
    }
    if (surface->layout != COPY_LAYOUT_SPLIT_CT32 || prior->build != MCH_BUILD_SPLIT ||
        prior->copy.mode != MCD_MODE_SPLIT) return COPY_ROUTE_REJECTED;

    const uint32_t width = surface->width;
    const uint32_t height = surface->height;
    if (width < CT32_PAGE_WIDTH || width > MAX_DIMENSION || width % CT32_PAGE_WIDTH ||
        height < 2u * CT32_PAGE_HEIGHT || height > MAX_DIMENSION ||
        height % (2u * CT32_PAGE_HEIGHT)) return COPY_ROUTE_REJECTED;

    const uint32_t half_height = height / 2u;
    const uint32_t half_pages = (width / CT32_PAGE_WIDTH) * (half_height / CT32_PAGE_HEIGHT);
    const uint32_t pages = 2u * half_pages;
    const uint32_t source = surface->source_page[0];
    const uint32_t destination = surface->destination_page;
    if (pages > VRAM_PAGES || source > VRAM_PAGES - pages || destination > VRAM_PAGES - pages ||
        surface->source_page[1] != source + half_pages ||
        (source < destination + pages && destination < source + pages)) {
        return COPY_ROUTE_REJECTED;
    }

    out->view[0] = (CopyRectangle){source, destination, 0, width, half_height};
    out->view[1] = (CopyRectangle){surface->source_page[1], destination, half_height, width, half_height};
    return COPY_ROUTE_SPLIT;
}
