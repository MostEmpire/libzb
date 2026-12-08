/*
 * ss_tlCCM.c -- CCM* and the MMO hash: the stack's authenticated encryption
 * and key hashing.
 *
 * CCM* (Zigbee spec annex A) is counter mode with CBC-MAC: the payload is
 * encrypted and a message integrity code (MIC) is computed over both the
 * payload and a header that travels in the clear. Zigbee's security level 5
 * uses a four-byte MIC, which is where every 4 in this file comes from -- it
 * is the M parameter, passed to each transform as its first argument.
 *
 * The file provides:
 *
 *   aes_ccmAuthTran      the CBC-MAC pass: computes the MIC
 *   aes_ccmBaseTran      the counter-mode pass, both directions
 *   aes_ccmEncTran,      the two directions of aes_ccmBaseTran
 *   aes_ccmDecTran
 *   aes_ccmDecAuthTran   recompute a MIC and compare it with the received one
 *   ss_ccmEncryption,    what the NWK and APS layers call: encrypt and append
 *   ss_ccmDecryption     the MIC, or decrypt and check it
 *   tl_cryHashFunction,  the Matyas-Meyer-Oseas hash (spec B.6)
 *   ss_mmoHash
 *   ss_ttlMAC,           the keyed hash (HMAC, spec B.1.4) and the key
 *   ss_keyHash           derivation built on it
 *   ss_tlChallengeGen    random challenge bytes
 *
 * AES-128 itself is the hardware block cipher, aes_encrypt (aes_drv.h).
 * Interface: ss_tlCCM.h and ss_ccm.h.
 */

/*
 * Copyright (c) 2021, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *   (libzb_router.a of the Telink Zigbee SDK, whose behaviour this file
 *   re-implements)
 * Copyright (C) 2026 The libzb authors.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "fw.h"
#include "sdk_ev.h"
#include "sdk_ev_buffer.h"
#include "sdk_string.h"
#include "aes_drv.h"
#include "ss_ccm.h"
#include "ss_tlCCM.h"

/*
 * Zigbee's MIC-32: four bytes of integrity code, appended after the payload.
 * The security level fixes it, so it is a constant here rather than a
 * parameter -- the transforms take it as one because they are general.
 */
#define SS_CCM_MIC_LEN              4

/*
 * CCM* counter mode: the nonce and the flags byte.
 *
 * Zigbee fixes L -- the width of the length field -- at two, which is what
 * makes the nonce thirteen bytes and leaves the last two bytes of the block
 * for the counter. The flags byte of a counter block is L-1 with every other
 * bit zero, so it is the constant one rather than anything computed.
 */
#define CCM_NONCE_LEN               13
#define CCM_CTR_FLAGS               1

/* aes_ccmBaseTran's ninth argument: the direction. */
#define CCM_TRAN_ENCRYPT            0
#define CCM_TRAN_DECRYPT            1

/* The same two values, as aes_ccmEncTran and aes_ccmDecTran pass them. */
#define AES_CCM_ENCRYPT             0
#define AES_CCM_DECRYPT             1

/* The low four bits of a length: its offset into a sixteen-byte block. */
#define AES_CCM_BLOCK_MASK          15

/*
 * Authenticated data is prefixed with its own length, two bytes big endian,
 * before being run through the MAC. That prefix is why the buffer allocated
 * for it is two bytes longer than the data.
 */
#define AES_CCM_AUTH_LEN_PREFIX     2

/* Nothing could be allocated to stage the authenticated data in. */
#define AES_CCM_AUTH_NO_BUF         0xff

/*
 * The largest MIC any of these transforms produces. CCM* allows 4, 8 or 16
 * bytes; the buffer is sized for the largest even though this stack only ever
 * asks for four, because the transform is told the length at run time.
 */
#define AES_CCM_MIC_MAX_LEN         16

/*
 * aes_ccmDecAuthTran's answer. Non-zero means "do not trust this message";
 * the value is 0xff rather than 1 so that a partially-cleared byte cannot
 * look like success.
 */
#define AES_CCM_AUTH_FAIL           0xff
#define AES_CCM_AUTH_OK             0

/*
 * The keyed hash of Zigbee spec B.1.4: HMAC built on the block-cipher hash.
 * The block is sixteen bytes because the underlying hash is AES-128 in
 * Matyas-Meyer-Oseas mode, so everything there is in units of sixteen.
 */
#define SS_HASH_BLOCK_LEN           16
#define SS_HMAC_IPAD                0x36
#define SS_HMAC_OPAD                0x5c

/*
 * The HMAC scratch buffer is a whole 128-byte ev_buffer and the padded key
 * takes the first block of it, which is what caps the message at 112.
 */
#define SS_HMAC_BUF_LEN             128
#define SS_HMAC_MAX_MSG_LEN         (SS_HMAC_BUF_LEN - SS_HASH_BLOCK_LEN)

/*
 * The source lines ss_ttlMAC reports with its two exceptions.
 * sys_exceptionPost takes (line, event), and the SDK's ZB_EXCEPTION_POST
 * macro fills the first from __LINE__, so these are the lines of the two
 * posts in Telink's own ss_tlCCM.c; they are kept so that an exception report
 * reads the same as the SDK library's.
 */
#define SS_TTL_MAC_TOO_LONG_SRC_LINE    138
#define SS_TTL_MAC_NO_BUF_SRC_LINE      156

/*
 * Exception codes (zb_common.h). They are named from what fails at the call
 * site: a parameter out of range, and no buffer to be had.
 */
#define SYS_EXCEPTTION_COMMON_PARAM_ERROR 4
#define SYS_EXCEPTTION_COMMON_BUFFER_OVERFLOWN 2

/*
 * The header block of CCM*: a flags byte, the nonce, and the message length
 * big endian. The flags carry the MIC length as (M-2)/2 in bits 3..5, a bit
 * for whether there is authenticated data at all, and L-1 in the low bits --
 * one, because Zigbee fixes L at two. This is the SDK's aes_ccm_flags_t; the
 * 3-bit M field truncates (M-2)/2 to three bits.
 */
typedef union {
	u8 val;
	struct {
		u8 L        : 3;        /* bits 0-2, L-1 */
		u8 M        : 3;        /* bits 3-5, (M-2)/2 */
		u8 aData    : 1;        /* bit  6   */
		u8 reserved : 1;        /* bit  7   */
	} bf;
} aes_ccm_flags_t;             /* 1 */

/*
 * Compute the CCM* integrity code over the authenticated data and the
 * message, into pMic (micLen bytes). Returns 0, or AES_CCM_AUTH_NO_BUF when
 * no buffer could be allocated to stage the authenticated data.
 *
 * This is CBC-MAC with AES-128 (spec A.2.2): a chain of blocks, each
 * exclusive-ORed into the running value before that value is encrypted, and
 * the first micLen bytes of what comes out are the code. The chain is the
 * header block B0 (flags, nonce, message length), then the authenticated
 * data prefixed with its two-byte length, then the message, each region
 * zero-padded to whole blocks. It does not encrypt the message -- the
 * counter-mode pass that does is aes_ccmBaseTran.
 *
 * The authenticated data is staged in an allocated buffer and the message is
 * not: the data has to be prefixed with its own length, and doing that in
 * place would mean writing in front of a caller buffer. The message needs no
 * prefix, so it is read where it lies.
 *
 * The blocks are staged one at a time into a sixteen-byte working block, and
 * the loop is rotated: each pass mixes in the block that was staged last and
 * then stages the next one. That is why the header block is built before the
 * loop and why the last block staged is never used -- the total says when to
 * stop, and by then the message is exhausted.
 *
 * A short final block of either region is zero-padded, as CCM* specifies;
 * leaving the tail of the working block alone would mix in whatever the
 * previous block left there.
 *
 * The running total of padded lengths is accumulated in a byte, and it can
 * wrap. Both regions are rounded up to whole blocks before they are added, so
 * the wrap comes as soon as roundUp16(authLen + 2) + roundUp16(msgLen)
 * exceeds 255 -- with no authenticated data, a message of 225 bytes. Past
 * that the total comes out small, the chain stops early, and the code is
 * computed over a prefix of the message. It cannot be reached in service: a
 * frame that gets here is bounded by the 127-byte MAC payload, so the two
 * rounded regions together stay under 160.
 *
 * The M field is three bits wide, so a MIC length whose (len - 2) / 2
 * exceeds seven is truncated rather than spilling into the Adata and
 * reserved bits. Every caller passes SS_CCM_MIC_LEN.
 */
u8 aes_ccmAuthTran(u8 micLen, u8 *pKey, u8 *pNonce, u8 *pMsg, u16 msgLen,
                   u8 *pAuth, u8 authLen, u8 *pMic)
{
	u8  x[AES_BLOCK_LEN];
	u8  block[AES_BLOCK_LEN];
	aes_ccm_flags_t flags;
	u8 *pAuthBuf;
	u32 offset;
	u32 total;
	u8  padLen;
	u8  authLeft;
	u8  msgBlock;
	u8  i;

	flags.bf.reserved = 0;
	flags.bf.L        = CCM_CTR_FLAGS;
	flags.bf.M        = (micLen - 2) >> 1;
	flags.bf.aData    = authLen ? 1 : 0;

	block[0] = flags.val;

	memcpy(&block[1], pNonce, CCM_NONCE_LEN);

	block[14] = (u8)(msgLen >> 8);
	block[15] = (u8)msgLen;

	pAuthBuf = ev_buf_allocate((u16)(authLen + AES_CCM_AUTH_LEN_PREFIX));

	if (!pAuthBuf) {
		return AES_CCM_AUTH_NO_BUF;
	}

	pAuthBuf[0] = 0;
	pAuthBuf[1] = authLen;

	memcpy(pAuthBuf + AES_CCM_AUTH_LEN_PREFIX, pAuth, authLen);

	authLeft = (u8)(authLen + AES_CCM_AUTH_LEN_PREFIX);

	memset(x, 0, AES_BLOCK_LEN);

	padLen = authLeft;

	if (padLen & AES_CCM_BLOCK_MASK) {
		padLen = (u8)((padLen & ~AES_CCM_BLOCK_MASK) + AES_BLOCK_LEN);
	}

	padLen = (u8)(padLen + msgLen);

	if (msgLen & AES_CCM_BLOCK_MASK) {
		padLen = (u8)((padLen & ~AES_CCM_BLOCK_MASK) + AES_BLOCK_LEN);
	}

	total    = padLen + AES_BLOCK_LEN;
	offset   = 0;
	msgBlock = 0;

	for (;;) {
		for (i = 0; i < AES_BLOCK_LEN; i++) {
			x[i] ^= block[i];
		}

		aes_encrypt(pKey, x, x);

		if (authLeft > AES_CCM_BLOCK_MASK) {
			memcpy(block, pAuthBuf + offset, AES_BLOCK_LEN);

			authLeft = (u8)(authLeft - AES_BLOCK_LEN);
		} else if (authLeft) {
			memcpy(block, pAuthBuf + offset, authLeft);
			memset(block + authLeft, 0,
			       (u32)(AES_BLOCK_LEN - authLeft));

			msgBlock = 0;
			authLeft = 0;
		} else if (msgLen > AES_CCM_BLOCK_MASK) {
			memcpy(block, pMsg + msgBlock * AES_BLOCK_LEN,
			       AES_BLOCK_LEN);

			msgBlock = (u8)(msgBlock + 1);
			msgLen   = (u16)(msgLen - AES_BLOCK_LEN);
			authLeft = 0;
		} else {
			memcpy(block, pMsg + msgBlock * AES_BLOCK_LEN, msgLen);
			memset(block + msgLen, 0, (u32)(AES_BLOCK_LEN - msgLen));

			authLeft = 0;
		}

		offset += AES_BLOCK_LEN;

		if (offset >= total) {
			break;
		}
	}

	memcpy(pMic, x, micLen);

	ev_buf_free(pAuthBuf);

	return 0;
}

/*
 * The counter-mode pass of CCM* (spec A.2.3), shared by encryption and
 * decryption: exclusive-ORs the MIC at pMic with the key stream of counter
 * block 0, then the message in place with the key stream of counter blocks
 * 1, 2, ... Always returns 0.
 *
 * Counter mode is its own inverse -- the payload is exclusive-ORed with a
 * key stream that depends only on the key and the counter, never on the
 * data -- so there is one function here and not two, and the ninth argument
 * is the only thing that tells the two apart. Block zero is reserved for the
 * integrity code, which is why the first thing encrypted is the counter
 * block with the counter still at zero, and why its key stream goes to the
 * MIC rather than to the payload. The MIC is masked first, before the
 * counter moves on to block one.
 *
 * pAuth and authLen are accepted and not used. They are the additional
 * authenticated data, which only ever reaches the CBC-MAC; they are in the
 * signature so that all four transforms take the same arguments in the same
 * places.
 *
 * On decryption an empty payload returns straight away; on encryption it
 * falls through to the length rounding, which reaches zero and returns
 * anyway. The two paths agree on the answer.
 *
 * The block count is worked out in a u8: the rounding is done on the payload
 * length truncated to eight bits, and rounding up wraps to zero for any
 * truncated length above 240, which returns without encrypting anything. A
 * Zigbee payload cannot reach 241 bytes, so this does not arise in service.
 *
 * The inner loop is bounded twice: by the key stream (sixteen bytes is a
 * block, so the block boundary ends it) and by the payload (the early exit
 * that stops the final partial block running off the end).
 *
 * The counter goes into the block big-endian, high byte first, as CCM*
 * specifies.
 */
u8 aes_ccmBaseTran(u8 micLen, u8 *pKey, u8 *pNonce, u8 *pMsg, u16 msgLen,
                   u8 *pAuth, u8 authLen, u8 *pMic, u8 dec)
{
	u8  ctrBlock[AES_BLOCK_LEN];
	u8  keyStream[AES_BLOCK_LEN];
	u8 *pKeyStream;
	u16 counter;
	u16 i;
	s32 j;
	u8  blockLen;

	ctrBlock[0] = CCM_CTR_FLAGS;

	memcpy(&ctrBlock[1], pNonce, CCM_NONCE_LEN);

	ctrBlock[AES_BLOCK_LEN - 2] = 0;
	ctrBlock[AES_BLOCK_LEN - 1] = 0;

	aes_encrypt(pKey, ctrBlock, keyStream);

	for (i = 0; i < micLen; i++) {
		pMic[i] ^= keyStream[i];
	}

	ctrBlock[AES_BLOCK_LEN - 2] = 0;
	ctrBlock[AES_BLOCK_LEN - 1] = 1;

	if (dec == CCM_TRAN_DECRYPT) {
		if (msgLen == 0) {
			return 0;
		}
	}

	blockLen = msgLen;

	if (blockLen & (AES_BLOCK_LEN - 1)) {
		blockLen = (blockLen & ~(AES_BLOCK_LEN - 1)) + AES_BLOCK_LEN;
	}

	if (blockLen == 0) {
		return 0;
	}

	counter = 1;

	for (i = 0; i < blockLen; i += AES_BLOCK_LEN) {
		aes_encrypt(pKey, ctrBlock, keyStream);

		j = i;
		pKeyStream = keyStream;

		while (j < msgLen) {
			pMsg[j] ^= *pKeyStream;

			j++;
			pKeyStream++;

			if (pKeyStream == &keyStream[AES_BLOCK_LEN]) {
				break;
			}
		}

		counter++;

		ctrBlock[AES_BLOCK_LEN - 2] = counter >> 8;
		ctrBlock[AES_BLOCK_LEN - 1] = counter;
	}

	return 0;
}

/*
 * Encrypt msgLen bytes at pMsg in place under pKey and the 13-byte nonce,
 * and append the four-byte MIC computed over the authenticated data and the
 * plaintext.
 *
 * Authenticate first, then encrypt: that order is CCM*, since the MIC is
 * computed over the plaintext together with the header, so it has to be
 * produced before the payload is turned into ciphertext. The MIC is built in
 * a local and copied in afterwards, so on the failure path nothing has been
 * written past the caller's payload.
 *
 * Returns the new length -- payload plus MIC -- or zero if the
 * authentication transform failed (no buffer).
 */
u8 ss_ccmEncryption(u8 *pKey, u8 *pNonce, u8 authLen, u8 *pAuth, u8 msgLen,
                    u8 *pMsg)
{
	u8 mic[SS_CCM_MIC_LEN];
	u8 len;

	len = 0;

	if (!aes_ccmAuthTran(SS_CCM_MIC_LEN, pKey, pNonce, pMsg, msgLen, pAuth,
	                     authLen, mic)) {
		aes_ccmEncTran(SS_CCM_MIC_LEN, pKey, pNonce, pMsg, msgLen, pAuth,
		               authLen, mic);

		memcpy(pMsg + msgLen, mic, SS_CCM_MIC_LEN);

		len = msgLen + SS_CCM_MIC_LEN;
	}

	return len;
}

/*
 * Decrypt a secured payload in place and check its MIC. Returns
 * AES_CCM_AUTH_OK (0) when the MIC matches, non-zero otherwise.
 *
 * msgLen includes the MIC, so the payload is four bytes shorter and the MIC
 * is the four bytes after it. Both transforms are told the payload length
 * and pointed at the MIC where it already sits.
 *
 * Decrypt before checking, the mirror of the encrypt side: the MIC covers
 * the plaintext, so the payload has to be plaintext again before it can be
 * verified. The caller's buffer is therefore modified even when the check
 * fails, and the return value is the only thing that says whether what is
 * now in it can be trusted.
 *
 * The payload length is narrowed to a byte before it reaches either call;
 * the MIC pointer uses the un-narrowed difference. A frame shorter than its
 * MIC (msgLen 0..3) therefore asks for 252..255 bytes of payload, and the
 * APS path reaches here without a length check.
 */
u8 ss_ccmDecryption(u8 *pKey, u8 *pNonce, u8 authLen, u8 *pAuth, u8 msgLen,
                    u8 *pMsg)
{
	u8 *pMic = pMsg + (msgLen - SS_CCM_MIC_LEN);
	u8  len  = msgLen - SS_CCM_MIC_LEN;

	aes_ccmDecTran(SS_CCM_MIC_LEN, pKey, pNonce, pMsg, len, pAuth, authLen,
	               pMic);

	return aes_ccmDecAuthTran(SS_CCM_MIC_LEN, pKey, pNonce, pMsg, len, pAuth,
	                          authLen, pMic);
}

/*
 * Recompute the integrity code over a decrypted message and compare it with
 * the micLen bytes at pMic. Returns AES_CCM_AUTH_OK or AES_CCM_AUTH_FAIL
 * (also when the MIC cannot be computed for want of a buffer).
 *
 * The message has already been decrypted by the time this runs (see
 * ss_ccmDecryption), so the MIC can be computed over the plaintext the same
 * way the sender did. A MIC length of zero passes: that is a security level
 * with no integrity code, where the caller has asked for none.
 *
 * The comparison is byte by byte and returns on the first difference; it is
 * not constant-time.
 */
u8 aes_ccmDecAuthTran(u8 micLen, u8 *pKey, u8 *pNonce, u8 *pMsg, u16 msgLen,
                      u8 *pAuth, u8 authLen, u8 *pMic)
{
	u8 mic[AES_CCM_MIC_MAX_LEN];
	u8 i;

	if (aes_ccmAuthTran(micLen, pKey, pNonce, pMsg, msgLen, pAuth, authLen,
	                    mic)) {
		return AES_CCM_AUTH_FAIL;
	}

	for (i = 0; i < micLen; i++) {
		if (pMic[i] != mic[i]) {
			return AES_CCM_AUTH_FAIL;
		}
	}

	return AES_CCM_AUTH_OK;
}

/*
 * The keyed-hash message authentication code of spec B.1.4: HMAC over the
 * Matyas-Meyer-Oseas hash, with a sixteen-byte key.
 *
 *     MAC = H((K ^ opad) || H((K ^ ipad) || M))
 *
 * Writes the sixteen-byte MAC of msgLen bytes at pMsg under pKey to pOut.
 * The two passes are what stop an attacker who can extend a hash from
 * extending a keyed one, and the two pads make the passes use different
 * keys. The key is not hashed first: HMAC reduces a key longer than the
 * block by hashing it, but a Zigbee key is always exactly one block, so the
 * loops are a flat sixteen iterations.
 *
 * The outer block is a local and the inner one is a pool buffer, because
 * only the inner has to hold the message: the outer is one block of padded
 * key followed by one block of inner hash.
 *
 * A message longer than 112 bytes and a failed allocation are both reported
 * as exceptions and produce no output; the caller's buffer is left as it was.
 */
void ss_ttlMAC(u8 msgLen, u8 *pMsg, u8 *pKey, u8 *pOut)
{
	u8  outerBlock[SS_HASH_BLOCK_LEN * 2];
	u8 *pInnerBlock;
	u8  i;
	s32 n;

	if (msgLen > SS_HMAC_MAX_MSG_LEN) {
		sys_exceptionPost(SS_TTL_MAC_TOO_LONG_SRC_LINE,
		                  SYS_EXCEPTTION_COMMON_PARAM_ERROR);

		return;
	}

	pInnerBlock = ev_buf_allocate(SS_HMAC_BUF_LEN);

	if (!pInnerBlock) {
		sys_exceptionPost(SS_TTL_MAC_NO_BUF_SRC_LINE,
		                  SYS_EXCEPTTION_COMMON_BUFFER_OVERFLOWN);

		return;
	}

	for (i = 0; i < SS_HASH_BLOCK_LEN; i++) {
		outerBlock[i] = pKey[i] ^ SS_HMAC_OPAD;
	}

	for (i = 0; i < SS_HASH_BLOCK_LEN; i++) {
		pInnerBlock[i] = pKey[i] ^ SS_HMAC_IPAD;
	}

	for (n = 0; n < msgLen; n++) {
		pInnerBlock[SS_HASH_BLOCK_LEN + n] = pMsg[n];
	}

	tl_cryHashFunction(pInnerBlock, msgLen + SS_HASH_BLOCK_LEN,
	                   &outerBlock[SS_HASH_BLOCK_LEN]);

	tl_cryHashFunction(outerBlock, SS_HASH_BLOCK_LEN * 2, pOut);

	ev_buf_free(pInnerBlock);
}

/*
 * The block-cipher hash of spec B.6: Matyas-Meyer-Oseas over AES-128.
 * Hashes inLen bytes at pIn into the sixteen bytes at pHash; always
 * returns 0.
 *
 *     H(0) = 0,  H(i) = E(H(i-1), M(i)) XOR M(i)
 *
 * The hash so far is used as the key and the message block as the
 * plaintext, and the block is exclusive-ORed back in afterwards. That
 * feedforward is what makes it one-way: without it the construction would be
 * invertible by anyone who knows the message, since AES is.
 *
 * The padding is Merkle-Damgard: a single 1 bit -- 0x80 -- then zeros, then
 * the message length in bits in the last two bytes. If the 0x80 lands at
 * offset 14 or 15 there is no room left for the length, so the block is
 * compressed as it stands and the length goes in a fresh one -- which is why
 * the compression step (encrypt, then feed forward) appears three times.
 */
u8 tl_cryHashFunction(u8 *pIn, u8 inLen, u8 *pHash)
{
	u8  block[SS_HASH_BLOCK_LEN];
	s32 bitLen;
	u32 n;
	u32 i;
	u32 j;

	memset(pHash, 0, SS_HASH_BLOCK_LEN);

	n = 0;
	i = 0;

	while (n < inLen) {
		block[i] = pIn[n];

		i++;
		n++;

		if (i > SS_HASH_BLOCK_LEN - 1) {
			aes_encrypt(pHash, block, pHash);

			for (j = 0; j < SS_HASH_BLOCK_LEN; j++) {
				pHash[j] ^= block[j];
			}

			i = 0;
		}
	}

	block[i] = 0x80;

	i++;

	while (i != SS_HASH_BLOCK_LEN - 2) {
		if (i > SS_HASH_BLOCK_LEN - 1) {
			aes_encrypt(pHash, block, pHash);

			for (j = 0; j < SS_HASH_BLOCK_LEN; j++) {
				pHash[j] ^= block[j];
			}

			i = 0;
		}

		block[i] = 0;

		i++;
	}

	bitLen = inLen << 3;

	block[SS_HASH_BLOCK_LEN - 2] = bitLen >> 8;
	block[SS_HASH_BLOCK_LEN - 1] = bitLen;

	aes_encrypt(pHash, block, pHash);

	for (j = 0; j < SS_HASH_BLOCK_LEN; j++) {
		pHash[j] ^= block[j];
	}

	return 0;
}

/* Fill a challenge with `len' random bytes. */
void ss_tlChallengeGen(u8 *data, u8 len)
{
	u8 i;

	for (i = 0; i < len; i++) {
		data[i] = drv_u32Rand();
	}
}

/*
 * The Matyas-Meyer-Oseas hash under the SDK's name (security_service.h):
 * hashes len bytes at data into the sixteen bytes at result. The length is
 * unsigned.
 */
void ss_mmoHash(u8 *data, u8 len, u8 *result)
{
	tl_cryHashFunction(data, len, result);
}

/*
 * Key hashing (spec B.1.4): the keyed hash of a one-byte message,
 * as used to derive the key-transport key (message 0x00) and the key-load
 * key (message 0x02) from a link key. Note the argument order: `key' is the
 * one-byte message and `data' is the HMAC key. Writes the sixteen-byte hash
 * to result and always returns 0.
 */
u8 ss_keyHash(u8 *key, u8 *data, u8 *result)
{
	ss_ttlMAC(1, key, data, result);

	return 0;
}

/*
 * CCM* encryption (security_service.h): the counter-mode pass in the
 * encrypting direction. The MIC at `result' is the one aes_ccmAuthTran
 * produced; it is masked with the key stream of counter block 0.
 */
u8 aes_ccmEncTran(u8 M, u8 *key, u8 *iv, u8 *mStr, u16 mStrLen,
                  u8 *aStr, u8 aStrLen, u8 *result)
{
	return aes_ccmBaseTran(M, key, iv, mStr, mStrLen, aStr, aStrLen, result,
	                       AES_CCM_ENCRYPT);
}

/*
 * CCM* decryption (security_service.h): the counter-mode pass in the
 * decrypting direction. The received MIC at `mic' is unmasked in place, ready
 * for aes_ccmDecAuthTran to check.
 */
u8 aes_ccmDecTran(u8 micLen, u8 *key, u8 *iv, u8 *mStr, u16 mStrLen,
                  u8 *aStr, u8 aStrLen, u8 *mic)
{
	return aes_ccmBaseTran(micLen, key, iv, mStr, mStrLen, aStr, aStrLen, mic,
	                       AES_CCM_DECRYPT);
}
