// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host C11 ASan+UBSan unit tests for EnumaPasscodeCore (soft AppleKeyStore + escape switches + MiniACM DRCS v2).
#include "EnumaPasscodeCore.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void test_passcode_lifecycle_and_persist(void) {
    struct enuma_keybag_state kb, kb2;
    const uint8_t dev_id[8] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88 };
    const uint8_t salt[16] = { 1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16 };
    const uint8_t salt2[16] = { 16,15,14,13,12,11,10,9,8,7,6,5,4,3,2,1 };
    const uint8_t pw[] = "123456";
    const uint8_t pw2[] = "654321";
    const uint8_t bad[] = "000000";

    enuma_pkb_init(&kb, dev_id, 0);
    assert(enuma_pkb_get_lock_state(&kb) == (ENUMA_AKS_STATE_NO_PIN | ENUMA_AKS_STATE_UNLOCKED_BOOT));

    // Set passcode
    assert(enuma_pkb_set_passcode(&kb, NULL, 0u, pw, 6u, salt, 100u) == ENUMA_PKB_OK);
    assert((enuma_pkb_get_lock_state(&kb) & ENUMA_AKS_STATE_NO_PIN) == 0u);

    // Lock and test wrong/right passcode
    assert(enuma_pkb_lock(&kb) == ENUMA_PKB_OK);
    assert((enuma_pkb_get_lock_state(&kb) & ENUMA_AKS_STATE_LOCKED) != 0u);
    assert(enuma_pkb_unlock(&kb, bad, 6u, 101u) == ENUMA_PKB_ERR_BAD_PASSCODE);
    assert(enuma_pkb_unlock(&kb, pw, 6u, 102u) == ENUMA_PKB_OK);
    assert((enuma_pkb_get_lock_state(&kb) & ENUMA_AKS_STATE_LOCKED) == 0u);

    // Change passcode
    assert(enuma_pkb_set_passcode(&kb, bad, 6u, pw2, 6u, salt2, 103u) == ENUMA_PKB_ERR_BAD_PASSCODE);
    assert(enuma_pkb_set_passcode(&kb, pw, 6u, pw2, 6u, salt2, 104u) == ENUMA_PKB_OK);

    // Serialize -> simulate reboot -> deserialize
    uint8_t wire[ENUMA_PKB_WIRE_SIZE];
    size_t wlen = 0u;
    assert(enuma_pkb_serialize(&kb, wire, sizeof(wire), &wlen) == ENUMA_PKB_OK);
    assert(wlen == ENUMA_PKB_WIRE_SIZE);
    assert(enuma_pkb_deserialize(&kb2, wire, wlen, 0) == ENUMA_PKB_OK);
    assert(memcmp(kb2.device_key_id, dev_id, 8u) == 0);
    // Locked & not yet unlocked since boot -> bio unlock refused
    assert(enuma_pkb_get_lock_state(&kb2) == ENUMA_AKS_STATE_LOCKED);
    assert(enuma_pkb_bio_unlock(&kb2) == ENUMA_PKB_ERR_LOCKED);
    // Unlock with persisted passcode
    assert(enuma_pkb_unlock(&kb2, pw2, 6u, 200u) == ENUMA_PKB_OK);
    assert(kb2.first_unlock_fired == 1u);

    // Corrupt checksum rejected
    wire[72] ^= 0xFFu;
    assert(enuma_pkb_deserialize(&kb2, wire, wlen, 0) == ENUMA_PKB_ERR_CORRUPT);

    // Delete passcode
    assert(enuma_pkb_delete_passcode(&kb, pw2, 6u, 201u) == ENUMA_PKB_OK);
    assert((enuma_pkb_get_lock_state(&kb) & ENUMA_AKS_STATE_NO_PIN) != 0u);
    assert(memcmp(kb.device_key_id, dev_id, 8u) == 0);
    printf("PASS: test_passcode_lifecycle_and_persist\n");
}

static void test_escape_switches_and_backoff_cap(void) {
    struct enuma_keybag_state kb, bypassed;
    const uint8_t dev_id[8] = { 0xAA, 0xBB, 0xCC, 0xDD, 0x01, 0x02, 0x03, 0x04 };
    const uint8_t salt[16] = { 7,7,7,7,7,7,7,7,7,7,7,7,7,7,7,7 };
    const uint8_t pw[] = "999999";
    const uint8_t bad[] = "111111";

    enuma_pkb_init(&kb, dev_id, 0);
    assert(enuma_pkb_set_passcode(&kb, NULL, 0u, pw, 6u, salt, 10u) == ENUMA_PKB_OK);
    uint8_t wire[ENUMA_PKB_WIRE_SIZE];
    size_t wlen = 0u;
    assert(enuma_pkb_serialize(&kb, wire, sizeof(wire), &wlen) == ENUMA_PKB_OK);

    // Escape B (enuma-aks-bypass=1): non-destructive unlocked noPin view, wire untouched
    assert(enuma_pkb_deserialize(&bypassed, wire, wlen, 1) == ENUMA_PKB_OK);
    assert(enuma_pkb_get_lock_state(&bypassed) == (ENUMA_AKS_STATE_NO_PIN | ENUMA_AKS_STATE_UNLOCKED_BOOT));
    assert(enuma_pkb_lock(&bypassed) == ENUMA_PKB_OK);
    assert(enuma_pkb_get_lock_state(&bypassed) == (ENUMA_AKS_STATE_NO_PIN | ENUMA_AKS_STATE_UNLOCKED_BOOT));
    assert(bypassed.has_passcode == 1u);

    // Escape A (enuma-passcode-reset=1): clears passcode while preserving device_key_id
    enuma_pkb_apply_reset_escape(&kb);
    assert(kb.has_passcode == 0u && kb.locked == 0u);
    assert(memcmp(kb.device_key_id, dev_id, 8u) == 0);

    // Backoff cap check (max 60s, never permanent lockout)
    assert(enuma_pkb_set_passcode(&kb, NULL, 0u, pw, 6u, salt, 100u) == ENUMA_PKB_OK);
    assert(enuma_pkb_lock(&kb) == ENUMA_PKB_OK);
    for (int i = 0; i < 20; ++i) {
        int rc = enuma_pkb_unlock(&kb, bad, 6u, 1000u + (uint64_t)i * 61u);
        assert(rc == ENUMA_PKB_ERR_BAD_PASSCODE);
    }
    assert(kb.backoff_until_s - (1000u + 19u * 61u) <= ENUMA_PKB_MAX_BACKOFF_S);
    assert(enuma_pkb_unlock(&kb, pw, 6u, kb.backoff_until_s) == ENUMA_PKB_OK);
    printf("PASS: test_escape_switches_and_backoff_cap\n");
}

static void test_bio_unlock_and_drcs(void) {
    struct enuma_keybag_state kb;
    const uint8_t dev_id[8] = { 1,2,3,4,5,6,7,8 };
    const uint8_t salt[16] = { 2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2 };
    const uint8_t pw[] = "4321";

    enuma_pkb_init(&kb, dev_id, 0);
    assert(enuma_pkb_set_passcode(&kb, NULL, 0u, pw, 4u, salt, 50u) == ENUMA_PKB_OK);
    assert(enuma_pkb_lock(&kb) == ENUMA_PKB_OK);
    assert(enuma_pkb_bio_unlock(&kb) == ENUMA_PKB_OK);
    assert(enuma_pkb_get_sls(&kb) == ENUMA_AKS_SLS_BIO_UNLOCKED);
    assert(enuma_pkb_consume_bio_unlock(&kb) == ENUMA_PKB_OK);
    assert(enuma_pkb_get_sls(&kb) == ENUMA_AKS_SLS_UNLOCKED);
    assert(enuma_pkb_consume_bio_unlock(&kb) == ENUMA_PKB_ERR_LOCKED); // single-shot

    uint8_t out[ENUMA_ACM_RATCHET_RESP_LEN];
    size_t olen = 0u;
    assert(enuma_acm_handle_drcs(&kb, ENUMA_ACM_CMD_CTX_SEED, 13u, out, sizeof(out), &olen) == ENUMA_PKB_OK && olen == 32u);
    assert(enuma_acm_handle_drcs(&kb, ENUMA_ACM_CMD_EVAL_ACL, 0u, out, sizeof(out), &olen) == ENUMA_PKB_OK && out[0] == 1u);
    assert(enuma_acm_handle_drcs(&kb, ENUMA_ACM_CMD_RATCHET_STATE, 0u, out, sizeof(out), &olen) == ENUMA_PKB_OK &&
           olen == ENUMA_ACM_RATCHET_RESP_LEN && out[0] == 1u && out[1] == 2u && out[2] == 0u);
    printf("PASS: test_bio_unlock_and_drcs\n");
}

static void test_wave1_verify_only_disabled_and_global_creds(void) {
    struct enuma_keybag_state kb, kb2;
    const uint8_t dev_id[8] = { 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38 };
    const uint8_t salt[16] = { 9,8,7,6,5,4,3,2,1,0,1,2,3,4,5,6 };
    const uint8_t pw[] = "123456";
    const uint8_t bad[] = "000000";

    // No passcode -> SLS_DISABLED (3)
    enuma_pkb_init(&kb, dev_id, 0);
    assert(enuma_pkb_get_sls(&kb) == ENUMA_AKS_SLS_DISABLED);

    // Set passcode, lock, verify_only must NOT unlock
    assert(enuma_pkb_set_passcode(&kb, NULL, 0u, pw, 6u, salt, 100u) == ENUMA_PKB_OK);
    assert(enuma_pkb_lock(&kb) == ENUMA_PKB_OK);
    assert(enuma_pkb_verify_only(&kb, bad, 6u, 101u) == ENUMA_PKB_ERR_BAD_PASSCODE);
    assert(kb.locked == 1u);
    assert(enuma_pkb_verify_only(&kb, pw, 6u, 102u) == ENUMA_PKB_OK);
    assert(kb.locked == 1u); // still locked!

    // Bypass mode -> SLS_DISABLED (3)
    uint8_t wire[ENUMA_PKB_WIRE_SIZE];
    size_t wlen = 0u;
    assert(enuma_pkb_serialize(&kb, wire, sizeof(wire), &wlen) == ENUMA_PKB_OK);
    assert(enuma_pkb_deserialize(&kb2, wire, wlen, 1) == ENUMA_PKB_OK);
    assert(enuma_pkb_get_sls(&kb2) == ENUMA_AKS_SLS_DISABLED);

    // Normal restore -> has_pw=1, locked=1, sls=LOCKED
    assert(enuma_pkb_deserialize(&kb2, wire, wlen, 0) == ENUMA_PKB_OK);
    assert(kb2.has_passcode == 1u && kb2.locked == 1u);
    assert(enuma_pkb_get_sls(&kb2) == ENUMA_AKS_SLS_LOCKED);

    // Bio unlock consumed via enuma_pkb_unlock with pw_len == 0
    assert(enuma_pkb_unlock(&kb2, pw, 6u, 200u) == ENUMA_PKB_OK);
    assert(enuma_pkb_lock(&kb2) == ENUMA_PKB_OK);
    assert(enuma_pkb_bio_unlock(&kb2) == ENUMA_PKB_OK);
    assert(enuma_pkb_get_sls(&kb2) == ENUMA_AKS_SLS_BIO_UNLOCKED);
    assert(enuma_pkb_unlock(&kb2, NULL, 0u, 201u) == ENUMA_PKB_OK);
    assert(kb2.locked == 0u);
    assert(enuma_pkb_get_sls(&kb2) == ENUMA_AKS_SLS_UNLOCKED);
    printf("PASS: test_wave1_verify_only_and_disabled\n");
}

int main(void) {
    test_passcode_lifecycle_and_persist();
    test_escape_switches_and_backoff_cap();
    test_bio_unlock_and_drcs();
    test_wave1_verify_only_disabled_and_global_creds();
    printf("test_passcode_aks: ALL 4 SUITES PASSED\n");
    return 0;
}
