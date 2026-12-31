#include "TranslationEngine.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <random>
#include <sstream>
#include <thread>
#include <utility>
#include <vector>

#include <glib.h>

#include "AcpCliClient.h"
#include "LocalAcademicStore.h"
#include "Win32DpapiSecret.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>
#endif

namespace AcademicTranslate {

namespace {

const std::vector<ProviderPreset> kPresets = {
        {"ai_assistant", "AI 学术精翻", "", "", "", false, true, false},
        {"smart_free", "在线翻译 + 本地词库", "", "", "", true, false, false},
        {"edge_free", "Edge 在线翻译", "", "", "", true, false, false},
        {"offline_local", "仅本地（词块直译/词库）", "", "", "", true, false, false},
        {"deepseek", "DeepSeek 学术", "https://api.deepseek.com/chat/completions", "deepseek-chat", "", false, false,
         true},
        {"qwen", "通义千问 (百炼)", "https://dashscope.aliyuncs.com/compatible-mode/v1/chat/completions", "qwen-plus",
         "qwen-vl-max", false, true, true},
        {"siliconflow", "硅基流动", "https://api.siliconflow.cn/v1/chat/completions", "Qwen/Qwen2.5-7B-Instruct",
         "Qwen/Qwen3-VL-32B-Instruct", false, true, true},
        {"gemini", "Google Gemini", "https://generativelanguage.googleapis.com/v1beta/openai/chat/completions",
         "gemini-2.5-flash", "gemini-2.5-flash", false, true, true},
        {"baidu", "百度翻译 API", "https://fanyi-api.baidu.com/api/trans/vip/translate", "", "", true, false, true},
        {"youdao", "有道智云 API", "https://openapi.youdao.com/api", "", "", true, false, true},
        {"ollama", "本地 Ollama", "http://127.0.0.1:11434/v1/chat/completions", "qwen2.5:7b", "qwen2.5vl:7b", false,
         true, false},
        {"local_acp", "本地 CLI 智能体 (ACP · 免 Key)", "", "", "", false, true, false},
        {"custom_openai", "自定义 OpenAI", "https://api.deepseek.com/chat/completions", "deepseek-chat", "", false,
         true, false},
};

const std::vector<AiProviderPreset> kAiPresets = {
        {"siliconflow", "硅基流动（推荐 · 单 Key 双模型）", "硅基流动",
         "https://api.siliconflow.cn/v1/chat/completions", "deepseek-ai/DeepSeek-V3",
         "Qwen/Qwen3-VL-32B-Instruct", true, true},
        {"local_acp", "本地 CLI 智能体（豆包 ACP · 免 Key）", "本地 CLI", "", "", "", true, false},
        {"gemini", "Google Gemini", "Gemini",
         "https://generativelanguage.googleapis.com/v1beta/openai/chat/completions", "gemini-2.5-flash",
         "gemini-2.5-flash", true, true},
        {"qwen", "阿里云百炼（通义千问）", "通义千问",
         "https://dashscope.aliyuncs.com/compatible-mode/v1/chat/completions", "qwen-plus", "qwen-vl-max", true,
         true},
        {"deepseek", "DeepSeek 官方（仅文本）", "DeepSeek", "https://api.deepseek.com/chat/completions",
         "deepseek-chat", "", false, true},
        {"ollama", "本地 Ollama（免 Key 端口）", "Ollama", "http://127.0.0.1:11434/v1/chat/completions",
         "qwen3-vl:4b", "qwen3-vl:4b", true, false},
        {"custom_openai", "自定义 OpenAI 接口", "自定义", "https://api.openai.com/v1/chat/completions", "gpt-4o-mini",
         "gpt-4o-mini", true, false},
};

std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (unsigned char c: s) {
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
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

std::string urlEncode(const std::string& s) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 2);
    for (unsigned char c: s) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
            c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[(c >> 4U) & 0x0FU]);
            out.push_back(kHex[c & 0x0FU]);
        }
    }
    return out;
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

uint32_t parseHex4(const std::string& s, size_t pos, bool& ok) {
    ok = false;
    if (pos + 4 > s.size()) {
        return 0;
    }
    uint32_t val = 0;
    for (size_t i = 0; i < 4; ++i) {
        char c = s[pos + i];
        val <<= 4U;
        if (c >= '0' && c <= '9') {
            val |= static_cast<uint32_t>(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            val |= static_cast<uint32_t>(10 + c - 'a');
        } else if (c >= 'A' && c <= 'F') {
            val |= static_cast<uint32_t>(10 + c - 'A');
        } else {
            return 0;
        }
    }
    ok = true;
    return val;
}

/// Minimal RFC 8259 JSON string decoder starting at the opening quote `pos`.
bool parseJsonStringAt(const std::string& json, size_t& pos, std::string& out) {
    out.clear();
    if (pos >= json.size() || json[pos] != '"') {
        return false;
    }
    ++pos;
    while (pos < json.size()) {
        char c = json[pos++];
        if (c == '"') {
            return true;
        }
        if (c == '\\') {
            if (pos >= json.size()) {
                return false;
            }
            char esc = json[pos++];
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
                    bool ok1 = false;
                    uint32_t u1 = parseHex4(json, pos, ok1);
                    if (!ok1) {
                        return false;
                    }
                    pos += 4;
                    if (u1 >= 0xD800U && u1 <= 0xDBFFU && pos + 6 <= json.size() && json[pos] == '\\' &&
                        json[pos + 1] == 'u') {
                        bool ok2 = false;
                        uint32_t u2 = parseHex4(json, pos + 2, ok2);
                        if (ok2 && u2 >= 0xDC00U && u2 <= 0xDFFFU) {
                            pos += 6;
                            uint32_t cp = 0x10000U + (((u1 - 0xD800U) << 10U) | (u2 - 0xDC00U));
                            appendUtf8Codepoint(out, cp);
                            break;
                        }
                    }
                    appendUtf8Codepoint(out, u1);
                    break;
                }
                default:
                    out.push_back(esc);
                    break;
            }
        } else {
            out.push_back(c);
        }
    }
    return false;
}

/// Finds first string value matching `"key": "..."` within `[startPos, endPos)`.
/// Skips JSON string literals so escaped tokens inside values cannot masquerade as keys,
/// and returns false immediately on `"key": null` instead of scanning into later fields.
bool findJsonStringField(const std::string& json, const std::string& key, std::string& outVal, size_t startPos = 0,
                         size_t endPos = std::string::npos) {
    outVal.clear();
    const size_t limit = std::min(endPos, json.size());
    size_t i = startPos;
    while (i < limit) {
        if (json[i] != '"') {
            ++i;
            continue;
        }
        size_t strPos = i;
        std::string token;
        if (!parseJsonStringAt(json, strPos, token)) {
            return false;
        }
        i = strPos;
        if (token != key) {
            continue;
        }
        size_t after = i;
        while (after < limit && std::isspace(static_cast<unsigned char>(json[after]))) {
            ++after;
        }
        if (after >= limit || json[after] != ':') {
            continue;
        }
        ++after;
        while (after < limit && std::isspace(static_cast<unsigned char>(json[after]))) {
            ++after;
        }
        if (after >= limit) {
            return false;
        }
        if (json[after] == '"') {
            return parseJsonStringAt(json, after, outVal);
        }
        if (json[after] == 'n') {
            outVal.clear();
            return false;
        }
        i = after;
    }
    return false;
}

/// Finds the matching closing brace index (exclusive) for the JSON object starting at `braceOpen`.
size_t findMatchingJsonObjectEnd(const std::string& json, size_t braceOpen) {
    if (braceOpen >= json.size() || json[braceOpen] != '{') {
        return json.size();
    }
    int depth = 0;
    size_t i = braceOpen;
    while (i < json.size()) {
        const char c = json[i];
        if (c == '"') {
            std::string dummy;
            if (!parseJsonStringAt(json, i, dummy)) {
                return json.size();
            }
            continue;
        }
        if (c == '{') {
            ++depth;
        } else if (c == '}') {
            --depth;
            if (depth == 0) {
                return i;
            }
        }
        ++i;
    }
    return json.size();
}

/// Extracts all string elements from a JSON string array matching `"key": ["...", "..."]`.
std::vector<std::string> findJsonStringArray(const std::string& json, const std::string& key) {
    std::vector<std::string> res;
    const std::string needle = "\"" + key + "\"";
    size_t p = json.find(needle);
    if (p == std::string::npos) {
        return res;
    }
    p = json.find('[', p + needle.size());
    if (p == std::string::npos) {
        return res;
    }
    ++p;
    while (p < json.size()) {
        while (p < json.size() && (std::isspace(static_cast<unsigned char>(json[p])) || json[p] == ',')) {
            ++p;
        }
        if (p >= json.size() || json[p] == ']') {
            break;
        }
        if (json[p] == '"') {
            std::string item;
            if (parseJsonStringAt(json, p, item)) {
                res.push_back(std::move(item));
            } else {
                break;
            }
        } else {
            break;
        }
    }
    return res;
}

/// Extracts SSE delta content inside OpenAI streaming chunk: `"delta": { ... "content": "..." }`.
bool extractSseDeltaContent(const std::string& payload, std::string& outDelta) {
    outDelta.clear();
    const char* targets[2] = {"\"delta\"", "\"message\""};
    for (const char* key: targets) {
        size_t pos = payload.find(key);
        if (pos == std::string::npos) {
            continue;
        }
        const size_t colon = payload.find(':', pos + std::char_traits<char>::length(key));
        if (colon == std::string::npos) {
            continue;
        }
        size_t braceOpen = colon + 1;
        while (braceOpen < payload.size() && std::isspace(static_cast<unsigned char>(payload[braceOpen]))) {
            ++braceOpen;
        }
        if (braceOpen < payload.size() && payload[braceOpen] == '{') {
            const size_t braceClose = findMatchingJsonObjectEnd(payload, braceOpen);
            return findJsonStringField(payload, "content", outDelta, braceOpen + 1, braceClose);
        }
    }
    return false;
}

/// Extracts trailing incomplete UTF-8 sequence bytes so UI never receives torn multi-byte chars.
std::string splitValidUtf8Chunk(std::string& utf8TailBuffer, const std::string& newBytes) {
    utf8TailBuffer.append(newBytes);
    if (utf8TailBuffer.empty()) {
        return {};
    }
    const char* endPtr = nullptr;
    if (g_utf8_validate(utf8TailBuffer.data(), static_cast<gssize>(utf8TailBuffer.size()), &endPtr)) {
        std::string ready = std::move(utf8TailBuffer);
        utf8TailBuffer.clear();
        return ready;
    }
    const size_t validLen = endPtr ? static_cast<size_t>(endPtr - utf8TailBuffer.data()) : 0;
    const size_t rem = utf8TailBuffer.size() - validLen;
    // Keep up to 3 trailing bytes if they could be the prefix of an incomplete UTF-8 character.
    if (rem <= 3 && (static_cast<unsigned char>(utf8TailBuffer[validLen]) & 0xC0U) == 0xC0U) {
        std::string ready = utf8TailBuffer.substr(0, validLen);
        utf8TailBuffer.erase(0, validLen);
        return ready;
    }
    // Truly invalid byte: emit sanitized copy and clear tail
    gchar* safe = g_utf8_make_valid(utf8TailBuffer.data(), static_cast<gssize>(utf8TailBuffer.size()));
    std::string ready = safe ? safe : "";
    g_free(safe);
    utf8TailBuffer.clear();
    return ready;
}

/// UTF-32 codepoint-accurate truncate() required by Youdao Zhiyun API v3.
std::string youdaoTruncate(const std::string& utf8) {
    std::vector<std::string> chars;
    const char* cur = utf8.c_str();
    const char* end = cur + utf8.size();
    while (cur < end) {
        const char* next = g_utf8_next_char(cur);
        if (next > end) {
            next = end;
        }
        chars.emplace_back(cur, static_cast<size_t>(next - cur));
        cur = next;
    }
    if (chars.size() <= 20) {
        return utf8;
    }
    std::string out;
    for (size_t i = 0; i < 10; ++i) {
        out += chars[i];
    }
    out += std::to_string(chars.size());
    for (size_t i = chars.size() - 10; i < chars.size(); ++i) {
        out += chars[i];
    }
    return out;
}

std::string randomSalt() {
    static std::mt19937_64 rng(static_cast<uint64_t>(
            std::chrono::high_resolution_clock::now().time_since_epoch().count()));
    return std::to_string(rng() % 900000000ULL + 100000000ULL);
}

std::string buildSessionGlossarySig(const std::vector<std::pair<std::string, std::string>>& g) {
    if (g.empty()) return {};
    std::string s;
    for (const auto& [k, v]: g) {
        s += k;
        s.push_back('=');
        s += v;
        s.push_back(';');
    }
    return TranslateCrypto::sha256Hex(s).substr(0, 12);
}

std::string appendMatchedTermsFooter(const std::string& baseTranslation, const std::string& srcText,
                                     const std::string& domain,
                                     const std::vector<std::pair<std::string, std::string>>& sessionGlossary) {
    const auto terms = LocalAcademicStore::instance().matchDomainTermsInText(srcText, domain, sessionGlossary);
    if (terms.empty()) {
        return baseTranslation;
    }
    std::ostringstream oss;
    oss << baseTranslation << "\n\n【专业术语】";
    for (size_t i = 0; i < terms.size(); ++i) {
        if (i > 0) oss << " · ";
        oss << terms[i].first << " → " << terms[i].second;
    }
    return oss.str();
}

std::string buildAcademicSystemPrompt(const TranslationRequest& req, const std::string& effectiveTarget) {
    const bool toEnglish = (effectiveTarget == "en");
    if (toEnglish) {
        if (req.granularity == SelectionGranularity::VisionFormula) {
            return "You are an academic translation and formula analysis assistant for math, physics, CS, and "
                   "engineering papers. Transcribe the formula, table, or passage in the image and respond concisely "
                   "in clear Academic English:\n"
                   "【Translation/Meaning】\n"
                   "(Concise, accurate explanation in Academic English)\n\n"
                   "【LaTeX】\n"
                   "(Copyable LaTeX source only if mathematical formulas are present)\n"
                   "Do not add greetings or filler.";
        }
        if (req.granularity == SelectionGranularity::WordOrTerm) {
            return "You are an academic terminology dictionary expert. Given the paper context, translate the target "
                   "Chinese academic word/phrase into precise Academic English. Strictly output three lines:\n"
                   "【Academic Term】Precise English term\n"
                   "【Alternatives】1-2 common scholarly alternatives\n"
                   "【Usage in Context】One concise sentence explaining its role in the sentence.";
        }
        return "You are a top-tier scientific paper translator. Translate the academic Chinese inside <target_text> "
               "into accurate, idiomatic Academic English suitable for international peer-reviewed journals.\n"
               "Rules:\n"
               "1. Use <paper_context> and <surrounding_paragraph> only to resolve terminology and references; "
               "translate ONLY <target_text>.\n"
               "2. Output plain readable text without raw LaTeX macro soup (e.g. avoid \\text{...}, \\quad); keep "
               "mathematical symbols and subscripts in readable Unicode (e.g. ℝ, 𝔼, x², α, ≤, →), units, and citation "
               "numbers (e.g. [12]).\n"
               "3. Output only the English translation directly without greetings, notes, quotes, or source text.";
    }
    const std::string target = req.config.targetLang.empty() ? "简体中文" : req.config.targetLang;
    if (req.granularity == SelectionGranularity::VisionFormula) {
        return "你是一位精通数学、物理、计算机与工程论文的学术翻译与公式解析助手。"
               "请识别截图中的公式、表格或英文段落，用简洁准确的" +
               target +
               "输出：\n"
               "【译文/含义】\n"
               "（用直白准确的学术" +
               target +
               "说明其含义）\n\n"
               "【LaTeX】\n"
               "（仅在含数学公式时给出可复制的 LaTeX 源码）\n"
               "不要寒暄或废话。";
    }
    if (req.granularity == SelectionGranularity::WordOrTerm) {
        return "你是一位学术文献阅读词典专家。结合给定论文背景与上下文，将目标英文单词/短语准确译为" + target +
               "，输出严格按以下三行组织（不要多余寒暄）：\n"
               "【本篇语境义】精准学科译名\n"
               "【常见学术义】1～2 个常见相关译名\n"
               "【句中作用】一句话点明它在原句里的准确含义。";
    }
    return "你是一位顶尖科研论文翻译专家。请将 <target_text> 中的学术英文精准、地道、自然地译为" + target +
           "。\n"
           "规则：\n"
           "1. 结合 <paper_context>（论文背景）和 <surrounding_paragraph>（上下文）消解多义词、学科术语与代词指代，但**只翻译 <target_text> 自身**，绝不翻译上下文。\n"
           "2. 若提供 <glossary> 或 <domain_terms>，请以符合中文句法的方式自然采纳其中推荐译名。\n"
           "3. 界面为纯文本显示框：禁止堆砌 \\text{...}、\\quad、\\dfrac 等原始 LaTeX 宏代码；请直接保留易读的 Unicode 数学与希腊符号（如 ℝ、𝔼、x²、α、≤、→）、数字单位、缩写及引用编号（如 [12]）。\n"
           "4. 拆解英语长嵌套从句为顺畅自然的专业学术" +
           target +
           "短分句，彻底杜绝生硬机翻腔。\n"
           "5. 只直接输出译文正文，不要加任何开场白、说明、引号或重复原文。";
}

std::string buildAcademicUserContent(const TranslationRequest& req) {
    std::ostringstream oss;
    if (req.config.includePaperContext) {
        if (!req.context.paperOverview.empty()) {
            oss << "<paper_context>\n" << req.context.paperOverview << "\n</paper_context>\n\n";
        }
        if (!req.context.surroundingParagraph.empty()) {
            oss << "<surrounding_paragraph>\n" << req.context.surroundingParagraph << "\n</surrounding_paragraph>\n\n";
        }
        if (!req.context.glossary.empty()) {
            oss << "<glossary>\n";
            for (const auto& [term, zh]: req.context.glossary) {
                oss << "- " << term << " => " << zh << "\n";
            }
            oss << "</glossary>\n\n";
        }
    }
    const auto domainHits = LocalAcademicStore::instance().matchDomainTermsInText(
            req.text, req.config.domainGlossary, req.context.glossary);
    if (!domainHits.empty()) {
        oss << "<domain_terms>\n";
        for (const auto& [term, zh]: domainHits) {
            oss << "- " << term << " => " << zh << "\n";
        }
        oss << "</domain_terms>\n\n";
    }
    oss << "<target_text>\n" << req.text << "\n</target_text>";
    return oss.str();
}

std::string baiduErrorExplain(const std::string& code) {
    if (code == "52001") return "百度翻译请求超时，请重试。";
    if (code == "52002") return "百度翻译服务端异常，请稍后重试。";
    if (code == "52003") return "百度翻译 AppID 或密钥无效，请在配置中核对。";
    if (code == "54003") return "百度翻译调用频率过高（QPS 超限），请稍候再试。";
    if (code == "54004") return "百度翻译账户余额不足，请检查开发者后台额度。";
    if (code == "54001") return "百度翻译签名校验失败，请检查密钥是否有多余空格。";
    return "百度翻译返回错误码：" + code;
}

std::string youdaoErrorExplain(const std::string& code) {
    if (code == "108") return "有道智云 AppKey 无效，请在配置中核对。";
    if (code == "202") return "有道智云签名校验失败，请检查应用密钥是否正确。";
    if (code == "401") return "有道智云账户余额不足。";
    if (code == "411") return "有道智云访问频率受限，请稍候再试。";
    return "有道智云返回错误码：" + code;
}

void closeHttpTokenOnce(const std::shared_ptr<HttpCancelToken>& tok) {
    if (!tok) {
        return;
    }
    std::function<void()> fn;
    {
        std::lock_guard<std::mutex> lk(tok->mu);
        if (tok->closed) {
            return;
        }
        tok->closed = true;
        fn = std::move(tok->cancelFn);
    }
    if (fn) {
        fn();
    }
}

std::string normalizeAcpCliCommand(const std::string& raw) {
    size_t start = 0;
    size_t end = raw.size();
    while (start < end && std::isspace(static_cast<unsigned char>(raw[start]))) {
        ++start;
    }
    while (end > start && std::isspace(static_cast<unsigned char>(raw[end - 1]))) {
        --end;
    }
    std::string trimmed = raw.substr(start, end - start);
    if (trimmed.empty()) {
        return {};
    }
    std::string lowerPrefix = trimmed.substr(0, std::min<size_t>(trimmed.size(), 8));
    std::transform(lowerPrefix.begin(), lowerPrefix.end(), lowerPrefix.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (lowerPrefix.rfind("http://", 0) == 0 || lowerPrefix.rfind("https://", 0) == 0) {
        return {};
    }
    return trimmed;
}

std::function<void(std::function<void()>)> makeAcpCancelBridge(const std::shared_ptr<HttpCancelToken>& tok) {
    return [tok](std::function<void()> fn) {
        bool invokeNow = false;
        {
            std::lock_guard<std::mutex> lk(tok->mu);
            if (tok->closed) {
                invokeNow = true;
            } else {
                tok->cancelFn = std::move(fn);
            }
        }
        if (invokeNow && fn) {
            fn();
        }
    };
}

using UnregisterCancelTokenFn = std::function<void(const std::shared_ptr<HttpCancelToken>&)>;

struct AcpTokenUnregisterGuard {
    std::shared_ptr<HttpCancelToken> tok;
    const UnregisterCancelTokenFn& unregisterFn;
    ~AcpTokenUnregisterGuard() {
        if (unregisterFn) {
            unregisterFn(tok);
        }
        if (tok) {
            std::lock_guard<std::mutex> lk(tok->mu);
            tok->cancelFn = nullptr;
        }
    }
};

#ifdef _WIN32
using RegisterHttpFn = std::function<void(const std::shared_ptr<HttpCancelToken>&)>;
using UnregisterHttpFn = std::function<void(const std::shared_ptr<HttpCancelToken>&)>;

struct SecretStringGuard {
    std::string& value;
    ~SecretStringGuard() { TranslateCrypto::secureZero(value); }
};

std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring ws(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), ws.data(), needed);
    return ws;
}

bool isLoopbackHost(const std::wstring& host) {
    std::wstring low = host;
    std::transform(low.begin(), low.end(), low.begin(), ::towlower);
    return low == L"localhost" || low == L"127.0.0.1" || low == L"::1" || low == L"[::1]";
}

struct ParsedUrl {
    bool isHttps = true;
    std::wstring host;
    std::wstring pathAndQuery;
    INTERNET_PORT port = INTERNET_DEFAULT_HTTPS_PORT;
};

bool crackUrl(const std::string& urlUtf8, ParsedUrl& out) {
    std::wstring wurl = utf8ToWide(urlUtf8);
    if (wurl.empty()) return false;
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t hostBuf[512]{};
    wchar_t pathBuf[2048]{};
    uc.lpszHostName = hostBuf;
    uc.dwHostNameLength = static_cast<DWORD>(std::size(hostBuf));
    uc.lpszUrlPath = pathBuf;
    uc.dwUrlPathLength = static_cast<DWORD>(std::size(pathBuf));
    uc.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(wurl.c_str(), static_cast<DWORD>(wurl.size()), 0, &uc)) {
        return false;
    }
    out.isHttps = (uc.nScheme == INTERNET_SCHEME_HTTPS);
    out.host.assign(uc.lpszHostName, uc.dwHostNameLength);
    out.port = uc.nPort;
    out.pathAndQuery.assign(uc.lpszUrlPath, uc.dwUrlPathLength);
    if (uc.lpszExtraInfo && uc.dwExtraInfoLength > 0) {
        out.pathAndQuery.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    }
    if (out.pathAndQuery.empty()) {
        out.pathAndQuery = L"/";
    }
    return true;
}

constexpr const wchar_t* kModernBrowserUa =
        L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) "
        L"Chrome/131.0.0.0 Safari/537.36 Edg/131.0.0.0";

// Process-wide persistent async WinHTTP sessions (HTTP/2 + TLS connection pooling, never closed during DLL teardown).
HINTERNET getSharedWinHttpAsyncSession(bool noProxy, const wchar_t* fallbackUa) {
    static std::mutex s_mu;
    static HINTERNET s_directSession = nullptr;
    static HINTERNET s_autoProxySession = nullptr;
    std::lock_guard<std::mutex> lk(s_mu);
    HINTERNET& slot = noProxy ? s_directSession : s_autoProxySession;
    if (slot) {
        return slot;
    }
    const DWORD accessType = noProxy ? WINHTTP_ACCESS_TYPE_NO_PROXY : WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY;
    HINTERNET h = WinHttpOpen(fallbackUa ? fallbackUa : L"XournalppStudio/2.0", accessType, WINHTTP_NO_PROXY_NAME,
                              WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC);
    if (!h) {
        return nullptr;
    }
#ifdef WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL
    DWORD proto = WINHTTP_PROTOCOL_FLAG_HTTP2;
    WinHttpSetOption(h, WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL, &proto, sizeof(proto));
#endif
    WinHttpSetTimeouts(h, 4000, 4000, 12000, 60000);
    slot = h;
    return slot;
}

std::string makeImageDataUrl(const std::string& b64OrDataUrl) {
    if (b64OrDataUrl.rfind("data:", 0) == 0) {
        return b64OrDataUrl;
    }
    if (b64OrDataUrl.rfind("/9j/", 0) == 0) {
        return "data:image/jpeg;base64," + b64OrDataUrl;
    }
    return "data:image/png;base64," + b64OrDataUrl;
}

struct AsyncWinHttpContext : std::enable_shared_from_this<AsyncWinHttpContext> {
    std::mutex apiMu;
    HINTERNET hRequest = nullptr;
    HINTERNET hConnect = nullptr;
    // Non-owning reference to the process-wide shared session; never closed by ~AsyncWinHttpContext().
    HINTERNET hSession = nullptr;

    ~AsyncWinHttpContext() {
        if (this->hRequest) {
            WinHttpCloseHandle(this->hRequest);
            this->hRequest = nullptr;
        }
        if (this->hConnect) {
            WinHttpCloseHandle(this->hConnect);
            this->hConnect = nullptr;
        }
        this->hSession = nullptr;
    }

    std::mutex stateMu;
    std::condition_variable cv;
    bool stepDone = false;
    bool stepFailed = false;
    DWORD asyncError = 0;
    DWORD bytesRead = 0;
    bool closingSeen = false;
    bool cancelRequested = false;
    bool callbackArmed = false;
    std::shared_ptr<AsyncWinHttpContext> callbackSelfRef;

    std::wstring hdrBlock;
    std::string reqBody;
    char readBuf[16384]{};

    static void CALLBACK onStatusCallback(HINTERNET,
                                          DWORD_PTR dwContext,
                                          DWORD dwInternetStatus,
                                          LPVOID lpvStatusInformation,
                                          DWORD dwStatusInformationLength) {
        if (!dwContext) {
            return;
        }
        auto* raw = reinterpret_cast<AsyncWinHttpContext*>(dwContext);
        switch (dwInternetStatus) {
            case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
            case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE: {
                {
                    std::lock_guard<std::mutex> lk(raw->stateMu);
                    raw->stepDone = true;
                }
                raw->cv.notify_all();
                break;
            }
            case WINHTTP_CALLBACK_STATUS_READ_COMPLETE: {
                {
                    std::lock_guard<std::mutex> lk(raw->stateMu);
                    raw->bytesRead = dwStatusInformationLength;
                    raw->stepDone = true;
                }
                raw->cv.notify_all();
                break;
            }
            case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR: {
                DWORD err = 0;
                if (lpvStatusInformation) {
                    const auto* res = static_cast<const WINHTTP_ASYNC_RESULT*>(lpvStatusInformation);
                    err = res->dwError;
                }
                {
                    std::lock_guard<std::mutex> lk(raw->stateMu);
                    raw->asyncError = err;
                    raw->stepFailed = true;
                    raw->stepDone = true;
                }
                raw->cv.notify_all();
                break;
            }
            case WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING: {
                std::shared_ptr<AsyncWinHttpContext> keepAlive;
                {
                    std::lock_guard<std::mutex> lk(raw->stateMu);
                    raw->closingSeen = true;
                    keepAlive = std::move(raw->callbackSelfRef);
                }
                raw->cv.notify_all();
                break;  // keepAlive destroys safely after notify_all()
            }
            default:
                break;
        }
    }

    void resetStep() {
        std::lock_guard<std::mutex> lk(this->stateMu);
        this->stepDone = false;
        this->stepFailed = false;
        this->asyncError = 0;
        this->bytesRead = 0;
    }

    bool isCloseRequested() {
        std::lock_guard<std::mutex> lk(this->stateMu);
        return this->cancelRequested || this->closingSeen;
    }

    void requestClose() {
        {
            std::lock_guard<std::mutex> lk(this->stateMu);
            this->cancelRequested = true;
        }
        this->cv.notify_all();
        // Serialize WinHttpCloseHandle against in-flight async API calls on this request handle.
        // onStatusCallback only locks stateMu (never apiMu), so synchronous callback reentry cannot deadlock.
        std::lock_guard<std::mutex> apiLk(this->apiMu);
        if (HINTERNET h = std::exchange(this->hRequest, nullptr)) {
            WinHttpCloseHandle(h);
        }
    }
};

bool runWinHttpAsyncRequest(const wchar_t* verb,
                            const wchar_t* userAgent,
                            const std::string& url,
                            const std::vector<std::wstring>& headers,
                            const std::string& body,
                            const std::function<bool(const char*, size_t)>& onChunk,
                            const RegisterHttpFn& registerHandle,
                            const UnregisterHttpFn& unregisterHandle,
                            const std::function<bool()>& isCancelled,
                            DWORD& outStatusCode,
                            std::string& outErrMsg,
                            int timeoutMs,
                            int totalDeadlineMs,
                            bool* outTimedOut,
                            const char* failLabel,
                            std::function<void()> onDeadlineTimeout = nullptr) {
    outStatusCode = 0;
    if (outTimedOut) {
        *outTimedOut = false;
    }
    ParsedUrl pu;
    if (!crackUrl(url, pu)) {
        outErrMsg = "无效的 API 地址：" + url;
        return false;
    }

    auto ctx = std::make_shared<AsyncWinHttpContext>();
    const bool useDirect = isLoopbackHost(pu.host);
    HINTERNET hSession = getSharedWinHttpAsyncSession(useDirect, userAgent);
    if (!hSession) {
        outErrMsg = "无法初始化 WinHTTP 会话。";
        return false;
    }
    ctx->hSession = hSession;

    HINTERNET hConnect = WinHttpConnect(hSession, pu.host.c_str(), pu.port, 0);
    if (!hConnect) {
        outErrMsg = "无法连接翻译服务主机。";
        return false;
    }
    ctx->hConnect = hConnect;

    const DWORD flags = pu.isHttps ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hRequest = WinHttpOpenRequest(hConnect, verb, pu.pathAndQuery.c_str(), nullptr, WINHTTP_NO_REFERER,
                                            WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!hRequest) {
        outErrMsg = "无法创建 HTTP 请求。";
        return false;
    }
    // Apply timeouts per-request so concurrent translation & OCR calls never stomp on each other.
    if (timeoutMs > 0) {
        const int resolveConnMs = std::min(std::max(timeoutMs, 1), 4000);
        const int sendMs = std::min(std::max(timeoutMs, 1), 12000);
        WinHttpSetTimeouts(hRequest, resolveConnMs, resolveConnMs, sendMs, timeoutMs);
    } else {
        WinHttpSetTimeouts(hRequest, 4000, 4000, 12000, 60000);
    }

    ctx->hRequest = hRequest;
    ctx->reqBody = body;
    for (const auto& h: headers) {
        ctx->hdrBlock += h;
        ctx->hdrBlock += L"\r\n";
    }

    // Bind context pointer BEFORE installing status callback so HANDLE_CLOSING is never missed.
    DWORD_PTR ctxVal = reinterpret_cast<DWORD_PTR>(ctx.get());
    if (!WinHttpSetOption(hRequest, WINHTTP_OPTION_CONTEXT_VALUE, &ctxVal, sizeof(ctxVal))) {
        outErrMsg = "无法配置异步请求上下文。";
        return false;
    }
    WINHTTP_STATUS_CALLBACK prevCb =
            WinHttpSetStatusCallback(hRequest, &AsyncWinHttpContext::onStatusCallback,
                                     WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES, 0);
    if (prevCb == WINHTTP_INVALID_STATUS_CALLBACK) {
        outErrMsg = "无法注册异步 HTTP 回调。";
        return false;
    }
    {
        std::lock_guard<std::mutex> lk(ctx->stateMu);
        ctx->callbackSelfRef = ctx;
        ctx->callbackArmed = true;
    }

    auto reqTok = std::make_shared<HttpCancelToken>();
    std::weak_ptr<AsyncWinHttpContext> weakCtx = ctx;
    reqTok->cancelFn = [weakCtx]() {
        if (auto c = weakCtx.lock()) {
            c->requestClose();
        }
    };
    if (registerHandle) {
        registerHandle(reqTok);
    }

    // Decouple terminal timeout notification from HANDLE_CLOSING completion.
    // Bounded 50ms wait keeps normal cleanup synchronous; if delayed, callbackSelfRef keeps ctx,
    // hConnect, and hSession alive on the heap until HANDLE_CLOSING fires and ~AsyncWinHttpContext closes them.
    struct AsyncCleanupGuard {
        std::shared_ptr<AsyncWinHttpContext> ctx;
        std::shared_ptr<HttpCancelToken> tok;
        const UnregisterHttpFn& unregisterFn;
        ~AsyncCleanupGuard() {
            if (unregisterFn) {
                unregisterFn(tok);
            }
            closeHttpTokenOnce(tok);
            ctx->requestClose();
            if (ctx->callbackArmed) {
                std::unique_lock<std::mutex> lk(ctx->stateMu);
                ctx->cv.wait_for(lk, std::chrono::milliseconds(50), [&]() { return ctx->closingSeen; });
            }
        }
    } cleanupGuard{ctx, reqTok, unregisterHandle};

    const bool hasDeadline = (totalDeadlineMs > 0);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(totalDeadlineMs, 0));
    bool deadlineFired = false;
    auto fireDeadlineOnce = [&]() {
        if (!deadlineFired) {
            deadlineFired = true;
            if (outTimedOut) {
                *outTimedOut = true;
            }
            if (onDeadlineTimeout && !isCancelled()) {
                onDeadlineTimeout();
            }
        }
    };

    auto waitForStep = [&](DWORD& outAsyncErr, bool& outStepFailed) -> bool {
        outAsyncErr = 0;
        outStepFailed = false;
        auto pred = [&]() { return ctx->stepDone || ctx->closingSeen || ctx->cancelRequested || isCancelled(); };
        std::unique_lock<std::mutex> lk(ctx->stateMu);
        if (hasDeadline) {
            if (!ctx->cv.wait_until(lk, deadline, pred)) {
                lk.unlock();
                fireDeadlineOnce();
                ctx->requestClose();
                return false;
            }
        } else {
            ctx->cv.wait(lk, pred);
        }
        if (isCancelled() || ctx->cancelRequested || ctx->closingSeen) {
            return false;
        }
        outStepFailed = ctx->stepFailed;
        outAsyncErr = ctx->asyncError;
        return true;
    };

    if (isCancelled() || ctx->isCloseRequested()) {
        return false;
    }

    // Step 1: WinHttpSendRequest
    {
        BOOL ok = FALSE;
        DWORD immErr = 0;
        {
            std::lock_guard<std::mutex> apiLk(ctx->apiMu);
            if (!ctx->hRequest || ctx->isCloseRequested() || isCancelled()) {
                return false;
            }
            ctx->resetStep();
            void* bodyPtr = ctx->reqBody.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(ctx->reqBody.data());
            const DWORD bodyLen = static_cast<DWORD>(ctx->reqBody.size());
            ok = WinHttpSendRequest(ctx->hRequest,
                                    ctx->hdrBlock.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : ctx->hdrBlock.c_str(),
                                    static_cast<DWORD>(ctx->hdrBlock.size()), bodyPtr, bodyLen, bodyLen, ctxVal);
            if (!ok) {
                immErr = GetLastError();
            }
        }
        if (!ok && immErr != ERROR_IO_PENDING) {
            if (!isCancelled()) {
                outErrMsg = std::string(failLabel) + "（WinHTTP 错误 " + std::to_string(immErr) + "），请检查网络或代理设置。";
            }
            return false;
        }
        DWORD asyncErr = 0;
        bool stepFailed = false;
        if (!waitForStep(asyncErr, stepFailed)) {
            return false;
        }
        if (stepFailed) {
            if (!isCancelled()) {
                outErrMsg = std::string(failLabel) + "（WinHTTP 错误 " + std::to_string(asyncErr) + "），请检查网络或代理设置。";
            }
            return false;
        }
    }

    // Step 2: WinHttpReceiveResponse
    {
        BOOL ok = FALSE;
        DWORD immErr = 0;
        {
            std::lock_guard<std::mutex> apiLk(ctx->apiMu);
            if (!ctx->hRequest || ctx->isCloseRequested() || isCancelled()) {
                return false;
            }
            ctx->resetStep();
            ok = WinHttpReceiveResponse(ctx->hRequest, nullptr);
            if (!ok) {
                immErr = GetLastError();
            }
        }
        if (!ok && immErr != ERROR_IO_PENDING) {
            if (!isCancelled()) {
                outErrMsg = std::string(failLabel) + "（WinHTTP 错误 " + std::to_string(immErr) + "），请检查网络或代理设置。";
            }
            return false;
        }
        DWORD asyncErr = 0;
        bool stepFailed = false;
        if (!waitForStep(asyncErr, stepFailed)) {
            return false;
        }
        if (stepFailed) {
            if (!isCancelled()) {
                outErrMsg = std::string(failLabel) + "（WinHTTP 错误 " + std::to_string(asyncErr) + "），请检查网络或代理设置。";
            }
            return false;
        }
    }

    // Query HTTP status code under apiMu.
    {
        std::lock_guard<std::mutex> apiLk(ctx->apiMu);
        if (!ctx->hRequest || ctx->isCloseRequested() || isCancelled()) {
            return false;
        }
        DWORD statusSize = sizeof(outStatusCode);
        WinHttpQueryHeaders(ctx->hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &outStatusCode, &statusSize, WINHTTP_NO_HEADER_INDEX);
    }

    // Step 3: Stream response body with asynchronous WinHttpReadData.
    while (!isCancelled() && !ctx->isCloseRequested()) {
        if (hasDeadline && std::chrono::steady_clock::now() >= deadline) {
            fireDeadlineOnce();
            ctx->requestClose();
            return false;
        }
        BOOL ok = FALSE;
        DWORD immErr = 0;
        {
            std::lock_guard<std::mutex> apiLk(ctx->apiMu);
            if (!ctx->hRequest || ctx->isCloseRequested() || isCancelled()) {
                return false;
            }
            ctx->resetStep();
            ok = WinHttpReadData(ctx->hRequest, ctx->readBuf, sizeof(ctx->readBuf), nullptr);
            if (!ok) {
                immErr = GetLastError();
            }
        }
        if (!ok && immErr != ERROR_IO_PENDING) {
            if (!isCancelled()) {
                outErrMsg = "读取翻译响应流中断。";
            }
            break;
        }
        DWORD asyncErr = 0;
        bool stepFailed = false;
        if (!waitForStep(asyncErr, stepFailed)) {
            break;
        }
        if (stepFailed) {
            if (!isCancelled()) {
                outErrMsg = "读取翻译响应流中断。";
            }
            break;
        }
        DWORD gotBytes = 0;
        {
            std::lock_guard<std::mutex> lk(ctx->stateMu);
            gotBytes = ctx->bytesRead;
        }
        if (gotBytes == 0) {
            break;
        }
        if (!onChunk(ctx->readBuf, gotBytes)) {
            break;
        }
        if (hasDeadline && std::chrono::steady_clock::now() >= deadline) {
            fireDeadlineOnce();
            ctx->requestClose();
            return false;
        }
    }

    const bool timedOutNow = (outTimedOut && *outTimedOut);
    return outErrMsg.empty() && !isCancelled() && !timedOutNow;
}

bool runWinHttpPost(const std::string& url,
                    const std::vector<std::wstring>& headers,
                    const std::string& body,
                    std::function<bool(const char*, size_t)> onChunk,
                    const RegisterHttpFn& registerHandle,
                    const UnregisterHttpFn& unregisterHandle,
                    std::function<bool()> isCancelled,
                    DWORD& outStatusCode,
                    std::string& outErrMsg,
                    int timeoutMs = 0,
                    const wchar_t* customUa = nullptr,
                    int totalDeadlineMs = 0,
                    bool* outTimedOut = nullptr,
                    std::function<void()> onDeadlineTimeout = nullptr) {
    return runWinHttpAsyncRequest(L"POST", customUa ? customUa : L"XournalppStudio/1.3.8", url, headers, body, onChunk,
                                  registerHandle, unregisterHandle, isCancelled, outStatusCode, outErrMsg, timeoutMs,
                                  totalDeadlineMs, outTimedOut, "网络请求失败", std::move(onDeadlineTimeout));
}
#endif

#ifdef _WIN32
bool runWinHttpGet(const std::string& url,
                   const std::vector<std::wstring>& headers,
                   int timeoutMs,
                   std::string& outBody,
                   const RegisterHttpFn& registerHandle,
                   const UnregisterHttpFn& unregisterHandle,
                   std::function<bool()> isCancelled,
                   DWORD& outStatusCode,
                   std::string& outErrMsg) {
    outBody.clear();
    auto onChunk = [&](const char* data, size_t len) -> bool {
        outBody.append(data, len);
        return outBody.size() <= 1024 * 512;
    };
    const bool ok = runWinHttpAsyncRequest(L"GET", kModernBrowserUa, url, headers, "", onChunk, registerHandle,
                                           unregisterHandle, isCancelled, outStatusCode, outErrMsg, timeoutMs,
                                           timeoutMs > 0 ? timeoutMs : 0, nullptr, "GET 请求失败");
    return ok && outStatusCode >= 200 && outStatusCode < 300;
}

/// Fetches & caches Microsoft Edge anonymous translation JWT token (valid ~10 min; cached for 7 min).
bool getEdgeFreeToken(std::string& outToken,
                      const RegisterHttpFn& registerHandle,
                      const UnregisterHttpFn& unregisterHandle,
                      std::function<bool()> isCancelled) {
    static std::mutex tokMu;
    static std::string cachedTok;
    static std::chrono::steady_clock::time_point fetchedAt{};
    {
        std::lock_guard<std::mutex> lk(tokMu);
        const auto age = std::chrono::duration_cast<std::chrono::seconds>(
                                 std::chrono::steady_clock::now() - fetchedAt)
                                 .count();
        if (!cachedTok.empty() && age < 420) {
            outToken = cachedTok;
            return true;
        }
    }
    std::string body;
    DWORD status = 0;
    std::string err;
    std::vector<std::wstring> hdrs = {L"Accept: text/plain, */*"};
    if (!runWinHttpGet("https://edge.microsoft.com/translate/auth", hdrs, 1800, body, registerHandle, unregisterHandle,
                       isCancelled, status, err)) {
        return false;
    }
    while (!body.empty() && (body.back() == '\r' || body.back() == '\n' || body.back() == ' ' || body.back() == '"')) {
        body.pop_back();
    }
    if (!body.empty() && body.front() == '"') {
        body.erase(body.begin());
    }
    if (body.size() < 40) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lk(tokMu);
        cachedTok = body;
        fetchedAt = std::chrono::steady_clock::now();
    }
    outToken = std::move(body);
    return true;
}

bool isUntranslatedEcho(const std::string& src, const std::string& dst) {
    auto norm = [](const std::string& s) {
        std::string out;
        out.reserve(s.size());
        for (unsigned char c: s) {
            if (std::isspace(c)) continue;
            out.push_back(static_cast<char>(std::tolower(c)));
        }
        return out;
    };
    const std::string ns = norm(src);
    if (ns.empty()) return false;
    bool hasLetterOrCjk = false;
    for (unsigned char c: ns) {
        if ((c >= 'a' && c <= 'z') || c >= 0x80) {
            hasLetterOrCjk = true;
            break;
        }
    }
    return hasLetterOrCjk && (ns == norm(dst));
}

bool translateViaEdgeFree(const std::string& text,
                          const std::string& targetLang,
                          std::string& outTranslated,
                          const RegisterHttpFn& registerHandle,
                          const UnregisterHttpFn& unregisterHandle,
                          std::function<bool()> isCancelled) {
    std::string tok;
    if (!getEdgeFreeToken(tok, registerHandle, unregisterHandle, isCancelled)) {
        return false;
    }
    std::string body = "[{\"Text\":\"" + jsonEscape(text) + "\"}]";
    std::vector<std::wstring> hdrs = {
            L"Content-Type: application/json",
            L"Authorization: Bearer " + utf8ToWide(tok),
    };
    std::string resp;
    DWORD status = 0;
    std::string err;
    const std::string edgeTo = (targetLang == "en") ? "en" : "zh-Hans";
    const std::string url =
            "https://api-edge.cognitive.microsofttranslator.com/translate?api-version=3.0&to=" + edgeTo;
    if (!runWinHttpPost(url, hdrs, body,
                        [&](const char* d, size_t n) {
                            resp.append(d, n);
                            return true;
                        },
                        registerHandle, unregisterHandle, isCancelled, status, err, 3800, kModernBrowserUa) ||
        status < 200 || status >= 300) {
        return false;
    }
    const size_t tpos = resp.find("\"translations\"");
    if (tpos == std::string::npos) {
        return false;
    }
    return findJsonStringField(resp, "text", outTranslated, tpos) && !outTranslated.empty();
}

bool parseGoogleGtxResponse(const std::string& resp, std::string& outTranslated) {
    // Parse leading nested array: [[["译文1","orig1",...],["译文2","orig2",...]],...]
    outTranslated.clear();
    if (resp.size() < 4 || resp[0] != '[' || resp[1] != '[') {
        return false;
    }
    size_t p = 2;
    while (p < resp.size()) {
        while (p < resp.size() && (std::isspace(static_cast<unsigned char>(resp[p])) || resp[p] == ',')) ++p;
        if (p >= resp.size() || resp[p] == ']') break;
        if (resp[p] != '[') break;
        ++p;
        while (p < resp.size() && std::isspace(static_cast<unsigned char>(resp[p]))) ++p;
        std::string seg;
        if (!parseJsonStringAt(resp, p, seg)) break;
        outTranslated += seg;
        int depth = 1;
        while (p < resp.size() && depth > 0) {
            if (resp[p] == '"') {
                std::string dummy;
                if (!parseJsonStringAt(resp, p, dummy)) break;
                continue;
            }
            if (resp[p] == '[') ++depth;
            else if (resp[p] == ']') --depth;
            ++p;
        }
    }
    return !outTranslated.empty();
}

bool translateViaGoogleGtxOnce(const std::string& text,
                               const std::string& sourceLang,
                               const std::string& targetLang,
                               std::string& outTranslated,
                               const RegisterHttpFn& registerHandle,
                               const UnregisterHttpFn& unregisterHandle,
                               std::function<bool()> isCancelled) {
    const std::string sl = sourceLang.empty() ? "auto" : sourceLang;
    const std::string tl = targetLang.empty() ? "zh-CN" : targetLang;
    std::string resp;
    DWORD status = 0;
    std::string err;
    if (text.size() > 400) {
        const std::string url =
                "https://translate.googleapis.com/translate_a/single?client=gtx&sl=" + urlEncode(sl) +
                "&tl=" + urlEncode(tl) + "&dt=t";
        const std::string body = "q=" + urlEncode(text);
        const std::vector<std::wstring> hdrs = {
                L"Content-Type: application/x-www-form-urlencoded; charset=UTF-8"};
        if (!runWinHttpPost(url, hdrs, body,
                            [&](const char* d, size_t n) {
                                resp.append(d, n);
                                return true;
                            },
                            registerHandle, unregisterHandle, isCancelled, status, err, 3800, kModernBrowserUa) ||
            status < 200 || status >= 300) {
            return false;
        }
    } else {
        const std::string url =
                "https://translate.googleapis.com/translate_a/single?client=gtx&sl=" + urlEncode(sl) +
                "&tl=" + urlEncode(tl) + "&dt=t&q=" + urlEncode(text);
        if (!runWinHttpGet(url, {}, 3800, resp, registerHandle, unregisterHandle, isCancelled, status, err)) {
            return false;
        }
    }
    return parseGoogleGtxResponse(resp, outTranslated);
}

bool translateViaGoogleGtx(const std::string& text,
                           const std::string& targetLang,
                           std::string& outTranslated,
                           const RegisterHttpFn& registerHandle,
                           const UnregisterHttpFn& unregisterHandle,
                           std::function<bool()> isCancelled) {
    if (translateViaGoogleGtxOnce(text, "auto", targetLang, outTranslated, registerHandle, unregisterHandle,
                                  isCancelled) &&
        !isUntranslatedEcho(text, outTranslated)) {
        return true;
    }
    if (isCancelled()) return false;
    const std::string explicitSl = (targetLang == "en") ? "zh-CN" : "en";
    if (translateViaGoogleGtxOnce(text, explicitSl, targetLang, outTranslated, registerHandle, unregisterHandle,
                                  isCancelled) &&
        !isUntranslatedEcho(text, outTranslated)) {
        return true;
    }
    outTranslated.clear();
    return false;
}

bool translateViaYoudaoPublic(const std::string& text,
                              std::string& outZh,
                              const RegisterHttpFn& registerHandle,
                              const UnregisterHttpFn& unregisterHandle,
                              std::function<bool()> isCancelled) {
    const std::string url =
            "https://fanyi.youdao.com/translate?&doctype=json&type=AUTO&i=" + urlEncode(text);
    std::string resp;
    DWORD status = 0;
    std::string err;
    if (!runWinHttpGet(url, {}, 3000, resp, registerHandle, unregisterHandle, isCancelled, status, err)) {
        return false;
    }
    outZh.clear();
    size_t pos = 0;
    while (true) {
        const size_t hit = resp.find("\"tgt\"", pos);
        if (hit == std::string::npos) break;
        std::string piece;
        if (findJsonStringField(resp, "tgt", piece, hit)) {
            outZh += piece;
        }
        pos = hit + 5;
    }
    return !outZh.empty();
}

bool lookupYoudaoPublicDict(const std::string& word,
                            std::string& outExplain,
                            const RegisterHttpFn& registerHandle,
                            const UnregisterHttpFn& unregisterHandle,
                            std::function<bool()> isCancelled) {
    auto normLow = [](const std::string& s) {
        std::string clean = LocalAcademicStore::stripOuterPunct(s);
        std::transform(clean.begin(), clean.end(), clean.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return clean;
    };
    const std::string qLow = normLow(word);
    if (qLow.empty()) return false;

    // Build acceptable stems to avoid accepting unrelated prefix-suggest completions
    std::vector<std::string> acceptable = {qLow};
    if (qLow.size() > 4 && qLow.ends_with("ies")) acceptable.push_back(qLow.substr(0, qLow.size() - 3) + "y");
    if (qLow.size() > 3 && qLow.ends_with("es")) acceptable.push_back(qLow.substr(0, qLow.size() - 2));
    if (qLow.size() > 2 && qLow.ends_with("s") && !qLow.ends_with("ss")) {
        acceptable.push_back(qLow.substr(0, qLow.size() - 1));
    }
    if (qLow.size() > 4 && qLow.ends_with("ed")) {
        acceptable.push_back(qLow.substr(0, qLow.size() - 2));
        acceptable.push_back(qLow.substr(0, qLow.size() - 1));
    }
    if (qLow.size() > 5 && qLow.ends_with("ing")) {
        acceptable.push_back(qLow.substr(0, qLow.size() - 3));
        acceptable.push_back(qLow.substr(0, qLow.size() - 3) + "e");
    }

    const std::string url = "https://dict.youdao.com/suggest?num=5&ver=3.0&doctype=json&cache=false&le=en&q=" +
                            urlEncode(word);
    std::string resp;
    DWORD status = 0;
    std::string err;
    if (!runWinHttpGet(url, {}, 2200, resp, registerHandle, unregisterHandle, isCancelled, status, err)) {
        return false;
    }

    const size_t arrStart = resp.find("\"entries\"");
    if (arrStart == std::string::npos) return false;
    size_t pos = resp.find('[', arrStart);
    if (pos == std::string::npos) return false;
    const size_t arrEnd = resp.find(']', pos);
    if (arrEnd == std::string::npos) return false;

    while (pos < arrEnd) {
        const size_t objStart = resp.find('{', pos);
        if (objStart == std::string::npos || objStart >= arrEnd) break;
        const size_t objEnd = resp.find('}', objStart);
        if (objEnd == std::string::npos || objEnd > arrEnd) break;
        const std::string obj = resp.substr(objStart, objEnd - objStart + 1);
        std::string entryStr;
        std::string explainStr;
        if (findJsonStringField(obj, "entry", entryStr) && findJsonStringField(obj, "explain", explainStr) &&
            !explainStr.empty()) {
            const std::string eLow = normLow(entryStr);
            if (std::find(acceptable.begin(), acceptable.end(), eLow) != acceptable.end()) {
                outExplain = explainStr;
                return true;
            }
        }
        pos = objEnd + 1;
    }
    return false;
}

#endif

std::string detectAutoTargetLang(const std::string& utf8) {
    size_t cjkCount = 0;
    size_t latinCount = 0;
    const char* p = utf8.c_str();
    const char* end = p + utf8.size();
    while (p < end) {
        const gunichar ch = g_utf8_get_char(p);
        if ((ch >= 0x4E00 && ch <= 0x9FFF) || (ch >= 0x3400 && ch <= 0x4DBF)) {
            ++cjkCount;
        } else if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z')) {
            ++latinCount;
        }
        const char* next = g_utf8_next_char(p);
        if (!next || next <= p) {
            break;
        }
        p = next;
    }
    return (cjkCount >= 2 && cjkCount * 2 >= latinCount) ? "en" : "zh-CN";
}

}  // namespace

const std::vector<ProviderPreset>& getProviderPresets() { return kPresets; }

const ProviderPreset& findProviderPreset(const std::string& providerId) {
    for (const auto& p: kPresets) {
        if (providerId == p.id) {
            return p;
        }
    }
    return kPresets.front();
}

TranslationEngine::TranslationEngine(): state(std::make_shared<SharedState>()) {}

TranslationEngine::~TranslationEngine() {
    cancel();
    std::vector<WorkerSlot> pending;
    {
        std::lock_guard<std::mutex> lk(this->workersMu);
        pending.swap(this->workers);
    }
    // Cap teardown wait to 300ms total so DNS/WPAD-blocked WinHTTP threads never freeze window close.
    // Worker closures only capture shared_ptr<SharedState> (never `this`), so detaching overdue threads is UAF-free.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
    for (auto& slot: pending) {
        if (!slot.thread.joinable()) {
            continue;
        }
        bool done = slot.finished && slot.finished->load();
        if (!done && slot.doneMu && slot.doneCv) {
            std::unique_lock<std::mutex> lk(*slot.doneMu);
            done = slot.doneCv->wait_until(lk, deadline, [&]() { return slot.finished->load(); });
        }
        if (done) {
            slot.thread.join();
        } else {
            slot.thread.detach();
        }
    }
}

void TranslationEngine::reapFinishedWorkers() {
    std::vector<std::thread> done;
    {
        std::lock_guard<std::mutex> lk(this->workersMu);
        auto it = this->workers.begin();
        while (it != this->workers.end()) {
            if (it->finished && it->finished->load()) {
                done.push_back(std::move(it->thread));
                it = this->workers.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (auto& t: done) {
        if (t.joinable()) {
            t.join();
        }
    }
}

void TranslationEngine::spawnWorker(std::function<void()> fn) {
    reapFinishedWorkers();
    auto finished = std::make_shared<std::atomic<bool>>(false);
    auto doneMu = std::make_shared<std::mutex>();
    auto doneCv = std::make_shared<std::condition_variable>();
    std::thread t([fn = std::move(fn), finished, doneMu, doneCv]() mutable {
        struct DoneGuard {
            std::shared_ptr<std::atomic<bool>> flag;
            std::shared_ptr<std::mutex> mu;
            std::shared_ptr<std::condition_variable> cv;
            ~DoneGuard() {
                {
                    std::lock_guard<std::mutex> lk(*mu);
                    flag->store(true);
                }
                cv->notify_all();
            }
        } guard{finished, doneMu, doneCv};
        fn();
    });
    std::lock_guard<std::mutex> lk(this->workersMu);
    this->workers.push_back(WorkerSlot{std::move(t), std::move(finished), std::move(doneMu), std::move(doneCv)});
}

void TranslationEngine::cancel() {
    if (!this->state) {
        return;
    }
    uint64_t nextGen = 0;
    {
        // Linearize cancellation under uiMu so no in-flight emit*() can pass activeGen check and write stale data.
        std::lock_guard<std::mutex> uiLk(this->state->uiMu);
        nextGen = this->state->activeGen.fetch_add(1) + 1;
        this->state->idleScheduled = false;
        this->state->pendingGen = nextGen;
        this->state->pendingReasoningDelta.clear();
        this->state->pendingDelta.clear();
        this->state->hasSourceInfo = false;
        this->state->pendingSourceBadge.clear();
        this->state->hasFinal = false;
        this->state->finalText.clear();
        this->state->finalUsedContext = false;
        this->state->finalSourceBadge.clear();
        this->state->hasError = false;
        this->state->errorMsg.clear();
        this->state->errorNeedsConfig = false;
    }
    std::shared_ptr<HttpCancelToken> toClose;
    {
        std::lock_guard<std::mutex> lk(this->state->handleMu);
        toClose = std::exchange(this->state->activeHttpToken, nullptr);
    }
    if (toClose) {
        // Forcefully abort blocking WinHTTP / local ACP request exactly once
        closeHttpTokenOnce(toClose);
    }
}

void TranslationEngine::scheduleFlushOnMain(const std::shared_ptr<SharedState>& st, uint64_t gen) {
    struct Payload {
        std::weak_ptr<SharedState> weak;
        uint64_t gen;
    };
    {
        std::lock_guard<std::mutex> lk(st->uiMu);
        if (st->activeGen.load() != gen) {
            return;
        }
        if (st->idleScheduled && st->pendingGen == gen) {
            return;
        }
        st->idleScheduled = true;
        st->pendingGen = gen;
    }
    auto* payload = new Payload{st, gen};
    g_idle_add_full(
            G_PRIORITY_HIGH_IDLE,
            +[](gpointer ptr) -> gboolean {
                auto* pl = static_cast<Payload*>(ptr);
                auto s = pl->weak.lock();
                if (!s) {
                    return G_SOURCE_REMOVE;
                }
                std::string reasoningDelta;
                std::string delta;
                bool doSourceInfo = false;
                std::string pendingSrcBadge;
                bool doDone = false;
                std::string finalTxt;
                bool usedCtx = false;
                std::string sourceBadge;
                bool doErr = false;
                std::string errMsg;
                bool needsCfg = false;
                TranslationCallbackBundle cbs;

                {
                    std::lock_guard<std::mutex> lk(s->uiMu);
                    if (s->activeGen.load() != pl->gen || s->pendingGen != pl->gen) {
                        return G_SOURCE_REMOVE;
                    }
                    s->idleScheduled = false;
                    reasoningDelta.swap(s->pendingReasoningDelta);
                    delta.swap(s->pendingDelta);
                    if (s->hasSourceInfo) {
                        doSourceInfo = true;
                        pendingSrcBadge.swap(s->pendingSourceBadge);
                        s->hasSourceInfo = false;
                    }
                    if (s->hasFinal) {
                        doDone = true;
                        finalTxt.swap(s->finalText);
                        usedCtx = s->finalUsedContext;
                        sourceBadge.swap(s->finalSourceBadge);
                        s->hasFinal = false;
                    }
                    if (s->hasError) {
                        doErr = true;
                        errMsg.swap(s->errorMsg);
                        needsCfg = s->errorNeedsConfig;
                        s->hasError = false;
                    }
                    cbs = s->callbacks;
                }

                if (doSourceInfo && !pendingSrcBadge.empty() && cbs.onSourceInfo) {
                    cbs.onSourceInfo(pendingSrcBadge);
                }
                if (!reasoningDelta.empty() && cbs.onReasoningDelta) {
                    cbs.onReasoningDelta(reasoningDelta);
                }
                if (!delta.empty() && cbs.onDelta) {
                    cbs.onDelta(delta);
                }
                if (doErr && cbs.onError) {
                    cbs.onError(errMsg, needsCfg);
                } else if (doDone) {
                    if (!sourceBadge.empty() && cbs.onSourceInfo) {
                        cbs.onSourceInfo(sourceBadge);
                    }
                    if (cbs.onDone) {
                        cbs.onDone(finalTxt, usedCtx);
                    }
                }
                return G_SOURCE_REMOVE;
            },
            payload, [](gpointer ptr) { delete static_cast<Payload*>(ptr); });
}

void TranslationEngine::emitSourceInfo(const std::shared_ptr<SharedState>& st, uint64_t gen,
                                       const std::string& sourceBadge) {
    if (sourceBadge.empty()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lk(st->uiMu);
        if (st->activeGen.load() != gen) {
            return;
        }
        st->hasSourceInfo = true;
        st->pendingSourceBadge = sourceBadge;
    }
    scheduleFlushOnMain(st, gen);
}

void TranslationEngine::emitReasoningDelta(const std::shared_ptr<SharedState>& st, uint64_t gen,
                                           const std::string& utf8Delta) {
    if (utf8Delta.empty()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lk(st->uiMu);
        if (st->activeGen.load() != gen) {
            return;
        }
        st->pendingReasoningDelta.append(utf8Delta);
    }
    scheduleFlushOnMain(st, gen);
}

void TranslationEngine::emitDelta(const std::shared_ptr<SharedState>& st, uint64_t gen, const std::string& utf8Delta) {
    if (utf8Delta.empty()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lk(st->uiMu);
        if (st->activeGen.load() != gen) {
            return;
        }
        st->pendingDelta.append(utf8Delta);
    }
    scheduleFlushOnMain(st, gen);
}

void TranslationEngine::emitDone(const std::shared_ptr<SharedState>& st, uint64_t gen, const std::string& full,
                                 bool usedCtx, const std::string& sourceBadge) {
    {
        std::lock_guard<std::mutex> lk(st->uiMu);
        if (st->activeGen.load() != gen) {
            return;
        }
        st->hasFinal = true;
        st->finalText = full;
        st->finalUsedContext = usedCtx;
        st->finalSourceBadge = sourceBadge;
    }
    scheduleFlushOnMain(st, gen);
}

void TranslationEngine::emitError(const std::shared_ptr<SharedState>& st, uint64_t gen, const std::string& err,
                                  bool needsCfg) {
    {
        std::lock_guard<std::mutex> lk(st->uiMu);
        if (st->activeGen.load() != gen) {
            return;
        }
        st->hasError = true;
        st->errorMsg = err;
        st->errorNeedsConfig = needsCfg;
    }
    scheduleFlushOnMain(st, gen);
}

void TranslationEngine::start(TranslationRequest req, TranslationCallbackBundle callbacks) {
    cancel();
    const uint64_t gen = this->state->activeGen.load();
    {
        std::lock_guard<std::mutex> lk(this->state->uiMu);
        this->state->callbacks = std::move(callbacks);
    }

    auto st = this->state;
    spawnWorker([st, gen, req = std::move(req)]() mutable {
        const auto& preset = findProviderPreset(req.config.provider);
        const std::string provider = preset.id;
        auto isCancelled = [&]() { return st->activeGen.load() != gen; };
        auto setHandle = [&](const std::shared_ptr<HttpCancelToken>& tok) {
            if (!tok) return;
            bool closeNow = false;
            {
                std::lock_guard<std::mutex> lk(st->handleMu);
                if (isCancelled()) {
                    closeNow = true;
                } else {
                    st->activeHttpToken = tok;
                }
            }
            if (closeNow) {
                closeHttpTokenOnce(tok);
            }
        };
        auto unsetHandle = [&](const std::shared_ptr<HttpCancelToken>& tok) {
            if (!tok) return;
            std::lock_guard<std::mutex> lk(st->handleMu);
            if (st->activeHttpToken == tok) {
                st->activeHttpToken.reset();
            }
        };

        const bool useSyncedAi =
                (provider == "ai_assistant" || provider == "smart_free" || provider == "edge_free");
        const auto& aiPreset = findAiProviderPreset(req.config.aiProvider);
        const std::string cacheProviderKey =
                useSyncedAi ? (std::string("ai:") + aiPreset.id) : provider;

        const bool isVisionReq = (req.granularity == SelectionGranularity::VisionFormula && !req.visionPngBase64.empty());
        const std::string domainId =
                req.config.domainGlossary.empty() ? "all_science" : req.config.domainGlossary;
        const std::string sessSig = buildSessionGlossarySig(req.context.glossary);
        const std::string effectiveTarget = detectAutoTargetLang(req.text);
        std::string modelSig;
        if (useSyncedAi) {
            if (std::string(aiPreset.id) == "local_acp") {
                modelSig = isVisionReq ? req.config.aiCliVisionModel : req.config.aiCliTextModel;
                if (modelSig.empty()) {
                    modelSig = isVisionReq ? "acp_vision_fast" : "acp_fast";
                }
            } else {
                modelSig = isVisionReq ? (!req.config.aiVisionModel.empty() ? req.config.aiVisionModel
                                                                            : aiPreset.defaultVisionModel)
                                       : (!req.config.aiTextModel.empty() ? req.config.aiTextModel
                                                                          : aiPreset.defaultTextModel);
                if (std::string(aiPreset.id) == "siliconflow" && modelSig == "Qwen/Qwen2.5-VL-72B-Instruct") {
                    modelSig = "Qwen/Qwen3-VL-32B-Instruct";
                }
            }
        } else {
            modelSig = isVisionReq ? (!req.config.visionModel.empty() ? req.config.visionModel
                                                                      : preset.defaultVisionModel)
                                   : (!req.config.textModel.empty() ? req.config.textModel
                                                                    : preset.defaultTextModel);
        }
        std::string extraCtxRaw = "m=" + modelSig;
        if (req.config.includePaperContext) {
            extraCtxRaw += "|po=" + req.context.paperOverview + "|sp=" + req.context.surroundingParagraph;
        }
        const std::string extraContextSig = TranslateCrypto::sha256Hex(extraCtxRaw).substr(0, 12);
        const std::string cacheKey = LocalAcademicStore::makeCacheKey(
                req.text, effectiveTarget, cacheProviderKey, domainId, req.config.includePaperContext, sessSig,
                extraContextSig);

        // 0. SQLite local cache lookup (instantaneous, cross-platform, zero network / zero compute)
        if (!isVisionReq && req.config.enableLocalCache && !req.bypassCache) {
            std::string cachedProviderTag;
            if (auto hit = LocalAcademicStore::instance().lookupCache(cacheKey, &cachedProviderTag)) {
                const std::string badge =
                        cachedProviderTag.empty() ? "⚡ 本地缓存" : ("⚡ 本地缓存 · " + cachedProviderTag);
                emitDone(st, gen, *hit, false, badge);
                return;
            }
        }

        // 0.5 Local offline academic dictionary/glossary (legacy free web MT routes retired into ai_assistant)
        if (provider == "offline_local") {
            if (isVisionReq && req.text.empty()) {
                emitError(st, gen, "免 Key 文本通道不支持纯图片公式识别，请切至通义千问 / 硅基流动 / 本地 Ollama。", false);
                return;
            }

            // Single word / short term fast funnel:
            const bool isWordOrShortTerm = (req.granularity == SelectionGranularity::WordOrTerm);
            if (isWordOrShortTerm && effectiveTarget == "en" && provider == "offline_local") {
                if (auto zhHit = LocalAcademicStore::instance().lookupChineseEntry(req.text, domainId)) {
                    emitDone(st, gen, zhHit->meaning + "\n\n离线翻译仅供参考", false, "离线翻译仅供参考");
                    return;
                }
            }
            if (isWordOrShortTerm && effectiveTarget != "en") {
                auto localEntry = LocalAcademicStore::instance().lookupDictionaryEntry(req.text, domainId);
                std::string onlineExplain;
#ifdef _WIN32
                if (provider != "offline_local" && (!localEntry || req.fetchOnlineDictExtra)) {
                    lookupYoudaoPublicDict(LocalAcademicStore::stripOuterPunct(req.text), onlineExplain, setHandle,
                                           unsetHandle, isCancelled);
                    if (isCancelled()) return;
                }
#endif
                if (localEntry || !onlineExplain.empty()) {
                    std::ostringstream oss;
                    if (localEntry) {
                        if (!localEntry->phonetic.empty()) {
                            oss << localEntry->phonetic << "\n";
                        }
                        if (localEntry->fromDomainGlossary) {
                            oss << "【" << getDomainGlossaryDisplayName(domainId) << "首选译名】"
                                << localEntry->meaning << "\n";
                        } else {
                            oss << (localEntry->pos.empty() ? "" : localEntry->pos + " ") << localEntry->meaning << "\n";
                        }
                        if (!localEntry->domainNote.empty()) {
                            oss << "说明：" << localEntry->domainNote << "\n";
                        }
                    }
                    if (!onlineExplain.empty()) {
                        oss << (localEntry ? "\n【有道公开词典】" : "") << onlineExplain;
                    }
                    const std::string finalDict = oss.str();
                    const std::string srcTag =
                            onlineExplain.empty()
                                    ? (localEntry->fromDomainGlossary ? "本地学科术语库" : "本地学术词典")
                                    : (localEntry ? "本地术语 + 网络释义" : "网络词典");
                    if (req.config.enableLocalCache) {
                        LocalAcademicStore::instance().putCache(cacheKey, req.text, effectiveTarget, srcTag,
                                                                domainId, finalDict);
                    }
                    emitDone(st, gen, finalDict, false, srcTag);
                    return;
                }
            }

            if (provider == "offline_local") {
                const std::string fb = LocalAcademicStore::instance().buildOfflineFallbackText(
                        req.text, domainId, req.context.glossary);
                emitDone(st, gen, fb, false, "离线词块释义");
                return;
            }

#ifndef _WIN32
            emitError(st, gen, "当前构建环境暂未启用 WinHTTP/libcurl 在线翻译传输，请切换至「仅本地」离线词库。", false);
            return;
#else
            std::string translated;
            std::string hitBadge;
            if (provider == "edge_free") {
                if (translateViaEdgeFree(req.text, effectiveTarget, translated, setHandle, unsetHandle, isCancelled) &&
                    !isUntranslatedEcho(req.text, translated)) {
                    hitBadge = "在线翻译";
                } else if (!isCancelled() &&
                           translateViaGoogleGtx(req.text, effectiveTarget, translated, setHandle, unsetHandle,
                                                 isCancelled)) {
                    hitBadge = "在线翻译";
                } else if (!isCancelled() &&
                           translateViaYoudaoPublic(req.text, translated, setHandle, unsetHandle, isCancelled) &&
                           !isUntranslatedEcho(req.text, translated)) {
                    hitBadge = "在线翻译";
                } else {
                    translated.clear();
                }
            } else {
                if (translateViaGoogleGtx(req.text, effectiveTarget, translated, setHandle, unsetHandle, isCancelled)) {
                    hitBadge = "在线翻译";
                } else if (!isCancelled() &&
                           translateViaEdgeFree(req.text, effectiveTarget, translated, setHandle, unsetHandle,
                                                isCancelled) &&
                           !isUntranslatedEcho(req.text, translated)) {
                    hitBadge = "在线翻译";
                } else if (!isCancelled() &&
                           translateViaYoudaoPublic(req.text, translated, setHandle, unsetHandle, isCancelled) &&
                           !isUntranslatedEcho(req.text, translated)) {
                    hitBadge = "在线翻译";
                } else {
                    translated.clear();
                }
            }

            if (isCancelled()) return;

            if (!translated.empty() && !isUntranslatedEcho(req.text, translated)) {
                const std::string finalOut =
                        (effectiveTarget != "en")
                                ? appendMatchedTermsFooter(translated, req.text, domainId, req.context.glossary)
                                : translated;
                if (req.config.enableLocalCache) {
                    LocalAcademicStore::instance().putCache(cacheKey, req.text, effectiveTarget, hitBadge,
                                                            domainId, finalOut);
                }
                emitDone(st, gen, finalOut, false, hitBadge);
                return;
            }

            // Network unreachable -> concise offline fallback (NEVER cache offline fallback into SQLite)
            const std::string fb =
                    LocalAcademicStore::instance().buildOfflineFallbackText(req.text, domainId, req.context.glossary);
            emitDone(st, gen, fb, false, "离线词块释义");
            return;
#endif
        }

        // 0.8 Cross-platform local ACP CLI agent (e.g. Doubao CLI) — zero API key required
        if (provider == "local_acp" || (useSyncedAi && std::string(aiPreset.id) == "local_acp")) {
            const bool useVision = isVisionReq;
            AcpPromptRequest acpReq;
            const std::string rawCliCmd = useSyncedAi
                                                  ? req.config.aiCliCommand
                                                  : (!req.config.translateCliCommand.empty()
                                                             ? req.config.translateCliCommand
                                                             : req.config.aiCliCommand);
            acpReq.customCliCommand = normalizeAcpCliCommand(rawCliCmd);
            acpReq.explicitModel =
                    useSyncedAi ? (useVision ? req.config.aiCliVisionModel : req.config.aiCliTextModel)
                                : (useVision ? req.config.visionModel : req.config.textModel);
            acpReq.tier = useVision ? AcpRouteTier::VisionFast : AcpRouteTier::FastText;
            acpReq.desiredEffort = "low";
            acpReq.systemPrompt = buildAcademicSystemPrompt(req, effectiveTarget);
            acpReq.userPrompt =
                    useVision ? "请识别并解析这张学术 PDF 截图中的公式/内容。" : buildAcademicUserContent(req);
            acpReq.imageBase64 = useVision ? req.visionPngBase64 : "";
            acpReq.timeoutMs = useVision ? 45000 : 90000;

            auto tok = std::make_shared<HttpCancelToken>();
            setHandle(tok);
            AcpTokenUnregisterGuard tokGuard{tok, unsetHandle};

            std::string resolvedLabel;
            AcpStreamCallbacks cbs;
            cbs.onModelResolved = [&](const std::string& badge) {
                if (!badge.empty()) {
                    resolvedLabel = badge;
                    emitSourceInfo(st, gen, "AI · " + badge);
                }
            };
            cbs.onTextDelta = [&](const std::string& delta) {
                if (!delta.empty()) {
                    emitDelta(st, gen, delta);
                }
            };

            std::string outFull;
            std::string outResolvedModel;
            std::string outErr;
            bool outNeedsCfg = false;
            const bool ok = AcpCliClient::instance().runPrompt(acpReq, cbs, isCancelled, makeAcpCancelBridge(tok),
                                                               outFull, outResolvedModel, outErr, outNeedsCfg);
            if (isCancelled()) {
                return;
            }
            if (!ok) {
                emitError(st, gen, outErr.empty() ? "本地 CLI 调用失败，请检查配置与登录状态。" : outErr, outNeedsCfg);
                return;
            }
            if (outFull.empty()) {
                emitError(st, gen, "本地 CLI 未返回有效译文。", false);
                return;
            }
            const std::string finalModel = !outResolvedModel.empty() ? outResolvedModel : resolvedLabel;
            const std::string badge =
                    !finalModel.empty() ? ("AI · " + finalModel) : std::string("AI · 本地 CLI");
            if (!isVisionReq && req.config.enableLocalCache) {
                LocalAcademicStore::instance().putCache(cacheKey, req.text, effectiveTarget, badge, domainId, outFull);
            }
            const bool usedCtx = req.config.includePaperContext &&
                                 (!req.context.paperOverview.empty() || !req.context.surroundingParagraph.empty() ||
                                  !req.context.glossary.empty());
            emitDone(st, gen, outFull, usedCtx, badge);
            return;
        }

#ifndef _WIN32
        emitError(st, gen, "当前构建环境暂未启用 WinHTTP/libcurl 云端翻译传输，请切换至「仅本地」离线词库。", false);
        return;
#else

        // 1. Baidu Translate Open Platform (MD5 signed)
        if (provider == "baidu") {
            if (req.granularity == SelectionGranularity::VisionFormula && req.text.empty()) {
                emitError(st, gen, "百度翻译不支持纯图片公式识别，请切换通义千问 / 硅基流动 / 本地 Ollama。", false);
                return;
            }
            const std::string appId = req.config.baiduAppId;
            std::string secret;
            SecretStringGuard secretGuard{secret};
            const bool decOk = TranslateCrypto::decryptSecret(req.config.baiduSecretEnc, secret);
            if (appId.empty() || !decOk || secret.empty()) {
                emitError(st, gen, decOk ? "请先填写百度翻译 AppID 和密钥。" : "当前设备无法解密百度密钥，请重新填写。",
                          true);
                return;
            }
            const std::string salt = randomSalt();
            const std::string sign = TranslateCrypto::md5Hex(appId + req.text + salt + secret);
            TranslateCrypto::secureZero(secret);

            const std::string baiduTo = (effectiveTarget == "en") ? "en" : "zh";
            std::string form = "q=" + urlEncode(req.text) + "&from=auto&to=" + baiduTo + "&appid=" + urlEncode(appId) +
                               "&salt=" + urlEncode(salt) + "&sign=" + urlEncode(sign);
            std::string resp;
            DWORD status = 0;
            std::string errMsg;
            std::vector<std::wstring> hdrs = {L"Content-Type: application/x-www-form-urlencoded; charset=UTF-8"};
            const std::string url = (req.config.customApiBase.find("127.0.0.1") != std::string::npos ||
                                     req.config.customApiBase.find("localhost") != std::string::npos) &&
                                                    req.config.customApiBase.find("baidu") != std::string::npos
                                            ? req.config.customApiBase
                                            : preset.defaultBaseUrl;
            if (!runWinHttpPost(url, hdrs, form,
                                [&](const char* d, size_t n) {
                                    resp.append(d, n);
                                    return true;
                                },
                                setHandle, unsetHandle, isCancelled, status, errMsg)) {
                if (!errMsg.empty()) emitError(st, gen, errMsg, false);
                return;
            }
            std::string errCode;
            if (findJsonStringField(resp, "error_code", errCode) && !errCode.empty() && errCode != "52000") {
                emitError(st, gen, baiduErrorExplain(errCode), errCode == "52003" || errCode == "54001");
                return;
            }
            std::string out;
            size_t pos = 0;
            while (true) {
                std::string dst;
                const size_t hit = resp.find("\"dst\"", pos);
                if (hit == std::string::npos) break;
                if (findJsonStringField(resp, "dst", dst, hit)) {
                    if (!out.empty()) out += "\n";
                    out += dst;
                }
                pos = hit + 5;
            }
            if (out.empty()) {
                emitError(st, gen, "百度翻译未返回有效译文：" + resp.substr(0, 160), false);
                return;
            }
            if (effectiveTarget != "en") {
                out = appendMatchedTermsFooter(out, req.text, domainId, req.context.glossary);
            }
            if (req.config.enableLocalCache) {
                LocalAcademicStore::instance().putCache(cacheKey, req.text, effectiveTarget, preset.displayName,
                                                        domainId, out);
            }
            emitDone(st, gen, out, false, preset.displayName);
            return;
        }

        // 2. Youdao Zhiyun API v3 (SHA-256 signed + dictionary phonetics & explains)
        if (provider == "youdao") {
            if (req.granularity == SelectionGranularity::VisionFormula && req.text.empty()) {
                emitError(st, gen, "有道智云文本接口不支持纯图片公式识别，请切换多模态大模型。", false);
                return;
            }
            const std::string appKey = req.config.youdaoAppKey;
            std::string secret;
            SecretStringGuard secretGuard{secret};
            const bool decOk = TranslateCrypto::decryptSecret(req.config.youdaoSecretEnc, secret);
            if (appKey.empty() || !decOk || secret.empty()) {
                emitError(st, gen, decOk ? "请先填写有道智云 AppKey 和应用密钥。" : "当前设备无法解密有道密钥，请重新填写。",
                          true);
                return;
            }
            const std::string salt = randomSalt();
            const std::string curtime = std::to_string(static_cast<long long>(std::time(nullptr)));
            const std::string trunc = youdaoTruncate(req.text);
            const std::string sign = TranslateCrypto::sha256Hex(appKey + trunc + salt + curtime + secret);
            TranslateCrypto::secureZero(secret);

            const std::string ydTo = (effectiveTarget == "en") ? "en" : "zh-CHS";
            std::string form = "q=" + urlEncode(req.text) + "&from=auto&to=" + ydTo + "&appKey=" + urlEncode(appKey) +
                               "&salt=" + urlEncode(salt) + "&sign=" + urlEncode(sign) + "&signType=v3&curtime=" +
                               urlEncode(curtime);
            std::string resp;
            DWORD status = 0;
            std::string errMsg;
            std::vector<std::wstring> hdrs = {L"Content-Type: application/x-www-form-urlencoded; charset=UTF-8"};
            const std::string url = (req.config.customApiBase.find("127.0.0.1") != std::string::npos ||
                                     req.config.customApiBase.find("localhost") != std::string::npos) &&
                                                    req.config.customApiBase.find("youdao") != std::string::npos
                                            ? req.config.customApiBase
                                            : preset.defaultBaseUrl;
            if (!runWinHttpPost(url, hdrs, form,
                                [&](const char* d, size_t n) {
                                    resp.append(d, n);
                                    return true;
                                },
                                setHandle, unsetHandle, isCancelled, status, errMsg)) {
                if (!errMsg.empty()) emitError(st, gen, errMsg, false);
                return;
            }
            std::string errCode;
            if (findJsonStringField(resp, "errorCode", errCode) && !errCode.empty() && errCode != "0") {
                emitError(st, gen, youdaoErrorExplain(errCode), errCode == "108" || errCode == "202");
                return;
            }
            auto transArr = findJsonStringArray(resp, "translation");
            std::ostringstream oss;
            for (size_t i = 0; i < transArr.size(); ++i) {
                if (i > 0) oss << "\n";
                oss << transArr[i];
            }
            // Enrich dictionary info when available (phonetic + multi-POS explains)
            std::string usPh, ukPh;
            const bool hasUs = findJsonStringField(resp, "us-phonetic", usPh);
            const bool hasUk = findJsonStringField(resp, "uk-phonetic", ukPh);
            if (hasUs || hasUk) {
                oss << "\n\n";
                if (hasUs) oss << "US /" << usPh << "/  ";
                if (hasUk) oss << "UK /" << ukPh << "/";
            }
            auto explains = findJsonStringArray(resp, "explains");
            if (!explains.empty()) {
                oss << "\n【词典释义】\n";
                for (const auto& ex: explains) {
                    oss << "• " << ex << "\n";
                }
            }
            const std::string out = oss.str();
            if (out.empty()) {
                emitError(st, gen, "有道智云未返回有效译文：" + resp.substr(0, 160), false);
                return;
            }
            if (req.config.enableLocalCache) {
                LocalAcademicStore::instance().putCache(cacheKey, req.text, effectiveTarget, preset.displayName,
                                                        domainId, out);
            }
            emitDone(st, gen, out, false, preset.displayName);
            return;
        }

        // 3. OpenAI-Compatible SSE Streaming LLM (DeepSeek / Qwen / SiliconFlow / Gemini / Ollama / Custom)
        std::string apiKey;
        SecretStringGuard keyGuard{apiKey};
        bool decOk = true;
        if (useSyncedAi) {
            if (!req.config.aiApiKeyEnc.empty()) {
                decOk = TranslateCrypto::decryptSecret(req.config.aiApiKeyEnc, apiKey);
            } else if (!req.config.llmApiKeyEnc.empty()) {
                decOk = TranslateCrypto::decryptSecret(req.config.llmApiKeyEnc, apiKey);
            }
            if (aiPreset.requiresKey && (!decOk || apiKey.empty())) {
                emitError(st, gen,
                          decOk ? (std::string("尚未配置 ") + aiPreset.shortLabel +
                                   " 的 API Key。请点击卡片右上角「配置 API」填写密钥，或切换至免 Key 的「本地豆包 CLI / Ollama」。")
                                : "当前设备无法解密 API Key，请重新填写保存。",
                          true);
                return;
            }
        } else {
            decOk = TranslateCrypto::decryptSecret(req.config.llmApiKeyEnc, apiKey);
            if (preset.requiresKey && (!decOk || apiKey.empty())) {
                emitError(st, gen,
                          decOk ? (std::string("请先填写 ") + preset.displayName +
                                   " 的 API Key（或切到本地 Ollama / 百度 / 有道）。")
                                : "当前设备无法解密 API Key，请重新填写。",
                          true);
                return;
            }
        }

        const bool useVision = (req.granularity == SelectionGranularity::VisionFormula && !req.visionPngBase64.empty());
        const bool effectiveSupportsVision =
                useSyncedAi ? (aiPreset.supportsVision || !req.config.aiVisionModel.empty())
                            : (preset.supportsVision || !req.config.visionModel.empty());
        if (useVision && !effectiveSupportsVision) {
            emitError(st, gen,
                      std::string(useSyncedAi ? aiPreset.shortLabel : preset.displayName) +
                              " 为纯文本模型，公式截图识别请切至通义千问 / 硅基流动 / 本地 Ollama。",
                      false);
            return;
        }

        const std::string url =
                useSyncedAi ? (!req.config.aiApiBase.empty() ? req.config.aiApiBase : aiPreset.defaultBaseUrl)
                            : ((provider == "custom_openai" && !req.config.customApiBase.empty())
                                       ? req.config.customApiBase
                                       : (provider == "ollama" && !req.config.customApiBase.empty() &&
                                                          (req.config.customApiBase.find("127.0.0.1") !=
                                                                   std::string::npos ||
                                                           req.config.customApiBase.find("localhost") !=
                                                                   std::string::npos)
                                                  ? req.config.customApiBase
                                                  : preset.defaultBaseUrl));

        std::string model;
        if (useSyncedAi) {
            std::string tModel =
                    !req.config.aiTextModel.empty() ? req.config.aiTextModel : aiPreset.defaultTextModel;
            std::string vModel =
                    !req.config.aiVisionModel.empty() ? req.config.aiVisionModel : aiPreset.defaultVisionModel;
            if (std::string(aiPreset.id) == "siliconflow" && vModel == "Qwen/Qwen2.5-VL-72B-Instruct") {
                vModel = "Qwen/Qwen3-VL-32B-Instruct";
            }
            model = useVision ? vModel : tModel;
            if (model.empty()) {
                model = useVision ? aiPreset.defaultVisionModel : aiPreset.defaultTextModel;
            }
        } else {
            model = useVision ? (!req.config.visionModel.empty() ? req.config.visionModel : preset.defaultVisionModel)
                              : (!req.config.textModel.empty() ? req.config.textModel : preset.defaultTextModel);
            if (model.empty()) {
                model = preset.defaultTextModel;
            }
        }

        const std::string sysPrompt = buildAcademicSystemPrompt(req, effectiveTarget);
        const std::string userContent = buildAcademicUserContent(req);

        std::ostringstream body;
        body << "{\"model\":\"" << jsonEscape(model) << "\",\"stream\":true,\"temperature\":0.2,\"messages\":[";
        body << "{\"role\":\"system\",\"content\":\"" << jsonEscape(sysPrompt) << "\"},";
        if (useVision) {
            body << "{\"role\":\"user\",\"content\":[";
            body << "{\"type\":\"text\",\"text\":\"" << jsonEscape("请识别并解析这张学术 PDF 截图中的公式/内容。") << "\"},";
            body << "{\"type\":\"image_url\",\"image_url\":{\"url\":\"" << jsonEscape(makeImageDataUrl(req.visionPngBase64))
                 << "\"}}]}]}";
        } else {
            body << "{\"role\":\"user\",\"content\":\"" << jsonEscape(userContent) << "\"}]}";
        }

        std::vector<std::wstring> headers = {L"Content-Type: application/json", L"Accept: text/event-stream"};
        if (!apiKey.empty()) {
            headers.push_back(L"Authorization: Bearer " + utf8ToWide(apiKey));
        }
        TranslateCrypto::secureZero(apiKey);

        const bool usedCtx = req.config.includePaperContext &&
                             (!req.context.paperOverview.empty() || !req.context.surroundingParagraph.empty() ||
                              !req.context.glossary.empty());
        const std::string doneBadge =
                useSyncedAi ? (std::string("AI · ") + aiPreset.shortLabel + (usedCtx ? "（结合语境）" : ""))
                            : std::string(preset.displayName);
        std::string sseLineBuffer;
        std::string utf8TailBuffer;
        std::string fullResponse;
        std::string rawErrorBody;
        DWORD statusCode = 0;
        std::string errMsg;
        bool notifiedThinking = false;

        auto processLine = [&](const std::string& lineRaw) -> bool {
            if (isCancelled()) return false;
            std::string line = lineRaw;
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            if (line.rfind("data:", 0) == 0) {
                std::string payload = line.substr(5);
                if (!payload.empty() && payload.front() == ' ') {
                    payload.erase(0, 1);
                }
                if (payload == "[DONE]") {
                    return false;
                }
                std::string delta;
                if (extractSseDeltaContent(payload, delta) && !delta.empty()) {
                    fullResponse.append(delta);
                    emitDelta(st, gen, delta);
                } else if (!notifiedThinking && fullResponse.empty() &&
                           payload.find("\"reasoning_content\"") != std::string::npos) {
                    notifiedThinking = true;
                    emitSourceInfo(st, gen, "💭 AI 思考精翻中…");
                }
            }
            return true;
        };

        const bool httpOk = runWinHttpPost(
                url, headers, body.str(),
                [&](const char* data, size_t len) -> bool {
                    if (statusCode >= 400) {
                        rawErrorBody.append(data, len);
                        return rawErrorBody.size() < 2048;
                    }
                    std::string safeChunk = splitValidUtf8Chunk(utf8TailBuffer, std::string(data, len));
                    sseLineBuffer.append(safeChunk);
                    size_t nl = 0;
                    while ((nl = sseLineBuffer.find('\n')) != std::string::npos) {
                        std::string oneLine = sseLineBuffer.substr(0, nl);
                        sseLineBuffer.erase(0, nl + 1);
                        if (!processLine(oneLine)) {
                            return false;
                        }
                    }
                    return true;
                },
                setHandle, unsetHandle, isCancelled, statusCode, errMsg);

        if (isCancelled()) {
            return;
        }
        if (statusCode >= 400) {
            std::string apiErr;
            findJsonStringField(rawErrorBody, "message", apiErr);
            if (apiErr.empty()) apiErr = rawErrorBody.substr(0, 220);
            emitError(st, gen, "接口返回 HTTP " + std::to_string(statusCode) + "：" + apiErr,
                      statusCode == 401 || statusCode == 403);
            return;
        }
        if (!httpOk && !errMsg.empty()) {
            emitError(st, gen, errMsg, false);
            return;
        }
        // Flush any remaining partial line (e.g. non-SSE JSON response)
        if (!utf8TailBuffer.empty()) {
            sseLineBuffer.append(splitValidUtf8Chunk(utf8TailBuffer, ""));
        }
        if (!sseLineBuffer.empty()) {
            if (sseLineBuffer.rfind("data:", 0) == 0) {
                processLine(sseLineBuffer);
            } else if (fullResponse.empty()) {
                std::string content;
                if (extractSseDeltaContent(sseLineBuffer, content) && !content.empty()) {
                    fullResponse = content;
                    emitDelta(st, gen, content);
                }
            }
        }
        if (fullResponse.empty()) {
            emitError(st, gen, "未收到有效译文内容，请检查模型名称与接口地址。", false);
            return;
        }
        if (!isVisionReq && req.config.enableLocalCache) {
            LocalAcademicStore::instance().putCache(cacheKey, req.text, effectiveTarget, doneBadge, domainId,
                                                    fullResponse);
        }
        emitDone(st, gen, fullResponse, usedCtx, doneBadge);
#endif
    });
}

const std::vector<AiProviderPreset>& getAiProviderPresets() { return kAiPresets; }

const AiProviderPreset& findAiProviderPreset(const std::string& providerId) {
    for (const auto& p: kAiPresets) {
        if (providerId == p.id) {
            return p;
        }
    }
    return kAiPresets.front();
}

namespace {

std::string utf8SafeTruncate(const std::string& s, size_t maxBytes) {
    if (s.size() <= maxBytes) {
        return s;
    }
    size_t pos = maxBytes;
    while (pos > 0 && (static_cast<unsigned char>(s[pos]) & 0xC0U) == 0x80U) {
        --pos;
    }
    return s.substr(0, pos);
}

bool extractSseDeltaField(const std::string& json, const std::string& fieldName, std::string& outDelta) {
    outDelta.clear();
    const size_t choicesPos = json.find("\"choices\"");
    if (choicesPos != std::string::npos) {
        size_t deltaKey = json.find("\"delta\"", choicesPos);
        if (deltaKey != std::string::npos) {
            size_t braceOpen = json.find('{', deltaKey + 7);
            if (braceOpen != std::string::npos) {
                size_t braceEnd = findMatchingJsonObjectEnd(json, braceOpen);
                if (findJsonStringField(json, fieldName, outDelta, braceOpen, braceEnd)) {
                    return true;
                }
            }
        }
        size_t msgKey = json.find("\"message\"", choicesPos);
        if (msgKey != std::string::npos) {
            size_t braceOpen = json.find('{', msgKey + 9);
            if (braceOpen != std::string::npos) {
                size_t braceEnd = findMatchingJsonObjectEnd(json, braceOpen);
                if (findJsonStringField(json, fieldName, outDelta, braceOpen, braceEnd)) {
                    return true;
                }
            }
        }
    }
    return findJsonStringField(json, fieldName, outDelta);
}

std::string buildAiSystemPrompt(AiTaskKind kind, const std::string& overview, const std::string& ctxSnippet) {
    std::ostringstream oss;
    oss << "你是嵌入在 Xournal++ Studio PDF 阅读与手写批注软件中的学术与理工学习助手。\n"
        << "回答规范：\n"
        << "- 默认使用清晰、自然的简体中文，直击要害，拒绝空泛套话；\n"
        << "- 结构紧凑易读，可用 ## 小标题、**重点**、• 要点列表；\n"
        << "- 界面采用原生易读数学排版而非网页 LaTeX 引擎：正文中严禁堆砌 \\text{...}、\\quad、\\dfrac、\\left、\\right 等原始 LaTeX 宏代码；请直接使用清晰易读的数学符号（如 (x² - 1) / (x² - 3x + 2)、x ≠ 1、≤、≥、→、∞、√、∫、·、×）并分步写清推导；仅当用户明确要求提取 LaTeX 源码时才输出 ```latex 代码块；\n"
        << "- 数学与物理推理尽量写出关键中间步骤，不确定处坦诚说明，不要臆造。";

    switch (kind) {
        case AiTaskKind::DocSummary:
            oss << "\n当前任务：【全文快速导读】请基于文档目录与所提供的代表性页面内容，依次输出：\n"
                << "1. ## 核心问题（1～2 句）\n"
                << "2. ## 主要方法与关键概念（分点精炼）\n"
                << "3. ## 关键结论与重点页\n"
                << "凡提到具体章节或结论，请务必在句末附上文中实际出现过的 `[P.页码]` 锚点（严禁编造未出现的页码），便于读者点击跳转。";
            break;
        case AiTaskKind::DocDeepSummary:
            oss << "\n当前任务：【全文深度导读】请综合文档目录与全部章节的分段研读笔记，输出结构清晰、论据可靠的全篇综合报告：\n"
                << "1. ## 研究背景与核心问题\n"
                << "2. ## 章节脉络与核心方法（按逻辑分点）\n"
                << "3. ## 关键结论、局限与重点页\n"
                << "严格保留原笔记中真实出现的 `[P.页码]` 锚点（严禁臆造页码）。";
            break;
        case AiTaskKind::PageSummary:
            oss << "\n当前任务：【本页精讲】请结合当前页内容（或渲染图片中的印刷与手写笔迹），用通俗清晰的语言梳理本页核心概念、推导主线与容易忽略的细节。";
            break;
        case AiTaskKind::VisionAsk:
            oss << "\n当前任务：【框选识图与手写查错】所附截图可能同时包含印刷原题/公式/图表以及用户的手写演算笔迹（红/蓝/黑等墨水）。请先简要确认识别到的关键内容，再直接回应用户的具体问题；若是手写解题查错，请明确指出哪一步开始出错、为什么错以及正确的修正步骤；若用户消息要求首行输出 `> 📝 识别问题：...`，请严格遵守该格式先回显识别出的问题与公式，再换行作答。";
            break;
        case AiTaskKind::VisionOcr:
            oss << "\n当前任务：【纯净 OCR 文字提取】请严格忠实识别截图中的全部印刷体与手写文字（中文、英文、数字、标点与符号），按原有阅读顺序与段落换行直接输出正文。\n"
                << "严格禁止输出任何开场白、寒暄、解释、总结或“识别结果如下”之类提示语；若包含少量行内数学公式，直接用清晰易读的 Unicode 数学符号输出；无法辨认的个别字用 `[?]` 标出。";
            break;
        case AiTaskKind::SelectionExplain:
            oss << "\n当前任务：【划词精解与追问】用户正在阅读文档并选中了一段内容提问。请结合提供的文章背景与上下文，用准确又通俗的方式回答，并允许自然衔接后续追问。";
            break;
        case AiTaskKind::SymbolGenealogy:
            oss << "\n当前任务：【符号与术语溯源】请严格依据本地检索出的各页原文证据（`=== [P.x] ===`），用简洁直白的 3 点回答：\n"
                << "1. **首次定义与出处**：指出在哪个 `[P.x]` 首次引入或定义（严禁编造证据中未出现的页码）；\n"
                << "2. **核心含义与作用**：解释其数学/物理/工程意义及单位或约束；\n"
                << "3. **当前页语境指代**：说明它在本页公式或论述中具体承担的角色。";
            break;
        case AiTaskKind::ScannedDocVisionSummary:
            oss << "\n当前任务：【扫描版文档视觉导读】所附图片是该无文字层扫描 PDF/试卷的关键页拼图，每格左上角标注有 `[P.x]`。请识别印刷正文与手写批注，依次输出：\n"
                << "1. ## 文档主题与类型\n"
                << "2. ## 页面/题型结构脉络（附上对应 `[P.x]`）\n"
                << "3. ## 关键重点与建议先读页";
            break;
        case AiTaskKind::FreeChat:
        case AiTaskKind::ConnectionTest:
            break;
    }

    if (!overview.empty() && kind != AiTaskKind::DocSummary && kind != AiTaskKind::DocDeepSummary &&
        kind != AiTaskKind::ConnectionTest && kind != AiTaskKind::VisionOcr) {
        oss << "\n\n【文档背景摘录】\n" << utf8SafeTruncate(overview, 1200);
    }
    if (!ctxSnippet.empty() && kind == AiTaskKind::SelectionExplain) {
        oss << "\n\n【当前选区上下文】\n" << utf8SafeTruncate(ctxSnippet, 1400);
    }
    return oss.str();
}

std::string formatAiHttpError(DWORD statusCode, const std::string& rawBody) {
    std::string apiErr;
    findJsonStringField(rawBody, "message", apiErr);
    if (apiErr.empty()) {
        apiErr = utf8SafeTruncate(rawBody, 220);
    }
    switch (statusCode) {
        case 401:
            return "鉴权失败（HTTP 401）：API Key 无效或已过期，请在模型配置中核对 Key。\n详情：" + apiErr;
        case 402:
            return "余额或额度不足（HTTP 402）：请检查服务商账户余额，或切换其他可用预设。\n详情：" + apiErr;
        case 403:
            return "访问被拒绝（HTTP 403）：当前 Key 可能无权调用所选模型。\n详情：" + apiErr;
        case 404:
            return "接口或模型不存在（HTTP 404）：请检查 API 地址与模型名称是否正确。\n详情：" + apiErr;
        case 429:
            return "请求过于频繁或配额已满（HTTP 429）：请稍后重试或切换其他模型。\n详情：" + apiErr;
        default:
            return "接口返回 HTTP " + std::to_string(statusCode) + "：" + apiErr;
    }
}

}  // namespace

void TranslationEngine::startAiChat(AiChatRequest req, TranslationCallbackBundle callbacks) {
    cancel();
    const uint64_t gen = this->state->activeGen.load();
    {
        std::lock_guard<std::mutex> lk(this->state->uiMu);
        this->state->callbacks = std::move(callbacks);
    }

    auto st = this->state;
    spawnWorker([st, gen, req = std::move(req)]() mutable {
        const auto& preset = findAiProviderPreset(req.config.aiProvider);
        auto isCancelled = [&]() { return st->activeGen.load() != gen; };
        auto setHandle = [&](const std::shared_ptr<HttpCancelToken>& tok) {
            if (!tok) return;
            bool closeNow = false;
            {
                std::lock_guard<std::mutex> lk(st->handleMu);
                if (isCancelled()) {
                    closeNow = true;
                } else {
                    st->activeHttpToken = tok;
                }
            }
            if (closeNow) {
                closeHttpTokenOnce(tok);
            }
        };
        auto unsetHandle = [&](const std::shared_ptr<HttpCancelToken>& tok) {
            if (!tok) return;
            std::lock_guard<std::mutex> lk(st->handleMu);
            if (st->activeHttpToken == tok) {
                st->activeHttpToken.reset();
            }
        };

        // Cross-platform local ACP CLI agent (e.g. Doubao CLI) — zero API key required
        if (std::string(preset.id) == "local_acp") {
            const std::string cliCmd = normalizeAcpCliCommand(req.config.aiCliCommand);

            if (req.taskKind == AiTaskKind::ConnectionTest) {
                const AcpCliStatus acpStatus = AcpCliClient::instance().probeStatus(cliCmd, true);
                if (isCancelled()) return;
                if (!acpStatus.binaryFound || !acpStatus.loggedIn) {
                    std::string err = acpStatus.statusMessage;
                    if (err.empty()) {
                        err = !acpStatus.binaryFound
                                      ? "未检测到本机 doubao CLI，请先安装或在「CLI 路径」填写自定义 ACP 命令。"
                                      : "本地 CLI 尚未登录，请点击「扫码登录」后再测试连接。";
                    }
                    emitError(st, gen, err, true);
                    return;
                }
                const auto slotOrAuto = [](const std::string& s) -> std::string { return s.empty() ? "自动" : s; };
                std::ostringstream okMsg;
                okMsg << "✓ 本地 CLI 已就绪（" << (acpStatus.versionText.empty() ? "ACP" : acpStatus.versionText)
                      << " · " << acpStatus.models.size() << " 个模型）\n快槽："
                      << slotOrAuto(acpStatus.resolvedFastModel) << " · 推理："
                      << slotOrAuto(acpStatus.resolvedProModel) << " · 视觉："
                      << slotOrAuto(acpStatus.resolvedVisionModel);
                emitDone(st, gen, okMsg.str(), false, preset.shortLabel);
                return;
            }

            size_t lastUserTurnIdx = std::string::npos;
            for (size_t i = 0; i < req.history.size(); ++i) {
                if (req.history[i].role != "assistant") {
                    lastUserTurnIdx = i;
                }
            }
            bool currentTurnHasImage =
                    (lastUserTurnIdx != std::string::npos && !req.history[lastUserTurnIdx].imagePngBase64.empty());

            // Two-stage Map-Reduce pipeline for long-document deep summary via local ACP
            if (req.taskKind == AiTaskKind::DocDeepSummary && req.deepChunks.size() >= 2) {
                const size_t totalChunks = req.deepChunks.size();
                const size_t totalPages = req.docTotalPages;
                size_t cumAnalyzed = 0;
                std::vector<std::string> chunkNotes;
                chunkNotes.reserve(totalChunks);

                const std::string mapSys =
                        "你是严谨的学术文献研读助手。请严格依据本段原文（`=== [P.x] ===`），用 3～5 条精炼中文要点总结核心论点、方法/公式与结论。每条要点末尾务必附上原文真实出现的 `[P.x]` 页码锚点，严禁编造未出现的页码。";

                for (size_t ci = 0; ci < totalChunks; ++ci) {
                    if (isCancelled()) return;
                    const auto& ch = req.deepChunks[ci];
                    cumAnalyzed += ch.analyzedPages;
                    emitSourceInfo(st, gen,
                                   "深度导读：正在研读第 " + std::to_string(ci + 1) + "/" +
                                           std::to_string(totalChunks) + " 部分（P." + std::to_string(ch.startPage1) +
                                           "–" + std::to_string(ch.endPage1) + "，累计 " + std::to_string(cumAnalyzed) +
                                           "/" + std::to_string(totalPages) + " 页）…");

                    AcpPromptRequest mapReq;
                    mapReq.customCliCommand = cliCmd;
                    mapReq.explicitModel = req.config.aiCliTextModel;
                    mapReq.tier = AcpRouteTier::FastText;
                    mapReq.systemPrompt = mapSys;
                    mapReq.userPrompt = ch.text;
                    mapReq.timeoutMs = 90000;

                    auto mapTok = std::make_shared<HttpCancelToken>();
                    setHandle(mapTok);
                    AcpTokenUnregisterGuard mapGuard{mapTok, unsetHandle};

                    std::string note;
                    std::string mapResolvedModel;
                    std::string mapErr;
                    bool mapNeedsCfg = false;
                    const bool mapOk = AcpCliClient::instance().runPrompt(
                            mapReq, AcpStreamCallbacks{}, isCancelled, makeAcpCancelBridge(mapTok), note,
                            mapResolvedModel, mapErr, mapNeedsCfg);
                    if (isCancelled()) return;
                    if (!mapOk) {
                        emitError(st, gen,
                                  "深度导读第 " + std::to_string(ci + 1) + " 部分失败：" +
                                          (mapErr.empty() ? "本地 CLI 调用异常。" : mapErr),
                                  mapNeedsCfg);
                        return;
                    }
                    if (note.empty()) {
                        emitError(st, gen, "深度导读第 " + std::to_string(ci + 1) + " 部分未返回有效摘要内容。", false);
                        return;
                    }
                    chunkNotes.push_back("### " + ch.title + "（P." + std::to_string(ch.startPage1) + "–" +
                                         std::to_string(ch.endPage1) + "，已分析 " + std::to_string(ch.analyzedPages) +
                                         " 页）\n" + note);
                }

                if (isCancelled()) return;
                emitSourceInfo(st, gen,
                               "深度导读：正在生成全篇综合报告（已覆盖 " + std::to_string(cumAnalyzed) + "/" +
                                       std::to_string(totalPages) + " 页）…");

                std::ostringstream reduceUser;
                reduceUser << "文档总页数：" << totalPages << "，累计实际精读页数：" << cumAnalyzed << "\n";
                if (!req.paperOverview.empty()) {
                    reduceUser << "=== 目录结构 ===\n" << utf8SafeTruncate(req.paperOverview, 3000) << "\n\n";
                }
                reduceUser << "以下为全部章节的分段研读笔记，请整合成结构清晰的全篇深度导读：\n\n";
                for (const auto& n: chunkNotes) {
                    reduceUser << n << "\n\n";
                }
                req.history.clear();
                req.history.push_back({"user", reduceUser.str(), {}, {}});
                lastUserTurnIdx = 0;
                currentTurnHasImage = false;
                req.docAnalyzedPages = cumAnalyzed;
            }

            const bool isVisionOcr = (req.taskKind == AiTaskKind::VisionOcr);
            AcpRouteTier tier = AcpRouteTier::ProReasoning;
            int timeoutMs = 120000;
            std::string explicitModel = req.config.aiCliTextModel;
            if (isVisionOcr) {
                tier = AcpRouteTier::VisionFast;
                timeoutMs = 35000;
                explicitModel = req.config.aiCliVisionModel;
            } else if (req.taskKind == AiTaskKind::VisionAsk || req.taskKind == AiTaskKind::ScannedDocVisionSummary ||
                       currentTurnHasImage) {
                tier = AcpRouteTier::VisionDeep;
                timeoutMs = 120000;
                explicitModel = req.config.aiCliVisionModel;
            } else if (req.taskKind == AiTaskKind::SelectionExplain) {
                tier = AcpRouteTier::FastText;
                timeoutMs = 90000;
                explicitModel = req.config.aiCliTextModel;
            }

            const std::string sysPrompt = buildAiSystemPrompt(
                    req.taskKind, isVisionOcr ? "" : req.paperOverview, isVisionOcr ? "" : req.contextSnippet);

            std::string userPrompt;
            if (isVisionOcr) {
                // Strict OCR privacy boundary: never attach paperOverview, contextSnippet, or prior turns
                if (lastUserTurnIdx != std::string::npos && !req.history[lastUserTurnIdx].text.empty()) {
                    userPrompt = req.history[lastUserTurnIdx].text;
                } else {
                    userPrompt = "请严格识别截图中的全部文字并直接输出正文。";
                }
            } else {
                size_t histStartIdx = req.history.size() > 12 ? (req.history.size() - 12) : 0;
                while (histStartIdx < req.history.size() && req.history[histStartIdx].role == "assistant") {
                    ++histStartIdx;
                }
                const size_t turnCount = req.history.size() > histStartIdx ? (req.history.size() - histStartIdx) : 0;
                std::ostringstream histOss;
                for (size_t i = histStartIdx; i < req.history.size(); ++i) {
                    const auto& turn = req.history[i];
                    const bool isAssistant = (turn.role == "assistant");
                    std::string content;
                    if (!isAssistant && !turn.imagePngBase64.empty() && (!currentTurnHasImage || i != lastUserTurnIdx)) {
                        content = "[历史选区截图]\n" + turn.text;
                    } else if (!isAssistant && i < lastUserTurnIdx && turn.text.size() > 1200) {
                        const std::string tag =
                                !turn.displayText.empty() ? turn.displayText : std::string("历史文档分析");
                        content = "[已完成请求] " + tag + "\n摘录：" + utf8SafeTruncate(turn.text, 600) + " …";
                    } else {
                        content = turn.text;
                    }
                    if (turnCount == 1 && !isAssistant) {
                        histOss << content;
                    } else {
                        if (i > histStartIdx) {
                            histOss << "\n\n";
                        }
                        histOss << (isAssistant ? "【助手】\n" : "【用户】\n") << content;
                    }
                }
                userPrompt = histOss.str();
            }

            AcpPromptRequest acpReq;
            acpReq.customCliCommand = cliCmd;
            acpReq.explicitModel = explicitModel;
            acpReq.tier = tier;
            acpReq.systemPrompt = sysPrompt;
            acpReq.userPrompt = userPrompt;
            acpReq.imageBase64 = currentTurnHasImage ? req.history[lastUserTurnIdx].imagePngBase64 : "";
            acpReq.timeoutMs = timeoutMs;

            const std::string coverageSuffix =
                    (req.docTotalPages > 0 &&
                     (req.taskKind == AiTaskKind::DocSummary || req.taskKind == AiTaskKind::DocDeepSummary))
                            ? (" · 已覆盖 " + std::to_string(req.docAnalyzedPages) + "/" +
                               std::to_string(req.docTotalPages) + " 页")
                            : "";

            auto tok = std::make_shared<HttpCancelToken>();
            setHandle(tok);
            AcpTokenUnregisterGuard tokGuard{tok, unsetHandle};

            std::string resolvedLabel;
            bool notifiedThinking = false;
            bool gotText = false;
            AcpStreamCallbacks cbs;
            cbs.onModelResolved = [&](const std::string& badge) {
                if (!badge.empty()) {
                    resolvedLabel = badge;
                    emitSourceInfo(st, gen, "本地 CLI · " + badge);
                }
            };
            cbs.onReasoningDelta = [&](const std::string& thoughtDelta) {
                if (thoughtDelta.empty() || gotText) {
                    return;
                }
                if (!notifiedThinking) {
                    notifiedThinking = true;
                    emitSourceInfo(st, gen, "💭 思考推理中…");
                }
                emitReasoningDelta(st, gen, thoughtDelta);
            };
            cbs.onTextDelta = [&](const std::string& textDelta) {
                if (!textDelta.empty()) {
                    gotText = true;
                    emitDelta(st, gen, textDelta);
                }
            };

            std::string fullText;
            std::string outResolvedModel;
            std::string outErr;
            bool outNeedsCfg = false;
            const bool ok = AcpCliClient::instance().runPrompt(acpReq, cbs, isCancelled, makeAcpCancelBridge(tok),
                                                               fullText, outResolvedModel, outErr, outNeedsCfg);
            if (isCancelled()) return;
            if (!ok) {
                emitError(st, gen, outErr.empty() ? "本地 CLI 调用失败。" : outErr, outNeedsCfg);
                return;
            }
            if (fullText.empty()) {
                emitError(st, gen, "未收到有效 AI 回复，请检查本地 CLI 状态与模型配置。", false);
                return;
            }
            const std::string finalModel =
                    !outResolvedModel.empty() ? outResolvedModel : (!resolvedLabel.empty() ? resolvedLabel : "ACP");
            const std::string activeBadge = "本地 CLI · " + finalModel + coverageSuffix;
            emitDone(st, gen, fullText, true, activeBadge);
            return;
        }

#ifndef _WIN32
        emitError(st, gen, "当前构建环境暂未启用 WinHTTP/libcurl 网络传输。", false);
        return;
#else

        std::string apiKey;
        SecretStringGuard keyGuard{apiKey};
        bool decOk = true;
        if (!req.config.aiApiKeyEnc.empty()) {
            decOk = TranslateCrypto::decryptSecret(req.config.aiApiKeyEnc, apiKey);
        } else if (!req.config.llmApiKeyEnc.empty() && req.config.aiProvider == req.config.provider) {
            decOk = TranslateCrypto::decryptSecret(req.config.llmApiKeyEnc, apiKey);
        }
        if (preset.requiresKey && (!decOk || apiKey.empty())) {
            emitError(st, gen,
                      decOk ? (std::string("尚未配置 ") + preset.shortLabel +
                               " 的 API Key。请在上方「模型设置」填写并保存 Key（或切换本地 Ollama 免 Key 端口）。")
                            : "当前设备无法解密已保存的 API Key，请重新输入保存。",
                      true);
            return;
        }

        // Only inspect the latest user turn for vision capability & only upload the newest image bytes
        size_t lastUserTurnIdx = std::string::npos;
        for (size_t i = 0; i < req.history.size(); ++i) {
            if (req.history[i].role != "assistant") {
                lastUserTurnIdx = i;
            }
        }
        bool currentTurnHasImage =
                (lastUserTurnIdx != std::string::npos && !req.history[lastUserTurnIdx].imagePngBase64.empty());
        const bool hasImage = currentTurnHasImage;
        if (hasImage && !preset.supportsVision && req.config.aiVisionModel.empty()) {
            emitError(st, gen,
                      std::string(preset.shortLabel) +
                              " 官方接口暂不支持图片识别，请在模型设置中切换至「硅基流动」「Google Gemini」或「通义千问」。",
                      true);
            return;
        }

        const std::string url = !req.config.aiApiBase.empty() ? req.config.aiApiBase : preset.defaultBaseUrl;
        std::string textModelName =
                !req.config.aiTextModel.empty() ? req.config.aiTextModel : preset.defaultTextModel;
        std::string visionModelName =
                !req.config.aiVisionModel.empty() ? req.config.aiVisionModel : preset.defaultVisionModel;
        // Gracefully upgrade retired SiliconFlow Qwen2.5-VL-72B-Instruct default at runtime
        if (std::string(preset.id) == "siliconflow" && visionModelName == "Qwen/Qwen2.5-VL-72B-Instruct") {
            visionModelName = "Qwen/Qwen3-VL-32B-Instruct";
        }
        std::string model = hasImage ? visionModelName : textModelName;
        if (model.empty()) {
            model = hasImage ? preset.defaultVisionModel : preset.defaultTextModel;
        }
        if (model.empty()) {
            emitError(st, gen, "未指定模型名称，请在高级参数中填写模型名。", true);
            return;
        }

        std::vector<std::wstring> headers = {L"Content-Type: application/json"};
        if (req.taskKind != AiTaskKind::ConnectionTest) {
            headers.push_back(L"Accept: text/event-stream");
        }
        if (!apiKey.empty()) {
            headers.push_back(L"Authorization: Bearer " + utf8ToWide(apiKey));
        }

        // Connection test (fast non-streaming ping for text AND vision model when configured)
        if (req.taskKind == AiTaskKind::ConnectionTest) {
            TranslateCrypto::secureZero(apiKey);
            const auto t0 = std::chrono::steady_clock::now();
            std::ostringstream pingBody;
            pingBody << "{\"model\":\"" << jsonEscape(textModelName)
                     << "\",\"stream\":false,\"max_tokens\":16,\"messages\":[{\"role\":\"user\",\"content\":\"回复 OK\"}]}";
            std::string rawResp;
            DWORD statusCode = 0;
            std::string errMsg;
            const bool ok = runWinHttpPost(
                    url, headers, pingBody.str(),
                    [&](const char* d, size_t n) {
                        rawResp.append(d, n);
                        return rawResp.size() < 16384;
                    },
                    setHandle, unsetHandle, isCancelled, statusCode, errMsg, 12000);
            if (isCancelled()) return;
            if (statusCode >= 400) {
                emitError(st, gen, "文本模型测试失败：" + formatAiHttpError(statusCode, rawResp),
                          statusCode == 401 || statusCode == 402 || statusCode == 403 || statusCode == 404);
                return;
            }
            if (!ok && !errMsg.empty()) {
                emitError(st, gen, errMsg, false);
                return;
            }
            std::string content;
            const bool hasContent = extractSseDeltaField(rawResp, "content", content) ||
                                    extractSseDeltaField(rawResp, "reasoning_content", content);
            const bool hasChoicesJson = (rawResp.find("\"choices\"") != std::string::npos &&
                                         rawResp.find('{') != std::string::npos);
            if (statusCode != 200 || !(hasContent || hasChoicesJson)) {
                emitError(st, gen, "已连通地址但未收到合法 OpenAI JSON 响应，请核对 API 地址。", true);
                return;
            }

            const bool shouldTestVision =
                    (preset.supportsVision || !req.config.aiVisionModel.empty()) && !visionModelName.empty() &&
                    visionModelName != textModelName;
            if (shouldTestVision) {
                // Minimal valid 1x1 white PNG data-URL for real multimodal endpoint probe
                static constexpr const char* kTinyPngB64 =
                        "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8BQDwAEhQGAhKmMIQAAAABJRU5ErkJggg==";
                std::ostringstream vBody;
                vBody << "{\"model\":\"" << jsonEscape(visionModelName)
                      << "\",\"stream\":false,\"max_tokens\":16,\"messages\":[{\"role\":\"user\",\"content\":["
                      << "{\"type\":\"text\",\"text\":\"OK\"},"
                      << "{\"type\":\"image_url\",\"image_url\":{\"url\":\"data:image/png;base64,"
                      << kTinyPngB64 << "\"}}]}]}";
                std::string vResp;
                DWORD vStatus = 0;
                std::string vErr;
                const bool vOk = runWinHttpPost(
                        url, headers, vBody.str(),
                        [&](const char* d, size_t n) {
                            vResp.append(d, n);
                            return vResp.size() < 16384;
                        },
                        setHandle, unsetHandle, isCancelled, vStatus, vErr, 15000);
                if (isCancelled()) return;
                const auto totalMs =
                        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0)
                                .count();
                if (vStatus >= 400) {
                    emitError(st, gen,
                              "文本已通（" + textModelName + "），但视觉模型（" + visionModelName + "）不可用：" +
                                      formatAiHttpError(vStatus, vResp),
                              true);
                    return;
                }
                if (!vOk && !vErr.empty()) {
                    emitError(st, gen, "文本已通，但视觉模型（" + visionModelName + "）连接异常：" + vErr, false);
                    return;
                }
                std::string vContent;
                const bool vHasContent = extractSseDeltaField(vResp, "content", vContent) ||
                                         extractSseDeltaField(vResp, "reasoning_content", vContent);
                const bool vHasChoicesJson = (vResp.find("\"choices\"") != std::string::npos &&
                                              vResp.find('{') != std::string::npos);
                if (vStatus != 200 || !(vHasContent || vHasChoicesJson)) {
                    emitError(st, gen,
                              "文本已通（" + textModelName + "），但视觉模型（" + visionModelName +
                                      "）未返回合法 OpenAI JSON 响应，请核对模型名。",
                              true);
                    return;
                }
                emitDone(st, gen,
                         "✓ 文本已通（" + textModelName + "）· 视觉已通（" + visionModelName + ", " +
                                 std::to_string(totalMs) + " ms）",
                         false, preset.shortLabel);
                return;
            }

            const auto ms =
                    std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
            emitDone(st, gen, "✓ 已连通（" + std::to_string(ms) + " ms）· " + textModelName, false,
                     preset.shortLabel);
            return;
        }

        // Two-stage Map-Reduce pipeline for long-document deep summary
        if (req.taskKind == AiTaskKind::DocDeepSummary && req.deepChunks.size() >= 2) {
            std::vector<std::wstring> mapHeaders = {L"Content-Type: application/json"};
            if (!apiKey.empty()) {
                mapHeaders.push_back(L"Authorization: Bearer " + utf8ToWide(apiKey));
            }
            // All request headers (including mapHeaders) are now constructed; wipe plaintext key immediately.
            TranslateCrypto::secureZero(apiKey);
            const size_t totalChunks = req.deepChunks.size();
            const size_t totalPages = req.docTotalPages;
            size_t cumAnalyzed = 0;
            std::vector<std::string> chunkNotes;
            chunkNotes.reserve(totalChunks);

            for (size_t ci = 0; ci < totalChunks; ++ci) {
                if (isCancelled()) return;
                const auto& ch = req.deepChunks[ci];
                cumAnalyzed += ch.analyzedPages;
                emitSourceInfo(st, gen,
                               "深度导读：正在研读第 " + std::to_string(ci + 1) + "/" +
                                       std::to_string(totalChunks) + " 部分（P." + std::to_string(ch.startPage1) +
                                       "–" + std::to_string(ch.endPage1) + "，累计 " + std::to_string(cumAnalyzed) +
                                       "/" + std::to_string(totalPages) + " 页）…");

                const std::string mapSys =
                        "你是严谨的学术文献研读助手。请严格依据本段原文（`=== [P.x] ===`），用 3～5 条精炼中文要点总结核心论点、方法/公式与结论。每条要点末尾务必附上原文真实出现的 `[P.x]` 页码锚点，严禁编造未出现的页码。";
                std::ostringstream mapBody;
                mapBody << "{\"model\":\"" << jsonEscape(textModelName)
                        << "\",\"stream\":false,\"temperature\":0.2,\"max_tokens\":900,\"messages\":[";
                mapBody << "{\"role\":\"system\",\"content\":\"" << jsonEscape(mapSys) << "\"},";
                mapBody << "{\"role\":\"user\",\"content\":\"" << jsonEscape(ch.text) << "\"}]}";

                std::string mapResp;
                DWORD mapStatus = 0;
                std::string mapErr;
                const bool mapOk = runWinHttpPost(
                        url, mapHeaders, mapBody.str(),
                        [&](const char* d, size_t n) {
                            mapResp.append(d, n);
                            return mapResp.size() < 262144;
                        },
                        setHandle, unsetHandle, isCancelled, mapStatus, mapErr, 45000);
                if (isCancelled()) return;
                if (mapStatus >= 400) {
                    emitError(st, gen,
                              "深度导读第 " + std::to_string(ci + 1) + " 部分失败：" +
                                      formatAiHttpError(mapStatus, mapResp),
                              mapStatus == 401 || mapStatus == 402 || mapStatus == 403 || mapStatus == 404);
                    return;
                }
                if (!mapOk && !mapErr.empty()) {
                    emitError(st, gen, "深度导读分段请求异常：" + mapErr, false);
                    return;
                }
                std::string note;
                if (!extractSseDeltaField(mapResp, "content", note) || note.empty()) {
                    extractSseDeltaField(mapResp, "reasoning_content", note);
                }
                if (note.empty()) {
                    emitError(st, gen, "深度导读第 " + std::to_string(ci + 1) + " 部分未返回有效摘要内容。", false);
                    return;
                }
                chunkNotes.push_back("### " + ch.title + "（P." + std::to_string(ch.startPage1) + "–" +
                                     std::to_string(ch.endPage1) + "，已分析 " + std::to_string(ch.analyzedPages) +
                                     " 页）\n" + note);
            }

            if (isCancelled()) return;
            emitSourceInfo(st, gen,
                           "深度导读：正在生成全篇综合报告（已覆盖 " + std::to_string(cumAnalyzed) + "/" +
                                   std::to_string(totalPages) + " 页）…");

            std::ostringstream reduceUser;
            reduceUser << "文档总页数：" << totalPages << "，累计实际精读页数：" << cumAnalyzed << "\n";
            if (!req.paperOverview.empty()) {
                reduceUser << "=== 目录结构 ===\n" << utf8SafeTruncate(req.paperOverview, 3000) << "\n\n";
            }
            reduceUser << "以下为全部章节的分段研读笔记，请整合成结构清晰的全篇深度导读：\n\n";
            for (const auto& n: chunkNotes) {
                reduceUser << n << "\n\n";
            }
            req.history.clear();
            req.history.push_back({"user", reduceUser.str(), {}, {}});
            lastUserTurnIdx = 0;
            currentTurnHasImage = false;
            req.docAnalyzedPages = cumAnalyzed;
        }

        // Single-stage / Reduce headers are ready; clear plaintext key before blocking network I/O.
        TranslateCrypto::secureZero(apiKey);

        const std::string sysPrompt = buildAiSystemPrompt(req.taskKind, req.paperOverview, req.contextSnippet);
        std::ostringstream body;
        if (req.taskKind == AiTaskKind::VisionOcr) {
            body << "{\"model\":\"" << jsonEscape(model)
                 << "\",\"stream\":true,\"temperature\":0.1,\"max_tokens\":2048,\"messages\":[";
        } else {
            body << "{\"model\":\"" << jsonEscape(model) << "\",\"stream\":true,\"temperature\":0.3,\"messages\":[";
        }
        body << "{\"role\":\"system\",\"content\":\"" << jsonEscape(sysPrompt) << "\"}";
        // Retain at most the last 12 turns and compact oversized historical user payloads (e.g. old doc digests)
        size_t histStartIdx = req.history.size() > 12 ? (req.history.size() - 12) : 0;
        while (histStartIdx < req.history.size() && req.history[histStartIdx].role == "assistant") {
            ++histStartIdx;
        }
        for (size_t i = histStartIdx; i < req.history.size(); ++i) {
            const auto& turn = req.history[i];
            const std::string role = (turn.role == "assistant") ? "assistant" : "user";
            body << ",{\"role\":\"" << role << "\",\"content\":";
            if (role == "user" && currentTurnHasImage && i == lastUserTurnIdx && !turn.imagePngBase64.empty() &&
                (preset.supportsVision || !req.config.aiVisionModel.empty())) {
                body << "[{\"type\":\"text\",\"text\":\"" << jsonEscape(turn.text) << "\"},"
                     << "{\"type\":\"image_url\",\"image_url\":{\"url\":\""
                     << jsonEscape(makeImageDataUrl(turn.imagePngBase64)) << "\"}}]";
            } else if (role == "user" && !turn.imagePngBase64.empty()) {
                body << "\"" << jsonEscape("[历史选区截图]\n" + turn.text) << "\"";
            } else if (role == "user" && i < lastUserTurnIdx && turn.text.size() > 1200) {
                const std::string tag = !turn.displayText.empty() ? turn.displayText : std::string("历史文档分析");
                body << "\"" << jsonEscape("[已完成请求] " + tag + "\n摘录：" + utf8SafeTruncate(turn.text, 600) + " …")
                     << "\"";
            } else {
                body << "\"" << jsonEscape(turn.text) << "\"";
            }
            body << "}";
        }
        body << "]}";

        const std::string coverageSuffix =
                (req.docTotalPages > 0 && (req.taskKind == AiTaskKind::DocSummary ||
                                           req.taskKind == AiTaskKind::DocDeepSummary))
                        ? (" · 已覆盖 " + std::to_string(req.docAnalyzedPages) + "/" +
                           std::to_string(req.docTotalPages) + " 页")
                        : "";
        const std::string activeBadge = std::string(preset.shortLabel) + " · " + model + coverageSuffix;
        std::string sseLineBuffer;
        std::string utf8TailBuffer;
        std::string fullResponse;
        std::string reasoningFallback;
        std::string rawErrorBody;
        bool notifiedThinking = false;
        DWORD statusCode = 0;
        std::string errMsg;

        auto processLine = [&](const std::string& lineRaw) -> bool {
            if (isCancelled()) return false;
            std::string line = lineRaw;
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            if (line.rfind("data:", 0) == 0) {
                std::string payload = line.substr(5);
                if (!payload.empty() && payload.front() == ' ') {
                    payload.erase(0, 1);
                }
                if (payload == "[DONE]") {
                    return false;
                }
                std::string delta;
                if (extractSseDeltaField(payload, "content", delta) && !delta.empty()) {
                    fullResponse.append(delta);
                    emitDelta(st, gen, delta);
                    return true;
                }
                std::string reasoning;
                if (extractSseDeltaField(payload, "reasoning_content", reasoning) && !reasoning.empty()) {
                    reasoningFallback.append(reasoning);
                    if (!notifiedThinking && fullResponse.empty()) {
                        notifiedThinking = true;
                        emitSourceInfo(st, gen, "💭 思考推理中…");
                    }
                    if (fullResponse.empty()) {
                        emitReasoningDelta(st, gen, reasoning);
                    }
                }
            }
            return true;
        };

        const bool isVisionOcr = (req.taskKind == AiTaskKind::VisionOcr);
        const int reqTimeoutMs = isVisionOcr ? 18000 : 0;
        const int reqDeadlineMs = isVisionOcr ? 18000 : 0;
        bool ocrTimedOut = false;
        bool ocrTimeoutEmitted = false;
        auto emitOcrTimeoutOnce = [&]() {
            if (!ocrTimeoutEmitted && !isCancelled()) {
                ocrTimeoutEmitted = true;
                emitError(st, gen, "云端视觉 OCR 请求超时（18 秒上限），请检查网络或视觉模型负载。", false);
            }
        };

        const bool httpOk = runWinHttpPost(
                url, headers, body.str(),
                [&](const char* data, size_t len) -> bool {
                    if (statusCode >= 400) {
                        rawErrorBody.append(data, len);
                        return rawErrorBody.size() < 4096;
                    }
                    std::string safeChunk = splitValidUtf8Chunk(utf8TailBuffer, std::string(data, len));
                    sseLineBuffer.append(safeChunk);
                    size_t nl = 0;
                    while ((nl = sseLineBuffer.find('\n')) != std::string::npos) {
                        std::string oneLine = sseLineBuffer.substr(0, nl);
                        sseLineBuffer.erase(0, nl + 1);
                        if (!processLine(oneLine)) {
                            return false;
                        }
                    }
                    return true;
                },
                setHandle, unsetHandle, isCancelled, statusCode, errMsg, reqTimeoutMs, nullptr, reqDeadlineMs,
                isVisionOcr ? &ocrTimedOut : nullptr,
                isVisionOcr ? std::function<void()>(emitOcrTimeoutOnce) : std::function<void()>{});

        if (isCancelled() || ocrTimeoutEmitted) return;
        if (ocrTimedOut) {
            emitOcrTimeoutOnce();
            return;
        }
        if (statusCode >= 400) {
            emitError(st, gen, formatAiHttpError(statusCode, rawErrorBody),
                      statusCode == 401 || statusCode == 402 || statusCode == 403 || statusCode == 404);
            return;
        }
        if (!httpOk && !errMsg.empty()) {
            emitError(st, gen, errMsg, false);
            return;
        }
        if (!utf8TailBuffer.empty()) {
            sseLineBuffer.append(splitValidUtf8Chunk(utf8TailBuffer, ""));
        }
        if (!sseLineBuffer.empty()) {
            if (sseLineBuffer.rfind("data:", 0) == 0) {
                processLine(sseLineBuffer);
            } else if (fullResponse.empty()) {
                std::string content;
                if (extractSseDeltaField(sseLineBuffer, "content", content) && !content.empty()) {
                    fullResponse = content;
                    emitDelta(st, gen, content);
                }
            }
        }
        if (fullResponse.empty() && !reasoningFallback.empty()) {
            fullResponse = reasoningFallback;
        }
        if (fullResponse.empty()) {
            emitError(st, gen, "未收到有效 AI 回复，请检查模型名称与接口地址。", false);
            return;
        }
        emitDone(st, gen, fullResponse, true, activeBadge);
#endif
    });
}

}  // namespace AcademicTranslate
