/* Synthetic host tests for accepted-contact ownership. */
#if defined(__linux__)
#define _GNU_SOURCE
#endif
#include "accepted_contact.h"
#include <assert.h>
#include <string.h>
#if defined(__linux__)
#include <sys/mman.h>
#include <unistd.h>
#endif

typedef struct {
    AcSnapshot bank[2];
    unsigned resets[2];
    unsigned reports;
    uint32_t last_bits;
} Banks;

static int capture_actor(void *ctx, AcKey actor, AcSnapshot *out) {
    Banks *b = (Banks *)ctx;
    if (actor == 1u || actor == 2u) {
        *out = b->bank[actor - 1u];
        return AC_SNAPSHOT;
    }
    return actor == 99u ? AC_NONE : AC_ERROR;
}

static int reset_if_current(void *ctx, const AcSnapshot *p) {
    Banks *b = (Banks *)ctx;
    unsigned idx = (unsigned)p->owner - 1u;
    assert(idx < 2u);
    if (b->bank[idx].generation != p->generation ||
        b->bank[idx].charge_epoch != p->charge_epoch) {
        return 0;
    }
    b->bank[idx].charge = 0.0f;
    b->bank[idx].charge_epoch++;
    b->resets[idx]++;
    return 1;
}

static void report_error(void *ctx, uint32_t bits) {
    Banks *b = (Banks *)ctx;
    assert(bits != 0u);
    b->reports++;
    b->last_bits = bits;
}

static AcState state;
static Banks banks;
static AcCallbacks cb = {&banks, capture_actor, reset_if_current, report_error};

static void fresh(void) {
    ac_init(&state);
    memset(&banks, 0, sizeof banks);
    banks.bank[0] = (AcSnapshot){1u, 7u, 10u, 20.0f, 100.0f};
    banks.bank[1] = (AcSnapshot){2u, 8u, 11u, 80.0f, 200.0f};
}

static void test_two_players_and_winner_arbitration(void) {
    AcSnapshot out;
    float ratio = -1.0f;
    AcReceiveEvidence r1 = {500u, 5000u, 100u, 1u, 1u, 1u, 1u};
    AcReceiveEvidence r2 = {500u, 5000u, 200u, 2u, 1u, 1u, 1u};
    AcReceiveEvidence r_other = {600u, 6000u, 100u, 1u, 1u, 1u, 1u};
    AcReceiveEvidence r_type0 = {500u, 5000u, 300u, 99u, 0u, 1u, 1u};
    AcReceiveEvidence r_unknown_type = {500u, 5000u, 300u, 1u, 8u, 1u, 1u};
    AcReceiveEvidence r_unsupported = {700u, 7000u, 999u, 1u, 1u, 1u, 0u};
    AcConsumeEvidence c500 = {500u, 5000u, AC_DAMAGE_STATUS_DIRECT, 1u, 0u};
    AcConsumeEvidence c600 = {600u, 6000u, AC_DAMAGE_STATUS_DIRECT, 1u, 0u};

    fresh();
    assert(ac_capture_send(&state, &cb, 100u, 1000u, 1u) == AC_SNAPSHOT);
    assert(ac_capture_send(&state, &cb, 200u, 2000u, 2u) == AC_SNAPSHOT);
    banks.bank[1].charge = 1.0f; /* Snapshot is immutable at send, not receive/consume. */

    ac_after_receive(&state, &cb, &r1);
    ac_after_receive(&state, &cb, &r2); /* Last accepted direct event replaces winner. */
    ac_after_receive(&state, &cb, &r_type0);        /* Type-0 cannot overwrite direct winner. */
    ac_after_receive(&state, &cb, &r_unknown_type); /* Unknown type ignored. */
    ac_after_receive(&state, &cb, &r_unsupported);  /* Unsupported recipient ignored cleanly. */

    assert(ac_get_accepted(&state, &cb, &c500, &out) == AC_SNAPSHOT);
    assert(out.owner == 2u && out.charge == 80.0f);
    assert(ac_consumer_ratio(&state, &cb, &c500, &ratio) == AC_SNAPSHOT);
    assert(ratio > 1.599f && ratio < 1.601f);

    /* Independent recipient keeps its own winner. */
    ac_after_receive(&state, &cb, &r_other);
    assert(ac_get_accepted(&state, &cb, &c600, &out) == AC_SNAPSHOT && out.owner == 1u);
    assert(ac_get_accepted(&state, &cb, &c500, &out) == AC_SNAPSHOT && out.owner == 2u);

    /* Reverse order selects P1 with no hit accumulation. */
    ac_after_receive(&state, &cb, &r1);
    assert(ac_get_accepted(&state, &cb, &c500, &out) == AC_SNAPSHOT && out.owner == 1u);
    assert(ac_consumer_ratio(&state, &cb, &c500, &ratio) == AC_SNAPSHOT);
    assert(ratio > 0.199f && ratio < 0.201f);

    /* Reset touches ONLY P1; P2 bank stays untouched. */
    assert(ac_consumer_reset(&state, &cb, &c500) == AC_SNAPSHOT);
    assert(banks.resets[0] == 1u && banks.resets[1] == 0u);
    assert(banks.bank[1].charge == 1.0f);
    /* Second reset on same event is a safe no-op (stale epoch), never falls back to P1. */
    assert(ac_consumer_reset(&state, &cb, &c500) == AC_SNAPSHOT);
    assert(banks.resets[0] == 1u);
    assert(state.errors == 0u);
}

static void test_prior_direct_then_cleared_status_and_delayed_reset(void) {
    float ratio = 99.0f;
    AcReceiveEvidence rx_p1 = {500u, 5000u, 100u, 1u, 1u, 1u, 1u};
    AcReceiveEvidence rx_p2 = {500u, 5000u, 200u, 2u, 1u, 1u, 1u};
    AcConsumeEvidence c_cleared = {500u, 5000u, AC_DAMAGE_STATUS_CLEARED, 1u, 0u};
    AcConsumeEvidence c_nondirect = {500u, 5000u, AC_DAMAGE_STATUS_NONDIRECT, 1u, 0u};
    AcConsumeEvidence c_self = {500u, 5000u, AC_DAMAGE_STATUS_SELF, 1u, 0u};
    AcConsumeEvidence c_direct = {500u, 5000u, AC_DAMAGE_STATUS_DIRECT, 1u, 0u};

    /* Explicit clear at the damage-status reset boundary. */
    fresh();
    assert(ac_capture_send(&state, &cb, 100u, 1000u, 1u) == AC_SNAPSHOT);
    ac_after_receive(&state, &cb, &rx_p1);
    ac_clear_damage_lock(&state, 5000u);
    assert(ac_consumer_ratio(&state, &cb, &c_cleared, &ratio) == AC_NO_CONTACT);
    assert(ratio == 0.0f);
    assert(ac_consumer_reset(&state, &cb, &c_cleared) == AC_NO_CONTACT);
    assert(banks.resets[0] == 0u && banks.bank[0].charge == 20.0f);
    assert(state.errors == 0u);

    /* Cleared status blocks stale ratios and delayed resets. */
    fresh();
    assert(ac_capture_send(&state, &cb, 200u, 2000u, 2u) == AC_SNAPSHOT);
    ac_after_receive(&state, &cb, &rx_p2);
    /* Status cleared to 0 without explicit ac_clear_damage_lock call: */
    ratio = 99.0f;
    assert(ac_consumer_ratio(&state, &cb, &c_cleared, &ratio) == AC_NO_CONTACT);
    assert(ratio == 0.0f);
    assert(ac_consumer_reset(&state, &cb, &c_cleared) == AC_NO_CONTACT);
    assert(banks.resets[1] == 0u && banks.bank[1].charge == 80.0f);
    assert(state.errors == 0u);
    /* And because stale slot was defensively evicted, a later status=3 without new receive
     * fails closed with AC_ERR_MISSING. */
    assert(ac_consumer_ratio(&state, &cb, &c_direct, &ratio) == AC_ERROR);
    assert(ratio == 0.0f && (state.errors & AC_ERR_MISSING) != 0u);

    /* Non-direct status discards the previous player's snapshot. */
    fresh();
    assert(ac_capture_send(&state, &cb, 100u, 1000u, 1u) == AC_SNAPSHOT);
    ac_after_receive(&state, &cb, &rx_p1);
    ratio = 99.0f;
    assert(ac_consumer_ratio(&state, &cb, &c_nondirect, &ratio) == AC_NONE);
    assert(ratio == 0.0f);
    assert(ac_consumer_reset(&state, &cb, &c_nondirect) == AC_NONE);
    assert(banks.resets[0] == 0u && state.errors == 0u);

    /* Self status provides no contact and does not reset either player. */
    fresh();
    assert(ac_capture_send(&state, &cb, 200u, 2000u, 2u) == AC_SNAPSHOT);
    ac_after_receive(&state, &cb, &rx_p2);
    assert(ac_consumer_ratio(&state, &cb, &c_self, &ratio) == AC_NO_CONTACT);
    assert(ratio == 0.0f);
    assert(ac_consumer_reset(&state, &cb, &c_self) == AC_NO_CONTACT);
    assert(banks.resets[1] == 0u && state.errors == 0u);

    /* An accepted self-hit clears the prior contact. */
    fresh();
    assert(ac_capture_send(&state, &cb, 200u, 2000u, 2u) == AC_SNAPSHOT);
    ac_after_receive(&state, &cb, &rx_p2);
    {
        AcReceiveEvidence rx_self = {500u, 5000u, 201u, 500u, 1u, 1u, 1u};
        ac_after_receive(&state, &cb, &rx_self);
    }
    assert(ac_consumer_ratio(&state, &cb, &c_direct, &ratio) == AC_ERROR);
    assert((state.errors & AC_ERR_MISSING) != 0u && ratio == 0.0f);
}

static void test_preview_never_guesses_from_accepted_and_preserves_pending(void) {
    float ratio = 99.0f;
    AcReceiveEvidence rx_p1 = {500u, 5000u, 100u, 1u, 1u, 1u, 1u};
    AcConsumeEvidence preview_cleared = {500u, 5000u, AC_DAMAGE_STATUS_CLEARED, 1u, 1u};
    AcConsumeEvidence preview_during_direct = {500u, 5000u, AC_DAMAGE_STATUS_DIRECT, 1u, 1u};
    AcConsumeEvidence real_direct = {500u, 5000u, AC_DAMAGE_STATUS_DIRECT, 1u, 0u};

    fresh();
    assert(ac_capture_send(&state, &cb, 100u, 1000u, 1u) == AC_SNAPSHOT);
    ac_after_receive(&state, &cb, &rx_p1);

    /* A preview on cleared status does not fall back to either player. */
    assert(ac_consumer_ratio(&state, &cb, &preview_cleared, &ratio) == AC_NO_CONTACT);
    assert(ratio == 0.0f);
    assert(ac_consumer_reset(&state, &cb, &preview_cleared) == AC_NO_CONTACT);
    assert(banks.resets[0] == 0u);

    /* A preview neither uses nor discards a pending direct contact. */
    ratio = 99.0f;
    assert(ac_consumer_ratio(&state, &cb, &preview_during_direct, &ratio) == AC_NO_CONTACT);
    assert(ratio == 0.0f);
    assert(state.errors == 0u);

    /* The pending direct contact remains available after the preview. */
    assert(ac_consumer_ratio(&state, &cb, &real_direct, &ratio) == AC_SNAPSHOT);
    assert(ratio > 0.199f && ratio < 0.201f);
}

static void test_valid_nonplayer_direct_preserved(void) {
    float ratio = 99.0f;
    AcReceiveEvidence rx_nonplayer = {500u, 5000u, 150u, 99u, 1u, 1u, 1u};
    AcConsumeEvidence c_direct = {500u, 5000u, AC_DAMAGE_STATUS_DIRECT, 1u, 0u};

    fresh();
    assert(ac_capture_send(&state, &cb, 150u, 1500u, 99u) == AC_NONE);
    ac_after_receive(&state, &cb, &rx_nonplayer);
    assert(ac_consumer_ratio(&state, &cb, &c_direct, &ratio) == AC_NONE);
    assert(ratio == 0.0f);
    assert(ac_consumer_reset(&state, &cb, &c_direct) == AC_NONE);
    assert(banks.resets[0] == 0u && banks.resets[1] == 0u && state.errors == 0u);

    /* An unknown sender fails closed. */
    assert(ac_capture_send(&state, &cb, 151u, 1501u, 777u) == AC_ERROR);
    assert((state.errors & AC_ERR_CALLBACK) != 0u && banks.reports > 0u);
}

static void test_retirement_and_same_address_reuse(void) {
    float ratio = 99.0f;
    AcReceiveEvidence rx_a_p2 = {500u, 5000u, 200u, 2u, 1u, 1u, 1u};
    AcReceiveEvidence rx_other_p1 = {600u, 6000u, 100u, 1u, 1u, 1u, 1u};
    AcConsumeEvidence c_b_cleared = {500u, 5000u, AC_DAMAGE_STATUS_CLEARED, 2u, 0u};
    AcConsumeEvidence c_b_direct = {500u, 5000u, AC_DAMAGE_STATUS_DIRECT, 2u, 0u};
    AcConsumeEvidence c_other = {600u, 6000u, AC_DAMAGE_STATUS_DIRECT, 1u, 0u};

    /* Retirement clears only that recipient's class. */
    fresh();
    assert(ac_capture_send(&state, &cb, 100u, 1000u, 1u) == AC_SNAPSHOT);
    assert(ac_capture_send(&state, &cb, 200u, 2000u, 2u) == AC_SNAPSHOT);
    ac_after_receive(&state, &cb, &rx_a_p2);
    ac_after_receive(&state, &cb, &rx_other_p1);

    ac_retire_object(&state, 500u); /* Retires recipient 500 -> invalidates class 5000 only. */
    /* Recipient 600 is unaffected. */
    assert(ac_consumer_ratio(&state, &cb, &c_other, &ratio) == AC_SNAPSHOT);
    assert(ratio > 0.199f && ratio < 0.201f);

    /* New recipient B reuses exact address 500 / class 5000 (gen 2) with cleared status -> AC_NO_CONTACT. */
    ratio = 99.0f;
    assert(ac_consumer_ratio(&state, &cb, &c_b_cleared, &ratio) == AC_NO_CONTACT);
    assert(ratio == 0.0f && state.errors == 0u);

    /* If B then receives a brand-new P1 hit on reused address 500 / class 5000, it succeeds cleanly. */
    {
        AcReceiveEvidence rx_b_p1 = {500u, 5000u, 100u, 1u, 1u, 2u, 1u};
        ac_after_receive(&state, &cb, &rx_b_p1);
    }
    assert(ac_consumer_ratio(&state, &cb, &c_b_direct, &ratio) == AC_SNAPSHOT);
    assert(ratio > 0.199f && ratio < 0.201f && state.errors == 0u);

    /* Without retirement, a mismatched incarnation fails closed at consumption. */
    fresh();
    assert(ac_capture_send(&state, &cb, 200u, 2000u, 2u) == AC_SNAPSHOT);
    ac_after_receive(&state, &cb, &rx_a_p2); /* Stored with gen=1 */
    /* New incarnation at exact same address 500/5000 with gen=2 attempts direct consume: */
    ratio = 99.0f;
    assert(ac_consumer_ratio(&state, &cb, &c_b_direct, &ratio) == AC_ERROR);
    assert(ratio == 0.0f && (state.errors & AC_ERR_MISSING) != 0u);
    assert(banks.resets[1] == 0u);

    /* A different recipient cannot consume a reused damage-class key. */
    fresh();
    assert(ac_capture_send(&state, &cb, 200u, 2000u, 2u) == AC_SNAPSHOT);
    ac_after_receive(&state, &cb, &rx_a_p2); /* Stored with recipient=500, class=5000 */
    {
        AcConsumeEvidence c_wrong_recipient = {999u, 5000u, AC_DAMAGE_STATUS_DIRECT, 1u, 0u};
        assert(ac_consumer_reset(&state, &cb, &c_wrong_recipient) == AC_ERROR);
        assert((state.errors & AC_ERR_MISSING) != 0u && banks.resets[1] == 0u);
    }

    /* Receiving for a new incarnation without prior retirement or clear is a collision. */
    fresh();
    assert(ac_capture_send(&state, &cb, 100u, 1000u, 1u) == AC_SNAPSHOT);
    assert(ac_capture_send(&state, &cb, 200u, 2000u, 2u) == AC_SNAPSHOT);
    ac_after_receive(&state, &cb, &rx_a_p2);
    {
        AcReceiveEvidence rx_unretired_reuse = {500u, 5000u, 100u, 1u, 1u, 2u, 1u};
        ac_after_receive(&state, &cb, &rx_unretired_reuse);
        assert((state.errors & AC_ERR_COLLISION) != 0u);
    }
}

#ifdef MAP_ANONYMOUS
static void test_opaque_keys_never_dereferenced(void) {
    long page = sysconf(_SC_PAGESIZE);
    void *mem_content = mmap(NULL, (size_t)page, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    void *mem_recipient = mmap(NULL, (size_t)page, PROT_READ | PROT_WRITE,
                               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    void *mem_dclass = mmap(NULL, (size_t)page, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    float ratio = -1.0f;

    assert(mem_content != MAP_FAILED && mem_recipient != MAP_FAILED && mem_dclass != MAP_FAILED);
    /* Make the key addresses unreadable before calling the component. */
    assert(mprotect(mem_content, (size_t)page, PROT_NONE) == 0);
    assert(mprotect(mem_recipient, (size_t)page, PROT_NONE) == 0);
    assert(mprotect(mem_dclass, (size_t)page, PROT_NONE) == 0);

    fresh();
    assert(ac_record_send(&state, (AcKey)mem_content, 1000u, &banks.bank[1]) == AC_SNAPSHOT);
    {
        AcReceiveEvidence rx = {
            (AcKey)mem_recipient, (AcKey)mem_dclass, (AcKey)mem_content, 2u, 1u, 1u, 1u};
        AcConsumeEvidence c_dir = {
            (AcKey)mem_recipient, (AcKey)mem_dclass, AC_DAMAGE_STATUS_DIRECT, 1u, 0u};
        AcConsumeEvidence c_clr = {
            (AcKey)mem_recipient, (AcKey)mem_dclass, AC_DAMAGE_STATUS_CLEARED, 1u, 0u};

        ac_after_receive(&state, &cb, &rx);
        ac_release_letter(&state, 1000u);
        assert(ac_consumer_ratio(&state, &cb, &c_dir, &ratio) == AC_SNAPSHOT);
        assert(ratio > 1.599f && ratio < 1.601f);

        ac_clear_damage_lock(&state, (AcKey)mem_dclass);
        assert(ac_consumer_ratio(&state, &cb, &c_clr, &ratio) == AC_NO_CONTACT);

        /* Re-receive then retire via opaque recipient key without touching memory. */
        assert(ac_record_send(&state, (AcKey)mem_content, 1000u, &banks.bank[0]) == AC_SNAPSHOT);
        ac_after_receive(&state, &cb, &rx);
        ac_retire_object(&state, (AcKey)mem_recipient);
        assert(ac_consumer_reset(&state, &cb, &c_clr) == AC_NO_CONTACT);
        assert(banks.resets[0] == 0u && state.errors == 0u);
    }

    assert(munmap(mem_content, (size_t)page) == 0);
    assert(munmap(mem_recipient, (size_t)page) == 0);
    assert(munmap(mem_dclass, (size_t)page) == 0);
}
#endif

static void test_repeated_churn_beyond_64_distinct_classes(void) {
    unsigned i;
    float ratio = 0.0f;

    /* Retirement lets the slots serve more distinct recipients than their capacity. */
    fresh();
    for (i = 1u; i <= 200u; i++) {
        AcKey recipient = 0x10000u + (AcKey)i * 0x100u;
        AcKey dclass = recipient + 0x20u;
        AcKey content = 0x50000u + (AcKey)i;
        AcKey alloc = 0x60000u + (AcKey)i;
        AcKey player = (i % 2u) ? 1u : 2u;
        AcReceiveEvidence rx = {recipient, dclass, content, player, 1u, i, 1u};
        AcConsumeEvidence c_dir = {recipient, dclass, AC_DAMAGE_STATUS_DIRECT, i, 0u};

        assert(ac_capture_send(&state, &cb, content, alloc, player) == AC_SNAPSHOT);
        ac_after_receive(&state, &cb, &rx);
        ac_release_letter(&state, alloc);
        assert(ac_consumer_ratio(&state, &cb, &c_dir, &ratio) == AC_SNAPSHOT);
        ac_retire_object(&state, recipient);
    }
    assert(state.errors == 0u);

    /* Clearing also allows slot reuse. */
    fresh();
    for (i = 1u; i <= 200u; i++) {
        AcKey recipient = 0x20000u + (AcKey)i * 0x100u;
        AcKey dclass = recipient + 0x20u;
        AcKey content = 0x70000u + (AcKey)i;
        AcKey alloc = 0x80000u + (AcKey)i;
        AcReceiveEvidence rx = {recipient, dclass, content, 2u, 1u, 0u, 1u};
        AcConsumeEvidence c_dir = {recipient, dclass, AC_DAMAGE_STATUS_DIRECT, 0u, 0u};
        AcConsumeEvidence c_clr = {recipient, dclass, AC_DAMAGE_STATUS_CLEARED, 0u, 0u};

        assert(ac_capture_send(&state, &cb, content, alloc, 2u) == AC_SNAPSHOT);
        ac_after_receive(&state, &cb, &rx);
        ac_release_letter(&state, alloc);
        assert(ac_consumer_ratio(&state, &cb, &c_dir, &ratio) == AC_SNAPSHOT);
        ac_clear_damage_lock(&state, dclass);
        assert(ac_consumer_ratio(&state, &cb, &c_clr, &ratio) == AC_NO_CONTACT);
    }
    assert(state.errors == 0u);

    /* The next simultaneously live class fails closed once capacity is reached. */
    fresh();
    assert(ac_record_send(&state, 1u, 1001u, &banks.bank[0]) == AC_SNAPSHOT);
    for (i = 1u; i <= AC_CAPACITY; i++) {
        assert(ac_record_receive(&state, 1u, 0x1000u + i, 0x2000u + i, 1u) == AC_SNAPSHOT);
    }
    assert(ac_record_receive(&state, 1u, 0x1000u + AC_CAPACITY + 1u, 0x2000u + AC_CAPACITY + 1u,
                             1u) == AC_ERROR);
    assert((state.errors & AC_ERR_CLASS_FULL) != 0u);
}

static void test_projectiles_launch_retire_and_keep_outstanding_letters(void) {
    float ratio = 0.0f;
    AcReceiveEvidence rx = {500u, 5000u, 100u, 777u, 1u, 1u, 1u};
    AcConsumeEvidence c_dir = {500u, 5000u, AC_DAMAGE_STATUS_DIRECT, 1u, 0u};

    fresh();
    assert(ac_projectile_launch(&state, &cb, 777u, 2u) == AC_SNAPSHOT);
    /* Shooter bank resets at launch; projectile keeps immutable snapshot. */
    banks.bank[1].charge = 0.0f;
    banks.bank[1].charge_epoch++;
    assert(ac_capture_send(&state, &cb, 100u, 1000u, 777u) == AC_SNAPSHOT);
    /* Retiring the projectile removes projectile registration only, NOT the in-flight letter. */
    ac_retire_object(&state, 777u);
    ac_after_receive(&state, &cb, &rx);
    assert(ac_consumer_ratio(&state, &cb, &c_dir, &ratio) == AC_SNAPSHOT);
    assert(ratio > 1.599f && ratio < 1.601f);
    assert(ac_consumer_reset(&state, &cb, &c_dir) == AC_SNAPSHOT);
    assert(banks.resets[1] == 0u); /* Stale epoch handled cleanly, no second reset. */

    /* Reusing projectile key 777 for a P1 shot works cleanly. */
    assert(ac_projectile_launch(&state, &cb, 777u, 1u) == AC_SNAPSHOT);
    assert(state.errors == 0u);
}

int main(void) {
    test_two_players_and_winner_arbitration();
    test_prior_direct_then_cleared_status_and_delayed_reset();
    test_preview_never_guesses_from_accepted_and_preserves_pending();
    test_valid_nonplayer_direct_preserved();
    test_retirement_and_same_address_reuse();
#ifdef MAP_ANONYMOUS
    test_opaque_keys_never_dereferenced();
#endif
    test_repeated_churn_beyond_64_distinct_classes();
    test_projectiles_launch_retire_and_keep_outstanding_letters();
    return 0;
}
