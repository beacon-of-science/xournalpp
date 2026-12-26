#include "Win32DpapiSecret.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <sstream>

#include <glib.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "util/PathUtil.h"
#endif

namespace TranslateCrypto {

namespace {
constexpr std::string_view kDpapiPrefix = "dpapi:v1:";
constexpr std::string_view kLocalKeyPrefix = "local:v1:";
constexpr const char kEntropyBytes[] = "XournalppStudio.TranslateSecret.v1";

#ifndef _WIN32
constexpr size_t kLocalKeySize = 32;
constexpr size_t kLocalNonceSize = 16;
constexpr std::array<uint8_t, 8> kLocalKeyMagic = {'X', 'O', 'P', 'P', 'K', 'E', 'Y', '1'};

void fillRandomBytes(uint8_t* dst, size_t len) {
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd >= 0) {
        size_t got = 0;
        while (got < len) {
            const ssize_t n = read(fd, dst + got, len - got);
            if (n <= 0) {
                break;
            }
            got += static_cast<size_t>(n);
        }
        close(fd);
        if (got == len) {
            return;
        }
    }
    for (size_t i = 0; i < len; ++i) {
        dst[i] = static_cast<uint8_t>(g_random_int() & 0xFFU);
    }
}

bool loadOrCreateLocalKey(std::array<uint8_t, kLocalKeySize>& outKey) {
    static std::mutex keyMu;
    std::lock_guard<std::mutex> lk(keyMu);

    const fs::path keyPath = Util::getConfigFile(".translate_secret.key");
    const auto u8 = keyPath.u8string();
    const std::string pathStr(reinterpret_cast<const char*>(u8.data()), u8.size());

    auto readExisting = [&]() -> bool {
        int fd = open(pathStr.c_str(), O_RDONLY);
        if (fd < 0) {
            return false;
        }
        std::array<uint8_t, kLocalKeyMagic.size() + kLocalKeySize> buf{};
        size_t got = 0;
        while (got < buf.size()) {
            const ssize_t n = read(fd, buf.data() + got, buf.size() - got);
            if (n <= 0) {
                break;
            }
            got += static_cast<size_t>(n);
        }
        close(fd);
        // Preferred format: 8-byte magic header + 32-byte key.
        if (got == buf.size() && std::equal(kLocalKeyMagic.begin(), kLocalKeyMagic.end(), buf.begin())) {
            std::copy_n(buf.begin() + static_cast<std::ptrdiff_t>(kLocalKeyMagic.size()), kLocalKeySize, outKey.begin());
            return true;
        }
        // Backward compatibility with headerless legacy 32-byte key files.
        if (got == kLocalKeySize) {
            std::copy_n(buf.begin(), kLocalKeySize, outKey.begin());
            return true;
        }
        return false;
    };

    if (readExisting()) {
        return true;
    }

    const fs::path parent = keyPath.parent_path();
    if (!parent.empty()) {
        std::error_code ec;
        fs::create_directories(parent, ec);
    }

    fillRandomBytes(outKey.data(), outKey.size());
    std::array<uint8_t, kLocalKeyMagic.size() + kLocalKeySize> fileBuf{};
    std::copy(kLocalKeyMagic.begin(), kLocalKeyMagic.end(), fileBuf.begin());
    std::copy(outKey.begin(), outKey.end(), fileBuf.begin() + static_cast<std::ptrdiff_t>(kLocalKeyMagic.size()));

    const std::string tmpPath = pathStr + ".tmp." + std::to_string(static_cast<long long>(getpid()));
    int fd = open(tmpPath.c_str(), O_WRONLY | O_CREAT | O_EXCL, S_IRUSR | S_IWUSR);
    if (fd < 0) {
        unlink(tmpPath.c_str());
        fd = open(tmpPath.c_str(), O_WRONLY | O_CREAT | O_EXCL, S_IRUSR | S_IWUSR);
    }
    if (fd < 0) {
        return readExisting();
    }
    fchmod(fd, S_IRUSR | S_IWUSR);
    size_t written = 0;
    bool ok = true;
    while (written < fileBuf.size()) {
        const ssize_t n = write(fd, fileBuf.data() + written, fileBuf.size() - written);
        if (n <= 0) {
            ok = false;
            break;
        }
        written += static_cast<size_t>(n);
    }
    if (ok) {
        fsync(fd);
    }
    close(fd);
    volatile uint8_t* fbp = fileBuf.data();
    for (size_t i = 0; i < fileBuf.size(); ++i) {
        fbp[i] = 0;
    }
    if (!ok || written != fileBuf.size()) {
        unlink(tmpPath.c_str());
        return false;
    }
    if (rename(tmpPath.c_str(), pathStr.c_str()) != 0) {
        unlink(tmpPath.c_str());
        return readExisting();
    }
    return true;
}

void xorKeystream(const std::array<uint8_t, kLocalKeySize>& key,
                  const uint8_t* nonce,
                  const uint8_t* in,
                  uint8_t* out,
                  size_t len) {
    uint32_t blockIdx = 0;
    size_t offset = 0;
    uint8_t blockDigest[32]{};
    while (offset < len) {
        GChecksum* cs = g_checksum_new(G_CHECKSUM_SHA256);
        g_checksum_update(cs, reinterpret_cast<const guchar*>(key.data()), key.size());
        g_checksum_update(cs, reinterpret_cast<const guchar*>(nonce), kLocalNonceSize);
        const uint8_t be[4] = {
                static_cast<uint8_t>((blockIdx >> 24U) & 0xFFU),
                static_cast<uint8_t>((blockIdx >> 16U) & 0xFFU),
                static_cast<uint8_t>((blockIdx >> 8U) & 0xFFU),
                static_cast<uint8_t>(blockIdx & 0xFFU),
        };
        g_checksum_update(cs, be, sizeof(be));
        gsize digestLen = sizeof(blockDigest);
        g_checksum_get_digest(cs, blockDigest, &digestLen);
        g_checksum_free(cs);

        const size_t chunk = std::min<size_t>(sizeof(blockDigest), len - offset);
        for (size_t i = 0; i < chunk; ++i) {
            out[offset + i] = static_cast<uint8_t>(in[offset + i] ^ blockDigest[i]);
        }
        offset += chunk;
        ++blockIdx;
    }
    volatile uint8_t* vp = blockDigest;
    for (size_t i = 0; i < sizeof(blockDigest); ++i) {
        vp[i] = 0;
    }
}
#endif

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
    std::array<uint8_t, kLocalKeySize> key{};
    if (!loadOrCreateLocalKey(key)) {
        return {};
    }
    std::vector<uint8_t> payload(kLocalNonceSize + plain.size(), 0);
    fillRandomBytes(payload.data(), kLocalNonceSize);
    xorKeystream(key, payload.data(), reinterpret_cast<const uint8_t*>(plain.data()), payload.data() + kLocalNonceSize,
                 plain.size());
    volatile uint8_t* kp = key.data();
    for (size_t i = 0; i < key.size(); ++i) {
        kp[i] = 0;
    }
    return std::string(kLocalKeyPrefix) + base64Encode(payload.data(), payload.size());
#endif
}

bool decryptSecret(std::string_view stored, std::string& outPlain) {
    secureZero(outPlain);
    if (stored.empty()) {
        return true;
    }
    if (stored.substr(0, kDpapiPrefix.size()) != kDpapiPrefix &&
        stored.substr(0, kLocalKeyPrefix.size()) != kLocalKeyPrefix) {
        // Legacy unencrypted value (caller may transparently upgrade on save)
        outPlain.assign(stored);
        return true;
    }
#ifdef _WIN32
    if (stored.substr(0, kDpapiPrefix.size()) != kDpapiPrefix) {
        return false;
    }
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
    if (stored.substr(0, kLocalKeyPrefix.size()) != kLocalKeyPrefix) {
        return false;
    }
    std::vector<uint8_t> payload;
    if (!base64Decode(stored.substr(kLocalKeyPrefix.size()), payload) || payload.size() < kLocalNonceSize) {
        return false;
    }
    std::array<uint8_t, kLocalKeySize> key{};
    if (!loadOrCreateLocalKey(key)) {
        return false;
    }
    const size_t plainLen = payload.size() - kLocalNonceSize;
    outPlain.resize(plainLen);
    if (plainLen > 0) {
        xorKeystream(key, payload.data(), payload.data() + kLocalNonceSize,
                     reinterpret_cast<uint8_t*>(outPlain.data()), plainLen);
    }
    volatile uint8_t* kp = key.data();
    for (size_t i = 0; i < key.size(); ++i) {
        kp[i] = 0;
    }
    return true;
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
