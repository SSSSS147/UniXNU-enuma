/* SPDX-License-Identifier: MIT */
#include "HakiosFairPlayCore.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void test_fips197_ecb(void)
{
	/* FIPS-197 Appendix B */
	static const uint8_t key[16] = {
		0x2b, 0x7e, 0x15, 0x16, 0x28, 0xae, 0xd2, 0xa6,
		0xab, 0xf7, 0x15, 0x88, 0x09, 0xcf, 0x4f, 0x3c,
	};
	static const uint8_t pt[16] = {
		0x32, 0x43, 0xf6, 0xa8, 0x88, 0x5a, 0x30, 0x8d,
		0x31, 0x31, 0x98, 0xa2, 0xe0, 0x37, 0x07, 0x34,
	};
	static const uint8_t expected_ct[16] = {
		0x39, 0x25, 0x84, 0x1d, 0x02, 0xdc, 0x09, 0xfb,
		0xdc, 0x11, 0x85, 0x97, 0x19, 0x6a, 0x0b, 0x32,
	};
	uint8_t rk[HAKIOS_FP_AES128_RK_BYTES];
	uint8_t ct[16];
	uint8_t dec[16];
	hakios_fp_aes128_expand_key(key, rk);
	hakios_fp_aes128_encrypt_block_rk(rk, pt, ct);
	assert(memcmp(ct, expected_ct, 16) == 0);
	hakios_fp_aes128_decrypt_block_rk(rk, ct, dec);
	assert(memcmp(dec, pt, 16) == 0);
}

static void test_cbc_4k_roundtrip_and_hook(void)
{
	static uint8_t key[16] = {
		0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
		0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f,
	};
	static uint8_t iv[16] = {
		0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
		0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f,
	};
	uint8_t rk[HAKIOS_FP_AES128_RK_BYTES];
	uint8_t pt[HAKIOS_FP_PAGE_SIZE];
	uint8_t ct[HAKIOS_FP_PAGE_SIZE];
	uint8_t out[HAKIOS_FP_PAGE_SIZE];

	for (size_t i = 0; i < sizeof(pt); ++i) {
		pt[i] = (uint8_t)((i * 37u + 13u) & 0xffu);
	}
	hakios_fp_aes128_expand_key(key, rk);

	/* CBC encrypt using ECB block primitive */
	uint8_t chain[16];
	memcpy(chain, iv, 16);
	for (size_t off = 0; off < sizeof(pt); off += 16) {
		uint8_t blk[16];
		for (unsigned j = 0; j < 16; ++j) {
			blk[j] = (uint8_t)(pt[off + j] ^ chain[j]);
		}
		hakios_fp_aes128_encrypt_block_rk(rk, blk, ct + off);
		memcpy(chain, ct + off, 16);
	}

	/* Disjoint decrypt */
	assert(hakios_fp_aes128_cbc_decrypt_rk(rk, iv, ct, out, sizeof(ct)) == HAKIOS_FP_OK);
	assert(memcmp(out, pt, sizeof(pt)) == 0);

	/* In-place decrypt */
	memcpy(out, ct, sizeof(ct));
	assert(hakios_fp_aes128_cbc_decrypt_rk(rk, iv, out, out, sizeof(out)) == HAKIOS_FP_OK);
	assert(memcmp(out, pt, sizeof(pt)) == 0);

	/* Invalid length rejected */
	assert(hakios_fp_aes128_cbc_decrypt_rk(rk, iv, ct, out, 15u) == HAKIOS_FP_ERR_INVAL);
	assert(hakios_fp_aes128_cbc_decrypt_rk(rk, iv, ct, out, 0u) == HAKIOS_FP_ERR_INVAL);
}

int main(void)
{
	test_fips197_ecb();
	test_cbc_4k_roundtrip_and_hook();
	printf("PASS test_fairplay_aes\n");
	return 0;
}
