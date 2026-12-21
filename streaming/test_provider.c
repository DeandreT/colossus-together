#include "provider.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define RAM_SIZE 0x220000u
#define S 0x100000u
#define GC 0x110000u
#define TABLE 0x120000u
#define DESC0 0x160000u
#define DESC1 0x160100u
#define RECTS0 0x161000u
#define RECTS1 0x162000u
#define P1 0x180000u
#define P2 0x190000u
#define COORDS 0x1c0000u
#define RECORD 0x1d0000u
#define BUFFER 0x200000u
#define EXECUTION 0x1f0000u
#define OTHER_EXECUTION 0x1f0100u

static unsigned char ram[RAM_SIZE];
static sp_provider p;
static sp_actor_ref refs[2];
static uint32_t current_thread, batch_calls, notices, policy_calls, submitted_cells;
static uint32_t current_execution, reads, resolutions;
static uint32_t native_args[7], bad_read, action;

static void put(uint32_t a, uint32_t v)
{
    assert(a <= RAM_SIZE - 4);
    ram[a] = (unsigned char)v; ram[a + 1] = (unsigned char)(v >> 8);
    ram[a + 2] = (unsigned char)(v >> 16); ram[a + 3] = (unsigned char)(v >> 24);
}

static uint32_t get(uint32_t a)
{
    assert(a <= RAM_SIZE - 4);
    return (uint32_t)ram[a] | (uint32_t)ram[a + 1] << 8 |
           (uint32_t)ram[a + 2] << 16 | (uint32_t)ram[a + 3] << 24;
}

static void half(uint32_t a, int32_t v)
{
    ram[a] = (unsigned char)v; ram[a + 1] = (unsigned char)((uint32_t)v >> 8);
}

static void real(uint32_t a, float f)
{
    union { float f; uint32_t u; } v;
    v.f = f; put(a, v.u);
}

static float number(uint32_t a)
{
    union { float f; uint32_t u; } v;
    v.u = get(a); return v.f;
}

static int reader(void *user, uint32_t a, void *out, uint32_t n)
{
    (void)user;
    ++reads;
    if (a == bad_read || a > RAM_SIZE || n > RAM_SIZE - a) return 0;
    memcpy(out, ram + a, n); return 1;
}

static int resolve(void *user, uint32_t slot, sp_actor_ref *out)
{
    (void)user; assert(slot < 2); ++resolutions; *out = refs[slot]; return 1;
}

static uint32_t thread(void *user) { (void)user; return current_thread; }
static uint32_t execution(void *user) { (void)user; return current_execution; }
static uint32_t layout(uint32_t actor) { return actor + 0x90; }

static void normalize(const float *pos, float *x, float *z)
{
    /* Test equivalent of G+245E0; real production entry is supplied, not this. */
    *x = (-pos[0] - number(S + 0x50)) / number(S + 0x40);
    *z = (-pos[2] - number(S + 0x54)) / number(S + 0x44);
}

static void rounded(const float *pos, int32_t *x, int32_t *z)
{
    float fx, fz;
    normalize(pos, &fx, &fz);
    *x = (int32_t)fx; *z = (int32_t)fz;
    if (fx - (float)*x >= 0.5f) ++*x;
    if (fz - (float)*z >= 0.5f) ++*z;
}

static int policy(uint32_t x, uint32_t z, uint32_t layer, uint32_t rx,
                  uint32_t rz, uint32_t cx, uint32_t cz)
{
    uint32_t d = get(TABLE + (z * 60 + x) * 24 + 16);
    uint32_t center = get(TABLE + (cz * 60 + cx) * 24 + 16);
    uint32_t mode = d ? get(d) : 0;
    int32_t near = (int32_t)get(S - 0x2c), far = near + (int32_t)get(S - 0x28);
    int32_t dx = (int32_t)x - (int32_t)rx, dz = (int32_t)z - (int32_t)rz;
    int close = dx >= -near && dx < near && dz >= -near && dz < near;
    ++policy_calls;
    if (action == 4) { action = 0; ++refs[1].generation; }
    if (mode == 1) return d == center;
    if ((mode == 2 || mode == 3) && d != center && !get(TABLE + (z * 60 + x) * 24 + 20)) return 0;
    if (!layer) return close;
    return !close && dx >= -far && dx < far && dz >= -far && dz < far;
}

static uint32_t original(uint32_t x, uint32_t z, uint32_t layer, uint32_t rx,
                         uint32_t rz, uint32_t cx, uint32_t cz)
{
    native_args[0] = x; native_args[1] = z; native_args[2] = layer;
    native_args[3] = rx; native_args[4] = rz; native_args[5] = cx; native_args[6] = cz;
    return 0x55u;
}

static void notified(void *user, sp_fault code)
{
    (void)user; assert(code != SP_OK); ++notices;
}

static uint32_t address(void *user, const void *ptr, uint32_t n)
{
    (void)user;
    assert(ptr == p.native_coords && n <= sizeof(p.native_coords));
    return BUFFER;
}

static uint32_t plan_tag(void)
{
    uint32_t i, tag = 0;
    for (i = 0; i < SU_MAX_CELLS; ++i)
        tag = tag * 33u + p.plan.desired[i] * 4u + p.plan.keep_p2[i];
    return tag;
}

static void position(uint32_t a, float x, float z);

static uint32_t batch(const sp_batch_args *args)
{
    uint32_t i, layer;
    assert(args->coords == BUFFER && args->count <= 256);
    assert(args->width && args->height && args->width <= 16 && args->height <= 16);
    assert(args->count <= args->width * args->height);
    assert(args->rounded_x == (uint32_t)p.actors[0].rounded_x);
    assert(args->rounded_z == (uint32_t)p.actors[0].rounded_z);
    assert(args->containing_x == (uint32_t)p.actors[0].containing_x);
    assert(args->containing_z == (uint32_t)p.actors[0].containing_z);
    assert(p.scope_active && p.busy && p.active_batch == p.batch_sequence && p.active_batch);
    assert(p.active_iteration == p.iteration && current_execution == EXECUTION);
    ++batch_calls;
    if (action == 1) { action = 0; ++refs[1].generation; }
    if (action == 2) { action = 0; sp_refresh_keep(&p); }
    if (action == 5) { action = 0; real(S + 0x50, -2900.0f); }
    if (action == 6) {
        uint32_t old_reads = reads, old_resolutions = resolutions;
        uint32_t old_tag = plan_tag(), nonce = p.active_batch;
        const uint32_t expected[7] = {11, 12, 1, 21, 22, 31, 32};
        action = 0;
        /* Simulated suspension: another ISYS coroutine runs on the exact
         * same kernel thread while the owner's batch frame remains live. */
        current_execution = OTHER_EXECUTION;
        assert(current_thread == p.config.owner_thread);
        assert(sp_predicate(&p, 11, 12, 1, 21, 22, 31, 32) == 0x55);
        assert(memcmp(native_args, expected, sizeof(expected)) == 0);
        assert(reads == old_reads && resolutions == old_resolutions);
        assert(p.fault == SP_OK && p.busy && p.scope_active);
        assert(p.active_batch == nonce && p.active_iteration == p.iteration && plan_tag() == old_tag);
        current_execution = EXECUTION;
        /* Owner resumes its original batch; subsequent normal iterations
         * below must still use the union override rather than the fallback. */
    }
    for (i = 0; i < args->count; ++i) {
        uint32_t x = p.native_coords[i].word[0], z = p.native_coords[i].word[1];
        assert(x >= args->min_x && x < args->min_x + args->width);
        assert(z >= args->min_z && z < args->min_z + args->height);
        assert(!p.native_coords[i].word[2] && !p.native_coords[i].word[3]);
        for (layer = 0; layer < 2; ++layer) {
            uint32_t a = TABLE + (z * 60 + x) * 24 + 8 + layer * 4;
            uint32_t enabled = sp_predicate(&p, x, z, layer, args->rounded_x,
                                          args->rounded_z, args->containing_x, args->containing_z);
            if (enabled && (get(a) & 15u) == 0) { put(a, 1); ++submitted_cells; }
        }
    }
    if (action == 3) { action = 0; return 0; }
    if (action == 7) {
        action = 0;
        /* Simulate P2 moving across a rounding boundary during suspension. */
        position(P2 + 0xa0, 45.75f, 30.25f);
    }
    return 1;
}

static void position(uint32_t a, float x, float z)
{
    real(a, 3000.0f - 100.0f * x); real(a + 4, 10.0f);
    real(a + 8, 3000.0f - 100.0f * z); real(a + 12, 1.0f);
}

static sp_config setup(void)
{
    sp_config c;
    memset(ram, 0, sizeof(ram)); memset(&c, 0, sizeof(c));
    put(S, 1); put(S + 8, TABLE); put(S + 0x38, 6); put(S + 0x3c, 6);
    real(S + 0x40, 100); real(S + 0x44, 100);
    put(S + 0x48, 60); put(S + 0x4c, 60);
    real(S + 0x50, -3000); real(S + 0x54, -3000);
    put(S - 0x2c, 1); put(S - 0x28, 2);
    refs[0].actor = P1; refs[0].generation = 7; refs[0].active = 1;
    refs[1].actor = P2; refs[1].generation = 11; refs[1].active = 1;
    put(P1 + 8, 9); put(P2 + 8, 9);
    put(P1 + 0x1c4, P1 + 0xa0); put(P2 + 0x1c4, P2 + 0xa0);
    position(GC + 0x340, 30.2f, 30.2f); position(P2 + 0xa0, 30.2f, 30.2f);
    current_thread = 9; current_execution = EXECUTION;
    batch_calls = notices = submitted_cells = policy_calls = bad_read = action = reads = resolutions = 0;
    memset(native_args, 0, sizeof(native_args));
    c.stream_state = S; c.gc_global = GC; c.width = c.height = 60; c.owner_thread = 9;
    c.owner_execution = EXECUTION; c.execution_id = execution;
    c.max_candidates = c.max_requests = 4096;
    c.read = reader; c.resolve = resolve; c.thread_id = thread; c.get_layout = layout;
    c.get_chip = rounded; c.get_chip_float = normalize; c.policy = policy;
    c.original_enable = original; c.batch = batch; c.buffer_address = address; c.on_fault = notified;
    assert(sp_init(&p, &c));
    return c;
}

static uint32_t cell(uint32_t x, uint32_t z) { return z * 60 + x; }

static void record(uint32_t x, uint32_t z, uint32_t layer)
{
    put(RECORD, x); put(RECORD + 4, z); put(RECORD + 8, layer);
    put(TABLE + cell(x, z) * 24 + layer * 4, RECORD);
    put(TABLE + cell(x, z) * 24 + 8 + layer * 4, 3);
}

static void basic(void)
{
    sp_config c;
    su_output solo;
    uint32_t calls;
    c = setup();
    /* Sanitized State-5 fixture values: actual pointed positions, not inline. */
    real(GC + 0x340, -295.3533935546875f); real(GC + 0x344, 12.141127586364746f);
    real(GC + 0x348, -278.3609924316406f);
    real(P2 + 0xa0, -292.8628845214844f); real(P2 + 0xa4, 9.778213500976562f);
    real(P2 + 0xa8, -281.9549255371094f);
    refs[1].active = 0;
    sp_begin(&p); sp_refresh_keep(&p);
    assert(p.fault == SP_OK && p.plan.desired_count == 36);
    solo = p.plan;
    refs[1].active = 1;
    assert(sp_init(&p, &c)); /* installer-owned rebind when registry activates */
    sp_begin(&p); sp_refresh_keep(&p);
    assert(p.fault == SP_OK && p.actors[0].rounded_x == 33 && p.actors[1].rounded_x == 33);
    assert(p.actors[0].containing_x == 32 && p.actors[1].containing_x == 32);
    assert(memcmp(solo.desired, p.plan.desired, sizeof(solo.desired)) == 0);
    assert(batch_calls == 0); /* refresh must not enqueue */
    sp_fallback(&p); calls = batch_calls;
    assert(calls && submitted_cells == 36 && p.submitted && !p.scope_active);
    sp_fallback(&p); assert(batch_calls == calls);
}

static void union_and_explicit(void)
{
    sp_config c = setup();
    uint8_t wanted[4096];
    sp_batch_args a;
    uint32_t x, z, n = 0, count;
    position(P2 + 0xa0, 45.2f, 30.2f);
    sp_begin(&p); sp_refresh_keep(&p);
    assert(p.plan.desired_count == 72 && p.fault == SP_OK);
    record(45, 30, 0); assert(sp_keep_record(&p, RECORD));
    sp_fallback(&p); assert(p.fault == SP_OK && submitted_cells == 71);
    /* Stationary P1, new iteration with moving P2 still submits via fallback. */
    position(P2 + 0xa0, 50.2f, 30.2f); count = batch_calls;
    sp_begin(&p); sp_fallback(&p);
    assert(p.fault == SP_OK && batch_calls > count && p.plan.desired[cell(50, 30)] == 0);
    setup(); position(P2 + 0xa0, 32.2f, 30.2f);
    sp_begin(&p); sp_refresh_keep(&p);
    assert(p.plan.desired[cell(31, 30)] == 0);
    memcpy(wanted, p.plan.desired, sizeof(wanted));
    position(GC + 0x340, 32.2f, 30.2f); position(P2 + 0xa0, 30.2f, 30.2f);
    sp_begin(&p); sp_refresh_keep(&p);
    assert(memcmp(wanted, p.plan.desired, sizeof(wanted)) == 0);
    c = setup(); (void)c;
    sp_begin(&p);
    for (z = 27; z < 33; ++z) for (x = 27; x < 33; ++x) {
        put(COORDS + n * 16, x); put(COORDS + n * 16 + 4, z); ++n;
    }
    a.coords = COORDS; a.count = n; a.min_x = a.min_z = 27; a.width = a.height = 6;
    a.rounded_x = a.rounded_z = a.containing_x = a.containing_z = 30;
    sp_submit(&p, &a);
    assert(p.fault == SP_OK && p.submitted && submitted_cells == 36);
    count = batch_calls; sp_fallback(&p); sp_submit(&p, &a); assert(batch_calls == count);
}

static void submit_iteration(int fallback)
{
    const sp_batch_args args = {COORDS, 1, 30, 30, 1, 1, 30, 30, 30, 30};
    put(COORDS, 30); put(COORDS + 4, 30);
    sp_begin(&p);
    if (fallback) sp_fallback(&p);
    else sp_submit(&p, &args);
    assert(batch_calls && p.submitted && p.fault == SP_OK);
}

static void post_batch_keep(int fallback)
{
    uint32_t layer, active;
    setup(); position(P2 + 0xa0, 45.25f, 30.25f);
    action = 7;
    submit_iteration(fallback);
    sp_refresh_keep(&p);
    for (layer = 0; layer < 2; ++layer) {
        record(42, 30, layer); assert(sp_keep_record(&p, RECORD)); /* pre-batch */
        record(48, 30, layer); assert(sp_keep_record(&p, RECORD)); /* refreshed */
        record(50, 30, layer); assert(!sp_keep_record(&p, RECORD)); /* neither */
    }
    sp_begin(&p);
    sp_refresh_keep(&p);
    for (layer = 0; layer < 2; ++layer) {
        record(42, 30, layer); assert(!sp_keep_record(&p, RECORD));
        record(48, 30, layer); assert(sp_keep_record(&p, RECORD));
    }
    assert(p.fault == SP_OK);

    for (active = 0; active < 2; ++active) {
        setup();
        refs[1].active = active;
        submit_iteration(fallback);
        for (layer = 0; layer < 2; ++layer) {
            record(50, 30, layer);
            assert(sp_keep_record(&p, RECORD));
            assert(p.fault == SP_NO_ITERATION);
        }
        sp_refresh_keep(&p);
        sp_begin(&p);
        assert(sp_keep_record(&p, RECORD));
        assert(p.fault == SP_NO_ITERATION && notices == 1);
    }
}

static void descriptor(uint32_t d, uint32_t r, uint32_t mode, uint32_t x, uint32_t z, uint32_t width)
{
    put(d, mode); put(d + 0x14, 1); put(d + 0x18, r);
    half(r, (int32_t)x); half(r + 2, (int32_t)z); half(r + 4, (int32_t)width); half(r + 6, 1);
    put(TABLE + cell(x, z) * 24 + 16, d);
}

static void modes_and_radii(void)
{
    setup(); position(GC + 0x340, 5.2f, 8.2f); position(P2 + 0xa0, 45.2f, 48.2f);
    descriptor(DESC0, RECTS0, 5, 5, 8, 3); descriptor(DESC1, RECTS1, 5, 45, 48, 2);
    sp_begin(&p); sp_refresh_keep(&p);
    assert(p.fault == SP_OK && p.plan.candidate_count == 5 && !batch_calls);
    record(45, 48, 1); assert(sp_keep_record(&p, RECORD));
    record(5, 8, 1); assert(!sp_keep_record(&p, RECORD));
    sp_fallback(&p); assert(p.fault == SP_OK && p.submitted);
    setup(); position(P2 + 0xa0, 40.2f, 40.2f);
    descriptor(DESC1, RECTS1, 3, 40, 40, 2);
    sp_begin(&p); sp_refresh_keep(&p); /* type3 unload-before-load */
    record(40, 40, 0); assert(sp_keep_record(&p, RECORD));
    assert(batch_calls == 0 && p.fault == SP_OK);
    /* P1 force-path radius changes are adopted without writing fog/globals. */
    put(S - 0x2c, 2); put(S - 0x28, 3);
    sp_refresh_keep(&p);
    assert(p.fault == SP_OK && p.actors[0].near_radius == 2 && p.actors[1].outer_band == 3);
    assert(get(S - 0x2c) == 2 && get(S - 0x28) == 3);
}

static void fallback_arguments_and_state5(void)
{
    uint32_t i;
    setup();
    assert(sp_predicate(&p, 11, 12, 1, 21, 22, 31, 32) == 0x55);
    { const uint32_t args[7] = {11, 12, 1, 21, 22, 31, 32};
      for (i = 0; i < 7; ++i) assert(native_args[i] == args[i]); }
    p.scope_active = 1; current_thread = 10;
    assert(sp_predicate(&p, 1, 2, 0, 3, 4, 5, 6) == 0x55);
    current_thread = 9; p.scope_active = 0;
    sp_begin(&p); sp_refresh_keep(&p);
    put(TABLE + cell(30, 30) * 24 + 8, 5);
    p.scope_active = 1;
    p.batch_sequence = p.active_batch = 1; p.active_iteration = p.iteration;
    assert(sp_predicate(&p, 30, 30, 0, 30, 30, 30, 30));
    put(TABLE + cell(30, 30) * 24 + 8, 3);
    assert(!sp_predicate(&p, 30, 30, 0, 30, 30, 30, 30));
    assert(p.plan.desired[cell(30, 30)] == 0);
    p.scope_active = p.active_batch = p.active_iteration = 0;
}

static void logical_execution_scope(void)
{
    uint32_t count;
    sp_config c = setup();
    sp_begin(&p); action = 6; sp_fallback(&p);
    assert(p.fault == SP_OK && p.submitted && submitted_cells == 36);
    assert(!p.busy && !p.scope_active && !p.active_batch && !p.active_iteration);
    assert(p.batch_sequence > 0);
    /* Expired nonce on the owner also cannot activate the override. */
    p.scope_active = 1; p.active_batch = p.batch_sequence + 1; p.active_iteration = p.iteration;
    count = resolutions;
    assert(sp_predicate(&p, 1, 2, 0, 3, 4, 5, 6) == 0x55);
    assert(resolutions == count && p.fault == SP_OK);
    /* A normal callback on a wrong coroutine is a placement fault, not an
     * apparent recursive call from the owner. Predicate is the exception. */
    assert(sp_init(&p, &c)); current_execution = OTHER_EXECUTION; sp_begin(&p);
    assert(p.fault == SP_EXECUTION);
    c = setup(); c.execution_id = 0; assert(!sp_init(&p, &c));
    c = setup(); c.owner_execution = 0; assert(!sp_init(&p, &c));
    c = setup(); c.owner_execution = EXECUTION + 1; assert(!sp_init(&p, &c));
    /* Original owner reentry test remains a hard fault, with nonce cleared
     * only when the suspended native invocation returns. */
    setup(); sp_begin(&p); action = 2; sp_fallback(&p);
    assert(p.fault == SP_REENTRY && !p.scope_active && !p.active_batch && !p.busy);
    setup(); sp_begin(&p); p.batch_sequence = UINT32_MAX; sp_fallback(&p);
    assert(p.fault == SP_BATCH && !batch_calls && !p.active_batch && !p.scope_active);
}

static void failures(void)
{
    sp_config c;
    uint32_t k;
    for (k = 1; k <= 5; ++k) {
        setup(); sp_begin(&p); action = k; sp_fallback(&p);
        assert(p.fault != SP_OK && notices == 1 && !p.scope_active && !p.busy && !p.active_batch);
        assert(sp_keep_record(&p, 0xffffffffu));
        sp_begin(&p); sp_fallback(&p); assert(notices == 1);
    }
    c = setup(); c.max_requests = 35; assert(sp_init(&p, &c));
    sp_begin(&p); sp_refresh_keep(&p);
    assert(p.fault == SP_CAPACITY && !batch_calls && sp_keep_record(&p, RECORD));
    setup(); descriptor(DESC1, RECTS1, 5, 30, 30, 2); put(DESC1 + 0x14, 513);
    sp_begin(&p); sp_refresh_keep(&p); assert(p.fault == SP_CAPACITY && !batch_calls);
    setup(); put(TABLE + cell(30, 30) * 24 + 16, DESC0); put(DESC0, 6);
    sp_begin(&p); sp_refresh_keep(&p); assert(p.fault == SP_MAP && !batch_calls);
    setup(); put(P2 + 0x1c4, 0x7fc00000u); sp_begin(&p);
    assert(p.fault != SP_OK && !p.snapshot_valid); /* pointer, not inline float */
    setup(); put(P2 + 0xa0, 0x7fc00000u); sp_begin(&p); assert(p.fault == SP_GEOMETRY);
    setup(); ram[P2 + 0x90 + 0x151] = 1; sp_begin(&p); assert(p.fault == SP_GEOMETRY);
    setup(); put(S + 0x40, 0); sp_begin(&p); assert(p.fault == SP_MAP);
    setup(); sp_begin(&p); ++refs[1].generation; sp_refresh_keep(&p);
    assert(p.fault == SP_GENERATION && sp_keep_record(&p, RECORD));
    setup(); sp_begin(&p); ++refs[1].generation; sp_begin(&p);
    assert(p.fault == SP_GENERATION && !p.scope_active && sp_keep_record(&p, RECORD));
    setup(); sp_begin(&p); put(S + 8, TABLE + 0x100); sp_begin(&p);
    assert(p.fault == SP_MAP && !batch_calls);
    setup(); bad_read = TABLE + 16; sp_begin(&p); sp_refresh_keep(&p); assert(p.fault == SP_READ);
    setup(); current_thread = 10; sp_begin(&p); assert(p.fault == SP_THREAD);
    setup(); sp_refresh_keep(&p); assert(p.fault == SP_NO_ITERATION);
    c = setup(); c.width = 4097; assert(!sp_init(&p, &c));
    c = setup(); c.on_fault = 0; assert(!sp_init(&p, &c));
    assert(!sp_ee_read(0, 0, &k, 4));
    assert(!sp_ee_read(0, SP_EE_END - 1, &k, 4));
}

typedef struct {
    su_output approved;
    uint8_t visited[SU_MAX_CELLS];
    unsigned calls, seen, base_batches;
    uint32_t iteration, desired, cancel, move_during_batch;
    int answer;
} decision_fixture;

static decision_fixture decision;

static int decide_plan(void *u, const su_output *plan, uint32_t iteration,
                       uint32_t width, uint32_t height)
{
    decision_fixture *d = u;
    assert(d == &decision && plan == &p.plan);
    assert(width == 60 && height == 60 && plan->cell_count == width * height);
    assert(iteration == p.iteration && iteration == d->iteration);
    assert(plan->desired_count == d->desired && p.plan_valid && p.busy);
    assert(!p.submitted && !p.scope_active && !p.active_batch && !p.active_iteration);
    assert(batch_calls == d->base_batches && !d->calls);
    ++d->calls;
    d->approved = *plan;
    if (d->cancel == 1) sp_refresh_keep(&p);
    if (d->cancel == 2) current_execution = OTHER_EXECUTION;
    if (d->cancel == 3) ++refs[1].generation;
    return d->answer;
}

static uint32_t verified_batch(const sp_batch_args *args)
{
    uint32_t i, first = batch_calls == decision.base_batches;
    uint32_t result;
    assert(decision.calls == 1 && memcmp(&p.plan, &decision.approved, sizeof(p.plan)) == 0);
    for (i = 0; i < args->count; ++i) {
        uint32_t index = cell(p.native_coords[i].word[0], p.native_coords[i].word[1]);
        assert(index < decision.approved.cell_count);
        assert(decision.approved.desired[index] <= 1 && !decision.visited[index]);
        decision.visited[index] = 1;
        ++decision.seen;
    }
    if (first && decision.move_during_batch) action = 6; /* Existing suspended-owner control. */
    result = batch(args);
    if (first && decision.move_during_batch) position(P2 + 0xa0, 30.2f, 30.2f);
    return result;
}

static sp_batch_args explicit_square(void)
{
    uint32_t x, z, n = 0;
    for (z = 27; z < 33; ++z) for (x = 27; x < 33; ++x) {
        put(COORDS + n * 16, x);
        put(COORDS + n * 16 + 4, z);
        ++n;
    }
    return (sp_batch_args){COORDS, n, 27, 27, 6, 6, 30, 30, 30, 30};
}

static void expected_decision(uint32_t desired, int answer)
{
    memset(&decision, 0, sizeof decision);
    decision.desired = desired;
    decision.iteration = p.iteration;
    decision.base_batches = batch_calls;
    decision.answer = answer;
}

static void checked(int fallback, const sp_batch_args *args, sp_admit_plan decide)
{
    if (fallback) sp_fallback_checked(&p, decide, &decision);
    else sp_submit_checked(&p, args, decide, &decision);
}

static void original_selection(int fallback)
{
    sp_config c = setup();
    const sp_batch_args args = explicit_square();
    const uint32_t keep_corner = cell(33, 33);
    c.batch = verified_batch;
    assert(sp_init(&p, &c));
    position(P2 + 0xa0, 31.2f, 31.2f);
    sp_begin(&p);
    expected_decision(47, 1);
    decision.move_during_batch = 1;
    sp_refresh_keep(&p);
    assert(!decision.calls && !batch_calls);
    checked(fallback, &args, decide_plan);
    assert(p.fault == SP_OK && p.submitted && !p.admission_denied);
    assert(decision.seen == 47 && submitted_cells == 47 && batch_calls == 4);
    assert(p.plan.desired_count == 47 && p.keep_stale && p.prior_keep_valid);
    assert(!p.scope_active && !p.active_batch && !p.active_iteration && !p.busy);
    sp_refresh_keep(&p);
    assert(p.fault == SP_OK && !p.keep_stale && p.plan.desired_count == 36 && p.iteration == 1);
    assert(decision.approved.desired_count == 47 && decision.approved.desired[keep_corner] <= 1);
    assert(p.plan.desired[keep_corner] == SU_NONE && p.plan.keep_p2[keep_corner] == SU_KEEP_BOTH);
    checked(!fallback, &args, decide_plan);
    sp_submit(&p, &args);
    sp_fallback(&p);
    assert(decision.calls == 1 && batch_calls == 4);
}

static void expect_keep(uint32_t x, uint32_t z, uint32_t keep)
{
    for (uint32_t layer = 0; layer < 2; ++layer) {
        record(x, z, layer);
        assert(sp_keep_record(&p, RECORD) == keep);
        assert(p.fault == SP_OK);
    }
}

static void unload_first_keep(int empty_submit)
{
    setup();
    position(P2 + 0xa0, 40.2f, 40.2f);
    descriptor(DESC1, RECTS1, 3, 40, 40, 2);
    put(TABLE + cell(37, 40) * 24 + 16, DESC1);
    sp_begin(&p);
    sp_refresh_keep(&p);
    expect_keep(37, 40, 1); /* Type-3 retention beyond the selection rectangle. */

    put(S - 0x2c, empty_submit ? 0 : 1);
    put(S - 0x28, 0); /* A supported force-path radius shrink. */
    if (empty_submit) {
        expected_decision(0, 0);
        sp_fallback_checked(&p, decide_plan, &decision);
        assert(p.submitted && !p.plan.desired_count && !decision.calls && !batch_calls);
        expect_keep(37, 40, 1); /* No tile, so no refresh is required yet. */
    }
    sp_refresh_keep(&p);
    expect_keep(37, 40, 1);
    assert(!batch_calls && !p.keep_stale);
    sp_begin(&p);
    sp_refresh_keep(&p);
    expect_keep(37, 40, 0);
}

static void empty_edge_keep(int fallback, int prior_refresh)
{
    const sp_batch_args args = {COORDS, 0, 59, 25, 1, 1, 60, 25, 59, 25};
    setup();
    position(GC + 0x340, 59.75f, 25.25f);
    position(P2 + 0xa0, prior_refresh == 2 ? 57.25f : 59.75f, 25.25f);
    put(S - 0x28, 0);
    sp_begin(&p);
    if (prior_refresh == 2) {
        sp_refresh_keep(&p);
        expect_keep(57, 25, 1); /* Nonzero history away from the edge. */
        position(P2 + 0xa0, 59.75f, 25.25f);
    }
    if (prior_refresh) {
        put(S - 0x2c, 0);
        sp_refresh_keep(&p);
        expect_keep(59, 25, 0); /* Initialize history without the edge bit. */
        put(S - 0x2c, 1);
    }
    assert(p.actors[1].rounded_x == 60 && p.actors[1].containing_x == 59);

    const uint32_t before = policy_calls;
    expected_decision(0, 0);
    checked(fallback, &args, decide_plan);
    assert(p.fault == SP_OK && p.submitted && !p.keep_stale && !p.admission_denied);
    assert(!p.plan.candidate_count && !p.plan.desired_count && policy_calls == before);
    assert(!decision.calls && !batch_calls);
    expect_keep(59, 25, 1); /* Retention includes the column selection omits. */

    put(S - 0x2c, 0);
    sp_refresh_keep(&p);
    expect_keep(59, 25, 1);
    expect_keep(57, 25, prior_refresh == 2);
    sp_begin(&p);
    sp_refresh_keep(&p);
    expect_keep(59, 25, 0);
    expect_keep(57, 25, 0);
    assert(!decision.calls && !batch_calls && policy_calls == before);
}

static void checked_keep_history(void)
{
    sp_config c = setup();
    c.batch = verified_batch;
    assert(sp_init(&p, &c));
    position(P2 + 0xa0, 40.2f, 40.2f);
    sp_begin(&p);
    sp_refresh_keep(&p);
    expect_keep(37, 40, 1);
    put(S - 0x28, 0);
    position(P2 + 0xa0, 50.2f, 50.2f);
    sp_refresh_keep(&p);
    expect_keep(50, 50, 1);
    position(P2 + 0xa0, 45.25f, 30.25f);
    sp_refresh_keep(&p);
    expect_keep(45, 30, 1);
    expect_keep(37, 40, 1);
    expect_keep(50, 50, 1);
    expect_keep(42, 30, 0);

    put(S - 0x28, 2); /* Observe additional interest in the actual dispatch plan. */
    expected_decision(72, 1);
    action = 7; /* Existing synthetic movement during the batch. */
    sp_fallback_checked(&p, decide_plan, &decision);
    assert(p.fault == SP_OK && p.submitted && p.keep_stale && decision.calls == 1);
    assert(batch_calls && decision.seen == 72);
    assert(!decision.approved.keep_p2[cell(37, 40)]);
    assert(!decision.approved.keep_p2[cell(50, 50)]);
    assert(decision.approved.desired[cell(37, 40)] == SU_NONE);
    assert(decision.approved.keep_p2[cell(42, 30)] == SU_KEEP_BOTH);

    position(P2 + 0xa0, 50.2f, 40.2f);
    sp_refresh_keep(&p);
    expect_keep(37, 40, 1); /* Explicit pre-batch refresh. */
    expect_keep(50, 50, 1); /* Independent intermediate explicit sample. */
    expect_keep(42, 30, 1); /* First tile's selection, outside earlier samples. */
    expect_keep(48, 30, 1); /* Verified batch-return sample. */
    expect_keep(50, 40, 1); /* Explicit post-batch refresh. */
    expect_keep(55, 55, 0);
    sp_begin(&p);
    sp_refresh_keep(&p);
    expect_keep(37, 40, 0);
    expect_keep(50, 50, 0);
    expect_keep(42, 30, 0);
    expect_keep(48, 30, 0);
    expect_keep(50, 40, 1);
}

static void refused(int fallback, sp_admit_plan decide, int answer)
{
    setup();
    const sp_batch_args args = explicit_square();
    sp_begin(&p);
    expected_decision(36, answer);
    checked(fallback, &args, decide);
    assert(p.plan_valid && p.plan.desired_count == 36 && p.admission_denied);
    assert(p.fault == SP_OK && !notices && !p.submitted && !p.keep_stale && !p.batch_sequence);
    assert(!p.scope_active && !p.active_batch && !p.active_iteration && !p.busy);
    assert(decision.calls == (decide != NULL) && !batch_calls && !submitted_cells);
    assert(!p.plan.keep_p2[cell(50, 50)]);
    uint32_t reads_before = reads;
    assert(sp_keep_record(&p, UINT32_MAX) == 1 && reads == reads_before);
    const uint32_t policy_before = policy_calls;
    sp_submit(&p, &args);
    sp_fallback(&p);
    checked(!fallback, &args, decide_plan);
    assert(policy_calls == policy_before && !batch_calls && decision.calls == (decide != NULL));

    sp_refresh_keep(&p);
    record(50, 50, 0);
    assert(p.admission_denied && sp_keep_record(&p, RECORD) == 1);
    checked(fallback, &args, decide_plan);
    assert(p.fault == SP_OK && !batch_calls && decision.calls == (decide != NULL));
    sp_begin(&p);
    expected_decision(36, 1);
    checked(fallback, &args, decide_plan);
    assert(!p.admission_denied && p.submitted && decision.calls == 1 && submitted_cells == 36);
}

static void solo_empty_and_next_iteration(void)
{
    sp_batch_args args = explicit_square();
    setup();
    refs[1].active = 0;
    sp_begin(&p);
    args.count = 0;
    expected_decision(0, 0);
    sp_submit_checked(&p, &args, decide_plan, &decision);
    assert(p.submitted && !p.admission_denied && !decision.calls && !batch_calls);
    sp_refresh_keep(&p);
    sp_fallback_checked(&p, decide_plan, &decision);
    assert(p.plan.desired_count == 36 && !decision.calls && !batch_calls);
    sp_begin(&p);
    expected_decision(36, 1);
    sp_fallback_checked(&p, decide_plan, &decision);
    assert(p.submitted && decision.calls == 1 && submitted_cells == 36 && p.fault == SP_OK);
    /* Checked approval still carries the existing post-batch refresh obligation. */
    assert(sp_keep_record(&p, RECORD) && p.fault == SP_NO_ITERATION);

    setup();
    refs[1].active = 0;
    put(S - 0x2c, 0);
    put(S - 0x28, 0);
    sp_begin(&p);
    sp_fallback_checked(&p, NULL, NULL);
    assert(p.submitted && !p.admission_denied && !batch_calls && p.fault == SP_OK);
}

static void callback_and_batch_failures(void)
{
    const sp_fault expected[] = {SP_REENTRY, SP_EXECUTION, SP_GENERATION};
    for (uint32_t i = 0; i < 3; ++i) {
        setup();
        sp_begin(&p);
        expected_decision(36, 1);
        decision.cancel = i + 1;
        sp_fallback_checked(&p, decide_plan, &decision);
        assert(decision.calls == 1 && !batch_calls && p.fault == expected[i]);
        assert(notices == 1 && !p.busy && !p.scope_active && sp_keep_record(&p, RECORD));
    }
    setup();
    sp_begin(&p);
    expected_decision(36, 1);
    action = 3; /* Existing batch fixture faults after some work was emitted. */
    sp_fallback_checked(&p, decide_plan, &decision);
    assert(decision.calls == 1 && batch_calls == 1 && submitted_cells > 0);
    assert(!p.scope_active && !p.submitted && p.fault == SP_BATCH);
    sp_fallback(&p);
    assert(batch_calls == 1 && notices == 1 && sp_keep_record(&p, RECORD));
}

enum {
    BOUNDARY_RETURN, BOUNDARY_FINAL, BOUNDARY_STILL, BOUNDARY_MODE5,
    BOUNDARY_DESCRIPTOR, BOUNDARY_BAD_POINT, BOUNDARY_BAD_CELL
};
static unsigned boundary_case, boundary_policy_calls;

static uint32_t boundary_batch(const sp_batch_args *args)
{
    const int first = batch_calls == 0;
    assert(args->min_x == (first ? 0u : 16u) && args->min_z == 0 &&
           args->count == (first ? 30u : 6u));
    if (first) boundary_policy_calls = policy_calls;
    assert(policy_calls == boundary_policy_calls && !p.admission_denied);
    assert(verified_batch(args) == 1); /* Exact approved plan and real predicate. */
    if (boundary_case == BOUNDARY_STILL) return 1;
    if (first) {
        if (boundary_case == BOUNDARY_BAD_POINT) {
            put(P2 + 0xa0, 0x7fc00000u);
        } else if (boundary_case == BOUNDARY_BAD_CELL) {
            bad_read = TABLE + cell(17, 7) * 24 + 16;
            position(P2 + 0xa0, 14.515625f, 7.25f);
        } else if (boundary_case == BOUNDARY_MODE5) {
            /* The center and row list are new, even without a position change. */
            descriptor(DESC1, RECTS1, 5, 54, 7, 2);
            put(TABLE + cell(14, 7) * 24 + 16, DESC1);
        } else if (boundary_case == BOUNDARY_DESCRIPTOR) {
            /* Cross a containing-cell boundary with the same rounded chip.
             * The new mode-3 center only retains matching descriptors. */
            descriptor(DESC1, RECTS1, 3, 15, 7, 1);
            put(TABLE + cell(17, 7) * 24 + 16, DESC1);
            position(P2 + 0xa0, 15.015625f, 7.25f);
        } else {
            position(P2 + 0xa0, 14.515625f, 7.25f);
        }
    } else {
        if (boundary_case == BOUNDARY_MODE5)
            put(TABLE + cell(14, 7) * 24 + 16, 0);
        if (boundary_case == BOUNDARY_DESCRIPTOR) {
            put(TABLE + cell(15, 7) * 24 + 16, 0);
            /* Keep the mask's old interest even though the candidate changes. */
            put(TABLE + cell(17, 7) * 24 + 16, DESC0);
        }
        position(P2 + 0xa0, boundary_case == BOUNDARY_FINAL ? 13.484375f :
                 boundary_case == BOUNDARY_DESCRIPTOR ? 14.96875f : 14.46875f, 7.25f);
    }
    return 1;
}

static void keep_both(uint32_t x, int retained)
{
    for (uint32_t layer = 0; layer < 2; ++layer) {
        record(x, 7, layer);
        assert(sp_keep_record(&p, RECORD) == (uint32_t)retained);
    }
}

static void batch_return_keeps(void)
{
    const sp_batch_args args = {COORDS, 1, 0, 0, 16, 16, 14, 7, 14, 7};
    for (boundary_case = BOUNDARY_RETURN; boundary_case <= BOUNDARY_BAD_CELL; ++boundary_case) {
        sp_config c = setup();
        const int descriptor_step = boundary_case == BOUNDARY_DESCRIPTOR;
        c.batch = boundary_batch;
        assert(sp_init(&p, &c));
        position(GC + 0x340, 14.484375f, 7.25f);
        position(P2 + 0xa0, descriptor_step ? 14.984375f : 14.484375f, 7.25f);
        if (descriptor_step) {
            /* Exclude x=17 from the initial mode-0 keep and selection
             * even though P2 rounds to 15. P1 still supplies x=11..16. */
            descriptor(DESC0, RECTS0, 3, 17, 7, 1);
            for (uint32_t z = 4; z < 10; ++z)
                put(TABLE + cell(17, z) * 24 + 16, DESC0);
        }
        put(COORDS, 14); put(COORDS + 4, 7);
        sp_begin(&p);
        expected_decision(36, 1);
        if (descriptor_step || boundary_case == BOUNDARY_MODE5)
            sp_fallback_checked(&p, decide_plan, &decision);
        else
            sp_submit_checked(&p, &args, decide_plan, &decision);
        assert(decision.calls == 1 && policy_calls == boundary_policy_calls);
        assert(!p.scope_active && !p.active_batch && !p.active_iteration && !p.busy);
        if (boundary_case >= BOUNDARY_BAD_POINT) {
            const sp_fault expected = boundary_case == BOUNDARY_BAD_POINT ? SP_GEOMETRY : SP_READ;
            assert(batch_calls == 1 && !p.submitted && p.fault == expected && notices == 1);
            sp_refresh_keep(&p); sp_begin(&p);
            keep_both(50, 1);
            assert(p.fault == expected && notices == 1 && batch_calls == 1);
            continue;
        }
        assert(batch_calls == 2 && p.submitted && p.keep_stale && p.fault == SP_OK);
        assert(!memcmp(&p.plan, &decision.approved, sizeof(p.plan)));
        if (boundary_case == BOUNDARY_FINAL)
            position(P2 + 0xa0, 14.46875f, 7.25f); /* Last return differed from final refresh. */
        sp_refresh_keep(&p);
        assert(!p.keep_stale && p.fault == SP_OK && batch_calls == 2 && decision.calls == 1);
        keep_both(11, !descriptor_step);
        keep_both(17, boundary_case == BOUNDARY_RETURN || boundary_case == BOUNDARY_FINAL ||
                      descriptor_step);
        keep_both(10, boundary_case == BOUNDARY_FINAL);
        keep_both(54, boundary_case == BOUNDARY_MODE5);
        keep_both(56, 0);
        if (boundary_case == BOUNDARY_STILL)
            assert(!memcmp(p.plan.keep_p2, decision.approved.keep_p2, sizeof(p.plan.keep_p2)));
        sp_begin(&p);
        sp_refresh_keep(&p);
        keep_both(54, 0);
        keep_both(10, 0);
        keep_both(17, 0);
        assert(p.fault == SP_OK);
    }
}

static const sp_batch_args deferral_args = {COORDS, 1, 10, 10, 1, 1, 10, 10, 10, 10};
static struct {
    unsigned credits, gates, move_after_first, fail_at, lose_sample_at;
    int change_owner;
} tile_run;

static int decide_tile(void *u, const su_tile *tile, uint32_t iteration, uint32_t last)
{
    assert(u == &decision && decision.calls == 1 && iteration == p.iteration);
    assert(p.busy && !p.scope_active && !p.active_batch && !p.active_iteration);
    assert(last == (batch_calls == decision.base_batches ? 0 : p.batch_sequence));
    assert(p.batch_sequence == batch_calls && !memcmp(&p.plan, &decision.approved, sizeof p.plan));
    assert(tile == &p.tile && tile->count && tile->width <= 16 && tile->height <= 16);
    for (uint32_t i = 0; i < tile->count; ++i) {
        const uint32_t x = (uint32_t)tile->coords[i].x, z = (uint32_t)tile->coords[i].z;
        assert(p.native_coords[i].word[0] == x && p.native_coords[i].word[1] == z);
        assert(decision.approved.desired[cell(x, z)] == 0);
    }
    ++tile_run.gates;
    if (tile_run.change_owner) current_execution = OTHER_EXECUTION;
    return tile_run.credits != 0;
}

static uint32_t deferral_batch(const sp_batch_args *args)
{
    assert(tile_run.credits);
    --tile_run.credits; /* Spend the synthetic reserve independently of the plan. */
    assert(verified_batch(args) == 1);
    if (tile_run.move_after_first && batch_calls == 1) position(P2 + 0xa0, 47.25f, 41.25f);
    if (tile_run.lose_sample_at == batch_calls) bad_read = P2 + 0xa0;
    return tile_run.fail_at != batch_calls;
}

static void guarded(int fallback, sp_admit_tile tile)
{
    if (fallback) sp_fallback_checked_tiles(&p, decide_plan, tile, &decision);
    else sp_submit_checked_tiles(&p, &deferral_args, decide_plan, tile, &decision);
}

static void deferral_setup(int fallback, unsigned credits)
{
    sp_config c = setup();
    c.batch = deferral_batch;
    assert(sp_init(&p, &c));
    memset(&tile_run, 0, sizeof tile_run);
    tile_run.credits = credits;
    put(COORDS, 10); put(COORDS + 4, 10);
    put(S - 0x28, 0);
    position(GC + 0x340, 10.25f, 10.25f);
    position(P2 + 0xa0, 51.25f, 43.25f);
    sp_begin(&p); sp_refresh_keep(&p);
    position(P2 + 0xa0, 32.25f, 32.25f);
    sp_refresh_keep(&p);
    expected_decision(fallback ? 8 : 5, 1); /* Five tiles; one or four cells in the first. */
}

static void check_held_routes(unsigned state, unsigned prefix)
{
    const unsigned iteration = p.iteration, gates = tile_run.gates, plans = decision.calls;
    assert(p.admission_denied == state && !p.submitted && p.fault == SP_OK);
    sp_refresh_keep(&p);
    assert(sp_keep_record(&p, UINT32_MAX) == 1);
    guarded(0, decide_tile); guarded(1, decide_tile);
    checked(0, &deferral_args, decide_plan); checked(1, &deferral_args, decide_plan);
    sp_submit(&p, &deferral_args); sp_fallback(&p);
    assert(p.iteration == iteration && p.admission_denied == state && p.fault == SP_OK &&
           !p.submitted && batch_calls == prefix && p.batch_sequence == prefix &&
           tile_run.gates == gates && decision.calls == plans && !notices);
}

static void defer_checked_tiles(int fallback, unsigned prefix)
{
    deferral_setup(fallback, prefix);
    tile_run.move_after_first = prefix == 4; /* Separate return-only sample on final veto. */
    guarded(fallback, decide_tile);
    const unsigned state = prefix ? SP_ADMISSION_PARTIAL : SP_ADMISSION_DENIED;
    assert(p.admission_denied == state && !p.submitted && p.fault == SP_OK && !notices &&
           !p.busy && !p.scope_active && !p.active_batch && !p.active_iteration);
    const unsigned issued = prefix ? (fallback ? 4 : 1) + prefix - 1 : 0;
    assert(batch_calls == prefix && p.batch_sequence == prefix && submitted_cells == issued &&
           p.keep_stale == (prefix != 0) && tile_run.gates == prefix + 1 && decision.calls == 1);
    assert(!decision.approved.keep_p2[cell(51, 43)] && p.prior_keep_p2[cell(51, 43)] == SU_KEEP_BOTH);
    assert(p.prior_keep_p2[cell(32, 32)] == SU_KEEP_BOTH);
    if (prefix == 4) assert(p.prior_keep_p2[cell(47, 41)] == SU_KEEP_BOTH);

    position(P2 + 0xa0, 49.25f, 39.25f);
    tile_run.credits = 5; /* The reserve returning does not clear the stop. */
    check_held_routes(state, prefix);
    if (prefix == 4) assert(p.plan.keep_p2[cell(47, 41)] == SU_KEEP_BOTH);
    if (prefix) {
        sp_begin(&p);
        assert(p.iteration == 1 && p.admission_denied == SP_ADMISSION_PARTIAL);
        assert(!sp_reconcile_partial(&p, 1, prefix, 0) &&
               !sp_reconcile_partial(&p, 1, prefix, 2) &&
               !sp_reconcile_partial(&p, 0, prefix, 1) &&
               !sp_reconcile_partial(&p, 1, prefix + 1, 1));
        assert(sp_reconcile_partial(&p, 1, prefix, 1));
        assert(!sp_reconcile_partial(&p, 1, prefix, 1)); /* Receipt is single-use. */
        check_held_routes(SP_ADMISSION_RECONCILED, prefix);
    } else {
        assert(!sp_reconcile_partial(&p, 1, 0, 1));
    }
    sp_begin(&p);
    assert(p.iteration == 2 && !p.admission_denied && !p.prior_keep_valid);
    assert(!sp_reconcile_partial(&p, 1, prefix, 1));
    expected_decision(fallback ? 8 : 5, 1);
    tile_run.gates = 0;
    guarded(fallback, decide_tile);
    assert(p.submitted && p.fault == SP_OK && tile_run.gates == 2 && decision.calls == 1 &&
           batch_calls == prefix + 2 && decision.approved.desired[cell(49, 39)] == 0 &&
           decision.approved.desired[cell(32, 32)] == SU_NONE);
    assert(submitted_cells == issued + (prefix ? 4 : fallback ? 8 : 5));
}

static void checked_tiles_other_paths(int fallback)
{
    for (unsigned scenario = 0; scenario < 6; ++scenario) {
        deferral_setup(fallback, 5);
        if (scenario == 0) tile_run.fail_at = 5;
        if (scenario == 1) tile_run.lose_sample_at = 5;
        if (scenario == 2) tile_run.change_owner = 1;
        if (scenario == 3) decision.answer = 0; /* Whole-plan veto still precedes tile admission. */
        if (scenario == 5) { /* No candidate on either route with zero radii. */
            const sp_batch_args empty = {COORDS, 0, 10, 10, 1, 1, 10, 10, 10, 10};
            put(S - 0x2c, 0);
            if (fallback) guarded(1, decide_tile);
            else sp_submit_checked_tiles(&p, &empty, decide_plan, decide_tile, &decision);
        } else {
            guarded(fallback, scenario == 4 ? NULL : decide_tile);
        }
        if (scenario <= 2) {
            const sp_fault wanted[] = {SP_BATCH, SP_READ, SP_EXECUTION};
            assert(p.fault == wanted[scenario] && batch_calls == (scenario == 2 ? 0u : 5u) &&
                   !p.admission_denied && !p.submitted && notices == 1);
            assert(!sp_reconcile_partial(&p, 1, batch_calls, 1));
            sp_refresh_keep(&p); sp_begin(&p);
            assert(p.iteration == 1 && p.fault == wanted[scenario] && sp_keep_record(&p, UINT32_MAX));
        } else {
            assert(p.fault == SP_OK && !batch_calls && !tile_run.gates &&
                   decision.calls == (scenario == 5 ? 0u : 1u));
            assert(p.submitted == (scenario == 5) && p.admission_denied ==
                   (scenario == 5 ? SP_ADMISSION_OPEN : SP_ADMISSION_DENIED));
        }
    }

    deferral_setup(fallback, 5);
    guarded(fallback, decide_tile);
    assert(p.fault == SP_OK && p.submitted && p.keep_stale && batch_calls == 5 && tile_run.gates == 5);
    const unsigned work = submitted_cells;
    sp_refresh_keep(&p);
    guarded(fallback, decide_tile);
    assert(p.fault == SP_OK && !p.keep_stale && !p.admission_denied && decision.calls == 1 &&
           batch_calls == 5 && submitted_cells == work);
}

int main(void)
{
    basic(); union_and_explicit(); modes_and_radii(); fallback_arguments_and_state5();
    post_batch_keep(0); post_batch_keep(1);
    logical_execution_scope(); failures();
    original_selection(0);
    original_selection(1);
    unload_first_keep(0);
    unload_first_keep(1);
    checked_keep_history();
    for (int fallback = 0; fallback <= 1; ++fallback) {
        for (int prior_refresh = 0; prior_refresh <= 2; ++prior_refresh)
            empty_edge_keep(fallback, prior_refresh);
        refused(fallback, decide_plan, 0);
        refused(fallback, decide_plan, -1);
        refused(fallback, decide_plan, 2);
        refused(fallback, NULL, 1);
        defer_checked_tiles(fallback, 0);
        defer_checked_tiles(fallback, 1);
        defer_checked_tiles(fallback, 4);
        checked_tiles_other_paths(fallback);
    }
    solo_empty_and_next_iteration();
    callback_and_batch_failures();
    batch_return_keeps();
    printf("provider checks passed; caller-owned storage=%lu bytes\n", (unsigned long)sp_storage_size());
    return 0;
}
