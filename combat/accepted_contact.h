#ifndef ACCEPTED_CONTACT_H
#define ACCEPTED_CONTACT_H

#include <stddef.h>
#include <stdint.h>

#define AC_CAPACITY 64u

typedef uintptr_t AcKey;

typedef struct {
    AcKey owner;
    uint32_t generation;
    uint32_t charge_epoch;
    float charge;
    float max_grip;
} AcSnapshot;

enum {
    AC_ERROR = -1,      /* Sticky or provenance failure: ratio=0, no reset, no P1 fallback */
    AC_NONE = 0,        /* Verified non-player or non-direct event (valid vanilla path) */
    AC_SNAPSHOT = 1,    /* Verified player snapshot consumed/handled (no P1 fallback) */
    AC_NO_CONTACT = 2   /* Cleared/self/preview/inactive state: ratio=0, no reset, no P1 fallback */
};

enum {
    AC_ERR_BAD_ARGUMENT = 1u << 0,
    AC_ERR_LETTER_FULL = 1u << 1,
    AC_ERR_CLASS_FULL = 1u << 2,
    AC_ERR_PROJECTILE_FULL = 1u << 3,
    AC_ERR_MISSING = 1u << 4,
    AC_ERR_COLLISION = 1u << 5,
    AC_ERR_CALLBACK = 1u << 6
};

/* Explicit current damage-state values supplied by caller (no opaque-key reads). */
enum {
    AC_DAMAGE_STATUS_CLEARED = 0u,
    AC_DAMAGE_STATUS_NONDIRECT = 1u,
    AC_DAMAGE_STATUS_SELF = 2u,
    AC_DAMAGE_STATUS_DIRECT = 3u
};

typedef struct {
    AcKey content;
    AcKey allocation;
    int status;
    AcSnapshot snapshot;
} AcLetter;

typedef struct {
    AcKey key;
    int status;
    AcSnapshot snapshot;
} AcProjectile;

typedef struct {
    AcKey damage_class;          /* 0 = empty slot */
    AcKey recipient;             /* Opaque owning recipient identity */
    uint32_t recipient_generation; /* 0 if caller uses opaque retire/clear only */
    int status;
    AcSnapshot snapshot;
} AcAccepted;

typedef struct {
    uint32_t errors;
    AcLetter letters[AC_CAPACITY];
    AcAccepted accepted[AC_CAPACITY];
    AcProjectile projectiles[AC_CAPACITY];
} AcState;

typedef struct {
    void *context;
    int (*capture_actor)(void *context, AcKey actor, AcSnapshot *out);
    int (*reset_if_current)(void *context, const AcSnapshot *snapshot);
    void (*report_error)(void *context, uint32_t bits);
} AcCallbacks;

/* Explicit receive evidence captured by caller while recipient & payload are live. */
typedef struct {
    AcKey recipient;
    AcKey damage_class;
    AcKey content;
    AcKey attacker;
    uint32_t letter_type;          /* 0 = non-direct, 1 = direct */
    uint32_t recipient_generation; /* Optional monotonic incarnation id (0 = untracked) */
    uint8_t recipient_supported;   /* 1 only for verified supported recipients */
} AcReceiveEvidence;

/* Explicit consumption evidence captured by caller at ratio/reset boundary. */
typedef struct {
    AcKey recipient;
    AcKey damage_class;
    uint32_t damage_status;        /* Current damage state: 0, 1, 2, or 3 */
    uint32_t recipient_generation; /* Must match received incarnation id */
    uint8_t is_preview;            /* 1 = pre-delivery preview; never read accepted[] */
} AcConsumeEvidence;

void ac_init(AcState *state);

int ac_record_send(AcState *state, AcKey content, AcKey allocation, const AcSnapshot *snapshot);
int ac_record_nonplayer(AcState *state, AcKey content, AcKey allocation);
int ac_capture_send(AcState *state, const AcCallbacks *cb, AcKey content, AcKey allocation,
                    AcKey attacker);
void ac_release_letter(AcState *state, AcKey allocation);

int ac_projectile_register(AcState *state, AcKey projectile, const AcSnapshot *snapshot);
void ac_projectile_release(AcState *state, AcKey projectile);
int ac_projectile_launch(AcState *state, const AcCallbacks *cb, AcKey projectile, AcKey owner);

int ac_record_receive(AcState *state, AcKey content, AcKey recipient, AcKey damage_class,
                      uint32_t recipient_generation);
void ac_after_receive(AcState *state, const AcCallbacks *cb, const AcReceiveEvidence *ev);

/* Invalidate by opaque key without dereferencing it. */
void ac_clear_class(AcState *state, AcKey damage_class);
void ac_clear_damage_lock(AcState *state, AcKey damage_class);
void ac_retire_object(AcState *state, AcKey object);

/* Explicit-evidence consumers: never reuse stale accepted state or guess previews. */
int ac_get_accepted(AcState *state, const AcCallbacks *cb, const AcConsumeEvidence *ev,
                    AcSnapshot *out);
int ac_consumer_ratio(AcState *state, const AcCallbacks *cb, const AcConsumeEvidence *ev,
                      float *out);
int ac_consumer_reset(AcState *state, const AcCallbacks *cb, const AcConsumeEvidence *ev);

#endif
