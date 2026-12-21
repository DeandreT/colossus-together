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

static int matches_issued_copy(const MchState *handoff, const MchSourceLease *lease,
                               const MchSubmission *frozen)
{
    if (!handoff || !lease || handoff->phase != MCH_AWAIT_COPY ||
        !lease->lease_id || lease->lease_id != handoff->issued_lease_id) {
        return 0;
    }
    const MchSubmission *prior = &handoff->record;
    return frozen->frame_id == prior->frame_id && frozen->identity_gen == prior->identity_gen &&
           frozen->submission_id == prior->submission_id && frozen->build == prior->build &&
           lease->submission_id == prior->submission_id &&
           same_binding(&frozen->copy, &prior->copy) && same_binding(&lease->copy, &prior->copy);
}

static CopyRoute separate_route(const MchSubmission *prior)
{
    if (prior->copy.mode != MCD_MODE_FULLSCREEN) return COPY_ROUTE_REJECTED;
    if (prior->build == MCH_BUILD_FULLSCREEN) return COPY_ROUTE_FULLSCREEN;
    if (prior->build == MCH_BUILD_SKIPPED) return COPY_ROUTE_FADE_ONLY;
    return COPY_ROUTE_REJECTED;
}

static int disjoint_pages(uint32_t source, uint32_t destination, uint32_t pages)
{
    return pages <= VRAM_PAGES && source <= VRAM_PAGES - pages && destination <= VRAM_PAGES - pages &&
           (source + pages <= destination || destination + pages <= source);
}

CopyRoute copy_layout_plan(const MchState *handoff, const MchSourceLease *lease,
                           const CopySurface *surface, CopySplitPlan *out)
{
    if (!surface || !out || !matches_issued_copy(handoff, lease, &surface->submitted))
        return COPY_ROUTE_REJECTED;

    const MchSubmission *prior = &handoff->record;
    if (surface->layout == COPY_LAYOUT_SEPARATE) return separate_route(prior);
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
    if (!disjoint_pages(source, destination, pages) || surface->source_page[1] != source + half_pages) {
        return COPY_ROUTE_REJECTED;
    }

    out->view[0] = (CopyRectangle){source, destination, 0, width, half_height};
    out->view[1] = (CopyRectangle){surface->source_page[1], destination, half_height, width, half_height};
    return COPY_ROUTE_SPLIT;
}

CopyRoute copy_full_layout_plan(const MchState *handoff, const MchSourceLease *lease,
                                const CopyFullSurface *surface, const MchDisplayWindow *window,
                                const CopyFullDestination *destination, CopyRectangle *out)
{
    if (!surface || !window || !destination || !out ||
        !matches_issued_copy(handoff, lease, &surface->submitted) ||
        destination->submission_id != lease->submission_id || destination->lease_id != lease->lease_id ||
        !window->binding_id || !window->incarnation || !window->window_id ||
        destination->window.binding_id != window->binding_id ||
        destination->window.incarnation != window->incarnation ||
        destination->window.window_id != window->window_id) return COPY_ROUTE_REJECTED;

    const CopyRoute route = separate_route(&handoff->record);
    const CopyFullImage *source = &surface->source, *target = &surface->destination;
    const CopyFullImage *live = &destination->image;
    const uint32_t width = source->width, height = source->height;
    if (route == COPY_ROUTE_REJECTED ||
        source->format != COPY_FULL_FORMAT_CT32 || target->format != COPY_FULL_FORMAT_CT32 ||
        width < CT32_PAGE_WIDTH || width > MAX_DIMENSION || width % CT32_PAGE_WIDTH ||
        height < CT32_PAGE_HEIGHT || height > MAX_DIMENSION || height % CT32_PAGE_HEIGHT ||
        source->pitch != width || target->pitch != width ||
        target->width != width || target->height != height ||
        live->format != target->format || live->page != target->page ||
        live->width != target->width || live->height != target->height || live->pitch != target->pitch)
        return COPY_ROUTE_REJECTED;

    const uint32_t pages = (width / CT32_PAGE_WIDTH) * (height / CT32_PAGE_HEIGHT);
    if (!disjoint_pages(source->page, target->page, pages)) return COPY_ROUTE_REJECTED;

    *out = (CopyRectangle){source->page, target->page, 0, width, height};
    return route;
}
