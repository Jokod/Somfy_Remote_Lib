#pragma once

#include <stddef.h>

// Authentication of configuration messages.
//
// A configuration message is signed with HMAC-SHA256 over
//   "<slot>\n<nonce>\n<body>"
// where the nonce is the current one-time value published by the gateway. The key never
// travels over MQTT, and a captured message is useless once the nonce has changed.

constexpr size_t CONFIG_MAC_HEX_LENGTH = 64;  // hex characters of an HMAC-SHA256

// Writes the lowercase hex HMAC (plus a terminator) into out, which must hold 65 bytes.
void configAuthSign(const char* key, size_t slot, const char* nonce, const char* body, char* out);

// True when macHex is the valid signature of the message. Constant time.
bool configAuthVerify(const char* key, size_t slot, const char* nonce, const char* body, const char* macHex);
