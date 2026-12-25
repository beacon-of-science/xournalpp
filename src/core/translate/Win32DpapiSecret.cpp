#include "Win32DpapiSecret.h"

#include <array>
#include <cstring>
#include <iomanip>
#include <sstream>

#include <glib.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>
#endif

namespace TranslateCrypto {

namespace {
constexpr std::string_view kDpapiPrefix = "dpapi:v1:";
constexpr const char kEntropyBytes[] = "XournalppStudio.TranslateSecret.v1";

std::string bytesToHexLower(const uint8_t* bytes, size_t len) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out.push_back(kHex[(bytes[i] >> 4U) & 0x0FU]);
        out.push_back(kHex[bytes[i] & 0x0FU]);
    }
    return out;
}

#ifdef _WIN32
std::string bcryptHashHex(LPCWSTR algId, std::string_view input) {
    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_HASH_HANDLE hHash = nullptr;
    std::string hex;

    if (BCryptOpenAlgorithmProvider(&hAlg, algId, nullptr, 0) != 0) {
        return hex;
    }
    DWORD hashLen = 0;
    DWORD cbData = 0;
    if (BCryptGetProperty(hAlg, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&hashLen), sizeof(hashLen), &cbData, 0) ==
                0 &&
        hashLen > 0) {
        std::vector<uint8_t> digest(hashLen, 0);
        if (BCryptCreateHash(hAlg, &hHash, nullptr, 0, nullptr, 0, 0) == 0) {
            if (BCryptHashData(hHash, reinterpret_cast<PUCHAR>(const_cast<char*>(input.data())),
                               static_cast<ULONG>(input.size()), 0) == 0 &&
                BCryptFinishHash(hHash, digest.data(), hashLen, 0) == 0) {
                hex = bytesToHexLower(digest.data(), digest.size());
            }
            BCryptDestroyHash(hHash);
        }
    }
    BCryptCloseAlgorithmProvider(hAlg, 0);
    return hex;
}
#endif
}  // namespace

std::string base64Encode(const uint8_t* data, size_t len) {
    if (!data || len == 0) {
        return {};
    }
    gchar* encoded = g_base64_encode(reinterpret_cast<const guchar*>(data), len);
    std::string out = encoded ? encoded : "";
    g_free(encoded);
    return out;
}

std::string base64Encode(std::string_view data) {
    return base64Encode(reinterpret_cast<const uint8_t*>(data.data()), data.size());
}

bool base64Decode(std::string_view b64, std::vector<uint8_t>& outBytes) {
    outBytes.clear();
    if (b64.empty()) {
        return false;
    }
    std::string zterm(b64);
    gsize outLen = 0;
    guchar* raw = g_base64_decode(zterm.c_str(), &outLen);
    if (!raw || outLen == 0) {
        g_free(raw);
        return false;
    }
    outBytes.assign(raw, raw + outLen);
    g_free(raw);
    return true;
}

void secureZero(std::string& s) {
    if (!s.empty()) {
#ifdef _WIN32
        SecureZeroMemory(s.data(), s.size());
#else
        volatile char* p = s.data();
        for (size_t i = 0; i < s.size(); ++i) {
            p[i] = 0;
        }
#endif
        s.clear();
    }
}

std::string encryptSecret(std::string_view plain) {
    if (plain.empty()) {
        return {};
    }
#ifdef _WIN32
    DATA_BLOB inBlob{};
    inBlob.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(plain.data()));
    inBlob.cbData = static_cast<DWORD>(plain.size());

    DATA_BLOB entropyBlob{};
    entropyBlob.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(kEntropyBytes));
    entropyBlob.cbData = static_cast<DWORD>(sizeof(kEntropyBytes) - 1);

    DATA_BLOB outBlob{};
    if (!CryptProtectData(&inBlob, L"Xournal++ Studio API Key", &entropyBlob, nullptr, nullptr,
                          CRYPTPROTECT_UI_FORBIDDEN, &outBlob)) {
        return {};
    }
    std::string encoded = std::string(kDpapiPrefix) + base64Encode(outBlob.pbData, outBlob.cbData);
    SecureZeroMemory(outBlob.pbData, outBlob.cbData);
    LocalFree(outBlob.pbData);
    return encoded;
#else
    return {};
#endif
}

bool decryptSecret(std::string_view stored, std::string& outPlain) {
    secureZero(outPlain);
    if (stored.empty()) {
        return true;
    }
    if (stored.substr(0, kDpapiPrefix.size()) != kDpapiPrefix) {
        // Legacy unencrypted value (caller may transparently upgrade on save)
        outPlain.assign(stored);
        return true;
    }
#ifdef _WIN32
    std::vector<uint8_t> cipher;
    if (!base64Decode(stored.substr(kDpapiPrefix.size()), cipher)) {
        return false;
    }
    DATA_BLOB inBlob{};
    inBlob.pbData = cipher.data();
    inBlob.cbData = static_cast<DWORD>(cipher.size());

    DATA_BLOB entropyBlob{};
    entropyBlob.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(kEntropyBytes));
    entropyBlob.cbData = static_cast<DWORD>(sizeof(kEntropyBytes) - 1);

    DATA_BLOB plainBlob{};
    if (!CryptUnprotectData(&inBlob, nullptr, &entropyBlob, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN,
                            &plainBlob)) {
        return false;
    }
    outPlain.assign(reinterpret_cast<const char*>(plainBlob.pbData), plainBlob.cbData);
    SecureZeroMemory(plainBlob.pbData, plainBlob.cbData);
    LocalFree(plainBlob.pbData);
    return true;
#else
    return false;
#endif
}

std::string md5Hex(std::string_view input) {
#ifdef _WIN32
    return bcryptHashHex(BCRYPT_MD5_ALGORITHM, input);
#else
    gchar* hex = g_compute_checksum_for_data(G_CHECKSUM_MD5, reinterpret_cast<const guchar*>(input.data()),
                                             input.size());
    std::string out = hex ? hex : "";
    g_free(hex);
    return out;
#endif
}

std::string sha256Hex(std::string_view input) {
#ifdef _WIN32
    return bcryptHashHex(BCRYPT_SHA256_ALGORITHM, input);
#else
    gchar* hex = g_compute_checksum_for_data(G_CHECKSUM_SHA256, reinterpret_cast<const guchar*>(input.data()),
                                             input.size());
    std::string out = hex ? hex : "";
    g_free(hex);
    return out;
#endif
}

}  // namespace TranslateCrypto
