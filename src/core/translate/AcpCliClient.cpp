#include "AcpCliClient.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <climits>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <glib.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#ifndef PIPE_REJECT_REMOTE_CLIENTS
#define PIPE_REJECT_REMOTE_CLIENTS 0x00000008
#endif
#ifndef FILE_FLAG_FIRST_PIPE_INSTANCE
#define FILE_FLAG_FIRST_PIPE_INSTANCE 0x00080000
#endif
#else
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace AcademicTranslate {

namespace {

// ============================================================================
// Strict RFC 8259 JSON DOM Parser & Serializer
// ============================================================================

enum class JsonType {
    Null,
    Bool,
    Number,
    String,
    Array,
    Object,
};

struct JsonValue {
    JsonType type = JsonType::Null;
    bool boolVal = false;
    std::string strVal;  // Decoded string value or raw Number token
    std::vector<JsonValue> arrVal;
    std::vector<std::pair<std::string, JsonValue>> objVal;

    bool isNull() const { return type == JsonType::Null; }
    bool isObject() const { return type == JsonType::Object; }
    bool isArray() const { return type == JsonType::Array; }
    bool isString() const { return type == JsonType::String; }
    bool isNumber() const { return type == JsonType::Number; }

    bool hasKey(const char* key) const {
        if (type != JsonType::Object || key == nullptr) {
            return false;
        }
        for (const auto& kv: objVal) {
            if (kv.first == key) {
                return true;
            }
        }
        return false;
    }

    const JsonValue& operator[](const char* key) const {
        static const JsonValue kNull{};
        if (type != JsonType::Object || key == nullptr) {
            return kNull;
        }
        for (const auto& kv: objVal) {
            if (kv.first == key) {
                return kv.second;
            }
        }
        return kNull;
    }

    std::string asString(const std::string& fallback = {}) const {
        if (type == JsonType::String) {
            return strVal;
        }
        return fallback;
    }

    bool asBool(bool fallback = false) const {
        if (type == JsonType::Bool) {
            return boolVal;
        }
        return fallback;
    }

    bool asStrictInt64(int64_t& outVal) const {
        if (type != JsonType::Number || strVal.empty()) {
            return false;
        }
        for (char c: strVal) {
            if (c == '.' || c == 'e' || c == 'E') {
                return false;
            }
        }
        errno = 0;
        char* endPtr = nullptr;
        const long long v = std::strtoll(strVal.c_str(), &endPtr, 10);
        if (errno == ERANGE || endPtr != strVal.c_str() + strVal.size()) {
            return false;
        }
        outVal = static_cast<int64_t>(v);
        return true;
    }
};

bool matchesStrictRpcInt(const JsonValue& val, int64_t expected) {
    int64_t parsed = 0;
    return val.asStrictInt64(parsed) && parsed == expected;
}

std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (char ch: s) {
        const auto c = static_cast<unsigned char>(ch);
        switch (c) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\b':
                out += "\\b";
                break;
            case '\f':
                out += "\\f";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (c < 0x20U) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(c));
                    out += buf;
                } else {
                    out.push_back(ch);
                }
                break;
        }
    }
    return out;
}

std::string serializeJsonId(const JsonValue& idVal) {
    if (idVal.type == JsonType::Number && !idVal.strVal.empty()) {
        return idVal.strVal;
    }
    if (idVal.type == JsonType::String) {
        return "\"" + jsonEscape(idVal.strVal) + "\"";
    }
    return "null";
}

void appendUtf8Codepoint(std::string& out, uint32_t cp) {
    if (cp <= 0x7FU) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFU) {
        out.push_back(static_cast<char>(0xC0U | (cp >> 6U)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    } else if (cp <= 0xFFFFU) {
        out.push_back(static_cast<char>(0xE0U | (cp >> 12U)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    } else if (cp <= 0x10FFFFU) {
        out.push_back(static_cast<char>(0xF0U | (cp >> 18U)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 12U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    }
}

class JsonParser {
public:
    explicit JsonParser(const std::string& src): s_(src) {}

    bool parseRoot(JsonValue& out) {
        skipWs();
        if (!parseValue(out, 0)) {
            return false;
        }
        skipWs();
        return pos_ == s_.size();
    }

private:
    static constexpr int kMaxDepth = 64;
    const std::string& s_;
    size_t pos_ = 0;

    void skipWs() {
        while (pos_ < s_.size()) {
            const char c = s_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    bool parseHex4(uint32_t& outVal) {
        if (pos_ + 4 > s_.size()) {
            return false;
        }
        uint32_t v = 0;
        for (size_t i = 0; i < 4; ++i) {
            const char c = s_[pos_ + i];
            v <<= 4U;
            if (c >= '0' && c <= '9') {
                v |= static_cast<uint32_t>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                v |= static_cast<uint32_t>(10 + (c - 'a'));
            } else if (c >= 'A' && c <= 'F') {
                v |= static_cast<uint32_t>(10 + (c - 'A'));
            } else {
                return false;
            }
        }
        pos_ += 4;
        outVal = v;
        return true;
    }

    bool parseStringRaw(std::string& out) {
        out.clear();
        if (pos_ >= s_.size() || s_[pos_] != '"') {
            return false;
        }
        ++pos_;
        while (pos_ < s_.size()) {
            const char c = s_[pos_++];
            if (c == '"') {
                return true;
            }
            if (static_cast<unsigned char>(c) < 0x20U) {
                return false;
            }
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (pos_ >= s_.size()) {
                return false;
            }
            const char esc = s_[pos_++];
            switch (esc) {
                case '"':
                    out.push_back('"');
                    break;
                case '\\':
                    out.push_back('\\');
                    break;
                case '/':
                    out.push_back('/');
                    break;
                case 'b':
                    out.push_back('\b');
                    break;
                case 'f':
                    out.push_back('\f');
                    break;
                case 'n':
                    out.push_back('\n');
                    break;
                case 'r':
                    out.push_back('\r');
                    break;
                case 't':
                    out.push_back('\t');
                    break;
                case 'u': {
                    uint32_t u1 = 0;
                    if (!parseHex4(u1)) {
                        return false;
                    }
                    if (u1 >= 0xD800U && u1 <= 0xDBFFU) {
                        if (pos_ + 2 <= s_.size() && s_[pos_] == '\\' && s_[pos_ + 1] == 'u') {
                            const size_t saved = pos_;
                            pos_ += 2;
                            uint32_t u2 = 0;
                            if (parseHex4(u2) && u2 >= 0xDC00U && u2 <= 0xDFFFU) {
                                const uint32_t cp = 0x10000U + ((u1 - 0xD800U) << 10U) + (u2 - 0xDC00U);
                                appendUtf8Codepoint(out, cp);
                            } else {
                                pos_ = saved;
                                appendUtf8Codepoint(out, 0xFFFDU);
                            }
                        } else {
                            appendUtf8Codepoint(out, 0xFFFDU);
                        }
                    } else if (u1 >= 0xDC00U && u1 <= 0xDFFFU) {
                        appendUtf8Codepoint(out, 0xFFFDU);
                    } else {
                        appendUtf8Codepoint(out, u1);
                    }
                    break;
                }
                default:
                    return false;
            }
        }
        return false;
    }

    bool parseNumber(JsonValue& out) {
        const size_t start = pos_;
        if (pos_ < s_.size() && s_[pos_] == '-') {
            ++pos_;
        }
        if (pos_ >= s_.size()) {
            return false;
        }
        if (s_[pos_] == '0') {
            ++pos_;
        } else if (s_[pos_] >= '1' && s_[pos_] <= '9') {
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') {
                ++pos_;
            }
        } else {
            return false;
        }
        if (pos_ < s_.size() && s_[pos_] == '.') {
            ++pos_;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') {
                return false;
            }
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') {
                ++pos_;
            }
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) {
                ++pos_;
            }
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') {
                return false;
            }
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') {
                ++pos_;
            }
        }
        out.type = JsonType::Number;
        out.strVal = s_.substr(start, pos_ - start);
        return true;
    }

    bool parseValue(JsonValue& out, int depth) {
        if (depth > kMaxDepth || pos_ >= s_.size()) {
            return false;
        }
        const char c = s_[pos_];
        if (c == '"') {
            out.type = JsonType::String;
            return parseStringRaw(out.strVal);
        }
        if (c == '{') {
            ++pos_;
            out.type = JsonType::Object;
            out.objVal.clear();
            skipWs();
            if (pos_ < s_.size() && s_[pos_] == '}') {
                ++pos_;
                return true;
            }
            while (pos_ < s_.size()) {
                skipWs();
                std::string key;
                if (!parseStringRaw(key)) {
                    return false;
                }
                skipWs();
                if (pos_ >= s_.size() || s_[pos_] != ':') {
                    return false;
                }
                ++pos_;
                skipWs();
                JsonValue val;
                if (!parseValue(val, depth + 1)) {
                    return false;
                }
                out.objVal.emplace_back(std::move(key), std::move(val));
                skipWs();
                if (pos_ >= s_.size()) {
                    return false;
                }
                if (s_[pos_] == '}') {
                    ++pos_;
                    return true;
                }
                if (s_[pos_] != ',') {
                    return false;
                }
                ++pos_;
            }
            return false;
        }
        if (c == '[') {
            ++pos_;
            out.type = JsonType::Array;
            out.arrVal.clear();
            skipWs();
            if (pos_ < s_.size() && s_[pos_] == ']') {
                ++pos_;
                return true;
            }
            while (pos_ < s_.size()) {
                skipWs();
                JsonValue elem;
                if (!parseValue(elem, depth + 1)) {
                    return false;
                }
                out.arrVal.push_back(std::move(elem));
                skipWs();
                if (pos_ >= s_.size()) {
                    return false;
                }
                if (s_[pos_] == ']') {
                    ++pos_;
                    return true;
                }
                if (s_[pos_] != ',') {
                    return false;
                }
                ++pos_;
            }
            return false;
        }
        if (c == 't') {
            if (s_.compare(pos_, 4, "true") == 0) {
                pos_ += 4;
                out.type = JsonType::Bool;
                out.boolVal = true;
                return true;
            }
            return false;
        }
        if (c == 'f') {
            if (s_.compare(pos_, 5, "false") == 0) {
                pos_ += 5;
                out.type = JsonType::Bool;
                out.boolVal = false;
                return true;
            }
            return false;
        }
        if (c == 'n') {
            if (s_.compare(pos_, 4, "null") == 0) {
                pos_ += 4;
                out.type = JsonType::Null;
                return true;
            }
            return false;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            return parseNumber(out);
        }
        return false;
    }
};

bool parseJsonLine(const std::string& line, JsonValue& out) {
    if (line.empty() || line.size() > static_cast<size_t>(G_MAXSSIZE)) {
        return false;
    }
    if (!g_utf8_validate(line.data(), static_cast<gssize>(line.size()), nullptr)) {
        return false;
    }
    JsonParser parser(line);
    return parser.parseRoot(out);
}

// ============================================================================
// String, Unicode Path & Platform Helpers
// ============================================================================

std::string trimCopy(const std::string& s) {
    size_t b = 0;
    while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) {
        ++b;
    }
    size_t e = s.size();
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) {
        --e;
    }
    return s.substr(b, e - b);
}

std::string toLowerAscii(const std::string& s) {
    std::string out = s;
    for (char& ch: out) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return out;
}

bool startsWithHttpUrl(const std::string& raw) {
    const std::string t = toLowerAscii(trimCopy(raw));
    return t.rfind("http://", 0) == 0 || t.rfind("https://", 0) == 0;
}

bool containsCi(const std::string& haystackLower, const char* needleLower) {
    return haystackLower.find(needleLower) != std::string::npos;
}

#ifdef _WIN32

std::wstring utf8ToWide(const std::string& s) {
    if (s.empty() || s.size() > static_cast<size_t>(INT_MAX)) {
        return {};
    }
    const int srcLen = static_cast<int>(s.size());
    const int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), srcLen, nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), srcLen, out.data(), needed);
    return out;
}

std::string wideToUtf8(const std::wstring& w) {
    if (w.empty() || w.size() > static_cast<size_t>(INT_MAX)) {
        return {};
    }
    const int srcLen = static_cast<int>(w.size());
    const int needed = WideCharToMultiByte(CP_UTF8, 0, w.data(), srcLen, nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), srcLen, out.data(), needed, nullptr, nullptr);
    return out;
}

std::filesystem::path makeFsPath(const std::string& utf8) {
    return std::filesystem::path(utf8ToWide(utf8));
}

std::string fsPathToUtf8(const std::filesystem::path& p) {
    return wideToUtf8(p.wstring());
}

bool fileExistsUtf8(const std::string& utf8Path) {
    const std::wstring w = utf8ToWide(utf8Path);
    if (w.empty()) {
        return false;
    }
    const DWORD attr = GetFileAttributesW(w.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

std::wstring buildWin32CommandLine(const std::vector<std::string>& argv) {
    std::wstring cmd;
    for (size_t idx = 0; idx < argv.size(); ++idx) {
        if (idx > 0) {
            cmd.push_back(L' ');
        }
        const std::wstring arg = utf8ToWide(argv[idx]);
        bool needQuotes = arg.empty();
        for (wchar_t ch: arg) {
            if (ch == L' ' || ch == L'\t' || ch == L'\n' || ch == L'\v' || ch == L'"') {
                needQuotes = true;
                break;
            }
        }
        if (!needQuotes) {
            cmd += arg;
            continue;
        }
        cmd.push_back(L'"');
        size_t backslashes = 0;
        for (wchar_t ch: arg) {
            if (ch == L'\\') {
                ++backslashes;
            } else if (ch == L'"') {
                cmd.append(backslashes * 2 + 1, L'\\');
                cmd.push_back(L'"');
                backslashes = 0;
            } else {
                cmd.append(backslashes, L'\\');
                backslashes = 0;
                cmd.push_back(ch);
            }
        }
        cmd.append(backslashes * 2, L'\\');
        cmd.push_back(L'"');
    }
    return cmd;
}

// Protect single Windows path backslashes from being eaten as POSIX escapes by g_shell_parse_argv.
std::string prepareWinCmdForShellParse(const std::string& src) {
    std::string out;
    out.reserve(src.size() + 16);
    size_t i = 0;
    while (i < src.size()) {
        if (src[i] != '\\') {
            out.push_back(src[i]);
            ++i;
            continue;
        }
        size_t j = i;
        while (j < src.size() && src[j] == '\\') {
            ++j;
        }
        const size_t count = j - i;
        const bool followedByQuote = (j < src.size() && src[j] == '"');
        if (!followedByQuote && count == 1) {
            out += "\\\\";
        } else {
            out.append(count, '\\');
        }
        i = j;
    }
    return out;
}

// Creates a pair of pipe handles where the parent end uses FILE_FLAG_OVERLAPPED (non-inheritable)
// and the child end is synchronous & inheritable. Eliminates blocking ReadFile/WriteFile deadlocks.
bool createWin32OverlappedPipe(HANDLE& outReadHandle, HANDLE& outWriteHandle, bool parentReads) {
    outReadHandle = nullptr;
    outWriteHandle = nullptr;

    static std::atomic<uint64_t> sPipeSeq{0};
    const uint64_t seq = sPipeSeq.fetch_add(1) + 1U;
    const std::wstring pipeName = L"\\\\.\\pipe\\xopp_acp_" + std::to_wstring(GetCurrentProcessId()) + L"_" +
                                  std::to_wstring(GetTickCount64()) + L"_" + std::to_wstring(seq);

    const DWORD openMode = (parentReads ? PIPE_ACCESS_INBOUND : PIPE_ACCESS_OUTBOUND) | FILE_FLAG_OVERLAPPED |
                           FILE_FLAG_FIRST_PIPE_INSTANCE;
    const DWORD pipeMode = PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS;

    HANDLE hParent = CreateNamedPipeW(pipeName.c_str(), openMode, pipeMode, 1, 65536, 65536, 0, nullptr);
    if (hParent == INVALID_HANDLE_VALUE) {
        return false;
    }
    if (!SetHandleInformation(hParent, HANDLE_FLAG_INHERIT, 0)) {
        CloseHandle(hParent);
        return false;
    }

    SECURITY_ATTRIBUTES saChild{};
    saChild.nLength = sizeof(saChild);
    saChild.lpSecurityDescriptor = nullptr;
    saChild.bInheritHandle = TRUE;

    const DWORD childAccess = parentReads ? GENERIC_WRITE : GENERIC_READ;
    HANDLE hChild =
            CreateFileW(pipeName.c_str(), childAccess, 0, &saChild, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hChild == INVALID_HANDLE_VALUE) {
        CloseHandle(hParent);
        return false;
    }

    if (parentReads) {
        outReadHandle = hParent;
        outWriteHandle = hChild;
    } else {
        outReadHandle = hChild;
        outWriteHandle = hParent;
    }
    return true;
}

bool readOverlappedChunk(HANDLE hPipe, HANDLE hIoEvent, HANDLE hStopEvent, char* buf, DWORD bufSize,
                         DWORD& outBytesRead) {
    outBytesRead = 0;
    if (hPipe == nullptr || hIoEvent == nullptr) {
        return false;
    }
    if (hStopEvent != nullptr && WaitForSingleObject(hStopEvent, 0) == WAIT_OBJECT_0) {
        return false;
    }

    ResetEvent(hIoEvent);
    OVERLAPPED ov{};
    ov.hEvent = hIoEvent;

    DWORD n = 0;
    if (!ReadFile(hPipe, buf, bufSize, &n, &ov)) {
        const DWORD err = GetLastError();
        if (err != ERROR_IO_PENDING) {
            return false;
        }
        HANDLE waits[2] = {hIoEvent, hStopEvent};
        const DWORD handleCount = (hStopEvent != nullptr) ? 2U : 1U;
        const DWORD w = WaitForMultipleObjects(handleCount, waits, FALSE, INFINITE);
        if (w != WAIT_OBJECT_0) {
            CancelIoEx(hPipe, &ov);
            DWORD ignored = 0;
            GetOverlappedResult(hPipe, &ov, &ignored, TRUE);
            return false;
        }
        if (!GetOverlappedResult(hPipe, &ov, &n, FALSE)) {
            return false;
        }
    }

    if (n == 0) {
        return false;
    }
    outBytesRead = n;
    return true;
}

bool writeOverlappedAll(HANDLE hPipe, HANDLE hStopEvent, const char* data, size_t totalLen, DWORD totalTimeoutMs) {
    if (hPipe == nullptr) {
        return false;
    }
    HANDLE hIoEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (hIoEvent == nullptr) {
        return false;
    }
    struct EventGuard {
        HANDLE h;
        ~EventGuard() {
            if (h != nullptr) {
                CloseHandle(h);
            }
        }
    } guard{hIoEvent};

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(totalTimeoutMs);
    size_t offset = 0;
    while (offset < totalLen) {
        if (hStopEvent != nullptr && WaitForSingleObject(hStopEvent, 0) == WAIT_OBJECT_0) {
            return false;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            return false;
        }
        const auto remMs = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
        const DWORD waitMs = remMs > 0 ? static_cast<DWORD>(std::min<long long>(remMs, 60000LL)) : 1U;

        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(totalLen - offset, 65536U));
        ResetEvent(hIoEvent);
        OVERLAPPED ov{};
        ov.hEvent = hIoEvent;

        DWORD written = 0;
        if (!WriteFile(hPipe, data + offset, chunk, &written, &ov)) {
            const DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) {
                return false;
            }
            HANDLE waits[2] = {hIoEvent, hStopEvent};
            const DWORD handleCount = (hStopEvent != nullptr) ? 2U : 1U;
            const DWORD w = WaitForMultipleObjects(handleCount, waits, FALSE, waitMs);
            if (w != WAIT_OBJECT_0) {
                CancelIoEx(hPipe, &ov);
                DWORD ignored = 0;
                GetOverlappedResult(hPipe, &ov, &ignored, TRUE);
                return false;
            }
            if (!GetOverlappedResult(hPipe, &ov, &written, FALSE)) {
                return false;
            }
        }
        if (written == 0) {
            return false;
        }
        offset += static_cast<size_t>(written);
    }
    return true;
}

HANDLE createKillOnCloseJobAndAssign(HANDLE hProcess) {
    HANDLE hJob = CreateJobObjectW(nullptr, nullptr);
    if (hJob == nullptr) {
        return nullptr;
    }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
    jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(hJob, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli))) {
        CloseHandle(hJob);
        return nullptr;
    }
    if (!AssignProcessToJobObject(hJob, hProcess)) {
        CloseHandle(hJob);
        return nullptr;
    }
    return hJob;
}

uint64_t currentProcessIdNumeric() {
    return static_cast<uint64_t>(GetCurrentProcessId());
}

bool isOtherProcessStillAlive(uint64_t pidVal) {
    if (pidVal == 0 || pidVal > static_cast<uint64_t>( MAXDWORD )) {
        return false;
    }
    const DWORD pid = static_cast<DWORD>(pidVal);
    HANDLE hSync = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (hSync != nullptr) {
        const DWORD w = WaitForSingleObject(hSync, 0);
        CloseHandle(hSync);
        return w == WAIT_TIMEOUT;
    }
    if (GetLastError() == ERROR_ACCESS_DENIED) {
        return true;  // Process exists under higher privilege; conservatively treat as alive.
    }
    HANDLE hLim = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (hLim != nullptr) {
        DWORD code = 0;
        const BOOL ok = GetExitCodeProcess(hLim, &code);
        CloseHandle(hLim);
        return !ok || code == STILL_ACTIVE;
    }
    return GetLastError() == ERROR_ACCESS_DENIED;
}

#else

std::filesystem::path makeFsPath(const std::string& utf8) {
    return std::filesystem::path(utf8);
}

std::string fsPathToUtf8(const std::filesystem::path& p) {
    return p.string();
}

bool fileExistsUtf8(const std::string& utf8Path) {
    if (utf8Path.empty()) {
        return false;
    }
    return g_file_test(utf8Path.c_str(), G_FILE_TEST_IS_REGULAR) == TRUE;
}

void setFdNonBlocking(int fd) {
    if (fd < 0) {
        return;
    }
    const int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
#ifdef F_SETNOSIGPIPE
    fcntl(fd, F_SETNOSIGPIPE, 1);
#endif
}

void childSetupNewProcessGroup(gpointer /*userData*/) {
    setpgid(0, 0);
}

bool tryReapPidNonBlocking(pid_t pid, int& outStatus, bool& outExited) {
    outExited = false;
    if (pid <= 0) {
        outExited = true;
        return false;
    }
    for (;;) {
        const pid_t w = waitpid(pid, &outStatus, WNOHANG);
        if (w == 0) {
            outExited = false;
            return true;
        }
        if (w == pid) {
            outExited = true;
            return true;
        }
        if (w < 0 && errno == EINTR) {
            continue;
        }
        if (w < 0 && errno == ECHILD) {
            outExited = true;
            return false;
        }
        return false;
    }
}

bool waitPidBlockingRetryIntr(pid_t pid, int& outStatus) {
    if (pid <= 0) {
        return false;
    }
    for (;;) {
        const pid_t w = waitpid(pid, &outStatus, 0);
        if (w == pid) {
            return true;
        }
        if (w < 0 && errno == EINTR) {
            continue;
        }
        return false;
    }
}

// Thread-safe write that suppresses SIGPIPE without altering process-wide signal handlers.
ssize_t writeNoSigpipe(int fd, const void* buf, size_t len) {
#ifdef F_SETNOSIGPIPE
    return write(fd, buf, len);
#else
    sigset_t blockSet;
    sigset_t oldMask;
    sigset_t prePending;
    sigemptyset(&blockSet);
    sigaddset(&blockSet, SIGPIPE);
    sigemptyset(&prePending);
    sigpending(&prePending);
    const bool alreadyPending = (sigismember(&prePending, SIGPIPE) == 1);

    const int maskRc = pthread_sigmask(SIG_BLOCK, &blockSet, &oldMask);
    const ssize_t w = write(fd, buf, len);
    const int savedErrno = errno;

    if (w < 0 && savedErrno == EPIPE && !alreadyPending) {
        struct timespec ts {};
        ts.tv_sec = 0;
        ts.tv_nsec = 0;
        while (sigtimedwait(&blockSet, nullptr, &ts) < 0 && errno == EINTR) {
        }
    }
    if (maskRc == 0) {
        pthread_sigmask(SIG_SETMASK, &oldMask, nullptr);
    }
    errno = savedErrno;
    return w;
#endif
}

bool writeNonBlockingAll(int fd, const std::atomic<bool>& stopFlag, const char* data, size_t totalLen, int timeoutMs) {
    if (fd < 0) {
        return false;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    size_t offset = 0;
    while (offset < totalLen) {
        if (stopFlag.load()) {
            return false;
        }
        const size_t chunk = std::min<size_t>(totalLen - offset, 65536U);
        const ssize_t w = writeNoSigpipe(fd, data + offset, chunk);
        if (w > 0) {
            offset += static_cast<size_t>(w);
            continue;
        }
        if (w < 0 && errno == EINTR) {
            continue;
        }
        if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                return false;
            }
            const auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
            const int sliceMs = static_cast<int>(std::min<long long>(rem, 50LL));
            struct pollfd pfd {};
            pfd.fd = fd;
            pfd.events = POLLOUT;
            const int prc = poll(&pfd, 1, sliceMs > 0 ? sliceMs : 1);
            if (prc < 0 && errno != EINTR) {
                return false;
            }
            if (prc > 0 && (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
                return false;
            }
            continue;
        }
        return false;
    }
    return true;
}

uint64_t currentProcessIdNumeric() {
    return static_cast<uint64_t>(getpid());
}

bool isOtherProcessStillAlive(uint64_t pidVal) {
    if (pidVal == 0 || pidVal > static_cast<uint64_t>(INT_MAX)) {
        return false;
    }
    const pid_t p = static_cast<pid_t>(pidVal);
    if (kill(p, 0) == 0) {
        return true;
    }
    return errno == EPERM;
}

#endif

bool writeBinaryFileSecure(const std::filesystem::path& target, const unsigned char* data, size_t len) {
#ifdef _WIN32
    const std::wstring wPath = target.wstring();
    HANDLE hFile = CreateFileW(wPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                               FILE_ATTRIBUTE_TEMPORARY, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return false;
    }
    size_t offset = 0;
    while (offset < len) {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - offset, 65536U));
        DWORD written = 0;
        if (!WriteFile(hFile, data + offset, chunk, &written, nullptr) || written == 0) {
            CloseHandle(hFile);
            return false;
        }
        offset += static_cast<size_t>(written);
    }
    CloseHandle(hFile);
    return true;
#else
    const int fd = open(target.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        return false;
    }
    size_t offset = 0;
    while (offset < len) {
        const size_t chunk = std::min<size_t>(len - offset, 65536U);
        const ssize_t w = writeNoSigpipe(fd, data + offset, chunk);
        if (w <= 0) {
            if (w < 0 && errno == EINTR) {
                continue;
            }
            close(fd);
            return false;
        }
        offset += static_cast<size_t>(w);
    }
    close(fd);
    return true;
#endif
}

struct ScopedTempFile {
    std::filesystem::path path;

    ~ScopedTempFile() {
        if (path.empty()) {
            return;
        }
        for (int attempt = 0; attempt < 3; ++attempt) {
            std::error_code ec;
            std::filesystem::remove(path, ec);
            if (!std::filesystem::exists(path, ec)) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }
};

void sweepStaleSandboxDirectories(const std::filesystem::path& baseTempDir) {
    if (baseTempDir.empty()) {
        return;
    }
    const uint64_t selfPid = currentProcessIdNumeric();
    static constexpr const char* kPrefix = "xournalpp_acp_sbx_";
    const size_t prefixLen = std::strlen(kPrefix);

    std::error_code ec;
    std::filesystem::directory_iterator it(baseTempDir, std::filesystem::directory_options::skip_permission_denied, ec);
    if (ec) {
        return;
    }
    for (const auto& entry: it) {
        std::error_code stEc;
        const std::filesystem::file_status st = entry.symlink_status(stEc);
        if (stEc || std::filesystem::is_symlink(st) || !std::filesystem::is_directory(st)) {
            continue;
        }
        const std::string nameUtf8 = fsPathToUtf8(entry.path().filename());
        if (nameUtf8.rfind(kPrefix, 0) != 0 || nameUtf8.size() <= prefixLen) {
            continue;
        }
        const std::string pidStr = nameUtf8.substr(prefixLen);
        bool allDigits = true;
        for (char c: pidStr) {
            if (c < '0' || c > '9') {
                allDigits = false;
                break;
            }
        }
        if (!allDigits) {
            continue;
        }
        errno = 0;
        char* endPtr = nullptr;
        const unsigned long long parsedPid = std::strtoull(pidStr.c_str(), &endPtr, 10);
        if (errno == ERANGE || endPtr != pidStr.c_str() + pidStr.size()) {
            continue;
        }
        const auto pidNum = static_cast<uint64_t>(parsedPid);
        if (pidNum == selfPid || isOtherProcessStillAlive(pidNum)) {
            continue;
        }
        std::error_code rmEc;
        std::filesystem::remove_all(entry.path(), rmEc);
    }
}

// ============================================================================
// Executable Discovery & Command Parsing (Zero Shell Injection)
// ============================================================================

std::string detectDoubaoNativeBinary() {
#ifdef _WIN32
    if (const wchar_t* localAppData = _wgetenv(L"LOCALAPPDATA"); localAppData != nullptr && *localAppData != L'\0') {
        std::filesystem::path candidate(localAppData);
        candidate /= L"doubao_cli";
        candidate /= L"app";
        candidate /= L"current";
        candidate /= L"doubao.exe";
        const std::string utf8 = fsPathToUtf8(candidate);
        if (fileExistsUtf8(utf8)) {
            return utf8;
        }
    }
#elif defined(__APPLE__)
    if (const char* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
        std::filesystem::path candidate(home);
        candidate /= "Library/Application Support/doubao_cli/app/current/doubao";
        const std::string utf8 = fsPathToUtf8(candidate);
        if (g_file_test(utf8.c_str(), G_FILE_TEST_IS_EXECUTABLE) == TRUE) {
            return utf8;
        }
    }
#else
    if (const char* xdg = std::getenv("XDG_DATA_HOME"); xdg != nullptr && *xdg != '\0') {
        std::filesystem::path candidate(xdg);
        candidate /= "doubao_cli/app/current/doubao";
        const std::string utf8 = fsPathToUtf8(candidate);
        if (g_file_test(utf8.c_str(), G_FILE_TEST_IS_EXECUTABLE) == TRUE) {
            return utf8;
        }
    }
    if (const char* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
        std::filesystem::path candidate(home);
        candidate /= ".local/share/doubao_cli/app/current/doubao";
        const std::string utf8 = fsPathToUtf8(candidate);
        if (g_file_test(utf8.c_str(), G_FILE_TEST_IS_EXECUTABLE) == TRUE) {
            return utf8;
        }
    }
#endif

    gchar* found = g_find_program_in_path("doubao");
    if (found != nullptr) {
        std::string res(found);
        g_free(found);
#ifdef _WIN32
        const std::string lower = toLowerAscii(res);
        if (lower.size() >= 4 && (lower.ends_with(".cmd") || lower.ends_with(".bat") || lower.ends_with(".ps1"))) {
            return {};
        }
#endif
        if (fileExistsUtf8(res)) {
            return res;
        }
    }
    return {};
}

struct ResolvedCliSpec {
    bool ok = false;
    bool isDoubao = false;
    std::string exePath;
    std::vector<std::string> serveArgv;
    std::vector<std::string> loginArgv;
    std::string errorMessage;
};

ResolvedCliSpec resolveCliCommand(const std::string& rawCustomCommand) {
    ResolvedCliSpec spec;
    const std::string trimmed = trimCopy(rawCustomCommand);

    if (trimmed.empty() || startsWithHttpUrl(trimmed)) {
        const std::string exe = detectDoubaoNativeBinary();
        if (exe.empty()) {
            spec.errorMessage =
                    "未检测到本机豆包 CLI（doubao），请先安装豆包 CLI（npm i -g @bytedance/doubao-cli）或在「CLI 路径」中填写兼容 ACP v1 的可执行程序路径。";
            return spec;
        }
        spec.ok = true;
        spec.isDoubao = true;
        spec.exePath = exe;
        spec.serveArgv = {exe, "acp", "serve", "--permission-mode", "default"};
        spec.loginArgv = {exe, "login"};
        return spec;
    }

    std::vector<std::string> parsedArgs;
    if (fileExistsUtf8(trimmed)) {
        parsedArgs.push_back(trimmed);
    } else {
        gint argc = 0;
        gchar** argv = nullptr;
        GError* gerr = nullptr;
#ifdef _WIN32
        const std::string prepared = prepareWinCmdForShellParse(trimmed);
        const gboolean parsedOk = g_shell_parse_argv(prepared.c_str(), &argc, &argv, &gerr);
#else
        const gboolean parsedOk = g_shell_parse_argv(trimmed.c_str(), &argc, &argv, &gerr);
#endif
        if (!parsedOk || argc <= 0 || argv == nullptr) {
            spec.errorMessage = "CLI 命令解析失败：";
            if (gerr != nullptr && gerr->message != nullptr) {
                spec.errorMessage += gerr->message;
            } else {
                spec.errorMessage += "请检查引号或路径格式。";
            }
            if (gerr != nullptr) {
                g_error_free(gerr);
            }
            if (argv != nullptr) {
                g_strfreev(argv);
            }
            return spec;
        }
        for (gint i = 0; i < argc; ++i) {
            if (argv[i] != nullptr) {
                parsedArgs.emplace_back(argv[i]);
            }
        }
        g_strfreev(argv);
    }

    if (parsedArgs.empty()) {
        spec.errorMessage = "CLI 命令为空。";
        return spec;
    }

    std::string prog = parsedArgs[0];
    std::string resolvedExe;
    if (fileExistsUtf8(prog)) {
        resolvedExe = prog;
    } else {
#ifdef _WIN32
        if (fileExistsUtf8(prog + ".exe")) {
            resolvedExe = prog + ".exe";
        }
#endif
        if (resolvedExe.empty()) {
            gchar* inPath = g_find_program_in_path(prog.c_str());
            if (inPath != nullptr) {
                resolvedExe = inPath;
                g_free(inPath);
            }
        }
    }

    const std::string baseFilenameLower =
            toLowerAscii(fsPathToUtf8(makeFsPath(resolvedExe.empty() ? prog : resolvedExe).filename()));
#ifdef _WIN32
    if (baseFilenameLower == "doubao.cmd" || baseFilenameLower == "doubao.bat" || baseFilenameLower == "doubao.ps1") {
        const std::string nativeDoubao = detectDoubaoNativeBinary();
        if (!nativeDoubao.empty()) {
            resolvedExe = nativeDoubao;
        }
    }
#endif

    if (resolvedExe.empty() || !fileExistsUtf8(resolvedExe)) {
        spec.errorMessage = "未找到指定的 CLI 可执行文件：" + prog;
        return spec;
    }

    parsedArgs[0] = resolvedExe;
    const std::string finalFilenameLower = toLowerAscii(fsPathToUtf8(makeFsPath(resolvedExe).filename()));
    spec.isDoubao = (finalFilenameLower == "doubao" || finalFilenameLower == "doubao.exe");

    spec.ok = true;
    spec.exePath = resolvedExe;
    spec.serveArgv = parsedArgs;

    if (spec.isDoubao) {
        bool hasAcpArg = false;
        for (size_t i = 1; i < spec.serveArgv.size(); ++i) {
            const std::string a = toLowerAscii(spec.serveArgv[i]);
            if (a == "acp" || a == "--acp") {
                hasAcpArg = true;
                break;
            }
        }
        if (!hasAcpArg) {
            spec.serveArgv.emplace_back("acp");
            spec.serveArgv.emplace_back("serve");
            spec.serveArgv.emplace_back("--permission-mode");
            spec.serveArgv.emplace_back("default");
        }
        spec.loginArgv = {resolvedExe, "login"};
    } else {
        spec.loginArgv = parsedArgs;
        spec.loginArgv.emplace_back("login");
    }

    return spec;
}

// ============================================================================
// Short One-Shot Subprocess Runner (Closed Stdin, Suspended+Job / ProcessGroup)
// ============================================================================

std::mutex& spawnHandleMutex() {
    static std::mutex mu;
    return mu;
}

struct ShortCmdResult {
    bool launched = false;
    bool timedOut = false;
    int exitCode = -1;
    std::string combinedOutput;
};

ShortCmdResult runShortProcessClosedStdin(const std::vector<std::string>& argv, int timeoutMs) {
    ShortCmdResult res;
    if (argv.empty()) {
        return res;
    }

#ifdef _WIN32
    HANDLE hStdinRead = nullptr;
    HANDLE hStdinWrite = nullptr;
    HANDLE hOutRead = nullptr;
    HANDLE hOutWrite = nullptr;
    HANDLE hErrRead = nullptr;
    HANDLE hErrWrite = nullptr;
    HANDLE hStopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (hStopEvent == nullptr) {
        return res;
    }

    PROCESS_INFORMATION pi{};
    {
        std::lock_guard<std::mutex> spawnLock(spawnHandleMutex());

        if (!createWin32OverlappedPipe(hStdinRead, hStdinWrite, false)) {
            CloseHandle(hStopEvent);
            return res;
        }
        if (!createWin32OverlappedPipe(hOutRead, hOutWrite, true)) {
            CloseHandle(hStdinRead);
            CloseHandle(hStdinWrite);
            CloseHandle(hStopEvent);
            return res;
        }
        if (!createWin32OverlappedPipe(hErrRead, hErrWrite, true)) {
            CloseHandle(hStdinRead);
            CloseHandle(hStdinWrite);
            CloseHandle(hOutRead);
            CloseHandle(hOutWrite);
            CloseHandle(hStopEvent);
            return res;
        }

        // Close parent's stdin write end immediately so child sees instant EOF.
        CloseHandle(hStdinWrite);
        hStdinWrite = nullptr;

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = hStdinRead;
        si.hStdOutput = hOutWrite;
        si.hStdError = hErrWrite;

        const std::wstring wExe = utf8ToWide(argv[0]);
        std::wstring cmdLine = buildWin32CommandLine(argv);

        const BOOL ok = CreateProcessW(wExe.c_str(), cmdLine.data(), nullptr, nullptr, TRUE,
                                       CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &si, &pi);
        const DWORD createErr = ok ? 0U : GetLastError();
        (void)createErr;

        CloseHandle(hStdinRead);
        CloseHandle(hOutWrite);
        CloseHandle(hErrWrite);

        if (!ok) {
            CloseHandle(hOutRead);
            CloseHandle(hErrRead);
            CloseHandle(hStopEvent);
            return res;
        }
    }

    HANDLE hJob = createKillOnCloseJobAndAssign(pi.hProcess);
    if (hJob == nullptr || ResumeThread(pi.hThread) == static_cast<DWORD>(-1)) {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 1000U);
        if (hJob != nullptr) {
            CloseHandle(hJob);
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        CloseHandle(hOutRead);
        CloseHandle(hErrRead);
        CloseHandle(hStopEvent);
        return res;
    }

    res.launched = true;
    std::string stdoutText;
    std::string stderrText;

    std::thread outReader([hOutRead, hStopEvent, &stdoutText]() {
        HANDLE hIoEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (hIoEvent == nullptr) {
            return;
        }
        char buf[4096];
        DWORD n = 0;
        while (readOverlappedChunk(hOutRead, hIoEvent, hStopEvent, buf, sizeof(buf), n)) {
            if (stdoutText.size() < 65536U) {
                stdoutText.append(buf, static_cast<size_t>(n));
            }
        }
        CloseHandle(hIoEvent);
    });

    std::thread errReader([hErrRead, hStopEvent, &stderrText]() {
        HANDLE hIoEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (hIoEvent == nullptr) {
            return;
        }
        char buf[4096];
        DWORD n = 0;
        while (readOverlappedChunk(hErrRead, hIoEvent, hStopEvent, buf, sizeof(buf), n)) {
            if (stderrText.size() < 65536U) {
                stderrText.append(buf, static_cast<size_t>(n));
            }
        }
        CloseHandle(hIoEvent);
    });

    const DWORD waitMs = timeoutMs > 0 ? static_cast<DWORD>(timeoutMs) : 12000U;
    const DWORD waitRc = WaitForSingleObject(pi.hProcess, waitMs);
    if (waitRc == WAIT_TIMEOUT) {
        res.timedOut = true;
        TerminateProcess(pi.hProcess, 1);
    } else {
        DWORD code = 0;
        if (GetExitCodeProcess(pi.hProcess, &code)) {
            res.exitCode = static_cast<int>(code);
        }
        // Give reader threads a brief moment to drain final buffered bytes before closing the job & cancelling IO.
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }

    // Kill any lingering grandchild holding pipe handles, wake Overlapped readers, then join with zero deadlock risk.
    CloseHandle(hJob);
    hJob = nullptr;
    WaitForSingleObject(pi.hProcess, 2000U);
    SetEvent(hStopEvent);

    if (outReader.joinable()) {
        outReader.join();
    }
    if (errReader.joinable()) {
        errReader.join();
    }

    CloseHandle(hOutRead);
    CloseHandle(hErrRead);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(hStopEvent);

    res.combinedOutput = stdoutText;
    if (!stderrText.empty()) {
        if (!res.combinedOutput.empty()) {
            res.combinedOutput.push_back('\n');
        }
        res.combinedOutput += stderrText;
    }
    return res;
#else
    std::vector<gchar*> cArgv;
    cArgv.reserve(argv.size() + 1);
    for (const auto& s: argv) {
        cArgv.push_back(const_cast<gchar*>(s.c_str()));
    }
    cArgv.push_back(nullptr);

    GPid childPid = 0;
    gint stdinFd = -1;
    gint stdoutFd = -1;
    gint stderrFd = -1;
    GError* gerr = nullptr;

    {
        std::lock_guard<std::mutex> spawnLock(spawnHandleMutex());
        if (!g_spawn_async_with_pipes(nullptr, cArgv.data(), nullptr, G_SPAWN_DO_NOT_REAP_CHILD,
                                      childSetupNewProcessGroup, nullptr, &childPid, &stdinFd, &stdoutFd, &stderrFd,
                                      &gerr)) {
            if (gerr != nullptr) {
                g_error_free(gerr);
            }
            return res;
        }
    }

    res.launched = true;
    if (stdinFd >= 0) {
        close(stdinFd);
    }
    setFdNonBlocking(stdoutFd);
    setFdNonBlocking(stderrFd);

    std::atomic<bool> stopReaders{false};
    std::string stdoutText;
    std::string stderrText;

    auto drainNonBlockingFd = [&stopReaders](int fd, std::string& target) {
        char buf[4096];
        while (!stopReaders.load()) {
            const ssize_t n = read(fd, buf, sizeof(buf));
            if (n > 0) {
                if (target.size() < 65536U) {
                    target.append(buf, static_cast<size_t>(n));
                }
                continue;
            }
            if (n == 0) {
                break;
            }
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                struct pollfd pfd {};
                pfd.fd = fd;
                pfd.events = POLLIN;
                const int prc = poll(&pfd, 1, 50);
                if (prc < 0 && errno != EINTR) {
                    break;
                }
                continue;
            }
            break;
        }
    };

    std::thread outReader([stdoutFd, &stdoutText, &drainNonBlockingFd]() {
        drainNonBlockingFd(stdoutFd, stdoutText);
        close(stdoutFd);
    });

    std::thread errReader([stderrFd, &stderrText, &drainNonBlockingFd]() {
        drainNonBlockingFd(stderrFd, stderrText);
        close(stderrFd);
    });

    const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs > 0 ? timeoutMs : 12000);
    int status = 0;
    bool exited = false;
    while (std::chrono::steady_clock::now() < deadline) {
        if (!tryReapPidNonBlocking(childPid, status, exited) || exited) {
            exited = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    if (!exited) {
        res.timedOut = true;
        kill(-childPid, SIGKILL);
        kill(childPid, SIGKILL);
        waitPidBlockingRetryIntr(childPid, status);
    } else {
        if (WIFEXITED(status)) {
            res.exitCode = WEXITSTATUS(status);
        }
        kill(-childPid, SIGKILL);
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }

    stopReaders.store(true);
    g_spawn_close_pid(childPid);

    if (outReader.joinable()) {
        outReader.join();
    }
    if (errReader.joinable()) {
        errReader.join();
    }

    res.combinedOutput = stdoutText;
    if (!stderrText.empty()) {
        if (!res.combinedOutput.empty()) {
            res.combinedOutput.push_back('\n');
        }
        res.combinedOutput += stderrText;
    }
    return res;
#endif
}

std::string firstNonEmptyLine(const std::string& text) {
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) {
            nl = text.size();
        }
        std::string line = trimCopy(text.substr(pos, nl - pos));
        if (!line.empty()) {
            return line;
        }
        pos = nl + 1;
    }
    return {};
}

bool textIndicatesLoginRequired(const std::string& text) {
    const std::string low = toLowerAscii(text);
    return containsCi(low, "login_required") || containsCi(low, "not logged in") || containsCi(low, "please login") ||
           containsCi(low, "doubao login") || low.find("未登录") != std::string::npos ||
           low.find("请先登录") != std::string::npos;
}

// ============================================================================
// Dynamic 3-Tier Routing, Effort Alignment & Sandbox Path Inspection
// ============================================================================

struct EffortOptionConfig {
    bool present = false;
    std::string currentValue;
    std::vector<std::string> allowedValues;
};

struct SessionMetadata {
    std::string sessionId;
    std::string currentModelId;
    std::vector<AcpModelInfo> models;
    EffortOptionConfig effortCfg;
};

void parseConfigOptionsInto(const JsonValue& cfgArr, std::string& ioCurrentModelId,
                            std::vector<AcpModelInfo>& ioModels, EffortOptionConfig& ioEffort) {
    if (!cfgArr.isArray()) {
        return;
    }
    // Always reset effort options before scanning fresh configOptions so stale effort lists never leak across models.
    ioEffort = EffortOptionConfig{};

    for (const auto& item: cfgArr.arrVal) {
        if (!item.isObject()) {
            continue;
        }
        const std::string optId = item["id"].asString();
        if (optId == "model") {
            const std::string cur = item["currentValue"].asString();
            if (!cur.empty()) {
                ioCurrentModelId = cur;
            }
            if (ioModels.empty() && item["options"].isArray()) {
                for (const auto& mOpt: item["options"].arrVal) {
                    if (!mOpt.isObject()) {
                        continue;
                    }
                    AcpModelInfo mi;
                    mi.id = mOpt["value"].asString();
                    if (mi.id.empty()) {
                        mi.id = mOpt["id"].asString();
                    }
                    mi.name = mOpt["name"].asString(mi.id);
                    if (!mi.id.empty()) {
                        ioModels.push_back(std::move(mi));
                    }
                }
            }
        } else if (optId == "effort") {
            ioEffort.present = true;
            ioEffort.currentValue = toLowerAscii(trimCopy(item["currentValue"].asString()));
            if (item["options"].isArray()) {
                for (const auto& eOpt: item["options"].arrVal) {
                    std::string val;
                    if (eOpt.isString()) {
                        val = eOpt.asString();
                    } else if (eOpt.isObject()) {
                        val = eOpt["value"].asString();
                        if (val.empty()) {
                            val = eOpt["id"].asString();
                        }
                    }
                    val = toLowerAscii(trimCopy(val));
                    if (!val.empty()) {
                        ioEffort.allowedValues.push_back(std::move(val));
                    }
                }
            }
        }
    }

    for (auto& m: ioModels) {
        m.isDefault = (!ioCurrentModelId.empty() && m.id == ioCurrentModelId);
        if (!ioCurrentModelId.empty() && m.id == ioCurrentModelId) {
            if (ioEffort.present) {
                m.supportedEfforts = ioEffort.allowedValues;
            } else {
                m.supportedEfforts.clear();
            }
        }
    }
}

SessionMetadata parseSessionNewResult(const JsonValue& resultObj) {
    SessionMetadata meta;
    meta.sessionId = resultObj["sessionId"].asString();

    const JsonValue& modelsObj = resultObj["models"];
    if (modelsObj.isObject()) {
        meta.currentModelId = modelsObj["currentModelId"].asString();
        const JsonValue& avail = modelsObj["availableModels"];
        if (avail.isArray()) {
            for (const auto& item: avail.arrVal) {
                if (!item.isObject()) {
                    continue;
                }
                AcpModelInfo mi;
                mi.id = item["modelId"].asString();
                if (mi.id.empty()) {
                    mi.id = item["id"].asString();
                }
                if (mi.id.empty()) {
                    mi.id = item["value"].asString();
                }
                if (mi.id.empty()) {
                    continue;
                }
                mi.name = item["name"].asString(mi.id);
                if (item["supportedEfforts"].isArray()) {
                    for (const auto& ef: item["supportedEfforts"].arrVal) {
                        if (ef.isString() && !ef.strVal.empty()) {
                            mi.supportedEfforts.push_back(toLowerAscii(ef.strVal));
                        }
                    }
                }
                mi.isDefault = (!meta.currentModelId.empty() && mi.id == meta.currentModelId);
                meta.models.push_back(std::move(mi));
            }
        }
    }

    parseConfigOptionsInto(resultObj["configOptions"], meta.currentModelId, meta.models, meta.effortCfg);

    if (meta.currentModelId.empty() && !meta.models.empty()) {
        meta.currentModelId = meta.models.front().id;
        meta.models.front().isDefault = true;
    }
    return meta;
}

const AcpModelInfo* findModelById(const std::vector<AcpModelInfo>& models, const std::string& id) {
    if (id.empty()) {
        return nullptr;
    }
    for (const auto& m: models) {
        if (m.id == id) {
            return &m;
        }
    }
    return nullptr;
}

const AcpModelInfo* matchExplicitModel(const std::vector<AcpModelInfo>& models, const std::string& rawExplicit) {
    const std::string exp = trimCopy(rawExplicit);
    if (exp.empty() || models.empty()) {
        return nullptr;
    }
    for (const auto& m: models) {
        if (m.id == exp || m.name == exp) {
            return &m;
        }
    }
    const std::string expLow = toLowerAscii(exp);
    for (const auto& m: models) {
        if (toLowerAscii(m.id) == expLow || toLowerAscii(m.name) == expLow) {
            return &m;
        }
    }
    for (const auto& m: models) {
        const std::string idLow = toLowerAscii(m.id);
        const std::string nameLow = toLowerAscii(m.name);
        if (idLow.find(expLow) != std::string::npos || nameLow.find(expLow) != std::string::npos) {
            return &m;
        }
    }
    return nullptr;
}

const AcpModelInfo* routeModelForTier(const std::vector<AcpModelInfo>& models, const std::string& currentModelId,
                                      AcpRouteTier tier) {
    if (models.empty()) {
        return nullptr;
    }

    auto pickFirst = [&](const auto& pred) -> const AcpModelInfo* {
        for (const auto& m: models) {
            const std::string hay = toLowerAscii(m.id + " " + m.name);
            if (pred(hay)) {
                return &m;
            }
        }
        return nullptr;
    };

    const AcpModelInfo* hit = nullptr;
    switch (tier) {
        case AcpRouteTier::FastText:
            hit = pickFirst([](const std::string& h) { return containsCi(h, "deepseek") && containsCi(h, "flash"); });
            if (!hit) {
                hit = pickFirst([](const std::string& h) {
                    return (containsCi(h, "2.2") || containsCi(h, "2-2")) && containsCi(h, "turbo");
                });
            }
            if (!hit) {
                hit = pickFirst([](const std::string& h) { return containsCi(h, "kimi") && containsCi(h, "flash"); });
            }
            if (!hit) {
                hit = pickFirst([](const std::string& h) { return containsCi(h, "flash") || containsCi(h, "turbo"); });
            }
            break;

        case AcpRouteTier::ProReasoning:
            hit = pickFirst([](const std::string& h) { return containsCi(h, "deepseek") && containsCi(h, "pro"); });
            if (!hit) {
                hit = pickFirst([](const std::string& h) {
                    return containsCi(h, "kimi") && containsCi(h, "pro") &&
                           (containsCi(h, "highspeed") || h.find("高速") != std::string::npos);
                });
            }
            if (!hit) {
                hit = pickFirst([](const std::string& h) {
                    return containsCi(h, "qwen4") || containsCi(h, "qwen 4") || containsCi(h, "glm-5-4") ||
                           containsCi(h, "glm 5.4");
                });
            }
            break;

        case AcpRouteTier::VisionFast:
        case AcpRouteTier::VisionDeep:
            hit = pickFirst([](const std::string& h) {
                return containsCi(h, "qwen4") || (containsCi(h, "qwen") && containsCi(h, "max"));
            });
            if (!hit) {
                hit = pickFirst([](const std::string& h) {
                    return (containsCi(h, "2.2") || containsCi(h, "2-2")) && containsCi(h, "turbo");
                });
            }
            if (!hit) {
                hit = pickFirst([](const std::string& h) {
                    return (containsCi(h, "doubao") || h.find("豆包") != std::string::npos) && containsCi(h, "pro");
                });
            }
            break;
    }

    if (hit != nullptr) {
        return hit;
    }
    if (const AcpModelInfo* cur = findModelById(models, currentModelId); cur != nullptr) {
        return cur;
    }
    return &models.front();
}

std::string defaultEffortForTier(AcpRouteTier tier) {
    switch (tier) {
        case AcpRouteTier::FastText:
            return "low";
        case AcpRouteTier::ProReasoning:
            return "medium";
        case AcpRouteTier::VisionFast:
            return "low";
        case AcpRouteTier::VisionDeep:
            return "high";
    }
    return "medium";
}

std::string alignEffortToSupported(const std::string& desiredRaw, const std::vector<std::string>& allowed) {
    if (allowed.empty()) {
        return {};
    }
    const std::string desired = toLowerAscii(trimCopy(desiredRaw));
    auto isSupported = [&](const std::string& v) {
        return std::find(allowed.begin(), allowed.end(), v) != allowed.end();
    };
    if (!desired.empty() && isSupported(desired)) {
        return desired;
    }

    std::vector<std::string> fallbacks;
    if (desired == "medium") {
        fallbacks = {"low", "high", "minimal", "xhigh", "max", "none"};
    } else if (desired == "high") {
        fallbacks = {"medium", "max", "xhigh", "low", "minimal"};
    } else if (desired == "low") {
        fallbacks = {"minimal", "medium", "none", "high"};
    } else if (desired == "minimal" || desired == "none") {
        fallbacks = {"low", "none", "minimal", "medium"};
    } else {
        fallbacks = {"high", "xhigh", "max", "medium", "low"};
    }

    for (const auto& cand: fallbacks) {
        if (isSupported(cand)) {
            return cand;
        }
    }
    return {};
}

// Recursively extracts all string values from rawInput / locations (including nested JSON-encoded strings).
void collectRecursiveToolStrings(const JsonValue& node, std::vector<std::string>& outStrings, int depth = 0) {
    if (depth > 32) {
        return;
    }
    if (node.isString()) {
        const std::string trimmed = trimCopy(node.strVal);
        if (trimmed.empty()) {
            return;
        }
        if (depth < 6 && ((trimmed.front() == '{' && trimmed.back() == '}') ||
                          (trimmed.front() == '[' && trimmed.back() == ']'))) {
            JsonValue embedded;
            if (parseJsonLine(trimmed, embedded)) {
                collectRecursiveToolStrings(embedded, outStrings, depth + 1);
                return;
            }
        }
        outStrings.push_back(trimmed);
        return;
    }
    if (node.isArray()) {
        for (const auto& el: node.arrVal) {
            collectRecursiveToolStrings(el, outStrings, depth + 1);
        }
        return;
    }
    if (node.isObject()) {
        for (const auto& kv: node.objVal) {
            collectRecursiveToolStrings(kv.second, outStrings, depth + 1);
        }
    }
}

bool stringHasPathTraits(const std::string& s) {
    if (s.find('/') != std::string::npos || s.find('\\') != std::string::npos || s.find("..") != std::string::npos ||
        s.find(':') != std::string::npos) {
        return true;
    }
    const size_t dot = s.rfind('.');
    if (dot != std::string::npos && dot + 1 < s.size() && (s.size() - dot - 1) <= 10U) {
        bool alnumExt = true;
        for (size_t i = dot + 1; i < s.size(); ++i) {
            const auto c = static_cast<unsigned char>(s[i]);
            if (!std::isalnum(c)) {
                alnumExt = false;
                break;
            }
        }
        if (alnumExt) {
            return true;
        }
    }
    return false;
}

bool isEquivalentToAllowedImage(const std::string& candStr, const std::filesystem::path& sbxDir,
                                const std::filesystem::path& allowedImagePath) {
    if (candStr.empty() || allowedImagePath.empty()) {
        return false;
    }
    std::filesystem::path candPath = makeFsPath(candStr);
    if (candPath.is_relative() && !sbxDir.empty()) {
        candPath = sbxDir / candPath;
    }
    std::error_code ec;
    const bool eq = std::filesystem::equivalent(candPath, allowedImagePath, ec);
    return !ec && eq;
}

// ============================================================================
// Persistent ACP Daemon Process (Bounded Non-Blocking I/O & Process Tree Kill)
// ============================================================================

class AcpDaemonProcess {
public:
    explicit AcpDaemonProcess(std::vector<std::string> argv): argv_(std::move(argv)) {}

    ~AcpDaemonProcess() { forceStop(); }

    const std::vector<std::string>& argv() const { return argv_; }
    const std::string& agentVersion() const { return agentVersion_; }

    bool start(std::string& errOut) {
        if (argv_.empty()) {
            errOut = "ACP 启动参数为空。";
            return false;
        }

#ifdef _WIN32
        hStopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (hStopEvent_ == nullptr) {
            errOut = "创建 ACP 停止事件句柄失败。";
            return false;
        }

        HANDLE hStdinRead = nullptr;
        HANDLE hStdinWrite = nullptr;
        HANDLE hOutRead = nullptr;
        HANDLE hOutWrite = nullptr;
        HANDLE hErrRead = nullptr;
        HANDLE hErrWrite = nullptr;

        PROCESS_INFORMATION pi{};
        {
            std::lock_guard<std::mutex> spawnLock(spawnHandleMutex());

            if (!createWin32OverlappedPipe(hStdinRead, hStdinWrite, false)) {
                CloseHandle(hStopEvent_);
                hStopEvent_ = nullptr;
                errOut = "创建 ACP stdin 异步管道失败。";
                return false;
            }
            if (!createWin32OverlappedPipe(hOutRead, hOutWrite, true)) {
                CloseHandle(hStdinRead);
                CloseHandle(hStdinWrite);
                CloseHandle(hStopEvent_);
                hStopEvent_ = nullptr;
                errOut = "创建 ACP stdout 异步管道失败。";
                return false;
            }
            if (!createWin32OverlappedPipe(hErrRead, hErrWrite, true)) {
                CloseHandle(hStdinRead);
                CloseHandle(hStdinWrite);
                CloseHandle(hOutRead);
                CloseHandle(hOutWrite);
                CloseHandle(hStopEvent_);
                hStopEvent_ = nullptr;
                errOut = "创建 ACP stderr 异步管道失败。";
                return false;
            }

            STARTUPINFOW si{};
            si.cb = sizeof(si);
            si.dwFlags = STARTF_USESTDHANDLES;
            si.hStdInput = hStdinRead;
            si.hStdOutput = hOutWrite;
            si.hStdError = hErrWrite;

            const std::wstring wExe = utf8ToWide(argv_[0]);
            std::wstring cmdLine = buildWin32CommandLine(argv_);

            const BOOL ok = CreateProcessW(wExe.c_str(), cmdLine.data(), nullptr, nullptr, TRUE,
                                           CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &si, &pi);
            const DWORD createErr = ok ? 0U : GetLastError();

            CloseHandle(hStdinRead);
            CloseHandle(hOutWrite);
            CloseHandle(hErrWrite);

            if (!ok) {
                CloseHandle(hStdinWrite);
                CloseHandle(hOutRead);
                CloseHandle(hErrRead);
                CloseHandle(hStopEvent_);
                hStopEvent_ = nullptr;
                errOut = "启动本地 ACP 守护进程失败（Win32 错误码 " + std::to_string(createErr) + "）。";
                return false;
            }
        }

        hJob_ = createKillOnCloseJobAndAssign(pi.hProcess);
        if (hJob_ == nullptr) {
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 1000U);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            CloseHandle(hStdinWrite);
            CloseHandle(hOutRead);
            CloseHandle(hErrRead);
            CloseHandle(hStopEvent_);
            hStopEvent_ = nullptr;
            errOut = "无法将本地 ACP 守护进程绑定至安全生命周期 Job Object。";
            return false;
        }

        if (ResumeThread(pi.hThread) == static_cast<DWORD>(-1)) {
            const DWORD resumeErr = GetLastError();
            TerminateProcess(pi.hProcess, 1);
            CloseHandle(hJob_);
            hJob_ = nullptr;
            WaitForSingleObject(pi.hProcess, 1000U);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            CloseHandle(hStdinWrite);
            CloseHandle(hOutRead);
            CloseHandle(hErrRead);
            CloseHandle(hStopEvent_);
            hStopEvent_ = nullptr;
            errOut = "恢复 ACP 守护进程主线程失败（Win32 错误码 " + std::to_string(resumeErr) + "）。";
            return false;
        }

        CloseHandle(pi.hThread);
        hProcess_ = pi.hProcess;
        hStdinWrite_ = hStdinWrite;
        hStdoutRead_ = hOutRead;
        hStderrRead_ = hErrRead;
#else
        std::vector<gchar*> cArgv;
        cArgv.reserve(argv_.size() + 1);
        for (const auto& s: argv_) {
            cArgv.push_back(const_cast<gchar*>(s.c_str()));
        }
        cArgv.push_back(nullptr);

        GPid childPid = 0;
        gint inFd = -1;
        gint outFd = -1;
        gint errFd = -1;
        GError* gerr = nullptr;

        {
            std::lock_guard<std::mutex> spawnLock(spawnHandleMutex());
            if (!g_spawn_async_with_pipes(nullptr, cArgv.data(), nullptr, G_SPAWN_DO_NOT_REAP_CHILD,
                                          childSetupNewProcessGroup, nullptr, &childPid, &inFd, &outFd, &errFd,
                                          &gerr)) {
                errOut = "启动本地 ACP 守护进程失败：";
                if (gerr != nullptr && gerr->message != nullptr) {
                    errOut += gerr->message;
                }
                if (gerr != nullptr) {
                    g_error_free(gerr);
                }
                return false;
            }
        }

        setFdNonBlocking(inFd);
        setFdNonBlocking(outFd);
        setFdNonBlocking(errFd);

        pid_ = childPid;
        stdinFd_ = inFd;
        stdoutFd_ = outFd;
        stderrFd_ = errFd;
#endif

        running_.store(true);
        stderrThread_ = std::thread([this]() { stderrLoop(); });
        stdoutThread_ = std::thread([this]() { stdoutLoop(); });
        return true;
    }

    bool initializeHandshake(int timeoutMs, const std::function<bool()>* checkCancelled, std::string& errOut) {
        if (timeoutMs <= 0) {
            errOut = "等待本地 ACP 守护进程 initialize 握手超时。";
            return false;
        }
        const int64_t reqId = nextId();
        const std::string initMsg =
                "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(reqId) +
                ",\"method\":\"initialize\",\"params\":{\"protocolVersion\":1,\"clientCapabilities\":{},"
                "\"clientInfo\":{\"name\":\"Xournal++ Studio\",\"version\":\"2.1.0\"}}}";

        if (!writeRpcLine(initMsg, std::min(timeoutMs, 3000))) {
            errOut = "向 ACP 守护进程发送 initialize 握手失败。";
            appendStderrHint(errOut);
            return false;
        }

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        while (std::chrono::steady_clock::now() < deadline) {
            if (checkCancelled != nullptr && (*checkCancelled)()) {
                errOut = "已取消";
                return false;
            }
            if (hasFatalProtocolError()) {
                errOut = "ACP 协议流异常或消息队列溢出。";
                return false;
            }
            JsonValue msg;
            if (!popMessageUntil(deadline, msg, 60)) {
                if (!isAlive()) {
                    errOut = "本地 ACP 守护进程在握手阶段提前退出。";
                    appendStderrHint(errOut);
                    return false;
                }
                continue;
            }
            if (msg.isObject() && msg.hasKey("id") && !msg.hasKey("method") &&
                matchesStrictRpcInt(msg["id"], reqId)) {
                if (msg["jsonrpc"].asString() != "2.0") {
                    errOut = "ACP initialize 响应缺少合法 jsonrpc 2.0 标头。";
                    return false;
                }
                if (msg.hasKey("error") && !msg["error"].isNull()) {
                    errOut = "ACP initialize 失败：" + msg["error"]["message"].asString("未知错误");
                    return false;
                }
                const JsonValue& resObj = msg["result"];
                if (!resObj.isObject() || !matchesStrictRpcInt(resObj["protocolVersion"], 1)) {
                    errOut = "ACP 协议版本不兼容（要求 protocolVersion == 1）。";
                    return false;
                }
                const JsonValue& agentInfo = resObj["agentInfo"];
                if (agentInfo.isObject()) {
                    const std::string name = agentInfo["name"].asString();
                    const std::string ver = agentInfo["version"].asString();
                    if (!name.empty() && !ver.empty()) {
                        agentVersion_ = name + " " + ver;
                    } else if (!ver.empty()) {
                        agentVersion_ = ver;
                    }
                }
                initialized_.store(true);
                return true;
            }
        }

        errOut = "等待本地 ACP 守护进程 initialize 握手超时。";
        appendStderrHint(errOut);
        return false;
    }

    bool isAlive() const {
        if (!running_.load() || eof_.load() || hasFatalProtocolError()) {
            return false;
        }
#ifdef _WIN32
        if (hProcess_ == nullptr) {
            return false;
        }
        return WaitForSingleObject(hProcess_, 0) == WAIT_TIMEOUT;
#else
        if (pid_ <= 0) {
            return false;
        }
        std::lock_guard<std::mutex> lk(reapMutex_);
        if (reaped_) {
            return false;
        }
        int status = 0;
        bool exited = false;
        const bool ok = tryReapPidNonBlocking(pid_, status, exited);
        if (ok && !exited) {
            return true;
        }
        if (exited) {
            reaped_ = true;
        }
        return false;
#endif
    }

    bool isInitialized() const { return initialized_.load() && isAlive(); }

    bool hasQueueOverflow() const { return queueOverflow_.load(); }
    bool hasProtocolWriteFailure() const { return protocolWriteFailed_.load(); }
    bool hasFatalProtocolError() const { return queueOverflow_.load() || protocolWriteFailed_.load(); }

    void setActiveTurnCancelled(bool val) { activeTurnCancelled_.store(val); }

    int64_t nextId() { return nextRpcId_.fetch_add(1); }

    bool writeRpcLine(const std::string& jsonNoNewline, int timeoutMs = 2000) {
        if (!running_.load() || stopIo_.load()) {
            return false;
        }
        const int effectiveTimeout = std::max(20, timeoutMs);
        std::unique_lock<std::timed_mutex> lk(writeMutex_, std::chrono::milliseconds(effectiveTimeout));
        if (!lk.owns_lock() || !running_.load() || stopIo_.load()) {
            return false;
        }

        std::string payload = jsonNoNewline;
        payload.push_back('\n');

#ifdef _WIN32
        if (hStdinWrite_ == nullptr) {
            return false;
        }
        return writeOverlappedAll(hStdinWrite_, hStopEvent_, payload.data(), payload.size(),
                                  static_cast<DWORD>(effectiveTimeout));
#else
        if (stdinFd_ < 0) {
            return false;
        }
        return writeNonBlockingAll(stdinFd_, stopIo_, payload.data(), payload.size(), effectiveTimeout);
#endif
    }

    void sendSessionCancelNonBlocking(const std::string& sessionId) {
        activeTurnCancelled_.store(true);
        if (sessionId.empty() || !running_.load() || stopIo_.load()) {
            return;
        }
        const std::string msg = "{\"jsonrpc\":\"2.0\",\"method\":\"session/cancel\",\"params\":{\"sessionId\":\"" +
                                jsonEscape(sessionId) + "\"}}";
        // Short 150ms bounded attempt: if pipe is wedged, the 2.5s cancel watchdog will forceStop() the daemon tree.
        if (!writeRpcLine(msg, 150)) {
            protocolWriteFailed_.store(true);
            queueCv_.notify_all();
        }
    }

    void notifyWaiters() { queueCv_.notify_all(); }

    void drainStaleMessages() {
        activeTurnCancelled_.store(false);
        std::lock_guard<std::mutex> lk(queueMutex_);
        incomingQueue_.clear();
        queuedBytes_ = 0;
    }

    bool popMessageUntil(const std::chrono::steady_clock::time_point& deadline, JsonValue& outMsg,
                         int maxWaitSliceMs = 60) {
        std::unique_lock<std::mutex> lk(queueMutex_);
        if (incomingQueue_.empty() && !eof_.load() && !hasFatalProtocolError()) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                return false;
            }
            auto waitUntil = now + std::chrono::milliseconds(maxWaitSliceMs);
            if (deadline < waitUntil) {
                waitUntil = deadline;
            }
            queueCv_.wait_until(lk, waitUntil, [this]() {
                return !incomingQueue_.empty() || eof_.load() || hasFatalProtocolError();
            });
        }
        if (incomingQueue_.empty()) {
            return false;
        }
        QueuedMessage front = std::move(incomingQueue_.front());
        incomingQueue_.pop_front();
        if (queuedBytes_ >= front.rawBytes) {
            queuedBytes_ -= front.rawBytes;
        } else {
            queuedBytes_ = 0;
        }
        outMsg = std::move(front.value);
        return true;
    }

    std::string getRecentStderr() const {
        std::lock_guard<std::mutex> lk(stderrMutex_);
        return trimCopy(stderrTail_);
    }

    void appendStderrHint(std::string& errOut) const {
        const std::string tail = getRecentStderr();
        if (!tail.empty()) {
            errOut += " [stderr: " + tail.substr(0, 400) + "]";
        }
    }

    // Never locks writeMutex_ before signalling stop & killing the entire child process tree!
    void forceStop() {
        const bool wasRunning = running_.exchange(false);
        stopIo_.store(true);
        initialized_.store(false);

#ifdef _WIN32
        if (hStopEvent_ != nullptr) {
            SetEvent(hStopEvent_);
        }
        if (hProcess_ != nullptr) {
            TerminateProcess(hProcess_, 1);
        }
        if (hJob_ != nullptr) {
            // Atomically terminates the daemon and all descendant processes.
            CloseHandle(hJob_);
            hJob_ = nullptr;
        }
        if (hProcess_ != nullptr) {
            WaitForSingleObject(hProcess_, 2000U);
        }
        if (stdoutThread_.joinable()) {
            stdoutThread_.join();
        }
        if (stderrThread_.joinable()) {
            stderrThread_.join();
        }
        {
            std::unique_lock<std::timed_mutex> lk(writeMutex_, std::chrono::milliseconds(500));
            if (hStdinWrite_ != nullptr) {
                CloseHandle(hStdinWrite_);
                hStdinWrite_ = nullptr;
            }
        }
        if (hStdoutRead_ != nullptr) {
            CloseHandle(hStdoutRead_);
            hStdoutRead_ = nullptr;
        }
        if (hStderrRead_ != nullptr) {
            CloseHandle(hStderrRead_);
            hStderrRead_ = nullptr;
        }
        if (hProcess_ != nullptr) {
            CloseHandle(hProcess_);
            hProcess_ = nullptr;
        }
        if (hStopEvent_ != nullptr) {
            CloseHandle(hStopEvent_);
            hStopEvent_ = nullptr;
        }
#else
        if (pid_ > 0) {
            std::lock_guard<std::mutex> lk(reapMutex_);
            if (!reaped_) {
                kill(-pid_, SIGKILL);
                kill(pid_, SIGKILL);
                int status = 0;
                waitPidBlockingRetryIntr(pid_, status);
                reaped_ = true;
            }
            g_spawn_close_pid(pid_);
            pid_ = 0;
        }
        if (stdoutThread_.joinable()) {
            stdoutThread_.join();
        }
        if (stderrThread_.joinable()) {
            stderrThread_.join();
        }
        {
            std::unique_lock<std::timed_mutex> lk(writeMutex_, std::chrono::milliseconds(500));
            if (stdinFd_ >= 0) {
                close(stdinFd_);
                stdinFd_ = -1;
            }
        }
        if (stdoutFd_ >= 0) {
            close(stdoutFd_);
            stdoutFd_ = -1;
        }
        if (stderrFd_ >= 0) {
            close(stderrFd_);
            stderrFd_ = -1;
        }
#endif
        if (wasRunning) {
            eof_.store(true);
            queueCv_.notify_all();
        }
    }

private:
    static constexpr size_t kStderrMaxBytes = 4096U;
    static constexpr size_t kMaxLineBytes = 16U * 1024U * 1024U;
    static constexpr size_t kMaxQueuedMessages = 2048U;
    static constexpr size_t kMaxQueuedBytes = 32U * 1024U * 1024U;

    struct QueuedMessage {
        JsonValue value;
        size_t rawBytes = 0;
    };

    std::vector<std::string> argv_;
    std::string agentVersion_;
    std::atomic<bool> running_{false};
    std::atomic<bool> stopIo_{false};
    std::atomic<bool> initialized_{false};
    std::atomic<bool> eof_{false};
    std::atomic<bool> queueOverflow_{false};
    std::atomic<bool> protocolWriteFailed_{false};
    std::atomic<bool> activeTurnCancelled_{false};
    std::atomic<int64_t> nextRpcId_{1};

    std::timed_mutex writeMutex_;
    mutable std::mutex stderrMutex_;
    std::string stderrTail_;

    std::mutex queueMutex_;
    std::condition_variable queueCv_;
    std::deque<QueuedMessage> incomingQueue_;
    size_t queuedBytes_ = 0;

    std::thread stdoutThread_;
    std::thread stderrThread_;

#ifdef _WIN32
    HANDLE hProcess_ = nullptr;
    HANDLE hJob_ = nullptr;
    HANDLE hStdinWrite_ = nullptr;
    HANDLE hStdoutRead_ = nullptr;
    HANDLE hStderrRead_ = nullptr;
    HANDLE hStopEvent_ = nullptr;
#else
    GPid pid_ = 0;
    mutable std::mutex reapMutex_;
    mutable bool reaped_ = false;
    int stdinFd_ = -1;
    int stdoutFd_ = -1;
    int stderrFd_ = -1;
#endif

    void handleServerSideRequestImmediate(const JsonValue& msg) {
        const std::string method = msg["method"].asString();
        const std::string rawId = serializeJsonId(msg["id"]);

        if (method == "session/request_permission") {
            std::string reply;
            if (activeTurnCancelled_.load() || stopIo_.load()) {
                reply = "{\"jsonrpc\":\"2.0\",\"id\":" + rawId + ",\"result\":{\"outcome\":{\"outcome\":\"cancelled\"}}}";
            } else {
                std::string rejectOnceId;
                std::string rejectAlwaysId;
                const JsonValue& opts = msg["params"]["options"];
                if (opts.isArray()) {
                    for (const auto& opt: opts.arrVal) {
                        if (!opt.isObject()) {
                            continue;
                        }
                        const std::string kind = opt["kind"].asString();
                        const std::string optId = opt["optionId"].asString();
                        if (optId.empty()) {
                            continue;
                        }
                        if (kind == "reject_once" && rejectOnceId.empty()) {
                            rejectOnceId = optId;
                        } else if (kind == "reject_always" && rejectAlwaysId.empty()) {
                            rejectAlwaysId = optId;
                        }
                    }
                }
                const std::string chosenRejectId = !rejectOnceId.empty() ? rejectOnceId : rejectAlwaysId;
                if (!chosenRejectId.empty()) {
                    reply = "{\"jsonrpc\":\"2.0\",\"id\":" + rawId +
                            ",\"result\":{\"outcome\":{\"outcome\":\"selected\",\"optionId\":\"" +
                            jsonEscape(chosenRejectId) + "\"}}}";
                } else {
                    reply = "{\"jsonrpc\":\"2.0\",\"id\":" + rawId +
                            ",\"result\":{\"outcome\":{\"outcome\":\"cancelled\"}}}";
                }
            }
            if (!writeRpcLine(reply, 250)) {
                protocolWriteFailed_.store(true);
                queueCv_.notify_all();
            }
            return;
        }

        const std::string errReply =
                "{\"jsonrpc\":\"2.0\",\"id\":" + rawId +
                ",\"error\":{\"code\":-32601,\"message\":\"Method disabled by host sandbox\"}}";
        if (!writeRpcLine(errReply, 250)) {
            protocolWriteFailed_.store(true);
            queueCv_.notify_all();
        }
    }

    void processStdoutLine(std::string& line) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty()) {
            return;
        }
        const size_t rawSize = line.size();
        JsonValue msg;
        if (!parseJsonLine(line, msg) || !msg.isObject()) {
            return;
        }

        // Gate 1: Immediate sandbox interception for any server-originated JSON-RPC request.
        if (msg.hasKey("id") && !msg["id"].isNull() && msg.hasKey("method") && msg["method"].isString() &&
            !msg["method"].strVal.empty()) {
            handleServerSideRequestImmediate(msg);
        }

        {
            std::lock_guard<std::mutex> lk(queueMutex_);
            if (incomingQueue_.size() >= kMaxQueuedMessages || queuedBytes_ + rawSize > kMaxQueuedBytes) {
                queueOverflow_.store(true);
                queueCv_.notify_all();
                return;
            }
            queuedBytes_ += rawSize;
            incomingQueue_.push_back(QueuedMessage{std::move(msg), rawSize});
        }
        queueCv_.notify_all();
    }

    void stdoutLoop() {
#ifdef _WIN32
        HANDLE hIoEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (hIoEvent == nullptr) {
            eof_.store(true);
            queueCv_.notify_all();
            return;
        }
#endif
        std::string pending;
        pending.reserve(8192);
        bool discardUntilNewline = false;
        char buf[8192];

        while (!stopIo_.load()) {
#ifdef _WIN32
            DWORD n = 0;
            if (!readOverlappedChunk(hStdoutRead_, hIoEvent, hStopEvent_, buf, sizeof(buf), n)) {
                break;
            }
            const size_t bytesRead = static_cast<size_t>(n);
#else
            const ssize_t n = read(stdoutFd_, buf, sizeof(buf));
            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    struct pollfd pfd {};
                    pfd.fd = stdoutFd_;
                    pfd.events = POLLIN;
                    const int prc = poll(&pfd, 1, 80);
                    if (prc < 0 && errno != EINTR) {
                        break;
                    }
                    continue;
                }
                break;
            }
            if (n == 0) {
                break;
            }
            const size_t bytesRead = static_cast<size_t>(n);
#endif
            size_t start = 0;
            for (size_t i = 0; i < bytesRead; ++i) {
                if (buf[i] == '\n') {
                    if (discardUntilNewline) {
                        discardUntilNewline = false;
                        pending.clear();
                    } else if (pending.size() + (i - start) <= kMaxLineBytes) {
                        pending.append(buf + start, i - start);
                        processStdoutLine(pending);
                        pending.clear();
                    } else {
                        pending.clear();
                        queueOverflow_.store(true);
                        queueCv_.notify_all();
                    }
                    start = i + 1;
                }
            }
            if (start < bytesRead) {
                if (!discardUntilNewline) {
                    const size_t tailLen = bytesRead - start;
                    if (pending.size() + tailLen <= kMaxLineBytes) {
                        pending.append(buf + start, tailLen);
                    } else {
                        pending.clear();
                        discardUntilNewline = true;
                        queueOverflow_.store(true);
                        queueCv_.notify_all();
                    }
                }
            }
        }

        if (!discardUntilNewline && !pending.empty() && !stopIo_.load()) {
            processStdoutLine(pending);
        }
        pending.clear();
#ifdef _WIN32
        CloseHandle(hIoEvent);
#endif
        eof_.store(true);
        queueCv_.notify_all();
    }

    void stderrLoop() {
#ifdef _WIN32
        HANDLE hIoEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (hIoEvent == nullptr) {
            return;
        }
#endif
        char buf[4096];
        while (!stopIo_.load()) {
#ifdef _WIN32
            DWORD n = 0;
            if (!readOverlappedChunk(hStderrRead_, hIoEvent, hStopEvent_, buf, sizeof(buf), n)) {
                break;
            }
            const size_t bytesRead = static_cast<size_t>(n);
#else
            const ssize_t n = read(stderrFd_, buf, sizeof(buf));
            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    struct pollfd pfd {};
                    pfd.fd = stderrFd_;
                    pfd.events = POLLIN;
                    const int prc = poll(&pfd, 1, 80);
                    if (prc < 0 && errno != EINTR) {
                        break;
                    }
                    continue;
                }
                break;
            }
            if (n == 0) {
                break;
            }
            const size_t bytesRead = static_cast<size_t>(n);
#endif
            std::lock_guard<std::mutex> lk(stderrMutex_);
            stderrTail_.append(buf, bytesRead);
            if (stderrTail_.size() > kStderrMaxBytes) {
                stderrTail_.erase(0, stderrTail_.size() - kStderrMaxBytes);
            }
        }
#ifdef _WIN32
        CloseHandle(hIoEvent);
#endif
    }
};

// ============================================================================
// Turn Cancellation Bridge & Singleton Runtime Coordinator
// ============================================================================

struct ActiveTurnCancelState {
    std::mutex mu;
    std::atomic<bool> cancelled{false};
    std::shared_ptr<AcpDaemonProcess> daemon;
    std::string sessionId;
    bool cancelDispatched = false;

    void bindSession(const std::shared_ptr<AcpDaemonProcess>& d, const std::string& sid) {
        bool sendNow = false;
        {
            std::lock_guard<std::mutex> lk(mu);
            daemon = d;
            sessionId = sid;
            if (cancelled.load() && !cancelDispatched && daemon && !sessionId.empty()) {
                cancelDispatched = true;
                sendNow = true;
            }
        }
        if (sendNow && d) {
            d->sendSessionCancelNonBlocking(sid);
            d->notifyWaiters();
        }
    }

    void requestCancel() {
        cancelled.store(true);
        std::shared_ptr<AcpDaemonProcess> d;
        std::string sid;
        bool sendNow = false;
        {
            std::lock_guard<std::mutex> lk(mu);
            d = daemon;
            sid = sessionId;
            if (!cancelDispatched && d && !sid.empty()) {
                cancelDispatched = true;
                sendNow = true;
            }
        }
        if (d) {
            d->setActiveTurnCancelled(true);
        }
        if (sendNow && d) {
            d->sendSessionCancelNonBlocking(sid);
        }
        if (d) {
            d->notifyWaiters();
        }
    }
};

class AcpCliRuntime {
public:
    AcpCliRuntime() = default;

    // Static destruction owns final cleanup here while all member mutexes & paths are still alive (fixes P0-01).
    ~AcpCliRuntime() {
        permanentlyDestroyed_.store(true);
        shutdownInternal();
    }

    std::vector<AcpModelInfo> getCachedModels() const {
        std::lock_guard<std::mutex> lk(cacheMutex_);
        return cachedModels_;
    }

    AcpCliStatus probeStatus(const std::string& customCliCommand, bool queryModels) {
        ActiveOpGuard opGuard(*this);
        AcpCliStatus st;
        if (isShuttingDown_.load() || permanentlyDestroyed_.load()) {
            st.statusMessage = "正在退出";
            return st;
        }

        const ResolvedCliSpec spec = resolveCliCommand(customCliCommand);
        if (!spec.ok) {
            st.binaryFound = false;
            st.loggedIn = false;
            st.statusMessage = spec.errorMessage;
            return st;
        }

        st.binaryFound = true;
        st.binaryPath = spec.exePath;

        if (spec.isDoubao) {
            const ShortCmdResult verRes = runShortProcessClosedStdin({spec.exePath, "--version"}, 12000);
            if (verRes.launched && !verRes.timedOut) {
                st.versionText = firstNonEmptyLine(verRes.combinedOutput);
            }

            const ShortCmdResult authRes =
                    runShortProcessClosedStdin({spec.exePath, "auth", "status", "--verify"}, 12000);
            if (!authRes.launched || authRes.timedOut || authRes.exitCode == 4 || authRes.exitCode != 0 ||
                textIndicatesLoginRequired(authRes.combinedOutput)) {
                st.loggedIn = false;
                if (authRes.timedOut) {
                    st.statusMessage = "豆包 CLI 登录状态校验超时（12s），请检查网络或重新扫码登录。";
                } else {
                    st.statusMessage = "豆包 CLI 尚未登录，请点击「扫码登录」或在终端运行 doubao login。";
                }
                return st;
            }
            st.loggedIn = true;
        } else {
            st.loggedIn = true;
        }

        if (!queryModels) {
            st.models = getCachedModels();
            populateResolvedLabels(st, {});
            st.statusMessage = "本地 CLI 已就绪";
            return st;
        }

        const auto probeDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(15000);
        std::unique_lock<std::timed_mutex> runLock(runMutex_, std::defer_lock);
        while (!runLock.try_lock_for(std::chrono::milliseconds(50))) {
            if (isShuttingDown_.load() || permanentlyDestroyed_.load()) {
                st.statusMessage = "正在退出";
                return st;
            }
            if (std::chrono::steady_clock::now() >= probeDeadline) {
                st.statusMessage = "本地 CLI 正忙，状态探测等待超时。";
                return st;
            }
        }

        if (isShuttingDown_.load() || permanentlyDestroyed_.load()) {
            st.statusMessage = "正在退出";
            return st;
        }

        auto probeRemMs = [&probeDeadline]() -> int {
            const auto now = std::chrono::steady_clock::now();
            if (now >= probeDeadline) {
                return 0;
            }
            return static_cast<int>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(probeDeadline - now).count());
        };

        std::shared_ptr<AcpDaemonProcess> daemon;
        std::string err;
        int rem = probeRemMs();
        if (rem <= 0 || !ensureDaemonReadyLocked(spec, rem, nullptr, daemon, err)) {
            if (textIndicatesLoginRequired(err)) {
                st.loggedIn = false;
                st.statusMessage = "本地 CLI 尚未登录，请先完成扫码登录。";
            } else {
                st.statusMessage = rem <= 0 ? "本地 CLI 探测超时。" : err;
            }
            return st;
        }

        if (st.versionText.empty() && !daemon->agentVersion().empty()) {
            st.versionText = daemon->agentVersion();
        }

        SessionMetadata meta;
        rem = probeRemMs();
        if (rem <= 0 || !openNewSessionLocked(daemon, rem, nullptr, meta, err)) {
            stopDaemonLocked();
            rem = probeRemMs();
            if (rem <= 0 || !ensureDaemonReadyLocked(spec, rem, nullptr, daemon, err) ||
                (rem = probeRemMs()) <= 0 || !openNewSessionLocked(daemon, rem, nullptr, meta, err)) {
                if (textIndicatesLoginRequired(err)) {
                    st.loggedIn = false;
                    st.statusMessage = "本地 CLI 登录已过期，请点击「扫码登录」重新授权。";
                } else {
                    st.statusMessage = rem <= 0 ? "本地 CLI 会话探测超时。" : err;
                }
                return st;
            }
        }

        updateCachedModels(meta.models);
        st.models = meta.models;
        populateResolvedLabels(st, meta.currentModelId);
        st.statusMessage = "本地 CLI 已就绪";
        return st;
    }

    bool runPrompt(const AcpPromptRequest& req,
                   const AcpStreamCallbacks& cbs,
                   const std::function<bool()>& isCancelled,
                   const std::function<void(std::function<void()>)>& registerCancelFn,
                   std::string& outFullText,
                   std::string& outResolvedModelLabel,
                   std::string& outError,
                   bool& outNeedsConfig) {
        static constexpr size_t kMaxOutputTextBytes = 4U * 1024U * 1024U;
        ActiveOpGuard opGuard(*this);

        outFullText.clear();
        outResolvedModelLabel.clear();
        outError.clear();
        outNeedsConfig = false;

        if (isShuttingDown_.load() || permanentlyDestroyed_.load()) {
            outError = "正在退出";
            return false;
        }

        const int totalTimeoutMs = std::max(1000, req.timeoutMs);
        const auto overallDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(totalTimeoutMs);
        auto remainingMs = [&overallDeadline]() -> int {
            const auto now = std::chrono::steady_clock::now();
            if (now >= overallDeadline) {
                return 0;
            }
            const auto diff = std::chrono::duration_cast<std::chrono::milliseconds>(overallDeadline - now).count();
            return diff > static_cast<std::chrono::milliseconds::rep>(INT_MAX) ? INT_MAX : static_cast<int>(diff);
        };

        auto cancelState = std::make_shared<ActiveTurnCancelState>();
        if (registerCancelFn) {
            registerCancelFn([cancelState]() { cancelState->requestCancel(); });
        }

        const std::function<bool()> checkCancelled = [&]() -> bool {
            if (isShuttingDown_.load() || permanentlyDestroyed_.load()) {
                cancelState->requestCancel();
                return true;
            }
            if (cancelState->cancelled.load()) {
                return true;
            }
            if (isCancelled && isCancelled()) {
                cancelState->requestCancel();
                return true;
            }
            return false;
        };

        if (checkCancelled()) {
            outError = isShuttingDown_.load() ? "正在退出" : "已取消";
            return false;
        }

        const ResolvedCliSpec spec = resolveCliCommand(req.customCliCommand);
        if (!spec.ok) {
            outError = spec.errorMessage;
            outNeedsConfig = true;
            return false;
        }

        // Acquire runMutex_ within overallDeadline BEFORE touching activeTurn_ or staging sandbox files (fixes P1-01 & P1-02).
        std::unique_lock<std::timed_mutex> runLock(runMutex_, std::defer_lock);
        while (!runLock.try_lock_for(std::chrono::milliseconds(40))) {
            if (isShuttingDown_.load() || permanentlyDestroyed_.load()) {
                outError = "正在退出";
                return false;
            }
            if (checkCancelled()) {
                outError = "已取消";
                return false;
            }
            if (remainingMs() <= 0) {
                outError = "本地 CLI 排队等待超时（" + std::to_string(totalTimeoutMs / 1000) + " 秒）。";
                return false;
            }
        }

        if (isShuttingDown_.load() || permanentlyDestroyed_.load()) {
            outError = "正在退出";
            return false;
        }
        if (checkCancelled()) {
            outError = "已取消";
            return false;
        }

        // Register activeTurn_ ONLY while holding runMutex_ so queued turns never overwrite an active turn.
        {
            std::lock_guard<std::mutex> lk(activeTurnMutex_);
            activeTurn_ = cancelState;
        }
        struct ActiveTurnCleanup {
            std::mutex& mu;
            std::shared_ptr<ActiveTurnCancelState>& slot;
            std::shared_ptr<ActiveTurnCancelState> self;
            ~ActiveTurnCleanup() {
                std::lock_guard<std::mutex> lk(mu);
                if (slot == self) {
                    slot.reset();
                }
            }
        } activeCleanup{activeTurnMutex_, activeTurn_, cancelState};

        // Ephemeral image staging inside dedicated empty sandbox directory (RAII burn-after-reading).
        ScopedTempFile tempImageGuard;
        std::filesystem::path allowedImagePath;
        const std::filesystem::path sbxDir = ensureSandboxDirectorySafe();
        if (sbxDir.empty()) {
            outError = "无法创建本地 ACP 专用临时沙箱目录。";
            return false;
        }

        if (!req.imageBase64.empty()) {
            std::string b64Payload = req.imageBase64;
            if (const size_t commaPos = b64Payload.find("base64,");
                commaPos != std::string::npos && commaPos < 128U && toLowerAscii(b64Payload.substr(0, 5)) == "data:") {
                b64Payload.erase(0, commaPos + 7U);
            }

            gsize decodedLen = 0;
            guchar* decoded = g_base64_decode(b64Payload.c_str(), &decodedLen);
            if (decoded == nullptr || decodedLen == 0) {
                if (decoded != nullptr) {
                    g_free(decoded);
                }
                outError = "图像 Base64 解码失败。";
                return false;
            }

            const bool isJpeg =
                    (decodedLen >= 3U && decoded[0] == 0xFFU && decoded[1] == 0xD8U && decoded[2] == 0xFFU);
            const uint64_t seq = imageSeq_.fetch_add(1) + 1U;
            const std::string fileName = "img_" + std::to_string(seq) + (isJpeg ? ".jpg" : ".png");
            std::filesystem::path imgPath = sbxDir / makeFsPath(fileName);

            // Register RAII deletion guard BEFORE creating/writing the file so partial writes never leak (fixes P1-08).
            tempImageGuard.path = imgPath;
            const bool wroteOk = writeBinaryFileSecure(imgPath, decoded, static_cast<size_t>(decodedLen));
            g_free(decoded);
            if (!wroteOk) {
                outError = "无法写入临时截图文件至安全沙箱目录。";
                return false;
            }
            allowedImagePath = std::move(imgPath);
        }

        auto failTimeout = [&]() -> bool {
            outError = "本地 CLI 响应超时（" + std::to_string(totalTimeoutMs / 1000) + " 秒）。";
            return false;
        };

        int rem = remainingMs();
        if (rem <= 0) {
            return failTimeout();
        }

        std::shared_ptr<AcpDaemonProcess> daemon;
        std::string err;
        if (!ensureDaemonReadyLocked(spec, std::min(15000, rem), &checkCancelled, daemon, err)) {
            if (checkCancelled()) {
                outError = isShuttingDown_.load() ? "正在退出" : "已取消";
                return false;
            }
            if (remainingMs() <= 0) {
                return failTimeout();
            }
            outError = err;
            outNeedsConfig = classifyNeedsConfig(spec, err, remainingMs());
            return false;
        }

        daemon->drainStaleMessages();

        SessionMetadata meta;
        rem = remainingMs();
        if (rem <= 0) {
            return failTimeout();
        }
        if (!openNewSessionLocked(daemon, std::min(15000, rem), &checkCancelled, meta, err)) {
            if (checkCancelled()) {
                outError = isShuttingDown_.load() ? "正在退出" : "已取消";
                return false;
            }
            stopDaemonLocked();
            rem = remainingMs();
            if (rem <= 0) {
                return failTimeout();
            }
            if (!ensureDaemonReadyLocked(spec, std::min(15000, rem), &checkCancelled, daemon, err) ||
                (rem = remainingMs()) <= 0 ||
                !openNewSessionLocked(daemon, std::min(15000, rem), &checkCancelled, meta, err)) {
                if (checkCancelled()) {
                    outError = isShuttingDown_.load() ? "正在退出" : "已取消";
                    return false;
                }
                if (remainingMs() <= 0) {
                    return failTimeout();
                }
                outError = err;
                outNeedsConfig = classifyNeedsConfig(spec, err, remainingMs());
                return false;
            }
        }

        cancelState->bindSession(daemon, meta.sessionId);
        if (checkCancelled()) {
            outError = isShuttingDown_.load() ? "正在退出" : "已取消";
            return false;
        }

        // Model selection & truthful model badge reporting (fixes P1-03).
        const std::string explicitTrimmed = trimCopy(req.explicitModel);
        if (!explicitTrimmed.empty()) {
            const AcpModelInfo* explicitHit = matchExplicitModel(meta.models, explicitTrimmed);
            const std::string desiredModelId = explicitHit != nullptr ? explicitHit->id : explicitTrimmed;
            if (desiredModelId != meta.currentModelId) {
                rem = remainingMs();
                if (rem <= 0) {
                    return failTimeout();
                }
                JsonValue setModelRes;
                std::string setErr;
                if (!setSessionConfigOptionLocked(daemon, meta.sessionId, "model", desiredModelId,
                                                  std::min(10000, rem), &checkCancelled, setModelRes, setErr)) {
                    if (checkCancelled()) {
                        outError = isShuttingDown_.load() ? "正在退出" : "已取消";
                        return false;
                    }
                    if (remainingMs() <= 0) {
                        return failTimeout();
                    }
                    outError = "无法切换到指定模型 \"" + explicitTrimmed + "\"：" + setErr;
                    return false;
                }
                meta.currentModelId = desiredModelId;
                parseConfigOptionsInto(setModelRes["configOptions"], meta.currentModelId, meta.models, meta.effortCfg);
            }
        } else {
            const AcpModelInfo* routed = routeModelForTier(meta.models, meta.currentModelId, req.tier);
            if (routed != nullptr && !routed->id.empty() && routed->id != meta.currentModelId) {
                rem = remainingMs();
                if (rem <= 0) {
                    return failTimeout();
                }
                JsonValue setModelRes;
                std::string setErr;
                if (setSessionConfigOptionLocked(daemon, meta.sessionId, "model", routed->id, std::min(10000, rem),
                                                 &checkCancelled, setModelRes, setErr)) {
                    meta.currentModelId = routed->id;
                    parseConfigOptionsInto(setModelRes["configOptions"], meta.currentModelId, meta.models,
                                           meta.effortCfg);
                } else if (checkCancelled()) {
                    outError = isShuttingDown_.load() ? "正在退出" : "已取消";
                    return false;
                } else if (remainingMs() <= 0) {
                    return failTimeout();
                }
                // On non-fatal auto-route rejection, meta.currentModelId stays at the server-confirmed model!
            }
        }

        // Adaptive effort alignment: only send session/set_config_option when valid and != currentValue.
        if (meta.effortCfg.present && !meta.effortCfg.allowedValues.empty()) {
            const std::string desiredEffort =
                    !trimCopy(req.desiredEffort).empty() ? req.desiredEffort : defaultEffortForTier(req.tier);
            const std::string alignedEffort = alignEffortToSupported(desiredEffort, meta.effortCfg.allowedValues);
            if (!alignedEffort.empty() && alignedEffort != meta.effortCfg.currentValue) {
                rem = remainingMs();
                if (rem <= 0) {
                    return failTimeout();
                }
                JsonValue setEffortRes;
                std::string setErr;
                if (setSessionConfigOptionLocked(daemon, meta.sessionId, "effort", alignedEffort, std::min(10000, rem),
                                                 &checkCancelled, setEffortRes, setErr)) {
                    parseConfigOptionsInto(setEffortRes["configOptions"], meta.currentModelId, meta.models,
                                           meta.effortCfg);
                } else if (checkCancelled()) {
                    outError = isShuttingDown_.load() ? "正在退出" : "已取消";
                    return false;
                } else if (remainingMs() <= 0) {
                    return failTimeout();
                }
            }
        }

        updateCachedModels(meta.models);

        const AcpModelInfo* confirmedModel = findModelById(meta.models, meta.currentModelId);
        if (confirmedModel != nullptr) {
            outResolvedModelLabel = !confirmedModel->name.empty() ? confirmedModel->name : confirmedModel->id;
        } else if (!meta.currentModelId.empty()) {
            outResolvedModelLabel = meta.currentModelId;
        } else {
            outResolvedModelLabel = "ACP Default";
        }

        if (cbs.onModelResolved) {
            cbs.onModelResolved(outResolvedModelLabel);
        }

        if (checkCancelled()) {
            outError = isShuttingDown_.load() ? "正在退出" : "已取消";
            return false;
        }
        rem = remainingMs();
        if (rem <= 0) {
            return failTimeout();
        }

        // Assemble prompt payload.
        std::string combinedPrompt;
        const std::string sysTrimmed = trimCopy(req.systemPrompt);
        if (!sysTrimmed.empty()) {
            combinedPrompt += sysTrimmed;
            combinedPrompt += "\n\n";
        }
        if (!allowedImagePath.empty()) {
            const std::string imgUtf8 = fsPathToUtf8(allowedImagePath);
            combinedPrompt += "[唯一待读取图像文件]\n";
            combinedPrompt +=
                    "请仅调用一次文件读取工具（Read）读取以下唯一图像文件，严禁访问任何其他路径或调用其他任何工具，读取后直接按要求作答：\n";
            combinedPrompt += imgUtf8;
            combinedPrompt += "\n\n";
        }
        combinedPrompt += req.userPrompt;

        const int64_t promptReqId = daemon->nextId();
        const std::string promptRpc = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(promptReqId) +
                                      ",\"method\":\"session/prompt\",\"params\":{\"sessionId\":\"" +
                                      jsonEscape(meta.sessionId) + "\",\"prompt\":[{\"type\":\"text\",\"text\":\"" +
                                      jsonEscape(combinedPrompt) + "\"}]}}";

        if (!daemon->writeRpcLine(promptRpc, std::min(5000, rem))) {
            stopDaemonLocked();
            outError = "向本地 ACP 守护进程发送 prompt 请求失败。";
            return false;
        }

        struct TrackedToolCall {
            std::string id;
            bool verifiedAllowedPath = false;
        };
        std::vector<TrackedToolCall> trackedToolCalls;

        bool abortReasonSet = false;
        std::string abortReason;
        bool cancelDrainActive = false;
        std::chrono::steady_clock::time_point cancelDrainDeadline{};

        auto triggerTurnAbort = [&](const std::string& reason, bool clearPartialText) {
            if (!abortReasonSet) {
                abortReasonSet = true;
                abortReason = reason;
                if (clearPartialText) {
                    outFullText.clear();
                }
                daemon->sendSessionCancelNonBlocking(meta.sessionId);
                cancelDrainActive = true;
                cancelDrainDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
            }
        };

        for (;;) {
            if (daemon->hasQueueOverflow()) {
                stopDaemonLocked();
                outFullText.clear();
                outError = "本地 CLI 消息队列溢出（超过 32 MiB 安全上限），已中止会话。";
                return false;
            }
            if (daemon->hasProtocolWriteFailure() && !cancelDrainActive) {
                stopDaemonLocked();
                outError = abortReasonSet ? abortReason : "与本地 ACP 守护进程的管道写入中断。";
                return false;
            }

            if (!cancelDrainActive && checkCancelled()) {
                cancelDrainActive = true;
                cancelDrainDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2500);
            }

            const auto now = std::chrono::steady_clock::now();
            if (cancelDrainActive && now >= cancelDrainDeadline) {
                // Stop wedged daemon immediately without wasting 8s synchronously warm-restarting (fixes P1-02).
                stopDaemonLocked();
                if (abortReasonSet) {
                    outError = abortReason;
                } else {
                    outError = isShuttingDown_.load() ? "正在退出" : "已取消";
                }
                return false;
            }

            if (!cancelDrainActive && now >= overallDeadline) {
                daemon->sendSessionCancelNonBlocking(meta.sessionId);
                stopDaemonLocked();
                return failTimeout();
            }

            const auto waitUntil = cancelDrainActive ? cancelDrainDeadline : overallDeadline;
            JsonValue msg;
            if (!daemon->popMessageUntil(waitUntil, msg, 50)) {
                if (!daemon->isAlive()) {
                    std::string crashErr = "本地 ACP 守护进程在推理期间意外退出。";
                    daemon->appendStderrHint(crashErr);
                    stopDaemonLocked();
                    if (abortReasonSet) {
                        outError = abortReason;
                    } else if (checkCancelled()) {
                        outError = isShuttingDown_.load() ? "正在退出" : "已取消";
                    } else {
                        outError = crashErr;
                        outNeedsConfig = classifyNeedsConfig(spec, crashErr, remainingMs());
                    }
                    return false;
                }
                continue;
            }

            if (!msg.isObject()) {
                continue;
            }

            // Gate 1 follow-up: any permission request during a turn immediately trips the sandbox circuit breaker.
            if (msg.hasKey("id") && !msg["id"].isNull() && msg.hasKey("method") && msg["method"].isString()) {
                if (msg["method"].asString() == "session/request_permission") {
                    triggerTurnAbort("安全沙箱已拦截外部权限请求（禁止访问沙箱外文件或执行系统命令）。", true);
                }
                continue;
            }

            // Final response for session/prompt.
            if (msg.hasKey("id") && !msg.hasKey("method") && matchesStrictRpcInt(msg["id"], promptReqId)) {
                if (abortReasonSet) {
                    outError = abortReason;
                    return false;
                }
                if (checkCancelled()) {
                    outError = isShuttingDown_.load() ? "正在退出" : "已取消";
                    return false;
                }
                if (msg.hasKey("error") && !msg["error"].isNull()) {
                    outError = "本地 CLI 推理失败：" + msg["error"]["message"].asString("未知协议错误");
                    outNeedsConfig = classifyNeedsConfig(spec, outError, remainingMs());
                    return false;
                }

                // Ensure every vision tool call actually presented and verified its allowedImagePath before end_turn.
                for (const auto& tc: trackedToolCalls) {
                    if (!tc.verifiedAllowedPath) {
                        outFullText.clear();
                        outError = "安全沙箱已拦截未申报目标路径的工具调用。";
                        return false;
                    }
                }

                const JsonValue& resObj = msg["result"];
                if (!resObj.isObject()) {
                    outError = "本地 CLI 返回了非法的 prompt 结果对象。";
                    return false;
                }
                const std::string stopReason = toLowerAscii(trimCopy(resObj["stopReason"].asString()));
                if (stopReason == "end_turn") {
                    return true;
                }
                if (stopReason == "cancelled") {
                    outError = "已取消";
                    return false;
                }
                if (stopReason == "max_tokens") {
                    const std::string truncNotice = "\n\n[提示：模型输出达到长度上限已截断]";
                    if (outFullText.size() + truncNotice.size() <= kMaxOutputTextBytes) {
                        outFullText += truncNotice;
                    }
                    if (cbs.onTextDelta) {
                        cbs.onTextDelta(truncNotice);
                    }
                    outResolvedModelLabel += " · 输出已截断";
                    if (cbs.onModelResolved) {
                        cbs.onModelResolved(outResolvedModelLabel);
                    }
                    return true;
                }

                outError = "本地 CLI 未正常完成生成（stopReason=" +
                           (stopReason.empty() ? std::string("missing") : stopReason) + "）。";
                return false;
            }

            if (msg["method"].asString() != "session/update") {
                continue;
            }

            const JsonValue& params = msg["params"];
            const std::string msgSid = params["sessionId"].asString();
            if (!msgSid.empty() && msgSid != meta.sessionId) {
                continue;
            }

            const JsonValue& upd = params.hasKey("update") ? params["update"] : params;
            if (!upd.isObject()) {
                continue;
            }
            const std::string updateKind = upd["sessionUpdate"].asString();

            // Gate 2: Deep recursive tool_call / tool_call_update inspection.
            if (updateKind == "tool_call" || updateKind == "tool_call_update") {
                if (allowedImagePath.empty()) {
                    triggerTurnAbort("安全沙箱已拦截工具调用：纯文本模式下严禁读取本地文件或执行任何工具。", true);
                    continue;
                }

                const std::string toolKind = toLowerAscii(trimCopy(upd["kind"].asString()));
                if (!toolKind.empty() && toolKind != "read") {
                    triggerTurnAbort("安全沙箱已拦截非只读工具调用（kind=" + toolKind + "）。", true);
                    continue;
                }

                std::string tcId = trimCopy(upd["toolCallId"].asString());
                if (tcId.empty()) {
                    if (updateKind == "tool_call" || trackedToolCalls.empty()) {
                        tcId = "__anon_" + std::to_string(trackedToolCalls.size() + 1U);
                    } else {
                        tcId = trackedToolCalls.back().id;
                    }
                }

                TrackedToolCall* tracked = nullptr;
                for (auto& entry: trackedToolCalls) {
                    if (entry.id == tcId) {
                        tracked = &entry;
                        break;
                    }
                }
                if (tracked == nullptr) {
                    if (trackedToolCalls.size() >= 2U) {
                        triggerTurnAbort("安全沙箱已拦截超限工具调用（单次识图读取次数超过上限 2 次）。", true);
                        continue;
                    }
                    trackedToolCalls.push_back(TrackedToolCall{tcId, false});
                    tracked = &trackedToolCalls.back();
                }

                std::vector<std::string> extractedStrings;
                if (upd.hasKey("rawInput")) {
                    collectRecursiveToolStrings(upd["rawInput"], extractedStrings);
                }
                if (upd.hasKey("locations")) {
                    collectRecursiveToolStrings(upd["locations"], extractedStrings);
                }

                bool violated = false;
                for (const auto& s: extractedStrings) {
                    if (isEquivalentToAllowedImage(s, sbxDir, allowedImagePath)) {
                        tracked->verifiedAllowedPath = true;
                    } else if (stringHasPathTraits(s)) {
                        violated = true;
                        break;
                    }
                }

                if (violated) {
                    triggerTurnAbort("安全沙箱已拦截越界路径读取：仅允许访问本次会话唯一临时图像。", true);
                    continue;
                }

                const std::string tcStatus = toLowerAscii(trimCopy(upd["status"].asString()));
                if ((tcStatus == "completed" || tcStatus == "done") && !tracked->verifiedAllowedPath) {
                    triggerTurnAbort("安全沙箱已拦截未携带合法沙箱图像路径的读取调用。", true);
                    continue;
                }
                continue;
            }

            if (cancelDrainActive || abortReasonSet) {
                continue;
            }

            if (updateKind == "agent_thought_chunk") {
                std::string delta = upd["content"]["text"].asString();
                if (delta.empty()) {
                    delta = upd["text"].asString();
                }
                if (!delta.empty() && cbs.onReasoningDelta) {
                    cbs.onReasoningDelta(delta);
                }
            } else if (updateKind == "agent_message_chunk") {
                std::string delta = upd["content"]["text"].asString();
                if (delta.empty()) {
                    delta = upd["text"].asString();
                }
                if (!delta.empty()) {
                    if (outFullText.size() + delta.size() > kMaxOutputTextBytes) {
                        triggerTurnAbort("本地 CLI 单次输出超过 4 MiB 安全上限，已中止生成。", false);
                        continue;
                    }
                    outFullText += delta;
                    if (cbs.onTextDelta) {
                        cbs.onTextDelta(delta);
                    }
                }
            }
        }
    }

    void shutdown() { shutdownInternal(); }

private:
    mutable std::mutex cacheMutex_;
    std::vector<AcpModelInfo> cachedModels_;

    std::mutex activeTurnMutex_;
    std::shared_ptr<ActiveTurnCancelState> activeTurn_;

    mutable std::mutex sandboxMutex_;
    std::filesystem::path sandboxDir_;
    bool staleSandboxSwept_ = false;

    std::timed_mutex runMutex_;
    std::shared_ptr<AcpDaemonProcess> daemon_;
    std::atomic<uint64_t> imageSeq_{0};
    static constexpr int64_t kDaemonIdleTimeoutMs = 180000;  // 3 minutes idle auto-sleep

    std::atomic<bool> isShuttingDown_{false};
    std::atomic<bool> permanentlyDestroyed_{false};
    std::atomic<int> activeOps_{0};
    std::atomic<int64_t> lastActiveSteadyMs_{0};
    std::mutex idleMu_;
    std::condition_variable idleCv_;
    std::thread idleThread_;
    bool idleThreadStarted_ = false;
    bool idleStopRequested_ = false;

    static int64_t steadyNowMs() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::steady_clock::now().time_since_epoch())
                .count();
    }

    struct ActiveOpGuard {
        AcpCliRuntime& rt;
        explicit ActiveOpGuard(AcpCliRuntime& r): rt(r) {
            rt.activeOps_.fetch_add(1, std::memory_order_relaxed);
            rt.lastActiveSteadyMs_.store(steadyNowMs(), std::memory_order_relaxed);
        }
        ~ActiveOpGuard() {
            rt.lastActiveSteadyMs_.store(steadyNowMs(), std::memory_order_relaxed);
            rt.activeOps_.fetch_sub(1, std::memory_order_relaxed);
        }
    };

    void ensureIdleReaperStarted() {
        std::lock_guard<std::mutex> lk(idleMu_);
        if (idleThreadStarted_ || permanentlyDestroyed_.load()) {
            return;
        }
        idleStopRequested_ = false;
        idleThreadStarted_ = true;
        idleThread_ = std::thread([this]() {
            while (true) {
                {
                    std::unique_lock<std::mutex> waitLk(idleMu_);
                    if (idleCv_.wait_for(waitLk, std::chrono::seconds(30),
                                         [this]() { return idleStopRequested_ || permanentlyDestroyed_.load(); })) {
                        break;
                    }
                }
                if (isShuttingDown_.load() || permanentlyDestroyed_.load()) {
                    continue;
                }
                if (activeOps_.load(std::memory_order_relaxed) != 0) {
                    continue;
                }
                const int64_t elapsed = steadyNowMs() - lastActiveSteadyMs_.load(std::memory_order_relaxed);
                if (elapsed < kDaemonIdleTimeoutMs) {
                    continue;
                }
                std::unique_lock<std::timed_mutex> runLock(runMutex_, std::try_to_lock);
                if (!runLock.owns_lock()) {
                    continue;
                }
                const int64_t elapsedLocked = steadyNowMs() - lastActiveSteadyMs_.load(std::memory_order_relaxed);
                if (!isShuttingDown_.load() && !permanentlyDestroyed_.load() &&
                    activeOps_.load(std::memory_order_relaxed) == 0 && elapsedLocked >= kDaemonIdleTimeoutMs &&
                    daemon_ != nullptr) {
                    stopDaemonLocked();
                }
            }
        });
    }

    void stopIdleReaper() {
        std::thread toJoin;
        {
            std::lock_guard<std::mutex> lk(idleMu_);
            if (!idleThreadStarted_) {
                return;
            }
            idleStopRequested_ = true;
            idleThreadStarted_ = false;
            toJoin = std::move(idleThread_);
        }
        idleCv_.notify_all();
        if (toJoin.joinable()) {
            toJoin.join();
        }
    }

    void shutdownInternal() {
        isShuttingDown_.store(true);
        {
            std::shared_ptr<ActiveTurnCancelState> turn;
            {
                std::lock_guard<std::mutex> lk(activeTurnMutex_);
                turn = activeTurn_;
            }
            if (turn) {
                turn->requestCancel();
            }
        }
        stopIdleReaper();
        {
            std::lock_guard<std::timed_mutex> runLock(runMutex_);
            stopDaemonLocked();
            cleanupSandboxDirectorySafe();
            if (!permanentlyDestroyed_.load()) {
                isShuttingDown_.store(false);
            }
        }
    }

    void updateCachedModels(const std::vector<AcpModelInfo>& models) {
        if (models.empty()) {
            return;
        }
        std::lock_guard<std::mutex> lk(cacheMutex_);
        cachedModels_ = models;
    }

    static std::string formatModelLabel(const AcpModelInfo* m) {
        if (m == nullptr) {
            return {};
        }
        return !m->name.empty() ? m->name : m->id;
    }

    static void populateResolvedLabels(AcpCliStatus& st, const std::string& currentModelId) {
        if (st.models.empty()) {
            return;
        }
        std::string curId = currentModelId;
        if (curId.empty()) {
            for (const auto& m: st.models) {
                if (m.isDefault) {
                    curId = m.id;
                    break;
                }
            }
        }
        st.resolvedFastModel = formatModelLabel(routeModelForTier(st.models, curId, AcpRouteTier::FastText));
        st.resolvedProModel = formatModelLabel(routeModelForTier(st.models, curId, AcpRouteTier::ProReasoning));
        st.resolvedVisionModel = formatModelLabel(routeModelForTier(st.models, curId, AcpRouteTier::VisionFast));
    }

    static std::filesystem::path computeBaseTempDirectory() {
#ifdef _WIN32
        wchar_t tmpBuf[MAX_PATH + 1]{};
        const DWORD len = GetTempPathW(MAX_PATH + 1, tmpBuf);
        if (len > 0 && len <= MAX_PATH) {
            wchar_t longBuf[32768]{};
            const DWORD longLen = GetLongPathNameW(tmpBuf, longBuf, 32768);
            if (longLen > 0 && longLen < 32768) {
                return std::filesystem::path(std::wstring(longBuf, static_cast<size_t>(longLen)));
            }
            return std::filesystem::path(std::wstring(tmpBuf, static_cast<size_t>(len)));
        }
        std::error_code ec;
        return std::filesystem::temp_directory_path(ec);
#else
        const gchar* tmpDir = g_get_tmp_dir();
        if (tmpDir == nullptr || *tmpDir == '\0') {
            return {};
        }
        return std::filesystem::path(tmpDir);
#endif
    }

    static std::filesystem::path computeSandboxDirectoryPath(const std::filesystem::path& baseTemp) {
        if (baseTemp.empty()) {
            return {};
        }
#ifdef _WIN32
        const std::wstring dirName = L"xournalpp_acp_sbx_" + std::to_wstring(GetCurrentProcessId());
        return baseTemp / dirName;
#else
        const std::string dirName = "xournalpp_acp_sbx_" + std::to_string(static_cast<long long>(getpid()));
        return baseTemp / dirName;
#endif
    }

    std::filesystem::path ensureSandboxDirectorySafe() {
        std::lock_guard<std::mutex> lk(sandboxMutex_);
        const std::filesystem::path baseTemp = computeBaseTempDirectory();
        if (!staleSandboxSwept_ && !baseTemp.empty()) {
            staleSandboxSwept_ = true;
            sweepStaleSandboxDirectories(baseTemp);
        }
        const std::filesystem::path dir = computeSandboxDirectoryPath(baseTemp);
        if (dir.empty()) {
            return {};
        }
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        if (ec && !std::filesystem::is_directory(dir, ec)) {
            return {};
        }
        sandboxDir_ = dir;
        return dir;
    }

    void cleanupSandboxDirectorySafe() {
        std::lock_guard<std::mutex> lk(sandboxMutex_);
        const std::filesystem::path dir =
                !sandboxDir_.empty() ? sandboxDir_ : computeSandboxDirectoryPath(computeBaseTempDirectory());
        if (!dir.empty()) {
            std::error_code ec;
            const std::filesystem::file_status st = std::filesystem::symlink_status(dir, ec);
            if (!ec && !std::filesystem::is_symlink(st) && std::filesystem::is_directory(st)) {
                std::filesystem::remove_all(dir, ec);
            }
        }
        sandboxDir_.clear();
    }

    void stopDaemonLocked() {
        if (daemon_) {
            daemon_->forceStop();
            daemon_.reset();
        }
    }

    bool ensureDaemonReadyLocked(const ResolvedCliSpec& spec, int timeoutMs,
                                 const std::function<bool()>* checkCancelled,
                                 std::shared_ptr<AcpDaemonProcess>& outDaemon, std::string& errOut) {
        if (timeoutMs <= 0) {
            errOut = "本地 CLI 启动超时。";
            return false;
        }
        if (daemon_ && daemon_->isInitialized() && daemon_->argv() == spec.serveArgv) {
            outDaemon = daemon_;
            return true;
        }
        stopDaemonLocked();

        auto proc = std::make_shared<AcpDaemonProcess>(spec.serveArgv);
        if (!proc->start(errOut)) {
            return false;
        }
        if (!proc->initializeHandshake(timeoutMs, checkCancelled, errOut)) {
            proc->forceStop();
            return false;
        }
        daemon_ = proc;
        outDaemon = proc;
        lastActiveSteadyMs_.store(steadyNowMs(), std::memory_order_relaxed);
        ensureIdleReaperStarted();
        return true;
    }

    bool openNewSessionLocked(const std::shared_ptr<AcpDaemonProcess>& daemon, int timeoutMs,
                              const std::function<bool()>* checkCancelled, SessionMetadata& outMeta,
                              std::string& errOut) {
        if (timeoutMs <= 0) {
            errOut = "等待 ACP session/new 响应超时。";
            return false;
        }
        const std::filesystem::path sbx = ensureSandboxDirectorySafe();
        if (sbx.empty()) {
            errOut = "无法准备本地 ACP 安全沙箱目录。";
            return false;
        }

        const int64_t reqId = daemon->nextId();
        const std::string msg = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(reqId) +
                                ",\"method\":\"session/new\",\"params\":{\"cwd\":\"" +
                                jsonEscape(fsPathToUtf8(sbx)) + "\",\"mcpServers\":[]}}";

        if (!daemon->writeRpcLine(msg, std::min(timeoutMs, 3000))) {
            errOut = "发送 ACP session/new 请求失败。";
            daemon->appendStderrHint(errOut);
            return false;
        }

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        while (std::chrono::steady_clock::now() < deadline) {
            if (checkCancelled != nullptr && (*checkCancelled)()) {
                errOut = "已取消";
                return false;
            }
            if (daemon->hasFatalProtocolError()) {
                errOut = "ACP 协议流异常或消息队列溢出。";
                return false;
            }
            JsonValue incoming;
            if (!daemon->popMessageUntil(deadline, incoming, 50)) {
                if (!daemon->isAlive()) {
                    errOut = "本地 ACP 守护进程在创建会话时退出。";
                    daemon->appendStderrHint(errOut);
                    return false;
                }
                continue;
            }
            if (incoming.isObject() && incoming.hasKey("id") && !incoming.hasKey("method") &&
                matchesStrictRpcInt(incoming["id"], reqId)) {
                if (incoming.hasKey("error") && !incoming["error"].isNull()) {
                    errOut = "创建 ACP 会话失败：" + incoming["error"]["message"].asString("未知错误");
                    return false;
                }
                if (!incoming["result"].isObject()) {
                    errOut = "ACP session/new 返回了非法的结果结构。";
                    return false;
                }
                outMeta = parseSessionNewResult(incoming["result"]);
                if (outMeta.sessionId.empty()) {
                    errOut = "ACP session/new 未返回有效的 sessionId。";
                    return false;
                }
                return true;
            }
        }

        errOut = "等待 ACP session/new 响应超时。";
        daemon->appendStderrHint(errOut);
        return false;
    }

    bool setSessionConfigOptionLocked(const std::shared_ptr<AcpDaemonProcess>& daemon, const std::string& sessionId,
                                      const std::string& configId, const std::string& value, int timeoutMs,
                                      const std::function<bool()>* checkCancelled, JsonValue& outResult,
                                      std::string& errOut) {
        if (timeoutMs <= 0) {
            errOut = "等待 session/set_config_option 响应超时。";
            return false;
        }
        const int64_t reqId = daemon->nextId();
        const std::string msg = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(reqId) +
                                ",\"method\":\"session/set_config_option\",\"params\":{\"sessionId\":\"" +
                                jsonEscape(sessionId) + "\",\"configId\":\"" + jsonEscape(configId) +
                                "\",\"value\":\"" + jsonEscape(value) + "\"}}";

        if (!daemon->writeRpcLine(msg, std::min(timeoutMs, 3000))) {
            errOut = "发送 session/set_config_option 失败。";
            return false;
        }

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        while (std::chrono::steady_clock::now() < deadline) {
            if (checkCancelled != nullptr && (*checkCancelled)()) {
                errOut = "已取消";
                return false;
            }
            if (daemon->hasFatalProtocolError()) {
                errOut = "ACP 协议流异常或消息队列溢出。";
                return false;
            }
            JsonValue incoming;
            if (!daemon->popMessageUntil(deadline, incoming, 50)) {
                if (!daemon->isAlive()) {
                    errOut = "ACP 守护进程在切换配置时退出。";
                    return false;
                }
                continue;
            }
            if (incoming.isObject() && incoming.hasKey("id") && !incoming.hasKey("method") &&
                matchesStrictRpcInt(incoming["id"], reqId)) {
                if (incoming.hasKey("error") && !incoming["error"].isNull()) {
                    errOut = incoming["error"]["message"].asString("设置配置项失败");
                    return false;
                }
                outResult = incoming["result"];
                return true;
            }
        }

        errOut = "等待 session/set_config_option 响应超时。";
        return false;
    }

    bool classifyNeedsConfig(const ResolvedCliSpec& spec, const std::string& errText, int budgetMs) const {
        if (textIndicatesLoginRequired(errText)) {
            return true;
        }
        if (spec.isDoubao && budgetMs >= 1500) {
            const ShortCmdResult authRes =
                    runShortProcessClosedStdin({spec.exePath, "auth", "status", "--verify"}, std::min(4000, budgetMs));
            if (authRes.launched && !authRes.timedOut &&
                (authRes.exitCode == 4 || authRes.exitCode != 0 ||
                 textIndicatesLoginRequired(authRes.combinedOutput))) {
                return true;
            }
        }
        return false;
    }
};

AcpCliRuntime& runtimeSingleton() {
    // Intentionally heap-leaked so overdue detached worker threads never touch a destroyed runtime mutex at exit.
    static AcpCliRuntime* rt = new AcpCliRuntime();
    return *rt;
}

}  // namespace

// ============================================================================
// Public AcpCliClient Facade
// ============================================================================

AcpCliClient& AcpCliClient::instance() {
    static AcpCliClient inst;
    return inst;
}

AcpCliStatus AcpCliClient::probeStatus(const std::string& customCliCommand, bool queryModels) {
    try {
        return runtimeSingleton().probeStatus(customCliCommand, queryModels);
    } catch (const std::exception& e) {
        AcpCliStatus st;
        st.statusMessage = std::string("探测本地 CLI 时发生异常：") + e.what();
        return st;
    } catch (...) {
        AcpCliStatus st;
        st.statusMessage = "探测本地 CLI 时发生未知异常。";
        return st;
    }
}

std::vector<AcpModelInfo> AcpCliClient::getCachedModels() const {
    try {
        return runtimeSingleton().getCachedModels();
    } catch (...) {
        return {};
    }
}

bool AcpCliClient::launchInteractiveLogin(const std::string& customCliCommand, std::string& errOut) {
    errOut.clear();
    try {
        const ResolvedCliSpec spec = resolveCliCommand(customCliCommand);
        if (!spec.ok) {
            errOut = spec.errorMessage;
            return false;
        }

#ifdef _WIN32
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};

        const std::wstring wExe = utf8ToWide(spec.loginArgv[0]);
        std::wstring cmdLine = buildWin32CommandLine(spec.loginArgv);

        std::lock_guard<std::mutex> spawnLock(spawnHandleMutex());
        const BOOL ok = CreateProcessW(wExe.c_str(), cmdLine.data(), nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE,
                                       nullptr, nullptr, &si, &pi);
        const DWORD errCode = ok ? 0U : GetLastError();
        if (!ok) {
            errOut = "无法打开独立登录终端窗口（Win32 错误码 " + std::to_string(errCode) +
                     "）。请手动在终端运行：\"" + spec.exePath + "\" login";
            return false;
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return true;
#else
        struct TerminalCandidate {
            const char* bin;
            const char* execFlag;
        };
        static constexpr TerminalCandidate kTerminals[] = {
                {"x-terminal-emulator", "-e"},
                {"gnome-terminal", "--"},
                {"konsole", "-e"},
                {"xfce4-terminal", "-x"},
                {"xterm", "-e"},
        };

        for (const auto& term: kTerminals) {
            gchar* termPath = g_find_program_in_path(term.bin);
            if (termPath == nullptr) {
                continue;
            }
            std::string termBin(termPath);
            g_free(termPath);

            std::vector<std::string> fullArgs;
            fullArgs.push_back(termBin);
            fullArgs.emplace_back(term.execFlag);
            for (const auto& a: spec.loginArgv) {
                fullArgs.push_back(a);
            }

            std::vector<gchar*> cArgv;
            cArgv.reserve(fullArgs.size() + 1);
            for (const auto& s: fullArgs) {
                cArgv.push_back(const_cast<gchar*>(s.c_str()));
            }
            cArgv.push_back(nullptr);

            GError* gerr = nullptr;
            std::lock_guard<std::mutex> spawnLock(spawnHandleMutex());
            if (g_spawn_async(nullptr, cArgv.data(), nullptr, G_SPAWN_DEFAULT, nullptr, nullptr, nullptr, &gerr)) {
                return true;
            }
            if (gerr != nullptr) {
                g_error_free(gerr);
            }
        }

        errOut = "未找到图形终端启动器，请在系统终端手动运行：\"" + spec.exePath + "\" login";
        return false;
#endif
    } catch (const std::exception& e) {
        errOut = std::string("启动扫码登录失败：") + e.what();
        return false;
    } catch (...) {
        errOut = "启动扫码登录时发生未知异常。";
        return false;
    }
}

bool AcpCliClient::runPrompt(const AcpPromptRequest& req,
                             const AcpStreamCallbacks& cbs,
                             const std::function<bool()>& isCancelled,
                             const std::function<void(std::function<void()>)>& registerCancelFn,
                             std::string& outFullText,
                             std::string& outResolvedModelLabel,
                             std::string& outError,
                             bool& outNeedsConfig) {
    try {
        return runtimeSingleton().runPrompt(req, cbs, isCancelled, registerCancelFn, outFullText, outResolvedModelLabel,
                                            outError, outNeedsConfig);
    } catch (const std::exception& e) {
        outFullText.clear();
        outError = std::string("本地 CLI 运行异常：") + e.what();
        outNeedsConfig = false;
        return false;
    } catch (...) {
        outFullText.clear();
        outError = "本地 CLI 运行时发生未知异常。";
        outNeedsConfig = false;
        return false;
    }
}

void AcpCliClient::shutdown() {
    try {
        runtimeSingleton().shutdown();
    } catch (...) {
    }
}

}  // namespace AcademicTranslate
