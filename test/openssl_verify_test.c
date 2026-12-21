/*
 * FAKETIME_EXCLUDE_LIBS with OpenSSL certificate verification.
 *
 * Builds a self-signed certificate valid from 2020-01-01 to 2099-12-31 in
 * memory and verifies it against itself. Run under FAKETIME='@2010-01-01
 * 00:00:00': OpenSSL reads the clock from libcrypto, so verification fails
 * with "certificate is not yet valid" unless FAKETIME_EXCLUDE_LIBS names
 * libcrypto. EXPECT_VERIFY is "ok" or "not_yet_valid". No network is used.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <openssl/evp.h>
#include <openssl/x509.h>
#include <openssl/x509_vfy.h>

#define NOT_BEFORE ((time_t)1577836800) /* 2020-01-01 00:00:00 UTC */
#define NOT_AFTER ((time_t)4102358400) /* 2099-12-31 00:00:00 UTC */

static X509 *make_certificate(void)
{
  EVP_PKEY *key = EVP_EC_gen("P-256");
  X509 *cert = X509_new();
  X509_NAME *name = X509_NAME_new();

  if (key == NULL || cert == NULL || name == NULL)
  {
    goto fail;
  }
  if (X509_set_version(cert, 2) != 1
      || ASN1_INTEGER_set(X509_get_serialNumber(cert), 1) != 1
      || X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
                                    (const unsigned char *)"libfaketime test", -1, -1, 0) != 1
      || X509_set_subject_name(cert, name) != 1
      || X509_set_issuer_name(cert, name) != 1
      || ASN1_TIME_set(X509_getm_notBefore(cert), NOT_BEFORE) == NULL
      || ASN1_TIME_set(X509_getm_notAfter(cert), NOT_AFTER) == NULL
      || X509_set_pubkey(cert, key) != 1
      || X509_sign(cert, key, EVP_sha256()) == 0)
  {
    goto fail;
  }
  X509_NAME_free(name);
  EVP_PKEY_free(key);
  return cert;

fail:
  X509_NAME_free(name);
  EVP_PKEY_free(key);
  X509_free(cert);
  return NULL;
}

int main(void)
{
  const char *expect = getenv("EXPECT_VERIFY");
  X509 *cert = make_certificate();
  X509_STORE *store = X509_STORE_new();
  X509_STORE_CTX *ctx = X509_STORE_CTX_new();
  const char *got;
  int error;

  if (expect == NULL || cert == NULL || store == NULL || ctx == NULL
      || X509_STORE_add_cert(store, cert) != 1
      || X509_STORE_CTX_init(ctx, store, cert, NULL) != 1)
  {
    fprintf(stderr, "openssl_verify_test: setup failed\n");
    return 2;
  }

  X509_verify_cert(ctx);
  error = X509_STORE_CTX_get_error(ctx);
  if (error == X509_V_OK)
  {
    got = "ok";
  }
  else if (error == X509_V_ERR_CERT_NOT_YET_VALID)
  {
    got = "not_yet_valid";
  }
  else
  {
    got = X509_verify_cert_error_string(error);
  }

  X509_STORE_CTX_free(ctx);
  X509_STORE_free(store);
  X509_free(cert);

  if (strcmp(got, expect) != 0)
  {
    fprintf(stderr, "openssl_verify_test: verification gave %s, expected %s\n", got, expect);
    return 1;
  }
  return 0;
}
