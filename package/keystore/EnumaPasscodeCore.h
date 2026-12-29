// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure-C11 soft AppleKeyStore keybag + MiniACM DRCS v2 core state machine for enuma (21H461).
//
// HARD SAFETY INVARIANTS:
// - Escape switch A (passcode_reset): clears passcode in memory to noPin; never touches Keychain deviceKey.
// - Escape switch B (aks_bypass): non-destructive temporary unlocked noPin view; never mutates saved bag.
// - Backoff is capped at 60 seconds; NEVER implements permanent lockout or wipe/erase.
// - Supports sls=7 (BioUnlocked) for Touch ID / 2D Face ID single-shot unlock consumption.
#ifndef ENUMA_PASSCODE_CORE_H
#define ENUMA_PASSCODE_CORE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ENUMA_PKB_MAGIC               0x45504B42u /* 'EPKB' */
#define ENUMA_PKB_VERSION             1u
#define ENUMA_PKB_SALT_LEN            16u
#define ENUMA_PKB_HASH_LEN            32u
#define ENUMA_PKB_MAX_BACKOFF_S       60u
#define ENUMA_PKB_FREE_ATTEMPTS       5u
#define ENUMA_PKB_HASH_ITERS          64u

// AppleKeyStore lock-state bits (matches 21H461 _aks_get_lock_state).
#define ENUMA_AKS_STATE_LOCKED        (1u << 0)
#define ENUMA_AKS_STATE_NO_PIN        (1u << 1)
#define ENUMA_AKS_STATE_UNLOCKED_BOOT (1u << 2)
#define ENUMA_AKS_STATE_MESA_TOKEN    (1u << 4)

// SBFMobileKeyBagState system lock states (sls = 0..7 verified in 21H461).
#define ENUMA_AKS_SLS_UNLOCKED        0u
#define ENUMA_AKS_SLS_LOCKED          1u
#define ENUMA_AKS_SLS_DISABLED        3u
#define ENUMA_AKS_SLS_BIO_UNLOCKED    7u

// Return codes.
#define ENUMA_PKB_OK                  0
#define ENUMA_PKB_ERR_PARAM           (-1)
#define ENUMA_PKB_ERR_BAD_PASSCODE    (-2)
#define ENUMA_PKB_ERR_BACKOFF         (-3)
#define ENUMA_PKB_ERR_CORRUPT         (-4)
#define ENUMA_PKB_ERR_LOCKED          (-5)

// MiniACM DRCS v2 command IDs (aligned with 21H461 SharedUtils / iola1999 analysis).
#define ENUMA_ACM_CMD_EVAL_ACL        32u
#define ENUMA_ACM_CMD_CTX_SEED        41u
#define ENUMA_ACM_CMD_RATCHET_STATE   51u
#define ENUMA_ACM_RATCHET_RESP_LEN    331u

struct enuma_keybag_state {
    uint32_t initialized;
    uint32_t has_passcode;
    uint32_t locked;
    uint32_t unlocked_since_boot;
    uint32_t sls;
    uint32_t bypass_active;       // enuma-aks-bypass=1 (non-destructive)
    uint32_t failed_attempts;
    uint64_t backoff_until_s;
    uint32_t generation;
    uint8_t  salt[ENUMA_PKB_SALT_LEN];
    uint8_t  passcode_hash[ENUMA_PKB_HASH_LEN];
    uint8_t  device_key_id[8];    // preserved across passcode reset (Keychain compatibility)
    uint32_t event_seq;           // incremented on 0xe3ffd00d state change broadcast
    uint32_t first_unlock_fired;  // 0xe3ffd00f
};

// Serialized on-disk record (76 bytes, little-endian, magic + version + checksum).
#define ENUMA_PKB_WIRE_SIZE           76u

void enuma_pkb_init(struct enuma_keybag_state *kb, const uint8_t device_key_id[8], int bypass_boot);
void enuma_pkb_apply_reset_escape(struct enuma_keybag_state *kb);
uint32_t enuma_pkb_get_lock_state(const struct enuma_keybag_state *kb);
uint32_t enuma_pkb_get_sls(const struct enuma_keybag_state *kb);

int enuma_pkb_set_passcode(struct enuma_keybag_state *kb, const uint8_t *old_pw, size_t old_len,
                           const uint8_t *new_pw, size_t new_len,
                           const uint8_t salt[ENUMA_PKB_SALT_LEN], uint64_t now_s);
int enuma_pkb_delete_passcode(struct enuma_keybag_state *kb, const uint8_t *cur_pw, size_t cur_len,
                              uint64_t now_s);
int enuma_pkb_lock(struct enuma_keybag_state *kb);
int enuma_pkb_unlock(struct enuma_keybag_state *kb, const uint8_t *pw, size_t pw_len, uint64_t now_s);
int enuma_pkb_verify_only(struct enuma_keybag_state *kb, const uint8_t *pw, size_t pw_len, uint64_t now_s);
int enuma_pkb_bio_unlock(struct enuma_keybag_state *kb);
int enuma_pkb_consume_bio_unlock(struct enuma_keybag_state *kb);

int enuma_pkb_serialize(const struct enuma_keybag_state *kb, uint8_t *out, size_t cap, size_t *out_len);
int enuma_pkb_deserialize(struct enuma_keybag_state *kb, const uint8_t *in, size_t len, int bypass_boot);

// Minimal MiniACM DRCS v2 dispatcher (cmd 32/41/51).
int enuma_acm_handle_drcs(const struct enuma_keybag_state *kb, uint32_t cmd, uint32_t type,
                          uint8_t *out, size_t cap, size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif // ENUMA_PASSCODE_CORE_H
