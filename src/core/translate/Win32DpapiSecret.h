#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace TranslateCrypto {

/// Current-user secret encryption returning "dpapi:v1:<Base64>" on Windows,
/// or "local:v1:<Base64>" using a 0600 per-user random key file on non-Windows platforms.
std::string encryptSecret(std::string_view plain);

/// Decrypts "dpapi:v1:<Base64>" (Windows) or "local:v1:<Base64>" (non-Windows).
/// Never modifies `stored` on failure (e.g. synced from another PC).
/// If `stored` has no known encryption prefix and is non-empty, returns true and yields it as legacy plaintext.
bool decryptSecret(std::string_view stored, std::string& outPlain);

/// Standard Base64 encode/decode helpers.
std::string base64Encode(const uint8_t* data, size_t len);
std::string base64Encode(std::string_view data);
bool base64Decode(std::string_view b64, std::vector<uint8_t>& outBytes);

/// Lowercase hex MD5 digest (for Baidu Translate API signing).
std::string md5Hex(std::string_view input);

/// Lowercase hex SHA-256 digest (for Youdao Zhiyun API v3 signing).
std::string sha256Hex(std::string_view input);

/// Best-effort memory wiping for sensitive plaintext buffers.
void secureZero(std::string& s);

}  // namespace TranslateCrypto
