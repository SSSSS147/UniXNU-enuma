// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure-C11 soft AppleKeyStore keybag + MiniACM DRCS v2 core state machine for enuma (21H461).
#include "EnumaPasscodeCore.h"

#include <string.h>

// Compact freestanding FIPS 180-4 SHA-256 (zero external deps).
static const uint32_t k_sha256_k[64] = {
    0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
    0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
    0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
    0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
    0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
    0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
    0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
    0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
};

static uint32_t rotr32(uint32_t x, unsigned n) { return (x >> n) | (x << (32u - n)); }

static void sha256_compress(uint32_t st[8], const uint8_t block[64])
{
    uint32_t w[64];
    for (unsigned i = 0u; i < 16u; ++i) {
        w[i] = ((uint32_t)block[i * 4u] << 24) |
               ((uint32_t)block[i * 4u + 1u] << 16) |
               ((uint32_t)block[i * 4u + 2u] << 8) |
               ((uint32_t)block[i * 4u + 3u]);
    }
    for (unsigned i = 16u; i < 64u; ++i) {
        uint32_t s0 = rotr32(w[i - 15u], 7u) ^ rotr32(w[i - 15u], 18u) ^ (w[i - 15u] >> 3);
        uint32_t s1 = rotr32(w[i - 2u], 17u) ^ rotr32(w[i - 2u], 19u) ^ (w[i - 2u] >> 10);
        w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
    }
    uint32_t a = st[0], b = st[1], c = st[2], d = st[3];
    uint32_t e = st[4], f = st[5], g = st[6], h = st[7];
    for (unsigned i = 0u; i < 64u; ++i) {
        uint32_t S1 = rotr32(e, 6u) ^ rotr32(e, 11u) ^ rotr32(e, 25u);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + S1 + ch + k_sha256_k[i] + w[i];
        uint32_t S0 = rotr32(a, 2u) ^ rotr32(a, 13u) ^ rotr32(a, 22u);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    st[0] += a; st[1] += b; st[2] += c; st[3] += d;
    st[4] += e; st[5] += f; st[6] += g; st[7] += h;
}

static void sha256_buf(const uint8_t *data, size_t len, uint8_t out[32])
{
    uint32_t st[8] = {
        0x6a09e667u,0xbb67ae85u,0x3c6ef372u,0xa54ff53au,
        0x510e527fu,0x9b05688cu,0x1f83d9abu,0x5be0cd19u
    };
    uint8_t blk[64];
    size_t i = 0u;
    while (len - i >= 64u) {
        sha256_compress(st, data + i);
        i += 64u;
    }
    size_t rem = len - i;
    memset(blk, 0, sizeof(blk));
    if (rem > 0u) memcpy(blk, data + i, rem);
    blk[rem] = 0x80u;
    if (rem > 55u) {
        sha256_compress(st, blk);
        memset(blk, 0, sizeof(blk));
    }
    uint64_t bits = (uint64_t)len * 8ULL;
    for (unsigned j = 0u; j < 8u; ++j) {
        blk[63u - j] = (uint8_t)((bits >> (j * 8u)) & 0xFFu);
    }
    sha256_compress(st, blk);
    for (unsigned j = 0u; j < 8u; ++j) {
        out[j * 4u + 0u] = (uint8_t)(st[j] >> 24);
        out[j * 4u + 1u] = (uint8_t)(st[j] >> 16);
        out[j * 4u + 2u] = (uint8_t)(st[j] >> 8);
        out[j * 4u + 3u] = (uint8_t)(st[j]);
    }
}

static void derive_pw_hash(const uint8_t salt[ENUMA_PKB_SALT_LEN],
                           const uint8_t *pw, size_t pw_len,
                           uint8_t out[ENUMA_PKB_HASH_LEN])
{
    uint8_t work[ENUMA_PKB_SALT_LEN + 128u];
    size_t use_len = (pw_len > 128u) ? 128u : pw_len;
    memcpy(work, salt, ENUMA_PKB_SALT_LEN);
    if (use_len > 0u && pw != NULL) {
        memcpy(work + ENUMA_PKB_SALT_LEN, pw, use_len);
    }
    sha256_buf(work, ENUMA_PKB_SALT_LEN + use_len, out);
    for (unsigned i = 1u; i < ENUMA_PKB_HASH_ITERS; ++i) {
        uint8_t iter[ENUMA_PKB_HASH_LEN + ENUMA_PKB_SALT_LEN];
        memcpy(iter, out, ENUMA_PKB_HASH_LEN);
        memcpy(iter + ENUMA_PKB_HASH_LEN, salt, ENUMA_PKB_SALT_LEN);
        sha256_buf(iter, sizeof(iter), out);
    }
}

static int ct_memeq(const uint8_t *a, const uint8_t *b, size_t n)
{
    uint8_t diff = 0u;
    for (size_t i = 0u; i < n; ++i) diff |= (uint8_t)(a[i] ^ b[i]);
    return diff == 0u;
}

static void wr_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint32_t rd_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t fnv1a_32(const uint8_t *data, size_t len)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0u; i < len; ++i) {
        h ^= data[i];
        h *= 16777619u;
    }
    return h;
}

void enuma_pkb_init(struct enuma_keybag_state *kb, const uint8_t device_key_id[8], int bypass_boot)
{
    if (!kb) return;
    memset(kb, 0, sizeof(*kb));
    kb->initialized = 1u;
    kb->unlocked_since_boot = 1u;
    kb->sls = ENUMA_AKS_SLS_UNLOCKED;
    kb->bypass_active = bypass_boot ? 1u : 0u;
    if (device_key_id) memcpy(kb->device_key_id, device_key_id, 8u);
}

void enuma_pkb_apply_reset_escape(struct enuma_keybag_state *kb)
{
    if (!kb) return;
    // Clear passcode ONLY; keep device_key_id intact so Keychain stays readable.
    kb->has_passcode = 0u;
    kb->locked = 0u;
    kb->unlocked_since_boot = 1u;
    kb->sls = ENUMA_AKS_SLS_UNLOCKED;
    kb->failed_attempts = 0u;
    kb->backoff_until_s = 0ULL;
    memset(kb->salt, 0, sizeof(kb->salt));
    memset(kb->passcode_hash, 0, sizeof(kb->passcode_hash));
    kb->generation++;
    kb->event_seq++;
}

uint32_t enuma_pkb_get_lock_state(const struct enuma_keybag_state *kb)
{
    if (!kb) return ENUMA_AKS_STATE_NO_PIN | ENUMA_AKS_STATE_UNLOCKED_BOOT;
    if (kb->bypass_active) {
        return ENUMA_AKS_STATE_NO_PIN | ENUMA_AKS_STATE_UNLOCKED_BOOT;
    }
    uint32_t st = 0u;
    if (!kb->has_passcode) st |= ENUMA_AKS_STATE_NO_PIN;
    if (kb->locked) st |= ENUMA_AKS_STATE_LOCKED;
    if (kb->unlocked_since_boot) st |= ENUMA_AKS_STATE_UNLOCKED_BOOT;
    return st;
}

uint32_t enuma_pkb_get_sls(const struct enuma_keybag_state *kb)
{
    if (!kb || kb->bypass_active || !kb->has_passcode) return ENUMA_AKS_SLS_DISABLED;
    return kb->sls;
}

static int verify_pw(struct enuma_keybag_state *kb, const uint8_t *pw, size_t pw_len, uint64_t now_s)
{
    if (!kb->has_passcode) return ENUMA_PKB_OK;
    if (kb->backoff_until_s > now_s) return ENUMA_PKB_ERR_BACKOFF;
    uint8_t cand[ENUMA_PKB_HASH_LEN];
    derive_pw_hash(kb->salt, pw, pw_len, cand);
    if (ct_memeq(cand, kb->passcode_hash, ENUMA_PKB_HASH_LEN)) {
        kb->failed_attempts = 0u;
        kb->backoff_until_s = 0ULL;
        return ENUMA_PKB_OK;
    }
    kb->failed_attempts++;
    if (kb->failed_attempts > ENUMA_PKB_FREE_ATTEMPTS) {
        uint32_t over = kb->failed_attempts - ENUMA_PKB_FREE_ATTEMPTS;
        uint32_t delay = over * 10u;
        if (delay > ENUMA_PKB_MAX_BACKOFF_S) delay = ENUMA_PKB_MAX_BACKOFF_S;
        kb->backoff_until_s = now_s + (uint64_t)delay;
    }
    return ENUMA_PKB_ERR_BAD_PASSCODE;
}

int enuma_pkb_set_passcode(struct enuma_keybag_state *kb, const uint8_t *old_pw, size_t old_len,
                           const uint8_t *new_pw, size_t new_len,
                           const uint8_t salt[ENUMA_PKB_SALT_LEN], uint64_t now_s)
{
    if (!kb || !new_pw || new_len == 0u || !salt) return ENUMA_PKB_ERR_PARAM;
    if (kb->has_passcode && !kb->bypass_active) {
        int rc = verify_pw(kb, old_pw, old_len, now_s);
        if (rc != ENUMA_PKB_OK) return rc;
    }
    memcpy(kb->salt, salt, ENUMA_PKB_SALT_LEN);
    derive_pw_hash(kb->salt, new_pw, new_len, kb->passcode_hash);
    kb->has_passcode = 1u;
    kb->locked = 0u;
    kb->unlocked_since_boot = 1u;
    kb->sls = ENUMA_AKS_SLS_UNLOCKED;
    kb->failed_attempts = 0u;
    kb->backoff_until_s = 0ULL;
    kb->generation++;
    kb->event_seq++;
    return ENUMA_PKB_OK;
}

int enuma_pkb_delete_passcode(struct enuma_keybag_state *kb, const uint8_t *cur_pw, size_t cur_len,
                              uint64_t now_s)
{
    if (!kb) return ENUMA_PKB_ERR_PARAM;
    if (!kb->has_passcode) return ENUMA_PKB_OK;
    if (!kb->bypass_active) {
        int rc = verify_pw(kb, cur_pw, cur_len, now_s);
        if (rc != ENUMA_PKB_OK) return rc;
    }
    enuma_pkb_apply_reset_escape(kb);
    return ENUMA_PKB_OK;
}

int enuma_pkb_lock(struct enuma_keybag_state *kb)
{
    if (!kb) return ENUMA_PKB_ERR_PARAM;
    if (kb->bypass_active || !kb->has_passcode) {
        return ENUMA_PKB_OK;
    }
    kb->locked = 1u;
    kb->sls = ENUMA_AKS_SLS_LOCKED;
    kb->event_seq++;
    return ENUMA_PKB_OK;
}

int enuma_pkb_verify_only(struct enuma_keybag_state *kb, const uint8_t *pw, size_t pw_len, uint64_t now_s)
{
    if (!kb) return ENUMA_PKB_ERR_PARAM;
    if (kb->bypass_active || !kb->has_passcode) return ENUMA_PKB_OK;
    return verify_pw(kb, pw, pw_len, now_s);
}

int enuma_pkb_unlock(struct enuma_keybag_state *kb, const uint8_t *pw, size_t pw_len, uint64_t now_s)
{
    if (!kb) return ENUMA_PKB_ERR_PARAM;
    if (kb->bypass_active || !kb->has_passcode) {
        kb->locked = 0u;
        kb->unlocked_since_boot = 1u;
        kb->sls = ENUMA_AKS_SLS_DISABLED;
        return ENUMA_PKB_OK;
    }
    if (pw_len == 0u && kb->sls == ENUMA_AKS_SLS_BIO_UNLOCKED) {
        return enuma_pkb_consume_bio_unlock(kb);
    }
    int rc = verify_pw(kb, pw, pw_len, now_s);
    if (rc != ENUMA_PKB_OK) return rc;
    kb->locked = 0u;
    if (!kb->unlocked_since_boot) {
        kb->unlocked_since_boot = 1u;
        kb->first_unlock_fired = 1u;
    }
    kb->sls = ENUMA_AKS_SLS_UNLOCKED;
    kb->event_seq++;
    return ENUMA_PKB_OK;
}

int enuma_pkb_bio_unlock(struct enuma_keybag_state *kb)
{
    if (!kb) return ENUMA_PKB_ERR_PARAM;
    if (!kb->unlocked_since_boot) return ENUMA_PKB_ERR_LOCKED; // First unlock after boot requires passcode
    kb->sls = ENUMA_AKS_SLS_BIO_UNLOCKED;
    kb->event_seq++;
    return ENUMA_PKB_OK;
}

int enuma_pkb_consume_bio_unlock(struct enuma_keybag_state *kb)
{
    if (!kb) return ENUMA_PKB_ERR_PARAM;
    if (kb->sls != ENUMA_AKS_SLS_BIO_UNLOCKED) return ENUMA_PKB_ERR_LOCKED;
    kb->locked = 0u;
    kb->sls = ENUMA_AKS_SLS_UNLOCKED;
    kb->failed_attempts = 0u;
    kb->backoff_until_s = 0ULL;
    kb->event_seq++;
    return ENUMA_PKB_OK;
}

int enuma_pkb_serialize(const struct enuma_keybag_state *kb, uint8_t *out, size_t cap, size_t *out_len)
{
    if (!kb || !out || cap < ENUMA_PKB_WIRE_SIZE) return ENUMA_PKB_ERR_PARAM;
    memset(out, 0, ENUMA_PKB_WIRE_SIZE);
    wr_le32(out + 0u, ENUMA_PKB_MAGIC);
    wr_le32(out + 4u, ENUMA_PKB_VERSION);
    wr_le32(out + 8u, kb->has_passcode ? 1u : 0u);
    wr_le32(out + 12u, kb->generation);
    memcpy(out + 16u, kb->salt, ENUMA_PKB_SALT_LEN);
    memcpy(out + 32u, kb->passcode_hash, ENUMA_PKB_HASH_LEN);
    memcpy(out + 64u, kb->device_key_id, 8u);
    uint32_t csum = fnv1a_32(out, 72u);
    wr_le32(out + 72u, csum);
    if (out_len) *out_len = ENUMA_PKB_WIRE_SIZE;
    return ENUMA_PKB_OK;
}

int enuma_pkb_deserialize(struct enuma_keybag_state *kb, const uint8_t *in, size_t len, int bypass_boot)
{
    if (!kb || !in || len < ENUMA_PKB_WIRE_SIZE) return ENUMA_PKB_ERR_CORRUPT;
    if (rd_le32(in + 0u) != ENUMA_PKB_MAGIC || rd_le32(in + 4u) != ENUMA_PKB_VERSION) {
        return ENUMA_PKB_ERR_CORRUPT;
    }
    if (fnv1a_32(in, 72u) != rd_le32(in + 72u)) {
        return ENUMA_PKB_ERR_CORRUPT;
    }
    memset(kb, 0, sizeof(*kb));
    kb->initialized = 1u;
    kb->has_passcode = rd_le32(in + 8u) ? 1u : 0u;
    kb->generation = rd_le32(in + 12u);
    memcpy(kb->salt, in + 16u, ENUMA_PKB_SALT_LEN);
    memcpy(kb->passcode_hash, in + 32u, ENUMA_PKB_HASH_LEN);
    memcpy(kb->device_key_id, in + 64u, 8u);
    kb->bypass_active = bypass_boot ? 1u : 0u;
    if (kb->has_passcode && !kb->bypass_active) {
        kb->locked = 1u;
        kb->unlocked_since_boot = 0u;
        kb->sls = ENUMA_AKS_SLS_LOCKED;
    } else {
        kb->locked = 0u;
        kb->unlocked_since_boot = 1u;
        kb->sls = ENUMA_AKS_SLS_UNLOCKED;
    }
    return ENUMA_PKB_OK;
}

int enuma_acm_handle_drcs(const struct enuma_keybag_state *kb, uint32_t cmd, uint32_t type,
                          uint8_t *out, size_t cap, size_t *out_len)
{
    if (!kb || !out) return ENUMA_PKB_ERR_PARAM;
    if (cmd == ENUMA_ACM_CMD_CTX_SEED && type == 13u) {
        if (cap < 32u) return ENUMA_PKB_ERR_PARAM;
        for (uint32_t i = 0u; i < 32u; ++i) {
            out[i] = (uint8_t)(0xA5u ^ (uint8_t)(i * 13u + kb->generation));
        }
        if (out_len) *out_len = 32u;
        return ENUMA_PKB_OK;
    }
    if (cmd == ENUMA_ACM_CMD_EVAL_ACL) {
        if (cap < 1u) return ENUMA_PKB_ERR_PARAM;
        out[0] = (kb->bypass_active || !kb->locked) ? 1u : 0u;
        if (out_len) *out_len = 1u;
        return ENUMA_PKB_OK;
    }
    if (cmd == ENUMA_ACM_CMD_RATCHET_STATE) {
        if (cap < ENUMA_ACM_RATCHET_RESP_LEN) return ENUMA_PKB_ERR_PARAM;
        memset(out, 0, ENUMA_ACM_RATCHET_RESP_LEN);
        out[0] = 1u; // ratchet version/enabled
        out[1] = 2u; // state = ready/notarmed
        out[2] = 0u; // error = none
        if (out_len) *out_len = ENUMA_ACM_RATCHET_RESP_LEN;
        return ENUMA_PKB_OK;
    }
    return ENUMA_PKB_ERR_PARAM;
}
