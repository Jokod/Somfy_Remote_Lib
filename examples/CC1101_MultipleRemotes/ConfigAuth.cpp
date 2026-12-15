#include "ConfigAuth.h"

#include <bearssl/bearssl_hmac.h>
#include <stdio.h>
#include <string.h>

void configAuthSign(const char* key, size_t slot, const char* nonce, const char* body, char* out) {
  char slotText[12];
  snprintf(slotText, sizeof(slotText), "%u", (unsigned)slot);

  br_hmac_key_context keyContext;
  br_hmac_key_init(&keyContext, &br_sha256_vtable, key, strlen(key));
  br_hmac_context context;
  br_hmac_init(&context, &keyContext, 0);
  br_hmac_update(&context, slotText, strlen(slotText));
  br_hmac_update(&context, "\n", 1);
  br_hmac_update(&context, nonce, strlen(nonce));
  br_hmac_update(&context, "\n", 1);
  br_hmac_update(&context, body, strlen(body));

  unsigned char digest[32];
  br_hmac_out(&context, digest);
  for (size_t i = 0; i < sizeof(digest); i++) {
    snprintf(out + 2 * i, 3, "%02x", digest[i]);
  }
}

bool configAuthVerify(const char* key, size_t slot, const char* nonce, const char* body, const char* macHex) {
  char expected[CONFIG_MAC_HEX_LENGTH + 1];
  configAuthSign(key, slot, nonce, body, expected);

  if (strlen(macHex) != CONFIG_MAC_HEX_LENGTH) {
    return false;
  }
  unsigned char difference = 0;
  for (size_t i = 0; i < CONFIG_MAC_HEX_LENGTH; i++) {
    char c = macHex[i];
    if (c >= 'A' && c <= 'F') {
      c = c - 'A' + 'a';
    }
    difference |= (unsigned char)(c ^ expected[i]);
  }
  return difference == 0;
}
