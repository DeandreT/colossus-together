#ifndef SP_PROVIDER_H
#define SP_PROVIDER_H

#include "planner.h"
#include <stddef.h>
#include <stdint.h>

#define SP_RECT_CAP 512u
#define SP_EE_END 0x02000000u
#if defined(__GNUC__)
#define SP_ALIGN __attribute__((aligned(16)))
#else
#error "Provider requires a compiler supporting explicit 16-byte alignment"
#endif

typedef struct {
    uint32_t actor, generation, active;
} sp_actor_ref;
typedef struct {
    uint32_t coords, count, min_x, min_z, width, height;
    uint32_t rounded_x, rounded_z, containing_x, containing_z;
} sp_batch_args;
typedef struct { uint32_t word[4]; } sp_native_coord;
typedef enum {
    SP_OK = 0, SP_CONFIG, SP_THREAD, SP_EXECUTION, SP_REENTRY, SP_READ, SP_MAP,
    SP_ACTOR, SP_GEOMETRY, SP_GENERATION, SP_CAPACITY, SP_POLICY,
    SP_BATCH, SP_NO_ITERATION, SP_RECORD
} sp_fault;

typedef enum {
    SP_ADMISSION_OPEN = 0, SP_ADMISSION_DENIED, SP_ADMISSION_PARTIAL, SP_ADMISSION_RECONCILED
} sp_admission_state;

/* Resolver returns 1 for a verified snapshot (active is exactly 0/1), 0 for
 * failure. Active means the authoritative registry's ACTIVE phase, with a
 * nonzero verified generation. Actor/phase/generation changes require an
 * installer-owned quiescent reinitialization, not silent acceptance next frame.
 * No fixed actor address.
 * All native function pointers below are startup-attested, GP-correct entries
 * or thunks. Native getters are G+1EA58 and G+245E0; policy is native.py's
 * stream_policy; original_enable includes the G+1EF58 state prefix. */
typedef struct {
    uint32_t stream_state, gc_global, width, height, owner_thread;
    /* Exact stream ISYS object returned by K+1D850 isysGetThisSubThread.
     * Keep owner_thread too: the token is a scheduler global, not OS TLS. */
    uint32_t owner_execution;
    /* max_requests bounds desired cells including loaded ones, not resource
     * bytes or the native batcher's eventual request count. */
    uint32_t max_candidates, max_requests;
    void *user;
    int (*read)(void *, uint32_t, void *, uint32_t); /* NULL: checked EE reader */
    int (*resolve)(void *, uint32_t slot, sp_actor_ref *);
    uint32_t (*thread_id)(void *);
    /* Synchronous/read-only isysGetThisSubThread binding; never GetThreadId.
     * Must not yield while reading the scheduler token. */
    uint32_t (*execution_id)(void *);
    uint32_t (*get_layout)(uint32_t actor);
    void (*get_chip)(const float *, int32_t *, int32_t *);
    void (*get_chip_float)(const float *, float *, float *);
    int (*policy)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
    uint32_t (*original_enable)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
    /* May suspend, then return on the same logical owner. Only the intended
     * native batching call is allowed; no unrelated recursive batching. */
    uint32_t (*batch)(const sp_batch_args *);
    /* NULL on EE: checked physical address of the provider-owned buffer.
     * Host fixtures may translate that exact buffer to a synthetic EE address. */
    uint32_t (*buffer_address)(void *, const void *, uint32_t);
    void (*on_fault)(void *, sp_fault); /* required: once, no reentry/yield */
} sp_config;

typedef struct {
    uint32_t table, width, height, size_x, size_z, origin_x, origin_z;
    int32_t near_radius, outer_band;
} sp_map_header;

typedef struct SP_ALIGN {
    sp_config config;
    sp_fault fault;
    uint32_t busy, scope_active, iteration, snapshot_valid, plan_valid, submitted;
    /* Nonzero, nonreused invocation nonce and iteration, valid only between
     * entry to config.batch and its normal return (including suspension). */
    uint32_t batch_sequence, active_batch, active_iteration;
    sp_actor_ref refs[2];
    float position[2][4] SP_ALIGN;
    sp_map_header geometry;
    su_actor actors[2];
    su_cell cells[SU_MAX_CELLS];
    su_rect rects[2][SP_RECT_CAP];
    su_coord p1_coords[SU_MAX_CELLS];
    su_workspace workspace;
    su_output plan;
    su_tile tile;
    sp_native_coord native_coords[256] SP_ALIGN;
    uint32_t keep_stale, prior_keep_valid;
    uint8_t prior_keep_p2[SU_MAX_CELLS];
    uint32_t admission_denied; /* sp_admission_state; nonzero holds all records. */
} sp_provider;

/* Initialization/reset only at an installer-owned quiescent boundary. Faults
 * are sticky: keep_record holds ALL records until the parent quiesces/rebinds.
 * No silent native fallback on failed submit, no teleport or eviction on fault.
 * on_fault must notify the parent installer to quiesce/reconcile co-op before
 * reset. The sticky retention barrier is not a normal unlimited hold policy.
 * Already submitted native work is not rolled back by this module. This is not
 * a resource-byte budget, a full-world capacity claim or async op-3 proof.
 * Config/state must be disjoint. Allocate sp_storage_size() bytes (or
 * sizeof(sp_provider) for this build) at 16-byte alignment; do not reuse an
 * older storage size. */
int sp_init(sp_provider *, const sp_config *);
int sp_ee_read(void *, uint32_t, void *, uint32_t);
size_t sp_storage_size(void);
void sp_begin(void *);
void sp_submit(void *, const sp_batch_args *);
uint32_t sp_predicate(void *, uint32_t x, uint32_t z, uint32_t layer,
                      uint32_t rounded_x, uint32_t rounded_z,
                      uint32_t containing_x, uint32_t containing_z);
/* After a submit or fallback invokes a possibly suspended batch, refresh
 * before the next keep decision even in solo P1. Refresh re-reads active
 * P2. Keep interests from every successful explicit sample, tileless submission,
 * pre-batch plan and verified batch return survive until the next successful
 * sp_begin. Skipping a required refresh faults with SP_NO_ITERATION. */
void sp_refresh_keep(void *);
/* A zero keep result alone does not authorize releasing any resource. */
uint32_t sp_keep_record(void *, uint32_t record);
void sp_fallback(void *);

/* Checked entries invoke decide once on the actual complete nonempty plan,
 * before opening any batch scope. The plan is borrowed only for this call.
 * The decision must be synchronous: no yielding, mutation or provider reentry.
 * Exactly 1 permits dispatch; NULL or any other result holds every record and
 * blocks both checked and unchecked submission for this iteration. Empty
 * plans complete as before. Approval is not a reservation or batch completion;
 * external obligations persist across suspension and any later fault. */
typedef int (*sp_admit_plan)(void *, const su_output *, uint32_t iteration,
                             uint32_t width, uint32_t height);
void sp_submit_checked(void *, const sp_batch_args *, sp_admit_plan, void *user);
void sp_fallback_checked(void *, sp_admit_plan, void *user);

/* In addition to whole-plan admission, decide on the exact prepared tile
 * before its batch scope opens. Borrowed tile, synchronous, read-only, no
 * reentry or yield. last_returned is zero before any successful batch in
 * this dispatch. Return 1 with current authority, 0 to defer this iteration
 * before work (also the result of a missing decision); other values fault.
 * The caller must protect the batch's actual work through suspension. */
typedef int (*sp_admit_tile)(void *, const su_tile *, uint32_t iteration,
                             uint32_t last_returned);
void sp_submit_checked_tiles(void *, const sp_batch_args *, sp_admit_plan, sp_admit_tile, void *user);
void sp_fallback_checked_tiles(void *, sp_admit_plan, sp_admit_tile, void *user);

/* Serialized owner only. Set accounted to exactly 1 only after independently
 * reconciling all work issued in this partial iteration through the identified
 * last verified return. IDs correlate within this initialized provider lifetime
 * only; discard them on reset/storage reuse. Matching IDs do not prove
 * reconciliation. Returns 1 on acknowledgment. Hold persists until a successful
 * sp_begin; the old plan never resumes. Use checked tile dispatch on all opted-in
 * routes with fresh authority and current native states. */
int sp_reconcile_partial(void *, uint32_t iteration, uint32_t last_returned, uint32_t accounted);

#endif
