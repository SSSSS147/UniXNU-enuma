/* SPDX-License-Identifier: MIT */
/*
 * HakiosAesArm64.S -- ARMv8.2-A hardware AES-128-CBC decrypt for XNU EL1.
 *
 * Signature:
 *   void hakios_fp_aes128_cbc_decrypt_hw(
 *       const uint8_t rk[176],  // x0: FIPS-197 forward round keys rk[0..10]
 *       const uint8_t *iv,      // x1: 16B IV or NULL (all-zero IV)
 *       const uint8_t *in,      // x2: ciphertext buffer (len bytes)
 *       uint8_t *out,           // x3: plaintext buffer (may alias in)
 *       size_t len);            // x4: byte length (multiple of 16)
 *
 * EL1 safety: saves/restores caller's v0-v15 on 16B-aligned stack and wipes
 * round keys and plaintext from v0-v13 before restoring.
 */

#if defined(__aarch64__) || defined(__arm64__)

.text
.align 4
.globl _hakios_fp_aes128_cbc_decrypt_hw
_hakios_fp_aes128_cbc_decrypt_hw:
	cbz	x4, L_ret
	tst	x4, #15
	b.ne	L_ret

	/* Save v0..v15 (256 bytes, 16-byte aligned SP). */
	sub	sp, sp, #256
	mov	x9, sp
	st1.4s	{v0, v1, v2, v3}, [x9], #64
	st1.4s	{v4, v5, v6, v7}, [x9], #64
	st1.4s	{v8, v9, v10, v11}, [x9], #64
	st1.4s	{v12, v13, v14, v15}, [x9], #64

	/* Load forward round keys rk[0..10] into v0..v10. */
	ld1.16b	{v0, v1, v2, v3}, [x0], #64
	ld1.16b	{v4, v5, v6, v7}, [x0], #64
	ld1.16b	{v8, v9, v10}, [x0]

	/* Convert inner round keys rk[1..9] to Equivalent Inverse Cipher form. */
	aesimc	v1.16b, v1.16b
	aesimc	v2.16b, v2.16b
	aesimc	v3.16b, v3.16b
	aesimc	v4.16b, v4.16b
	aesimc	v5.16b, v5.16b
	aesimc	v6.16b, v6.16b
	aesimc	v7.16b, v7.16b
	aesimc	v8.16b, v8.16b
	aesimc	v9.16b, v9.16b

	/* Load IV into v11 (zero if NULL). */
	cbz	x1, L_zero_iv
	ldr	q11, [x1]
	b	L_loop
L_zero_iv:
	movi	v11.16b, #0

.align 4
L_loop:
	ldr	q12, [x2], #16
	mov	v13.16b, v12.16b

	aesd	v12.16b, v10.16b
	aesimc	v12.16b, v12.16b
	aesd	v12.16b, v9.16b
	aesimc	v12.16b, v12.16b
	aesd	v12.16b, v8.16b
	aesimc	v12.16b, v12.16b
	aesd	v12.16b, v7.16b
	aesimc	v12.16b, v12.16b
	aesd	v12.16b, v6.16b
	aesimc	v12.16b, v12.16b
	aesd	v12.16b, v5.16b
	aesimc	v12.16b, v12.16b
	aesd	v12.16b, v4.16b
	aesimc	v12.16b, v12.16b
	aesd	v12.16b, v3.16b
	aesimc	v12.16b, v12.16b
	aesd	v12.16b, v2.16b
	aesimc	v12.16b, v12.16b
	aesd	v12.16b, v1.16b
	eor	v12.16b, v12.16b, v0.16b

	eor	v12.16b, v12.16b, v11.16b
	str	q12, [x3], #16
	mov	v11.16b, v13.16b

	subs	x4, x4, #16
	b.ne	L_loop

	/* Wipe key material and plaintext residues before restoring caller state. */
	movi	v0.16b, #0
	movi	v1.16b, #0
	movi	v2.16b, #0
	movi	v3.16b, #0
	movi	v4.16b, #0
	movi	v5.16b, #0
	movi	v6.16b, #0
	movi	v7.16b, #0
	movi	v8.16b, #0
	movi	v9.16b, #0
	movi	v10.16b, #0
	movi	v11.16b, #0
	movi	v12.16b, #0
	movi	v13.16b, #0

	mov	x9, sp
	ld1.4s	{v0, v1, v2, v3}, [x9], #64
	ld1.4s	{v4, v5, v6, v7}, [x9], #64
	ld1.4s	{v8, v9, v10, v11}, [x9], #64
	ld1.4s	{v12, v13, v14, v15}, [x9], #64
	add	sp, sp, #256

L_ret:
	ret

#endif /* __aarch64__ || __arm64__ */
