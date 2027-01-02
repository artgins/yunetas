/***********************************************************************
 *          TEST_JWT_ALG_CONFUSION.C
 *
 *  Regression test for GHSA-q843-6q5f-w55g — the algorithm-confusion JWT
 *  forgery (an RSA/EC public-key JWK accepted to verify an HS* token, which
 *  the buggy HMAC path then validates against the public-key bytes -> auth
 *  bypass). The fix binds the JWA algorithm to the JWK's actual key type at
 *  both setkey time (jwt_checker_setkey -> __setkey_check) and verify time
 *  (jwt_checker_verify2 -> __verify_config_post / __check_hmac).
 *
 *  Mirrors the live reachable path in c_authz.c: jwks_create -> jwk_process_one
 *  -> jwks_item_add -> jwt_checker_setkey -> jwt_checker_verify2.
 *
 *  Beyond the forgery proper, it sweeps malformed JWKs, malformed/none/null
 *  tokens, and jwt_checker_* NULL-safety (ported from upstream
 *  tests/jwt_security.c) to confirm the parser degrades gracefully instead of
 *  crashing or silently accepting. See README.md.
 *
 *  Standalone (no gobj framework): libjwt + jansson both default to libc
 *  malloc when no allocator is installed, so there is no allocator-timing
 *  dependency here.
 *
 *          Copyright (c) 2026 ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <limits.h>
#include <jansson.h>
#include <jwt.h>

/***************************************************************************
 *  Fixtures (deterministically generated; see README.md)
 ***************************************************************************/
/* RSA-2048 PUBLIC modulus/exponent, shared by every RSA fixture below so the
 * malformed variants differ only in the field under test. */
#define RSA_N \
    "rOZFafPW2chmRHt8Y_qj14jZy0lS-SCAe9jHkL1w7CITDNEGaFgbiPgFYadZ3uCv" \
    "KxzYa6PYStbMVFoop7_P3e2jXI8Ss1bHjpPRwYPR9vVbThz558u2OhmXzXmk5Xm4TpJeJdR" \
    "ummVPqXYQET5rtMs8KSvUNhPTh3s6wHVANLAtaH8-z_YvNjARPNr5AALcxLtYRJ8leUWbQm" \
    "v3NjnKulCF98gqi9vqwhY-w-oD0PU0znQs3rtpNLRc8K0e9i67tav-3TXI5Y6jpLmsw2dPn" \
    "Fd1vtBalIPqQvVsmu6T1HO1ObaoZ5sdbJBz9niM5TcnBWL6KTiiG0qs42KWKQ_55w"

/* RSA-2048 PUBLIC key as a JWK, advertising alg RS256 (a normal server key). */
static const char *RSA_JWK =
    "{\"kty\":\"RSA\",\"kid\":\"test-rsa\",\"alg\":\"RS256\","
    "\"n\":\"" RSA_N "\",\"e\":\"AQAB\"}";

/* Forged token: header alg=HS256, HMAC signature over header.payload. An
 * attacker crafts this using the RSA public key as the HMAC secret; it must be
 * REJECTED before any signature check by the kty<->alg guard. */
static const char *FORGED_HS256 =
    "eyJhbGciOiAiSFMyNTYiLCAidHlwIjogIkpXVCJ9."
    "eyJzdWIiOiAiYXR0YWNrZXIiLCAiYWRtaW4iOiB0cnVlfQ."
    "-NwGCILt6w4sYl-H8UOUJpeEu4rnjCas3yicgNHZ5U0";

/* A genuine octet (HMAC) key + a token correctly signed with it: the positive
 * control proving the guard does not break legitimate HS256 verification. */
static const char *OCT_JWK =
    "{\"kty\":\"oct\",\"kid\":\"test-oct\",\"alg\":\"HS256\","
    "\"k\":\"AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8\"}";
static const char *LEGIT_HS256 =
    "eyJhbGciOiAiSFMyNTYiLCAidHlwIjogIkpXVCJ9."
    "eyJzdWIiOiAibGVnaXQtdXNlciJ9."
    "OCrX7FnQNBRKxGw-s8WYrBGtqjSXKHi6l5ESlRbXTtQ";

/* Same OCT key + a token whose signature is VALID but whose exp is in the
 * past (1000000000 = 2001-09-09). The default checker (jwt_checker_new enables
 * JWT_CLAIM_EXP) must reject it on the claims check independent of the good
 * signature, isolating the expiry path. Minted with the OCT_JWK key, same
 * HMAC-SHA256 method as LEGIT_HS256 (see README.md). */
static const char *EXPIRED_HS256 =
    "eyJhbGciOiAiSFMyNTYiLCAidHlwIjogIkpXVCJ9."
    "eyJzdWIiOiAibGVnaXQtdXNlciIsICJleHAiOiAxMDAwMDAwMDAwfQ."
    "HzI28qR3dmwN86I8_U_nYr31dPISjsv1Dq6o-xY0XRI";

/* EC P-256 and Ed25519 (OKP) PUBLIC keys — the asymmetric-confusion siblings
 * of the RSA case: presenting the same HS256 token against either must be
 * rejected by the kty<->alg guard. */
static const char *EC_JWK =
    "{\"kty\":\"EC\",\"kid\":\"test-ec\",\"crv\":\"P-256\",\"alg\":\"ES256\","
    "\"x\":\"hdDVnG87UkyLwriVoB2sHO7MUAlgS3QeQMXwVjMoEn8\","
    "\"y\":\"zOnl6oZn0r0X0Tmfpu2GKuqmKGRukajReTxwX7zPJ9c\"}";
static const char *OKP_JWK =
    "{\"kty\":\"OKP\",\"kid\":\"test-okp\",\"crv\":\"Ed25519\",\"alg\":\"EdDSA\","
    "\"x\":\"5RJJy6yoVz8qPUotL-SwaP95OwC3jHLivx00c7yyY_M\"}";

/* alg:none token (no signature). The classic alg-stripping attack: a checker
 * bound to a real key/alg must reject it. */
static const char *NONE_TOKEN =
    "eyJhbGciOiAibm9uZSIsICJ0eXAiOiAiSldUIn0."
    "eyJzdWIiOiAiYXR0YWNrZXIiLCAiYWRtaW4iOiB0cnVlfQ.";

/* @rfc{7515,4.1.11} "crit" (Critical) header. The vendored copy understands no
 * extension headers, so any token carrying a well-formed "crit" array MUST be
 * rejected (jwt_check_crit, backport of upstream fe8840a). crit is enforced
 * right after parse, before key/signature work, so the signature segment is
 * irrelevant here. CRIT_TOKEN header: {"alg":"HS256","crit":["foo"],"foo":"bar"};
 * CRIT_NOT_ARRAY header: {"alg":"HS256","crit":"foo"} (malformed crit). */
static const char *CRIT_TOKEN =
    "eyJhbGciOiJIUzI1NiIsImNyaXQiOlsiZm9vIl0sImZvbyI6ImJhciJ9."
    "eyJzdWIiOiJsZWdpdC11c2VyIn0."
    "OCrX7FnQNBRKxGw-s8WYrBGtqjSXKHi6l5ESlRbXTtQ";
static const char *CRIT_NOT_ARRAY =
    "eyJhbGciOiJIUzI1NiIsImNyaXQiOiJmb28ifQ."
    "eyJzdWIiOiJsZWdpdC11c2VyIn0."
    "OCrX7FnQNBRKxGw-s8WYrBGtqjSXKHi6l5ESlRbXTtQ";

/* EC P-256 PRIVATE keys (openssl ecparam -name prime256v1 -genkey). EC_A is a
 * consistent key; the EC_BAD_* variants keep EC_A's public point (x, y) and
 * change only "d": another key's d (in range, wrong), d = 1, d = 0 and d = n
 * (the group order). Each must be refused when it loads (RFC 7518 6.2.2.1,
 * backport of upstream ccd7c6b). */
#define EC_A_XY \
    "\"x\":\"aDYJU-7kjDvXdBXPs3NPT6wurTbbdETza6zDXBAixYo\"," \
    "\"y\":\"j5gid6U1nF2FGWD3eJ_l7XwM61EWqSmJ9VMXyxoxWvw\""
#define EC_PRIV_JWK(__d) \
    "{\"kty\":\"EC\",\"kid\":\"test-ec-priv\",\"crv\":\"P-256\"," \
    "\"alg\":\"ES256\"," EC_A_XY ",\"d\":\"" __d "\"}"
static const char *EC_A_PRIV_JWK =
    EC_PRIV_JWK("QdbEnSYxfm_CDJxdHNvUs5bGcFN9uapCoDbyhuRKTmE");
static const char *EC_BAD_OTHER_D =
    EC_PRIV_JWK("x2XCs-yJDHAUCP4Aqc8Rj1-Djcc5wc7M-hFyNORjkog");
static const char *EC_BAD_D_ONE =
    EC_PRIV_JWK("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAE");
static const char *EC_BAD_D_ZERO =
    EC_PRIV_JWK("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");
static const char *EC_BAD_D_ORDER =
    EC_PRIV_JWK("_____wAAAAD__________7zm-q2nF56E87nKwvxjJVE");

/* An EC key and a token for each ES* algorithm, made and signed by another
 * implementation (python-cryptography 46): a backend that signs and verifies
 * with one mistake of its own agrees with itself, and not with this. `sig` is
 * the signature of a JWS, r || s (RFC 7518 3.4), and `sig_der` is the same one
 * in DER, which is the format of TLS and of X.509 and is not of a JWS. The r
 * of the ES256 one begins with a zero byte. */
typedef struct {
    jwt_alg_t alg;
    const char *alg_name;
    const char *crv;
    const char *x;
    const char *y;
    const char *d;
    const char *signed_text;    // header.payload
    const char *sig;
    const char *sig_der;
} ec_vector_t;

static const ec_vector_t ec_vectors[] = {
    {
        JWT_ALG_ES256, "ES256", "P-256",
        "Ur-cTJA0XAo_nYaQpJzQLZu0CjYEdN_1j-eAV_T36us",
        "2OBXZMUUoCCGwx7cIq01UcbvCGiNpbHx-Kb63fsp-aM",
        "s6aVaRWO88-SE9xlNIYbA2i_XVjQykAb5DkUGlTdmsU",
        "eyJhbGciOiAiRVMyNTYiLCAidHlwIjogIkpXVCJ9.eyJzdWIiOiAibGVnaXQtdXNlciJ9",
        "AGvRkU_E7YgNoN_CscdS5jfBabR8I9tZhL3qDik3HhqzUPdP_fqSiee17HjTlQ3Idp1FoeV4MXuQGCbI_LkFmw",
        "MEQCH2vRkU_E7YgNoN_CscdS5jfBabR8I9tZhL3qDik3HhoCIQCzUPdP_fqSiee17HjTlQ3Idp1FoeV4MXuQGCbI"
        "_LkFmw"
    },
    {
        JWT_ALG_ES384, "ES384", "P-384",
        "b42p37ye-M0n4z_SSP4R3Ce8KLFpDykogYgRonSL7FFg_7Ucsxmx2xYVJqsTUeth",
        "RD4H5BnBNB99tjNrDMP2DtAIlVvmg9rs5K8RbyJFRdTKfd-Y-dIM04EE5yKSxx4M",
        "yDg-CShEVRgigTAR34st0kjTdQNzSRoxbNGDXb4tXk7S3YSZsE0J0MApRowI75KN",
        "eyJhbGciOiAiRVMzODQiLCAidHlwIjogIkpXVCJ9.eyJzdWIiOiAibGVnaXQtdXNlciJ9",
        "v5wJBCkwPlKt0oYs2Ij_Dz4-93irPmthJGeiXKOqF-xd0SSnpWNiPL6BrBbnmZAi-4hO-aIt8eCJkoFgk7xf0xcs"
        "WUW7jwOtp5zJAkRVlOyXvPjvFQiFDmYfncBmkhz7",
        "MGYCMQC_nAkEKTA-Uq3ShizYiP8PPj73eKs-a2EkZ6Jco6oX7F3RJKelY2I8voGsFueZkCICMQD7iE75oi3x4ImS"
        "gWCTvF_TFyxZRbuPA62nnMkCRFWU7Je8-O8VCIUOZh-dwGaSHPs"
    },
    {
        JWT_ALG_ES512, "ES512", "P-521",
        "AIKOCq74tTQCLbgemVWTrgDe9xULRhyZuDkHV-rTkWjfL7SbfgOyi_teKVXw5MudixPQeWhCQ9DsYPDuJJ8KOxQh",
        "AL6hB0_d_4IlMkuAh_Q720mApjyutLxzamcUCz_V_z2s8ZqAN12xtd6cWOxmSz0y5EDqyBiyKsRJS3gy6G3P7JxO",
        "ATsYc7Z89mFsGNjOhQQ_xyO-Ze25V0NOIAvO2WjPPbnFC91_tjOLaYWEgq7gOPR-sJqi2KCWpymwlfehwpF2zEtK",
        "eyJhbGciOiAiRVM1MTIiLCAidHlwIjogIkpXVCJ9.eyJzdWIiOiAibGVnaXQtdXNlciJ9",
        "AQLMupSWdDe9Z8cTmm5IXpNuCZ605FDPFjwuY9WwAjXy6nTchRwzRMUenufHUdYHoJfiyFnRAiZTxDGhEmukucM_"
        "AWeSpueCxxdatBnrjic4wpW1JRr8hD80_oAQ9F9XKFPR2qxj6q6A7BKrB5MoilMFjnxz05_MrGEe43Vvs7bXVKOZ",
        "MIGIAkIBAsy6lJZ0N71nxxOabkhek24JnrTkUM8WPC5j1bACNfLqdNyFHDNExR6e58dR1gegl-LIWdECJlPEMaES"
        "a6S5wz8CQgFnkqbngscXWrQZ644nOMKVtSUa_IQ_NP6AEPRfVyhT0dqsY-qugOwSqweTKIpTBY58c9OfzKxhHuN1"
        "b7O211SjmQ"
    },
    {
        JWT_ALG_ES256K, "ES256K", "secp256k1",
        "TXmHJa1QOjiAaflmN3qvoPuuP1vl94CCTsWlOvKdUhU",
        "QWGU8gBNAr2TYFRVh1h1aoDLGeJh3NFcAkpfzxCGOPY",
        "89D7yBylLcRJJ2w5LICfx0dT5648ybI72S78O506BMk",
        "eyJhbGciOiAiRVMyNTZLIiwgInR5cCI6ICJKV1QifQ.eyJzdWIiOiAibGVnaXQtdXNlciJ9",
        "_WxuOoA0Pt9fs_8bhG86icRT9n-LvaiOK0iRyJEC9joO5uGXjOgTk5tzGjd3RroqF_wQcxPFhiB5PBSHsx63zQ",
        "MEUCIQD9bG46gDQ-31-z_xuEbzqJxFP2f4u9qI4rSJHIkQL2OgIgDubhl4zoE5Obcxo3d0a6Khf8EHMTxYYgeTwU"
        "h7Met80"
    },
};

/* The default maximum token size of a checker (1 MiB, upstream 1760016). A
 * static buffer, so the test allocates nothing for it. */
#define MAX_TOKEN_SIZE (1024 * 1024)
static char big_token[MAX_TOKEN_SIZE + 2];

/***************************************************************************
 *  Tiny assert harness
 ***************************************************************************/
static int failed = 0;

static void check(int cond, const char *msg)
{
    if(cond) {
        printf("  ok   - %s\n", msg);
    } else {
        printf("  FAIL - %s\n", msg);
        failed++;
    }
}

/***************************************************************************
 *  Load a JWK json string into a fresh item added to the keyring.
 *  jwk_process_one json_deep_copy's its argument, so we still own (and free)
 *  the parsed json — exactly as c_authz does.
 ***************************************************************************/
static jwk_item_t *load_jwk(jwk_set_t *keyring, const char *jwk_json)
{
    json_error_t jerr;
    json_t *jn = json_loads(jwk_json, 0, &jerr);
    if(jn == NULL) {
        printf("  FAIL - json_loads JWK: %s\n", jerr.text);
        failed++;
        return NULL;
    }
    jwk_item_t *item = jwk_process_one(keyring, jn);
    json_decref(jn);
    if(item != NULL) {
        jwks_item_add(keyring, item);
    }
    return item;
}

/***************************************************************************
 *  Asymmetric-key forgery (RSA / EC / OKP): an HS256 token must never verify
 *  against an asymmetric key, and that key must not be settable as an HMAC
 *  key. Parameterized over the three asymmetric key types.
 *
 *  NOTE the verify2 contract (post-hardening): it returns the parsed claims
 *  ONLY when jwt_checker_error()==0, and NULL on any failure — so the return
 *  value itself carries the verdict and a caller keying off the pointer is
 *  safe. These forgery checks assert via jwt_checker_error(); the dedicated
 *  test_verify2_fail_closed() below pins the non-NULL-iff-verified contract.
 ***************************************************************************/
static void test_asym_forgery(const char *label, const char *jwk_json,
    jwt_alg_t native_alg, const char *native_alg_name)
{
    printf("%s key (GHSA-q843 forgery):\n", label);

    jwk_set_t *keyring = jwks_create(NULL);
    jwk_item_t *key = load_jwk(keyring, jwk_json);
    check(key != NULL, "JWK parses into a jwk_item");
    if(key == NULL) {
        jwks_free(keyring);
        return;
    }

    /* Positive control: the key's native alg is a valid pairing, so a later
     * rejection can only be the HS256 confusion, not a broken setup. */
    jwt_checker_t *ok = jwt_checker_new();
    if(native_alg == JWT_ALG_EDDSA && strcmp(jwt_get_crypto_ops(), "mbedtls") == 0) {
        /*  MbedTLS has no EdDSA: the key is in error, so nobody can use it  */
        check(jwks_item_error(key) && jwt_checker_setkey(ok, native_alg, key) != 0,
            "setkey(native alg, key) refused: this backend has no EdDSA");
    } else {
        check(jwt_checker_setkey(ok, native_alg, key) == 0,
            "setkey(native alg, key) accepted (legit config)");
    }
    printf("        native alg: %s\n", native_alg_name);

    /* The forgery: an HS256 token verified against the asymmetric-key checker
     * must be rejected. */
    json_t *payload = jwt_checker_verify2(ok, FORGED_HS256);
    check(jwt_checker_error(ok) != 0,
        "verify(HS256 token, asym-key checker) REJECTED (alg confusion blocked)");
    printf("        reason: %s\n", jwt_checker_error_msg(ok));
    json_decref(payload);
    jwt_checker_free(ok);

    /* The same confusion blocked one layer earlier, at setkey time. */
    jwt_checker_t *bad = jwt_checker_new();
    check(jwt_checker_setkey(bad, JWT_ALG_HS256, key) != 0,
        "setkey(HS256, asym key) rejected (cannot be an HMAC key)");
    jwt_checker_free(bad);

    jwks_free(keyring);
}

/***************************************************************************
 *  alg:none stripping — a checker bound to a real key/alg must reject a token
 *  that declares alg=none and carries no signature.
 ***************************************************************************/
static void test_alg_none(void)
{
    printf("alg:none (stripping attack):\n");

    jwk_set_t *keyring = jwks_create(NULL);
    jwk_item_t *rsa = load_jwk(keyring, RSA_JWK);
    if(rsa == NULL) {
        check(0, "RSA JWK parses for alg:none test");
        jwks_free(keyring);
        return;
    }

    jwt_checker_t *checker = jwt_checker_new();
    jwt_checker_setkey(checker, JWT_ALG_RS256, rsa);

    json_t *payload = jwt_checker_verify2(checker, NONE_TOKEN);
    check(jwt_checker_error(checker) != 0,
        "verify(alg:none token, real-key checker) REJECTED");
    printf("        reason: %s\n", jwt_checker_error_msg(checker));
    json_decref(payload);
    jwt_checker_free(checker);

    jwks_free(keyring);
}

/***************************************************************************
 *  Case 4: octet key — legitimate HS256 verification still works.
 ***************************************************************************/
static void test_oct_key(void)
{
    printf("OCT key (positive control):\n");

    jwk_set_t *keyring = jwks_create(NULL);
    jwk_item_t *oct = load_jwk(keyring, OCT_JWK);
    check(oct != NULL, "OCT JWK parses into a jwk_item");
    if(oct == NULL) {
        jwks_free(keyring);
        return;
    }

    jwt_checker_t *checker = jwt_checker_new();
    check(jwt_checker_setkey(checker, JWT_ALG_HS256, oct) == 0,
        "setkey(HS256, OCT) accepted");

    json_t *payload = jwt_checker_verify2(checker, LEGIT_HS256);
    check(jwt_checker_error(checker) == 0,
        "verify(legit HS256 token, OCT key) ACCEPTED (guard not over-rejecting)");
    if(payload != NULL) {
        const char *sub = json_string_value(json_object_get(payload, "sub"));
        check(sub != NULL && strcmp(sub, "legit-user") == 0,
            "verified payload carries the expected sub claim");
    }
    json_decref(payload);
    jwt_checker_free(checker);

    jwks_free(keyring);
}

/***************************************************************************
 *  verify2 fail-closed contract (the hardening). A non-NULL return MUST mean
 *  the token fully verified; every failure path must return NULL with the
 *  claims withheld. The negative assertions below FAIL against the
 *  pre-hardening library (which returned claims regardless) and PASS after —
 *  pinning the contract shut so a caller keying off the return pointer alone
 *  is safe. (json_decref(NULL) is a no-op, so the decref calls are safe on
 *  the NULL-return paths.)
 ***************************************************************************/
static void test_verify2_fail_closed(void)
{
    printf("verify2 fail-closed contract (return value carries the verdict):\n");

    jwk_set_t *keyring = jwks_create(NULL);
    jwk_item_t *oct = load_jwk(keyring, OCT_JWK);
    jwk_item_t *rsa = load_jwk(keyring, RSA_JWK);
    if(oct == NULL || rsa == NULL) {
        check(0, "OCT+RSA JWKs parse for verify2 contract test");
        jwks_free(keyring);
        return;
    }

    /* Positive: a fully-valid token returns non-NULL claims with no error. */
    jwt_checker_t *ok = jwt_checker_new();
    jwt_checker_setkey(ok, JWT_ALG_HS256, oct);
    json_t *p_ok = jwt_checker_verify2(ok, LEGIT_HS256);
    check(jwt_checker_error(ok) == 0 && p_ok != NULL,
        "verify2(valid token) returns non-NULL claims (error==0)");
    json_decref(p_ok);
    jwt_checker_free(ok);

    /* Negative (claims/exp): a token with a VALID signature but exp in the
     * past must fail the default EXP check and yield NULL — proves claims are
     * withheld even when the crypto itself is good. */
    jwt_checker_t *expd = jwt_checker_new();
    jwt_checker_setkey(expd, JWT_ALG_HS256, oct);
    json_t *p_exp = jwt_checker_verify2(expd, EXPIRED_HS256);
    check(jwt_checker_error(expd) != 0 && p_exp == NULL,
        "verify2(valid sig, expired exp) returns NULL (claims withheld)");
    json_decref(p_exp);  /* NULL-safe */
    jwt_checker_free(expd);

    /* Negative (claims/iss): a required 'iss' the token lacks must fail and
     * yield NULL, not the parsed claims. */
    jwt_checker_t *iss = jwt_checker_new();
    jwt_checker_setkey(iss, JWT_ALG_HS256, oct);
    jwt_checker_claim_set(iss, JWT_CLAIM_ISS, "https://issuer.example/");
    json_t *p_iss = jwt_checker_verify2(iss, LEGIT_HS256);
    check(jwt_checker_error(iss) != 0 && p_iss == NULL,
        "verify2(valid sig, missing required iss) returns NULL (claims withheld)");
    json_decref(p_iss);  /* NULL-safe */
    jwt_checker_free(iss);

    /* Negative (alg confusion): HS256 forgery vs an RSA key must yield NULL. */
    jwt_checker_t *conf = jwt_checker_new();
    jwt_checker_setkey(conf, JWT_ALG_RS256, rsa);
    json_t *p_conf = jwt_checker_verify2(conf, FORGED_HS256);
    check(jwt_checker_error(conf) != 0 && p_conf == NULL,
        "verify2(alg-confusion forgery) returns NULL (claims withheld)");
    json_decref(p_conf);  /* NULL-safe */
    jwt_checker_free(conf);

    /* Negative (alg:none stripping): must yield NULL against a real-key checker. */
    jwt_checker_t *none = jwt_checker_new();
    jwt_checker_setkey(none, JWT_ALG_RS256, rsa);
    json_t *p_none = jwt_checker_verify2(none, NONE_TOKEN);
    check(jwt_checker_error(none) != 0 && p_none == NULL,
        "verify2(alg:none token) returns NULL (claims withheld)");
    json_decref(p_none);  /* NULL-safe */
    jwt_checker_free(none);

    jwks_free(keyring);
}

/***************************************************************************
 *  Malformed-JWK robustness (ported from upstream tests/jwt_security.c).
 *  A malformed JWK must be handled gracefully — either rejected at JSON parse
 *  or surfaced as jwks_item_error() != 0 — never a crash or a silently-usable
 *  key. WANT_REJECT asserts rejection; WANT_ACCEPT asserts a clean parse (the
 *  non-string-"alg" cases exercise the alg_str NULL-deref hardening: the alg
 *  hint is ignored, the key still parses).
 ***************************************************************************/
/* WANT_REJECT: must surface an error. WANT_ACCEPT: must parse clean.
 * WANT_NOCRASH: either outcome is fine — the assertion is only that the
 * malformed input was handled without a crash (e.g. the non-string-"alg"
 * NULL-deref hardening; the vendored copy rejects, upstream tolerates — both
 * safe, so don't pin the verdict). */
enum { WANT_ACCEPT = 0, WANT_REJECT = 1, WANT_NOCRASH = 2 };

static void check_jwk(const char *jwk_json, int want, const char *label)
{
    jwk_set_t *keyring = jwks_create(NULL);
    json_error_t jerr;
    json_t *jn = json_loads(jwk_json, 0, &jerr);
    if(jn == NULL) {
        /* Not even valid JSON -> a parse-level rejection is correct. */
        check(want != WANT_ACCEPT, label);
        jwks_free(keyring);
        return;
    }
    jwk_item_t *item = jwk_process_one(keyring, jn);
    json_decref(jn);
    if(item == NULL) {
        check(want != WANT_ACCEPT, label);
        jwks_free(keyring);
        return;
    }
    jwks_item_add(keyring, item);
    int err = jwks_item_error(item);
    if(want == WANT_REJECT) {
        check(err != 0, label);
    } else if(want == WANT_ACCEPT) {
        check(err == 0, label);
    } else { /* WANT_NOCRASH: reaching here is the pass */
        check(1, label);
    }
    if(err != 0 && want != WANT_ACCEPT) {
        printf("        reason: %s\n", jwks_item_error_msg(item));
    }
    jwks_free(keyring);
}

static void test_malformed_jwks(void)
{
    printf("Malformed JWKs (graceful handling):\n");

    /* "alg" of a non-string type: tolerated (hint ignored), key still parses —
     * the alg_str NULL-deref hardening. */
    check_jwk("{\"kty\":\"RSA\",\"n\":\"" RSA_N "\",\"e\":\"AQAB\",\"alg\":256}",
        WANT_NOCRASH, "RSA with alg as integer handled (no NULL-deref)");
    check_jwk("{\"kty\":\"RSA\",\"n\":\"" RSA_N "\",\"e\":\"AQAB\",\"alg\":null}",
        WANT_NOCRASH, "RSA with alg as null handled (no NULL-deref)");
    check_jwk("{\"kty\":\"RSA\",\"n\":\"" RSA_N "\",\"e\":\"AQAB\",\"alg\":true}",
        WANT_NOCRASH, "RSA with alg as boolean handled (no NULL-deref)");
    check_jwk("{\"kty\":\"RSA\",\"n\":\"" RSA_N "\",\"e\":\"AQAB\",\"alg\":\"PS256\"}",
        WANT_ACCEPT, "RSA with alg PS256 parses (positive control)");

    /* Missing / wrong-typed kty. */
    check_jwk("{\"kty\":123}", WANT_REJECT, "kty as integer rejected");
    check_jwk("{}", WANT_REJECT, "empty object rejected (no kty)");
    check_jwk("{\"kty\":\"BOGUS\",\"n\":\"" RSA_N "\",\"e\":\"AQAB\"}",
        WANT_REJECT, "unknown kty rejected");

    /* Missing required key components. */
    check_jwk("{\"kty\":\"RSA\",\"e\":\"AQAB\",\"alg\":\"RS256\"}",
        WANT_REJECT, "RSA missing n rejected");
    check_jwk("{\"kty\":\"RSA\",\"n\":\"" RSA_N "\",\"alg\":\"RS256\"}",
        WANT_REJECT, "RSA missing e rejected");
    check_jwk("{\"kty\":\"EC\",\"crv\":\"P-256\","
        "\"y\":\"zOnl6oZn0r0X0Tmfpu2GKuqmKGRukajReTxwX7zPJ9c\",\"alg\":\"ES256\"}",
        WANT_REJECT, "EC missing x rejected");
    check_jwk("{\"kty\":\"EC\","
        "\"x\":\"hdDVnG87UkyLwriVoB2sHO7MUAlgS3QeQMXwVjMoEn8\","
        "\"y\":\"zOnl6oZn0r0X0Tmfpu2GKuqmKGRukajReTxwX7zPJ9c\",\"alg\":\"ES256\"}",
        WANT_REJECT, "EC missing crv rejected");
    check_jwk("{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"alg\":\"EdDSA\"}",
        WANT_REJECT, "OKP/EdDSA missing x rejected");

    /* Wrong value types / structural abuse. */
    check_jwk("{\"kty\":\"RSA\",\"n\":12345,\"e\":[1,2,3],\"alg\":\"RS256\"}",
        WANT_REJECT, "RSA with non-string n/e rejected");
    check_jwk("{\"kty\":\"RSA\",\"n\":{\"a\":{\"b\":{\"c\":\"deep\"}}},\"e\":\"AQAB\"}",
        WANT_REJECT, "RSA with deeply-nested n rejected");
    check_jwk("{\"kty\":\"oct\",\"k\":\"!!!not-valid-base64!!!\",\"alg\":\"HS256\"}",
        WANT_REJECT, "oct with invalid base64 k rejected");

    /* Not valid JSON at all. */
    check_jwk("", WANT_REJECT, "empty string rejected at parse");
}

/***************************************************************************
 *  Malformed-token robustness (ported from upstream tests/jwt_security.c).
 *  Against a checker bound to a real key, every structurally broken or
 *  alg-stripped token must be rejected (jwt_checker_verify() != 0). NULL/empty
 *  inputs must be handled without crashing.
 ***************************************************************************/
static void expect_token_rejected(jwt_checker_t *checker, const char *token,
    const char *label)
{
    jwt_checker_error_clear(checker);
    check(jwt_checker_verify(checker, token) != 0, label);
}

static void test_malformed_tokens(void)
{
    printf("Malformed tokens (rejected by a real-key checker):\n");

    jwk_set_t *keyring = jwks_create(NULL);
    jwk_item_t *rsa = load_jwk(keyring, RSA_JWK);
    if(rsa == NULL) {
        check(0, "RSA JWK parses for malformed-token test");
        jwks_free(keyring);
        return;
    }
    jwt_checker_t *checker = jwt_checker_new();
    jwt_checker_setkey(checker, JWT_ALG_RS256, rsa);

    expect_token_rejected(checker, NULL,         "NULL token rejected (no crash)");
    expect_token_rejected(checker, "",           "empty token rejected");
    expect_token_rejected(checker, "nodotshere", "token with no dots rejected");
    expect_token_rejected(checker, "one.dot",    "token with one dot rejected");
    expect_token_rejected(checker, "a.b.c.d.e.f","token with many dots rejected");
    expect_token_rejected(checker, ".eyJ0ZXN0IjoiMSJ9.",
        "empty header rejected");
    expect_token_rejected(checker, "bm90IGpzb24.eyJ0ZXN0IjoiMSJ9.",
        "header valid base64 but not JSON rejected");
    expect_token_rejected(checker, "eyJ0eXAiOiJKV1QifQ.eyJ0ZXN0IjoiMSJ9.",
        "header missing alg rejected");
    expect_token_rejected(checker, "eyJhbGciOiJCT0dVUyJ9.eyJ0ZXN0IjoiMSJ9.",
        "header invalid alg (BOGUS) rejected");
    expect_token_rejected(checker, "eyJhbGciOjI1Nn0.eyJ0ZXN0IjoiMSJ9.",
        "header alg as integer rejected");
    expect_token_rejected(checker, "eyJhbGciOiJub25lIn0.!!!invalid!!!.",
        "alg:none with invalid-base64 payload rejected");

    jwt_checker_free(checker);
    jwks_free(keyring);
}

/***************************************************************************
 *  "crit" header rejection (RFC 7515 4.1.11; backport of upstream fe8840a).
 *  We understand no extension headers, so any token carrying "crit" must be
 *  rejected on BOTH verify entry points, and verify2 must withhold the claims
 *  (return NULL). A token WITHOUT crit (LEGIT_HS256) still verifies — covered
 *  by test_oct_key() as the positive control, so the guard is not over-broad.
 ***************************************************************************/
static void test_crit_header(void)
{
    printf("crit header rejection (RFC 7515 4.1.11):\n");

    jwk_set_t *keyring = jwks_create(NULL);
    jwk_item_t *oct = load_jwk(keyring, OCT_JWK);
    if(oct == NULL) {
        check(0, "OCT JWK parses for crit test");
        jwks_free(keyring);
        return;
    }
    jwt_checker_t *checker = jwt_checker_new();
    jwt_checker_setkey(checker, JWT_ALG_HS256, oct);

    expect_token_rejected(checker, CRIT_TOKEN,
        "token with well-formed crit rejected (unsupported critical header)");
    expect_token_rejected(checker, CRIT_NOT_ARRAY,
        "token with non-array crit rejected");

    /* verify2 (the path c_authz drives) must withhold the claims. */
    jwt_checker_error_clear(checker);
    json_t *payload = jwt_checker_verify2(checker, CRIT_TOKEN);
    check(payload == NULL, "verify2(crit token) returns NULL (claims withheld)");
    if(payload) {
        json_decref(payload);
    }

    jwt_checker_free(checker);
    jwks_free(keyring);
}

/***************************************************************************
 *  NULL-safety of the jwt_checker_* entry points and of the jwks_* keyring
 *  API (ported from upstream tests/jwt_security.c). The checker calls are
 *  the verify path c_authz drives; they must not crash and must report
 *  failure on a NULL checker.
 *
 *  The keyring guards (jwks_item_get, jwks_error, jwks_error_any,
 *  jwks_error_msg, jwks_error_clear) are a local backport of upstream's
 *  (see kernel/c/libjwt/README.md): up to 7.25.4 jwks_item_get(NULL)
 *  dereferenced jwk_set->head and crashed. Not reachable from c_authz,
 *  whose keyring is always valid, but the API documents NULL as safe.
 ***************************************************************************/
static void test_null_safety(void)
{
    printf("NULL safety (jwt_checker_* entry points):\n");

    check(jwt_checker_verify(NULL, "x") != 0, "verify(NULL checker) fails");
    check(jwt_checker_error(NULL) != 0,       "error(NULL checker) != 0");
    check(jwt_checker_error_msg(NULL) == NULL,"error_msg(NULL checker) == NULL");
    check(jwt_checker_setkey(NULL, JWT_ALG_NONE, NULL) != 0,
        "setkey(NULL checker) fails");

    printf("NULL safety (jwks_* keyring API):\n");

    check(jwks_item_get(NULL, 0) == NULL,     "item_get(NULL set) == NULL");
    check(jwks_item_free(NULL, 0) == 0,       "item_free(NULL set) == 0");
    check(jwks_item_free_all(NULL) == 0,      "item_free_all(NULL set) == 0");
    check(jwks_error(NULL) != 0,              "error(NULL set) != 0");
    check(jwks_error_any(NULL) != 0,          "error_any(NULL set) != 0");
    check(jwks_error_msg(NULL) == NULL,       "error_msg(NULL set) == NULL");
    jwks_error_clear(NULL);
    check(1,                                  "error_clear(NULL set) does not crash");
    jwks_free(NULL);
    check(1,                                  "free(NULL set) does not crash");

    /*
     *  Not guarded upstream either (as of its master): a local patch, since
     *  the commit that guarded the others claimed them too
     */
    check(jwks_item_count(NULL) == 0,         "item_count(NULL set) == 0");
    check(jwks_find_bykid(NULL, "k") == NULL, "find_bykid(NULL set) == NULL");
    check(jwks_item_add(NULL, NULL) != 0,     "item_add(NULL set) fails");
    check(jwks_item_free_bad(NULL) == 0,      "item_free_bad(NULL set) == 0");

    jwk_set_t *keyring = jwks_create(NULL);
    if(keyring) {
        check(jwks_find_bykid(keyring, NULL) == NULL, "find_bykid(NULL kid) == NULL");
        check(jwks_item_add(keyring, NULL) != 0,      "item_add(NULL item) fails");
        check(jwks_item_count(keyring) == 0,          "the set is still empty");
        jwks_free(keyring);
    } else {
        check(0,                                      "jwks_create(NULL) gives an empty set");
    }
}

/***************************************************************************
 *  A key in error is never used (backport of upstream cd9f46d,
 *  GHSA-4jp4-6w6j-ff4q). Two kinds of key are in error: one that failed to
 *  load (no key object), and one that loaded and was then flagged (here an
 *  "alg" that is not a string: the octets are good, and before the backport
 *  this key signed and verified tokens). Both must be refused by
 *  jwt_checker_setkey() and jwt_builder_setkey(), with the cause, and so at
 *  load time in c_authz instead of on every token.
 ***************************************************************************/
static void expect_setkey_refused(jwk_item_t *item, jwt_alg_t alg,
    const char *label)
{
    jwt_checker_t *checker = jwt_checker_new();
    int ret = jwt_checker_setkey(checker, alg, item);
    const char *msg = jwt_checker_error_msg(checker);
    check(ret != 0 && msg && strstr(msg, "Key is in error") != NULL, label);
    if(ret == 0) {
        /* Before the backport the setkey succeeded: show what it let through */
        jwt_checker_error_clear(checker);
        check(jwt_checker_verify(checker, LEGIT_HS256) != 0,
            "    ...and a token does not verify with it");
    }
    jwt_checker_free(checker);
}

static void test_key_in_error(void)
{
    printf("Key in error (GHSA-4jp4 backport):\n");

    jwk_set_t *keyring = jwks_create(NULL);

    /* Failed to load: an RSA JWK with no modulus, a valid alg */
    jwk_item_t *no_n = load_jwk(keyring,
        "{\"kty\":\"RSA\",\"kid\":\"no-n\",\"alg\":\"RS256\",\"e\":\"AQAB\"}");
    if(no_n && jwks_item_error(no_n)) {
        expect_setkey_refused(no_n, JWT_ALG_RS256,
            "checker refuses an RSA key that failed to load");
    } else {
        check(0, "an RSA JWK with no n is in error");
    }

    /* Flagged after it loaded: good octets, "alg" not a string */
    jwk_item_t *bad_alg = load_jwk(keyring,
        "{\"kty\":\"oct\",\"kid\":\"bad-alg\",\"alg\":256,"
        "\"k\":\"AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8\"}");
    if(bad_alg && jwks_item_error(bad_alg)) {
        expect_setkey_refused(bad_alg, JWT_ALG_HS256,
            "checker refuses a loaded key flagged in error");

        jwt_builder_t *builder = jwt_builder_new();
        int ret = jwt_builder_setkey(builder, JWT_ALG_HS256, bad_alg);
        const char *msg = jwt_builder_error_msg(builder);
        check(ret != 0 && msg && strstr(msg, "Key is in error") != NULL,
            "builder refuses a loaded key flagged in error");
        jwt_builder_free(builder);
    } else {
        check(0, "an oct JWK with a non-string alg is in error");
    }

    /* Positive control: the same octets with a string alg still verify */
    jwk_item_t *good = load_jwk(keyring, OCT_JWK);
    jwt_checker_t *checker = jwt_checker_new();
    check(good && jwt_checker_setkey(checker, JWT_ALG_HS256, good) == 0 &&
        jwt_checker_verify(checker, LEGIT_HS256) == 0,
        "a good key with the same octets still verifies (positive control)");
    jwt_checker_free(checker);

    jwks_free(keyring);
}

/***************************************************************************
 *  alg:none with NO key (backport of upstream c1ced0e, v3.7.0). A checker
 *  with no key used to accept an unsigned token. This tree has no
 *  jwt_checker_setalgs() to opt in, so an unsigned token is refused always,
 *  on both entry points, and with a key too.
 ***************************************************************************/
static void test_alg_none_keyless(void)
{
    printf("alg:none against a checker with no key (upstream c1ced0e):\n");

    jwt_checker_t *checker = jwt_checker_new();
    int ret = jwt_checker_verify(checker, NONE_TOKEN);
    const char *msg = jwt_checker_error_msg(checker);
    check(ret != 0 && msg && strstr(msg, "Unsigned tokens are not allowed"),
        "verify(alg:none token, keyless checker) REJECTED");
    printf("        reason: %s\n", msg? msg : "(null)");
    jwt_checker_free(checker);

    checker = jwt_checker_new();
    json_t *payload = jwt_checker_verify2(checker, NONE_TOKEN);
    check(payload == NULL && jwt_checker_error(checker) != 0,
        "verify2(alg:none token, keyless checker) returns NULL");
    json_decref(payload);
    jwt_checker_free(checker);

    jwk_set_t *keyring = jwks_create(NULL);
    jwk_item_t *rsa = load_jwk(keyring, RSA_JWK);
    checker = jwt_checker_new();
    jwt_checker_setkey(checker, JWT_ALG_RS256, rsa);
    jwt_checker_verify(checker, NONE_TOKEN);
    msg = jwt_checker_error_msg(checker);
    check(msg && strstr(msg, "Unsigned tokens are not allowed"),
        "a keyed checker names the same reason");
    jwt_checker_free(checker);
    jwks_free(keyring);
}

/***************************************************************************
 *  Maximum token size (backport of upstream 1760016, v3.8.0). A token over
 *  1 MiB is refused with "Token too large" before it is parsed; one of
 *  exactly 1 MiB passes the size check (and fails later, on its content).
 *  jwt_checker_setmaxsize() takes 1 to INT_MAX - 1 and keeps the old limit
 *  on a bad value.
 ***************************************************************************/
static void test_max_size(void)
{
    printf("Maximum token size (upstream 1760016):\n");

    jwk_set_t *keyring = jwks_create(NULL);
    jwk_item_t *oct = load_jwk(keyring, OCT_JWK);
    if(oct == NULL) {
        check(0, "OCT JWK parses for the max-size test");
        jwks_free(keyring);
        return;
    }

    /* "aaa...a.a.a": a three-segment shape, all of it base64url */
    memset(big_token, 'a', MAX_TOKEN_SIZE + 1);
    big_token[10] = '.';
    big_token[20] = '.';
    big_token[MAX_TOKEN_SIZE + 1] = '\0';

    jwt_checker_t *checker = jwt_checker_new();
    jwt_checker_setkey(checker, JWT_ALG_HS256, oct);
    int ret = jwt_checker_verify(checker, big_token);
    const char *msg = jwt_checker_error_msg(checker);
    check(ret != 0 && msg && strcmp(msg, "Token too large") == 0,
        "verify(1 MiB + 1 byte) refused: Token too large");

    jwt_checker_error_clear(checker);
    json_t *payload = jwt_checker_verify2(checker, big_token);
    msg = jwt_checker_error_msg(checker);
    check(payload == NULL && msg && strcmp(msg, "Token too large") == 0,
        "verify2(1 MiB + 1 byte) refused: Token too large");
    json_decref(payload);

    big_token[MAX_TOKEN_SIZE] = '\0';
    jwt_checker_error_clear(checker);
    ret = jwt_checker_verify(checker, big_token);
    msg = jwt_checker_error_msg(checker);
    check(ret != 0 && msg && strcmp(msg, "Token too large") != 0,
        "verify(exactly 1 MiB) passes the size check");
    printf("        reason: %s\n", msg? msg : "(null)");

    jwt_checker_error_clear(checker);
    check(jwt_checker_verify(checker, LEGIT_HS256) == 0,
        "a normal token still verifies (positive control)");

    check(jwt_checker_setmaxsize(checker, 0) != 0,
        "setmaxsize(0) refused");
    check(jwt_checker_setmaxsize(checker, (size_t)INT_MAX) != 0,
        "setmaxsize(INT_MAX) refused");
    jwt_checker_error_clear(checker);
    check(jwt_checker_verify(checker, LEGIT_HS256) == 0,
        "a refused setmaxsize keeps the old limit");

    check(jwt_checker_setmaxsize(checker, 16) == 0,
        "setmaxsize(16) accepted");
    jwt_checker_error_clear(checker);
    ret = jwt_checker_verify(checker, LEGIT_HS256);
    msg = jwt_checker_error_msg(checker);
    check(ret != 0 && msg && strcmp(msg, "Token too large") == 0,
        "with a 16-byte limit a normal token is too large");

    check(jwt_checker_setmaxsize(checker, 2 * MAX_TOKEN_SIZE) == 0,
        "setmaxsize(2 MiB) accepted");
    big_token[MAX_TOKEN_SIZE] = 'a';
    jwt_checker_error_clear(checker);
    jwt_checker_verify(checker, big_token);
    msg = jwt_checker_error_msg(checker);
    check(msg && strcmp(msg, "Token too large") != 0,
        "with a 2 MiB limit 1 MiB + 1 byte passes the size check");

    check(jwt_checker_setmaxsize(NULL, 16) != 0, "setmaxsize(NULL) refused");

    jwt_checker_free(checker);
    jwks_free(keyring);
}

/***************************************************************************
 *  EC private key whose "d" is not the key of (x, y) (backport of upstream
 *  ccd7c6b, v3.7.0). It must be in error when it loads, so a builder cannot
 *  sign with it: before, it loaded and signed tokens that nothing verified
 *  (the controlcenter signs its assertions with an EC private JWK).
 ***************************************************************************/
static void expect_ec_priv_refused(const char *jwk_json, const char *label)
{
    jwk_set_t *keyring = jwks_create(NULL);
    jwk_item_t *item = load_jwk(keyring, jwk_json);
    check(item != NULL && jwks_item_error(item) != 0, label);
    if(item) {
        printf("        reason: %s\n", jwks_item_error_msg(item));

        jwt_builder_t *builder = jwt_builder_new();
        check(jwt_builder_setkey(builder, JWT_ALG_ES256, item) != 0,
            "    ...and a builder refuses to sign with it");
        jwt_builder_free(builder);
    }
    jwks_free(keyring);
}

static void test_ec_private_mismatch(void)
{
    printf("EC private key consistency (upstream ccd7c6b):\n");

    jwk_set_t *keyring = jwks_create(NULL);
    jwk_item_t *good = load_jwk(keyring, EC_A_PRIV_JWK);
    check(good != NULL && !jwks_item_error(good) && jwks_item_is_private(good),
        "a consistent EC private key loads (positive control)");
    jwt_builder_t *builder = jwt_builder_new();
    check(good && jwt_builder_setkey(builder, JWT_ALG_ES256, good) == 0,
        "    ...and a builder takes it");
    jwt_builder_free(builder);
    jwks_free(keyring);

    expect_ec_priv_refused(EC_BAD_OTHER_D, "EC key with another key's d refused");
    expect_ec_priv_refused(EC_BAD_D_ONE, "EC key with d = 1 refused");
    expect_ec_priv_refused(EC_BAD_D_ZERO, "EC key with d = 0 refused");
    expect_ec_priv_refused(EC_BAD_D_ORDER, "EC key with d = n refused");
}

/***************************************************************************
 *  The tokens of ES256, ES384, ES512 and ES256K: what another implementation
 *  signed verifies, what this one signs verifies, and nothing else does. Up to
 *  7.48.2 the MbedTLS backend loaded no EC key, and it took the signature for
 *  DER: no ES* token verified with it.
 ***************************************************************************/
static jwk_item_t *load_ec_key(jwk_set_t *keyring, const ec_vector_t *v, int with_d)
{
    char jwk[1024];
    snprintf(jwk, sizeof(jwk),
        "{\"kty\":\"EC\",\"kid\":\"test-%s\",\"crv\":\"%s\",\"alg\":\"%s\","
        "\"x\":\"%s\",\"y\":\"%s\"%s%s%s}",
        v->alg_name, v->crv, v->alg_name, v->x, v->y,
        with_d ? ",\"d\":\"" : "", with_d ? v->d : "", with_d ? "\"" : ""
    );
    return load_jwk(keyring, jwk);
}

static void check_ec_token(const ec_vector_t *v, const jwk_item_t *key,
    const char *signature, int want_valid, const char *what)
{
    char token[2048];
    char label[256];
    snprintf(token, sizeof(token), "%s.%s", v->signed_text, signature);
    snprintf(label, sizeof(label), "%s: %s", v->alg_name, what);

    jwt_checker_t *checker = jwt_checker_new();
    int set = jwt_checker_setkey(checker, v->alg, key);
    json_t *claims = set == 0 ? jwt_checker_verify2(checker, token) : NULL;
    check(set == 0 && (claims != NULL) == (want_valid != 0), label);
    json_decref(claims);
    jwt_checker_free(checker);
}

static void test_ec_tokens(void)
{
    printf("tokens of the ES* algorithms:\n");

    for(size_t i = 0; i < sizeof(ec_vectors)/sizeof(ec_vectors[0]); i++) {
        const ec_vector_t *v = &ec_vectors[i];
        const ec_vector_t *other = &ec_vectors[(i + 1) % (sizeof(ec_vectors)/sizeof(ec_vectors[0]))];
        char label[256];
        char bad[512];

        jwk_set_t *keyring = jwks_create(NULL);
        jwk_item_t *public_key = load_ec_key(keyring, v, 0);
        jwk_item_t *private_key = load_ec_key(keyring, v, 1);
        snprintf(label, sizeof(label), "%s: the public and the private key load", v->alg_name);
        check(public_key && !jwks_item_error(public_key) && !jwks_item_is_private(public_key) &&
            private_key && !jwks_item_error(private_key) && jwks_item_is_private(private_key), label);
        if(!public_key || !private_key || jwks_item_error(public_key) || jwks_item_error(private_key)) {
            printf("        reason: %s\n", public_key ? jwks_item_error_msg(public_key) : "");
            jwks_free(keyring);
            continue;
        }

        check_ec_token(v, public_key, v->sig, 1, "a token of another implementation verifies");
        check_ec_token(v, private_key, v->sig, 1, "...and with the private key too");
        check_ec_token(v, public_key, v->sig_der, 0, "the same signature in DER is refused");

        snprintf(bad, sizeof(bad), "%s", v->sig);
        bad[10] = bad[10] == 'A' ? 'B' : 'A';
        check_ec_token(v, public_key, bad, 0, "a signature with one character changed is refused");
        snprintf(bad, sizeof(bad), "%s", v->sig);
        bad[strlen(bad) - 4] = 0;
        check_ec_token(v, public_key, bad, 0, "a signature with the end cut is refused");
        check_ec_token(v, public_key, other->sig, 0, "the signature of another key is refused");
        memset(bad, 'A', strlen(v->sig));   /*  base64url of bytes that are all zero  */
        bad[strlen(v->sig)] = 0;
        check_ec_token(v, public_key, bad, 0, "a signature with r and s of zero is refused");

        /*  The same x with another y is a point that is not on the curve  */
        ec_vector_t off_curve = *v;
        char bad_y[256];
        snprintf(bad_y, sizeof(bad_y), "%s", v->y);
        bad_y[10] = bad_y[10] == 'A' ? 'B' : 'A';
        off_curve.y = bad_y;
        jwk_item_t *bad_key = load_ec_key(keyring, &off_curve, 0);
        snprintf(label, sizeof(label), "%s: a public key that is not on its curve is in error", v->alg_name);
        check(bad_key && jwks_item_error(bad_key), label);

        jwt_builder_t *builder = jwt_builder_new();
        char *token = NULL;
        if(jwt_builder_setkey(builder, v->alg, private_key) == 0) {
            token = jwt_builder_generate(builder);
        }
        snprintf(label, sizeof(label), "%s: it signs a token", v->alg_name);
        check(token != NULL, label);
        if(token) {
            jwt_checker_t *checker = jwt_checker_new();
            jwt_checker_setkey(checker, v->alg, public_key);
            json_t *claims = jwt_checker_verify2(checker, token);
            snprintf(label, sizeof(label), "%s: ...that the public key verifies", v->alg_name);
            check(claims != NULL, label);
            json_decref(claims);
            jwt_checker_free(checker);
            const char *signature = strrchr(token, '.');
            snprintf(label, sizeof(label), "%s: ...with a signature of the size of r || s", v->alg_name);
            check(signature && strlen(signature + 1) == strlen(v->sig), label);
            free(token);
        }
        jwt_builder_free(builder);
        jwks_free(keyring);
    }
}

/***************************************************************************
 *  Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    (void)argc;
    (void)argv;

    printf("test_jwt_alg_confusion: GHSA-q843-6q5f-w55g regression\n");

    test_asym_forgery("RSA", RSA_JWK, JWT_ALG_RS256, "RS256");
    test_asym_forgery("EC", EC_JWK, JWT_ALG_ES256, "ES256");
    test_asym_forgery("OKP/EdDSA", OKP_JWK, JWT_ALG_EDDSA, "EdDSA");
    test_alg_none();
    test_oct_key();
    test_verify2_fail_closed();
    test_malformed_jwks();
    test_malformed_tokens();
    test_crit_header();
    test_null_safety();
    test_key_in_error();
    test_alg_none_keyless();
    test_max_size();
    test_ec_private_mismatch();
    test_ec_tokens();

    if(failed) {
        printf("RESULT: FAILED (%d)\n", failed);
        return 1;
    }
    printf("RESULT: OK\n");
    return 0;
}
