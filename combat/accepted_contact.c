/* Keys are opaque identities and are never dereferenced. */
#include "accepted_contact.h"

static void fail(AcState *s, uint32_t bit) {
    s->errors |= bit;
}

static void report(const AcState *s, const AcCallbacks *cb) {
    if (s && s->errors && cb && cb->report_error) {
        cb->report_error(cb->context, s->errors);
    }
}

static int snapshot_valid(const AcSnapshot *p) {
    return p != NULL && p->owner != 0 && p->generation != 0 && p->charge_epoch != 0 &&
           (p->charge >= 0.0f) && (p->max_grip >= 0.0f);
}

static void clear_accepted_slot(AcAccepted *r) {
    r->damage_class = 0;
    r->recipient = 0;
    r->recipient_generation = 0;
    r->status = AC_NONE;
    r->snapshot.owner = 0;
    r->snapshot.generation = 0;
    r->snapshot.charge_epoch = 0;
    r->snapshot.charge = 0.0f;
    r->snapshot.max_grip = 0.0f;
}

static AcProjectile *find_projectile(AcProjectile *table, AcKey key) {
    unsigned i;
    for (i = 0; i < AC_CAPACITY; i++) {
        if (table[i].key == key) {
            return &table[i];
        }
    }
    return NULL;
}

static AcAccepted *find_accepted(AcAccepted *table, AcKey damage_class) {
    unsigned i;
    for (i = 0; i < AC_CAPACITY; i++) {
        if (table[i].damage_class == damage_class) {
            return &table[i];
        }
    }
    return NULL;
}

void ac_init(AcState *s) {
    unsigned i;
    if (!s) {
        return;
    }
    s->errors = 0;
    for (i = 0; i < AC_CAPACITY; i++) {
        s->letters[i].content = 0;
        s->letters[i].allocation = 0;
        s->letters[i].status = AC_NONE;
        s->projectiles[i].key = 0;
        s->projectiles[i].status = AC_NONE;
        clear_accepted_slot(&s->accepted[i]);
    }
}

static int send_status(AcState *s, AcKey content, AcKey allocation, int status,
                       const AcSnapshot *snapshot) {
    unsigned i;
    AcLetter *empty = NULL;
    if (!s) {
        return AC_ERROR;
    }
    if (!content || !allocation || (status == AC_SNAPSHOT && !snapshot_valid(snapshot))) {
        fail(s, AC_ERR_BAD_ARGUMENT);
        return AC_ERROR;
    }
    for (i = 0; i < AC_CAPACITY; i++) {
        AcLetter *p = &s->letters[i];
        if (!p->content) {
            if (!empty) {
                empty = p;
            }
            continue;
        }
        /* No overwrite of live letter keys; reuse requires prior release. */
        if (p->content == content || p->allocation == allocation) {
            fail(s, AC_ERR_COLLISION);
            return AC_ERROR;
        }
    }
    if (!empty) {
        fail(s, AC_ERR_LETTER_FULL);
        return AC_ERROR;
    }
    empty->content = content;
    empty->allocation = allocation;
    empty->status = status;
    if (status == AC_SNAPSHOT) {
        empty->snapshot = *snapshot;
    }
    return status;
}

int ac_record_send(AcState *s, AcKey content, AcKey allocation, const AcSnapshot *snapshot) {
    return send_status(s, content, allocation, AC_SNAPSHOT, snapshot);
}

int ac_record_nonplayer(AcState *s, AcKey content, AcKey allocation) {
    return send_status(s, content, allocation, AC_NONE, NULL);
}

int ac_capture_send(AcState *s, const AcCallbacks *cb, AcKey content, AcKey allocation,
                    AcKey attacker) {
    AcSnapshot p;
    AcProjectile *proj;
    int status;

    if (!s) {
        return AC_ERROR;
    }
    proj = attacker ? find_projectile(s->projectiles, attacker) : NULL;
    if (proj) {
        p = proj->snapshot;
        status = AC_SNAPSHOT;
    } else if (cb && cb->capture_actor) {
        status = cb->capture_actor(cb->context, attacker, &p);
    } else {
        status = AC_ERROR;
    }

    if (status != AC_NONE && status != AC_SNAPSHOT) {
        fail(s, AC_ERR_CALLBACK);
        status = AC_ERROR;
    }
    status = send_status(s, content, allocation, status, status == AC_SNAPSHOT ? &p : NULL);
    report(s, cb);
    return status;
}

void ac_release_letter(AcState *s, AcKey allocation) {
    unsigned i;
    if (!s || !allocation) {
        return;
    }
    for (i = 0; i < AC_CAPACITY; i++) {
        if (s->letters[i].allocation == allocation) {
            s->letters[i].allocation = 0;
            s->letters[i].content = 0;
            s->letters[i].status = AC_NONE;
        }
    }
}

int ac_projectile_register(AcState *s, AcKey projectile, const AcSnapshot *snapshot) {
    AcProjectile *r;
    if (!s) {
        return AC_ERROR;
    }
    if (!projectile || !snapshot_valid(snapshot)) {
        fail(s, AC_ERR_BAD_ARGUMENT);
        return AC_ERROR;
    }
    if (find_projectile(s->projectiles, projectile)) {
        fail(s, AC_ERR_COLLISION);
        return AC_ERROR;
    }
    r = find_projectile(s->projectiles, 0);
    if (!r) {
        fail(s, AC_ERR_PROJECTILE_FULL);
        return AC_ERROR;
    }
    r->key = projectile;
    r->status = AC_SNAPSHOT;
    r->snapshot = *snapshot;
    return AC_SNAPSHOT;
}

void ac_projectile_release(AcState *s, AcKey projectile) {
    AcProjectile *r;
    if (!s || !projectile) {
        return;
    }
    r = find_projectile(s->projectiles, projectile);
    if (r) {
        r->key = 0;
        r->status = AC_NONE;
    }
}

int ac_projectile_launch(AcState *s, const AcCallbacks *cb, AcKey projectile, AcKey owner) {
    AcSnapshot p;
    int result;

    if (!s) {
        return AC_ERROR;
    }
    /* New-shot boundary: retire any prior registration even if new capture fails. */
    ac_projectile_release(s, projectile);
    if (!cb || !cb->capture_actor || cb->capture_actor(cb->context, owner, &p) != AC_SNAPSHOT) {
        fail(s, AC_ERR_CALLBACK);
        result = AC_ERROR;
    } else {
        result = ac_projectile_register(s, projectile, &p);
    }
    report(s, cb);
    return result;
}

int ac_record_receive(AcState *s, AcKey content, AcKey recipient, AcKey damage_class,
                      uint32_t recipient_generation) {
    unsigned i;
    AcLetter *letter = NULL;
    AcAccepted *r = NULL;
    AcAccepted *empty = NULL;

    if (!s) {
        return AC_ERROR;
    }
    if (!content || !recipient || !damage_class) {
        fail(s, AC_ERR_BAD_ARGUMENT);
        return AC_ERROR;
    }

    for (i = 0; i < AC_CAPACITY; i++) {
        if (s->letters[i].content == content) {
            letter = &s->letters[i];
            break;
        }
    }

    for (i = 0; i < AC_CAPACITY; i++) {
        AcAccepted *slot = &s->accepted[i];
        if (!slot->damage_class) {
            if (!empty) {
                empty = slot;
            }
            continue;
        }
        if (slot->damage_class == damage_class) {
            /* Same live recipient replacing its one accepted winner is valid arbitration.
             * A different recipient or generation on the same class means retirement/clear was missed. */
            if (slot->recipient != recipient ||
                slot->recipient_generation != recipient_generation) {
                clear_accepted_slot(slot);
                fail(s, AC_ERR_COLLISION);
                return AC_ERROR;
            }
            r = slot;
            break;
        }
        if (slot->recipient == recipient && slot->damage_class != damage_class) {
            fail(s, AC_ERR_COLLISION);
            return AC_ERROR;
        }
    }

    if (!r) {
        r = empty;
    }
    if (!r) {
        fail(s, AC_ERR_CLASS_FULL);
        return AC_ERROR;
    }

    r->damage_class = damage_class;
    r->recipient = recipient;
    r->recipient_generation = recipient_generation;
    /* Replaces the one accepted direct event for this class; never accumulates hits. */
    r->status = letter ? letter->status : AC_ERROR;
    if (letter && letter->status == AC_SNAPSHOT) {
        r->snapshot = letter->snapshot;
    }
    if (!letter) {
        fail(s, AC_ERR_MISSING);
    }
    return r->status;
}

void ac_clear_class(AcState *s, AcKey damage_class) {
    AcAccepted *r;
    if (!s || !damage_class) {
        return;
    }
    r = find_accepted(s->accepted, damage_class);
    if (r) {
        clear_accepted_slot(r);
    }
}

void ac_clear_damage_lock(AcState *s, AcKey damage_class) {
    /* Called at the per-tick damage-status clear boundary (status -> 0). */
    ac_clear_class(s, damage_class);
}

void ac_retire_object(AcState *s, AcKey object) {
    unsigned i;
    if (!s || !object) {
        return;
    }
    /* Invalidate both projectile registration and any accepted contact owned by this object. */
    ac_projectile_release(s, object);
    for (i = 0; i < AC_CAPACITY; i++) {
        if (s->accepted[i].damage_class &&
            (s->accepted[i].recipient == object || s->accepted[i].damage_class == object)) {
            clear_accepted_slot(&s->accepted[i]);
        }
    }
}

void ac_after_receive(AcState *s, const AcCallbacks *cb, const AcReceiveEvidence *ev) {
    if (!s || !ev) {
        if (s) {
            fail(s, AC_ERR_BAD_ARGUMENT);
            report(s, cb);
        }
        return;
    }
    /* Non-direct (type 0) and unknown packet types cannot replace an accepted direct winner. */
    if (ev->letter_type != 1u || !ev->recipient || !ev->recipient_supported) {
        return;
    }
    if (!ev->damage_class) {
        fail(s, AC_ERR_BAD_ARGUMENT);
        report(s, cb);
        return;
    }
    if (ev->attacker == ev->recipient) {
        ac_clear_class(s, ev->damage_class);
        return;
    }
    ac_record_receive(s, ev->content, ev->recipient, ev->damage_class, ev->recipient_generation);
    report(s, cb);
}

static int resolve_consume(AcState *s, const AcCallbacks *cb, const AcConsumeEvidence *ev,
                           AcSnapshot *out) {
    AcAccepted *r;

    if (!s) {
        return AC_ERROR;
    }
    /* Sticky error prevents stale or P1 substitution. */
    if (s->errors) {
        report(s, cb);
        return AC_ERROR;
    }
    if (!ev || !ev->recipient || !ev->damage_class) {
        fail(s, AC_ERR_BAD_ARGUMENT);
        report(s, cb);
        return AC_ERROR;
    }
    /* Pre-delivery preview must never guess a player from accepted state, and must not
     * fall back to P1 globals or disturb a pending direct contact for another event. */
    if (ev->is_preview) {
        return AC_NO_CONTACT;
    }

    switch (ev->damage_status) {
    case AC_DAMAGE_STATUS_CLEARED:
    case AC_DAMAGE_STATUS_SELF:
        /* Defensively clear any unretired stale slot so a prior hit can never be reused. */
        ac_clear_class(s, ev->damage_class);
        return AC_NO_CONTACT;
    case AC_DAMAGE_STATUS_NONDIRECT:
        /* Non-direct event: clear any stale direct entry, preserve valid non-player fallback. */
        ac_clear_class(s, ev->damage_class);
        return AC_NONE;
    case AC_DAMAGE_STATUS_DIRECT:
        break;
    default:
        fail(s, AC_ERR_BAD_ARGUMENT);
        report(s, cb);
        return AC_ERROR;
    }

    r = find_accepted(s->accepted, ev->damage_class);
    if (!r) {
        /* Active direct event with missing provenance must fail closed, never fall back to P1. */
        fail(s, AC_ERR_MISSING);
        report(s, cb);
        return AC_ERROR;
    }
    if (r->recipient != ev->recipient || r->recipient_generation != ev->recipient_generation) {
        /* Stale accepted entry from a different recipient or incarnation: evict and fail closed. */
        clear_accepted_slot(r);
        fail(s, AC_ERR_MISSING);
        report(s, cb);
        return AC_ERROR;
    }
    if (r->status == AC_SNAPSHOT) {
        if (out) {
            *out = r->snapshot;
        }
        return AC_SNAPSHOT;
    }
    if (r->status == AC_NONE) {
        return AC_NONE;
    }
    report(s, cb);
    return AC_ERROR;
}

int ac_get_accepted(AcState *s, const AcCallbacks *cb, const AcConsumeEvidence *ev,
                    AcSnapshot *out) {
    if (!out) {
        if (s) {
            fail(s, AC_ERR_BAD_ARGUMENT);
            report(s, cb);
        }
        return AC_ERROR;
    }
    return resolve_consume(s, cb, ev, out);
}

int ac_consumer_ratio(AcState *s, const AcCallbacks *cb, const AcConsumeEvidence *ev, float *out) {
    AcSnapshot p;
    int status;

    if (!out) {
        if (s) {
            fail(s, AC_ERR_BAD_ARGUMENT);
            report(s, cb);
        }
        return AC_ERROR;
    }
    *out = 0.0f;
    status = resolve_consume(s, cb, ev, &p);
    if (status == AC_SNAPSHOT) {
        *out = (p.charge * (p.max_grip / 100.0f)) / 100.0f;
    }
    return status;
}

int ac_consumer_reset(AcState *s, const AcCallbacks *cb, const AcConsumeEvidence *ev) {
    AcSnapshot p;
    int status;
    int reset;

    status = resolve_consume(s, cb, ev, &p);
    if (status != AC_SNAPSHOT) {
        return status;
    }
    if (!cb || !cb->reset_if_current) {
        fail(s, AC_ERR_CALLBACK);
        report(s, cb);
        return AC_ERROR;
    }
    /* Callback atomically checks owner + generation + epoch and resets only that bank. */
    reset = cb->reset_if_current(cb->context, &p);
    if (reset < 0) {
        fail(s, AC_ERR_CALLBACK);
        report(s, cb);
        return AC_ERROR;
    }
    return AC_SNAPSHOT;
}
