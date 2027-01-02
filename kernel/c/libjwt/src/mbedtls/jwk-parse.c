/* Copyright (C) 2015-2025 maClara, LLC <info@maclara-llc.com>
   This file is part of the JWT C Library

   SPDX-License-Identifier:  MPL-2.0
   This Source Code Form is subject to the terms of the Mozilla Public
   License, v. 2.0. If a copy of the MPL was not distributed with this
   file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/* mbedTLS v4.0 JWK parsing:
 * - RSA public keys: decode n/e from JWK, build SubjectPublicKeyInfo DER
 *   using mbedtls_asn1_write_* helpers, parse with mbedtls_pk_parse_public_key,
 *   then export to PEM for storage in item->pem.
 * - EC keys, public and private: a port of upstream's parser (d8056594 and
 *   ccd7c6bc), with the key kept as PEM in item->pem, as the RSA one.
 * - EdDSA remains an unimplemented stub: PSA has none here. */

#include <string.h>

#include <mbedtls/pk.h>
#include <mbedtls/asn1write.h>
#include <mbedtls/platform_util.h>
#include <psa/crypto.h>

#include "../jwt.h"
#include "../jwt-private.h"
#include "jwt-mbedtls.h"

JWT_NO_EXPORT
int mbedtls_process_eddsa(json_t *jwk, jwk_item_t *item)
{
	jwt_write_error(item, "MBedTLS does not yet implement EdDSA JWK");
	return -1;
}

JWT_NO_EXPORT
int mbedtls_process_rsa(json_t *jwk, jwk_item_t *item)
{
	/* OID for rsaEncryption: 1.2.840.113549.1.1.1 */
	static const char oid_rsa[] = "\x2a\x86\x48\x86\xf7\x0d\x01\x01\x01";

	json_t *jn, *je;
	unsigned char *bin_n = NULL, *bin_e = NULL;
	int len_n = 0, len_e = 0;
	int ret = -1;

	/* Require n (modulus) and e (exponent) */
	jn = json_object_get(jwk, "n");
	je = json_object_get(jwk, "e");

	if (jn == NULL || je == NULL ||
	    !json_is_string(jn) || !json_is_string(je)) {
		jwt_write_error(item, "Missing or invalid RSA components n or e");
		goto cleanup;
	}

	bin_n = jwt_base64uri_decode(json_string_value(jn), &len_n);
	bin_e = jwt_base64uri_decode(json_string_value(je), &len_e);

	if (bin_n == NULL || len_n <= 0 || bin_e == NULL || len_e <= 0) {
		jwt_write_error(item, "Failed to decode RSA n or e from base64url");
		goto cleanup;
	}

	{
		/*
		 * Step 1: Build RSAPublicKey DER (PKCS#1):
		 *   SEQUENCE { INTEGER n, INTEGER e }
		 *
		 * mbedtls_asn1_write_* works backwards from the end of the buffer.
		 * Each call moves the pointer left and writes before prior content.
		 */
		unsigned char rsa_buf[4096];
		unsigned char *rp = rsa_buf + sizeof(rsa_buf);
		size_t rsa_seq_len;

		unsigned char *rsa_der;
		size_t rsa_der_len;

		/* Write e (written first — goes at higher address, i.e. end) */
		ret = mbedtls_asn1_write_integer(&rp, rsa_buf,
						 (const unsigned char *)bin_e,
						 (size_t)len_e);
		if (ret < 0) {
			jwt_write_error(item, "ASN.1 write e failed");
			goto cleanup;
		}

		/* Write n */
		ret = mbedtls_asn1_write_integer(&rp, rsa_buf,
						 (const unsigned char *)bin_n,
						 (size_t)len_n);
		if (ret < 0) {
			jwt_write_error(item, "ASN.1 write n failed");
			goto cleanup;
		}

		/* Wrap both INTEGERs in a SEQUENCE */
		rsa_seq_len = (size_t)(rsa_buf + sizeof(rsa_buf) - rp);
		ret = mbedtls_asn1_write_len(&rp, rsa_buf, rsa_seq_len);
		if (ret < 0) {
			jwt_write_error(item, "ASN.1 write SEQUENCE len failed");
			goto cleanup;
		}
		ret = mbedtls_asn1_write_tag(&rp, rsa_buf,
					     MBEDTLS_ASN1_CONSTRUCTED |
					     MBEDTLS_ASN1_SEQUENCE);
		if (ret < 0) {
			jwt_write_error(item, "ASN.1 write SEQUENCE tag failed");
			goto cleanup;
		}

		rsa_der = rp;
		rsa_der_len = (size_t)(rsa_buf + sizeof(rsa_buf) - rp);

		/*
		 * Step 2: Build SubjectPublicKeyInfo DER (RFC 5480):
		 *   SEQUENCE {
		 *     SEQUENCE { OID(rsaEncryption), NULL },
		 *     BIT STRING { RSAPublicKey }
		 *   }
		 *
		 * spki_buf is separate from rsa_buf so that
		 * mbedtls_asn1_write_bitstring can safely copy from rsa_der.
		 */
		unsigned char spki_buf[4096 + 64];
		unsigned char *sp = spki_buf + sizeof(spki_buf);
		size_t spki_outer_len;

		unsigned char *spki_der;
		size_t spki_der_len;

		/* BIT STRING wrapping RSAPublicKey (0 unused bits) */
		ret = mbedtls_asn1_write_bitstring(&sp, spki_buf,
						   rsa_der,
						   rsa_der_len * 8);
		if (ret < 0) {
			jwt_write_error(item, "ASN.1 write BIT STRING failed");
			goto cleanup;
		}

		/* AlgorithmIdentifier: SEQUENCE { OID(rsaEncryption), NULL } */
		ret = mbedtls_asn1_write_algorithm_identifier(&sp, spki_buf,
							      oid_rsa,
							      sizeof(oid_rsa) - 1,
							      0);
		if (ret < 0) {
			jwt_write_error(item, "ASN.1 write AlgorithmIdentifier failed");
			goto cleanup;
		}

		/* Outer SEQUENCE */
		spki_outer_len = (size_t)(spki_buf + sizeof(spki_buf) - sp);
		ret = mbedtls_asn1_write_len(&sp, spki_buf, spki_outer_len);
		if (ret < 0) {
			jwt_write_error(item, "ASN.1 write outer SEQUENCE len failed");
			goto cleanup;
		}
		ret = mbedtls_asn1_write_tag(&sp, spki_buf,
					     MBEDTLS_ASN1_CONSTRUCTED |
					     MBEDTLS_ASN1_SEQUENCE);
		if (ret < 0) {
			jwt_write_error(item, "ASN.1 write outer SEQUENCE tag failed");
			goto cleanup;
		}

		spki_der = sp;
		spki_der_len = (size_t)(spki_buf + sizeof(spki_buf) - sp);

		/*
		 * Step 3: Parse the SubjectPublicKeyInfo DER into a pk context,
		 * obtain the bit length, and export to PEM for storage.
		 */
		mbedtls_pk_context pk;
		mbedtls_pk_init(&pk);

		psa_crypto_init();

		ret = mbedtls_pk_parse_public_key(&pk, spki_der, spki_der_len);
		if (ret != 0) {
			jwt_write_error(item, "Failed to parse RSA public key DER");
			mbedtls_pk_free(&pk);
			goto cleanup;
		}

		item->bits    = mbedtls_pk_get_bitlen(&pk);
		item->provider = JWT_CRYPTO_OPS_MBEDTLS;

		unsigned char pem_buf[4096];
		ret = mbedtls_pk_write_pubkey_pem(&pk, pem_buf, sizeof(pem_buf));
		mbedtls_pk_free(&pk);
		if (ret != 0) {
			jwt_write_error(item, "Failed to export RSA public key to PEM");
			goto cleanup;
		}

		size_t pem_len = strlen((char *)pem_buf);
		item->pem = jwt_malloc(pem_len + 1);
		if (item->pem == NULL) {
			jwt_write_error(item, "Out of memory for RSA PEM");
			goto cleanup;
		}
		memcpy(item->pem, pem_buf, pem_len + 1);
		ret = 0;
	}

cleanup:
	jwt_freemem(bin_n);
	jwt_freemem(bin_e);
	return ret;
}

/* Map a JWK "crv" to a PSA ECC family and key size. Non-zero: unknown curve */
static int crv_to_psa(const char *crv, psa_ecc_family_t *family, size_t *bits)
{
	if (!strcmp(crv, "P-256")) {
		*family = PSA_ECC_FAMILY_SECP_R1;
		*bits = 256;
	} else if (!strcmp(crv, "P-384")) {
		*family = PSA_ECC_FAMILY_SECP_R1;
		*bits = 384;
	} else if (!strcmp(crv, "P-521")) {
		*family = PSA_ECC_FAMILY_SECP_R1;
		*bits = 521;
	} else if (!strcmp(crv, "secp256k1")) {
		*family = PSA_ECC_FAMILY_SECP_K1;
		*bits = 256;
	} else {
		return 1;
	}

	return 0;
}

/* Decode a base64url member of the JWK to a big-endian integer of field_len
 * bytes, padded at its left. Non-zero: it is no such integer */
static int decode_field(json_t *jmember, unsigned char *dest, size_t field_len)
{
	unsigned char *bin;
	int len = 0;

	if (!json_is_string(jmember)) {
		return 1;
	}

	bin = jwt_base64uri_decode(json_string_value(jmember), &len);
	if (bin == NULL) {
		return 1;
	}
	if (len <= 0 || (size_t)len > field_len) {
		jwt_scrub_and_free(bin, len > 0 ? (size_t)len : 0);
		return 1;
	}

	memset(dest, 0, field_len);
	memcpy(dest + field_len - (size_t)len, bin, (size_t)len);
	jwt_scrub_and_free(bin, (size_t)len);

	return 0;
}

/* @rfc{7518,6.2} The import in PSA is the check of the key: the point must be
 * on its curve, and the private scalar in its range */
JWT_NO_EXPORT
int mbedtls_process_ec(json_t *jwk, jwk_item_t *item)
{
	unsigned char pub[1 + 2 * PSA_BITS_TO_BYTES(521)];
	unsigned char derived[1 + 2 * PSA_BITS_TO_BYTES(521)];
	unsigned char scalar[PSA_BITS_TO_BYTES(521)];
	unsigned char pem_buf[4096];
	psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
	mbedtls_svc_key_id_t kid = MBEDTLS_SVC_KEY_ID_INIT;
	mbedtls_pk_context pk;
	psa_ecc_family_t family;
	psa_status_t status;
	json_t *jcrv, *jx, *jy, *jd;
	size_t bits, field_len, pub_len, derived_len = 0, pem_len;
	int priv, ret = -1;

	mbedtls_pk_init(&pk);

	jcrv = json_object_get(jwk, "crv");
	jx = json_object_get(jwk, "x");
	jy = json_object_get(jwk, "y");
	jd = json_object_get(jwk, "d");

	if (!json_is_string(jcrv) || !json_is_string(jx) ||
	    !json_is_string(jy)) {
		jwt_write_error(item, "Missing or invalid type for one of crv, x, or y for pub key");
		goto cleanup;
	}

	strncpy(item->curve, json_string_value(jcrv), sizeof(item->curve) - 1);
	item->curve[sizeof(item->curve) - 1] = '\0';

	if (crv_to_psa(json_string_value(jcrv), &family, &bits)) {
		jwt_write_error(item, "Unsupported EC curve");
		goto cleanup;
	}
	field_len = PSA_BITS_TO_BYTES(bits);

	/* Uncompressed point: 0x04 || X || Y */
	pub_len = 1 + 2 * field_len;
	pub[0] = 0x04;
	if (decode_field(jx, pub + 1, field_len) ||
	    decode_field(jy, pub + 1 + field_len, field_len)) {
		jwt_write_error(item, "Error generating pub key from components");
		goto cleanup;
	}

	/* Only private keys contain this field */
	priv = (jd != NULL);
	if (priv && decode_field(jd, scalar, field_len)) {
		jwt_write_error(item, "Error parsing component d");
		goto cleanup;
	}

	if (psa_crypto_init() != PSA_SUCCESS) {
		jwt_write_error(item, "Cannot start the PSA crypto");
		goto cleanup;
	}

	psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_EXPORT);
	psa_set_key_algorithm(&attr, PSA_ALG_ECDSA(PSA_ALG_ANY_HASH));
	if (priv) {
		psa_set_key_type(&attr, PSA_KEY_TYPE_ECC_KEY_PAIR(family));
		status = psa_import_key(&attr, scalar, field_len, &kid);
	} else {
		psa_set_key_type(&attr, PSA_KEY_TYPE_ECC_PUBLIC_KEY(family));
		status = psa_import_key(&attr, pub, pub_len, &kid);
	}
	if (status != PSA_SUCCESS) {
		jwt_write_error(item, priv ? "Error importing EC private key" :
				"Error generating pub key from components");
		goto cleanup;
	}

	/* @rfc{7518,6.2.2.1} "d" is the private key of (x, y), not of another */
	if (priv && (psa_export_public_key(kid, derived, sizeof(derived),
					   &derived_len) != PSA_SUCCESS ||
		     derived_len != pub_len || memcmp(derived, pub, pub_len))) {
		jwt_write_error(item, "EC private key does not match its public key");
		goto cleanup;
	}

	if (mbedtls_pk_copy_from_psa(kid, &pk) ||
	    (priv ? mbedtls_pk_write_key_pem(&pk, pem_buf, sizeof(pem_buf)) :
		    mbedtls_pk_write_pubkey_pem(&pk, pem_buf, sizeof(pem_buf)))) {
		jwt_write_error(item, "Failed to export EC key to PEM");
		goto cleanup;
	}

	pem_len = strlen((char *)pem_buf);
	item->pem = jwt_malloc(pem_len + 1);
	if (item->pem == NULL) {
		jwt_write_error(item, "Out of memory for EC PEM");
		goto cleanup;
	}
	memcpy(item->pem, pem_buf, pem_len + 1);

	/* The key is good: only now does the item describe it */
	item->bits = bits;
	item->is_private_key = priv;
	item->provider = JWT_CRYPTO_OPS_MBEDTLS;
	ret = 0;

cleanup:
	mbedtls_pk_free(&pk);
	psa_destroy_key(kid);
	mbedtls_platform_zeroize(scalar, sizeof(scalar));
	mbedtls_platform_zeroize(pem_buf, sizeof(pem_buf));

	return ret;
}

JWT_NO_EXPORT
void mbedtls_process_item_free(jwk_item_t *item)
{
	if (item == NULL || item->provider != JWT_CRYPTO_OPS_MBEDTLS)
		return;

	/* The PEM of a private key does not stay in the freed memory */
	jwt_scrub_and_free(item->pem, item->pem ? strlen(item->pem) : 0);
	item->pem = NULL;
	item->provider = JWT_CRYPTO_OPS_NONE;
}
