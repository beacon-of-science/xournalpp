#include "UniversalPdfNoteFormat.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <sstream>
#include <string_view>
#include <utility>
#include <vector>

#include <glib.h>

namespace UniversalPdfNoteFormat {
namespace {

constexpr const char* kRuleLine = "────────────";  // 12x U+2500 (BMP box-drawing horizontal)

inline bool isAsciiAlpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
inline bool isAsciiDigit(char c) { return c >= '0' && c <= '9'; }
inline bool isAsciiAlnum(char c) { return isAsciiAlpha(c) || isAsciiDigit(c); }

std::string trimAsciiWs(std::string_view sv) {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r')) {
        sv.remove_suffix(1);
    }
    return std::string(sv);
}

std::string trimRightWs(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) {
        s.pop_back();
    }
    return s;
}

std::string extractBracedArg(const std::string& s, size_t openPos, size_t& outAfter) {
    if (openPos >= s.size() || s[openPos] != '{') {
        outAfter = openPos;
        return {};
    }
    int depth = 1;
    size_t i = openPos + 1;
    while (i < s.size() && depth > 0) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            i += 2;
            continue;
        }
        if (s[i] == '{') {
            ++depth;
        } else if (s[i] == '}') {
            --depth;
        }
        ++i;
    }
    outAfter = i;
    if (depth == 0) {
        return s.substr(openPos + 1, i - openPos - 2);
    }
    return s.substr(openPos + 1);
}

std::string extractBracketArg(const std::string& s, size_t openPos, size_t& outAfter) {
    if (openPos >= s.size() || s[openPos] != '[') {
        outAfter = openPos;
        return {};
    }
    int depth = 1;
    size_t i = openPos + 1;
    while (i < s.size() && depth > 0) {
        if (s[i] == '[') {
            ++depth;
        } else if (s[i] == ']') {
            --depth;
        }
        ++i;
    }
    outAfter = i;
    if (depth == 0) {
        return s.substr(openPos + 1, i - openPos - 2);
    }
    return s.substr(openPos + 1);
}

bool needsParensInFrac(const std::string& part) {
    if (part.empty()) return false;
    int depth = 0;
    const char* cur = part.c_str();
    const char* end = cur + part.size();
    while (cur < end) {
        const gunichar cp = g_utf8_get_char_validated(cur, static_cast<gssize>(end - cur));
        if (cp == static_cast<gunichar>(-1) || cp == static_cast<gunichar>(-2)) {
            ++cur;
            continue;
        }
        cur = g_utf8_next_char(cur);
        if (cp == '(' || cp == '[' || cp == '{') {
            ++depth;
        } else if (cp == ')' || cp == ']' || cp == '}') {
            if (depth > 0) --depth;
        } else if (depth == 0) {
            switch (cp) {
                case '+':
                case '-':
                case ' ':
                case '\t':
                case '/':
                case '*':
                case '=':
                case ',':
                case ';':
                case 0x00D7U:  // ×
                case 0x00B7U:  // ·
                case 0x00F7U:  // ÷
                case 0x2212U:  // −
                case 0x00B1U:  // ±
                case 0x2213U:  // ∓
                case 0x2264U:  // ≤
                case 0x2265U:  // ≥
                case 0x2260U:  // ≠
                case 0x2248U:  // ≈
                case 0x2261U:  // ≡
                case 0x221DU:  // ∝
                case 0x21D2U:  // ⇒
                case 0x21D4U:  // ⇔
                case 0x2192U:  // →
                case 0x2190U:  // ←
                    return true;
                default:
                    break;
            }
        }
    }
    return false;
}

/// Only convert to Unicode superscript when EVERY character has a widely supported BMP glyph.
bool tryConvertBmpSuperscript(const std::string& arg, std::string& out) {
    if (arg.empty()) return false;
    std::string res;
    for (char c: arg) {
        switch (c) {
            case '0': res += "⁰"; break;
            case '1': res += "¹"; break;
            case '2': res += "²"; break;
            case '3': res += "³"; break;
            case '4': res += "⁴"; break;
            case '5': res += "⁵"; break;
            case '6': res += "⁶"; break;
            case '7': res += "⁷"; break;
            case '8': res += "⁸"; break;
            case '9': res += "⁹"; break;
            case '+': res += "⁺"; break;
            case '-': res += "⁻"; break;
            case '=': res += "⁼"; break;
            case '(': res += "⁽"; break;
            case ')': res += "⁾"; break;
            case 'n': res += "ⁿ"; break;
            case 'i': res += "ⁱ"; break;
            default: return false;
        }
    }
    out = std::move(res);
    return true;
}

/// Only convert to Unicode subscript for digits/operators supported in standard CJK/Latin PDF fonts.
bool tryConvertBmpSubscript(const std::string& arg, std::string& out) {
    if (arg.empty()) return false;
    std::string res;
    for (char c: arg) {
        switch (c) {
            case '0': res += "₀"; break;
            case '1': res += "₁"; break;
            case '2': res += "₂"; break;
            case '3': res += "₃"; break;
            case '4': res += "₄"; break;
            case '5': res += "₅"; break;
            case '6': res += "₆"; break;
            case '7': res += "₇"; break;
            case '8': res += "₈"; break;
            case '9': res += "₉"; break;
            case '+': res += "₊"; break;
            case '-': res += "₋"; break;
            case '=': res += "₌"; break;
            case '(': res += "₍"; break;
            case ')': res += "₎"; break;
            default: return false;
        }
    }
    out = std::move(res);
    return true;
}

const char* combiningAccentLabel(gunichar cp) {
    switch (cp) {
        case 0x0302U: return "hat";
        case 0x0303U: return "tilde";
        case 0x0304U: return "bar";
        case 0x0307U: return "dot";
        case 0x0308U: return "ddot";
        case 0x20D7U: return "vec";
        default: return nullptr;
    }
}

bool isCombiningMark(gunichar cp) {
    return (cp >= 0x0300U && cp <= 0x036FU) || cp == 0x20D7U;
}

/// Normalize to NFC, rewrite mathematical combining accents to readable functional forms,
/// fold supplementary math alphanumerics via NFKC, and strip only emoji/dingbat/control ranges
/// so CJK Extension ideographs (e.g. 𠮷) and math symbols remain intact.
std::string sanitizeForUniversalPdfFonts(const std::string& utf8) {
    gchar* nfcPtr = g_utf8_normalize(utf8.c_str(), static_cast<gssize>(utf8.size()), G_NORMALIZE_NFC);
    const std::string src = nfcPtr ? std::string(nfcPtr) : utf8;
    if (nfcPtr) {
        g_free(nfcPtr);
    }

    auto formatVisibleBase = [](gunichar cp, std::string& dest) {
        if (cp >= 0x1D400U && cp <= 0x1D7FFU) {
            char mb[6]{};
            const int n = g_unichar_to_utf8(cp, mb);
            gchar* folded = g_utf8_normalize(mb, n, G_NORMALIZE_NFKC);
            if (folded) {
                dest += folded;
                g_free(folded);
                return;
            }
        }
        char buf[6]{};
        const int n = g_unichar_to_utf8(cp, buf);
        dest.append(buf, static_cast<size_t>(n));
    };

    std::string out;
    out.reserve(src.size());
    const char* cur = src.c_str();
    const char* end = cur + src.size();
    while (cur < end) {
        const gunichar cp = g_utf8_get_char_validated(cur, static_cast<gssize>(end - cur));
        if (cp == static_cast<gunichar>(-1) || cp == static_cast<gunichar>(-2)) {
            ++cur;
            continue;
        }
        cur = g_utf8_next_char(cur);

        // Preserve printable ASCII whitespace we handle explicitly
        if (cp == '\n' || cp == '\t' || cp == ' ') {
            out.push_back(static_cast<char>(cp));
            continue;
        }
        if (cp < 0x20U || (cp >= 0x7FU && cp <= 0x9FU)) {
            continue;
        }
        // Drop variation selectors, zero-width joiners, BOM, orphan combining marks
        if ((cp >= 0xFE00U && cp <= 0xFE0FU) || cp == 0x200DU || cp == 0x200BU || cp == 0x200CU ||
            cp == 0xFEFFU || isCombiningMark(cp)) {
            continue;
        }
        // Drop explicit non-BMP emoji / pictograph blocks (keep CJK Extensions like U+20BB7)
        if ((cp >= 0x1F000U && cp <= 0x1FAFFU) || (cp >= 0x1FC00U && cp <= 0x1FFFFU)) {
            continue;
        }
        // Map common BMP decorative glyphs to crisp universal marks
        switch (cp) {
            case 0x2726U:  // ✦
            case 0x2727U:  // ✧
                out += "[AI]";
                continue;
            case 0x2713U:  // ✓
            case 0x2714U:  // ✔
                out += "√";
                continue;
            case 0x2717U:  // ✗
            case 0x2718U:  // ✘
                out += "×";
                continue;
            case 0x2197U:  // ↗
                continue;
            default:
                break;
        }
        // Drop BMP miscellaneous emoji/dingbat ranges that lack CJK popup font coverage
        if ((cp >= 0x2600U && cp <= 0x26FFU) || (cp >= 0x2700U && cp <= 0x27BFU)) {
            continue;
        }

        // Look ahead for mathematical combining accents attached to this base character
        const char* accentLabel = nullptr;
        while (cur < end) {
            const gunichar nxt = g_utf8_get_char_validated(cur, static_cast<gssize>(end - cur));
            if (nxt == static_cast<gunichar>(-1) || nxt == static_cast<gunichar>(-2)) {
                break;
            }
            if (!isCombiningMark(nxt)) {
                break;
            }
            if (!accentLabel) {
                accentLabel = combiningAccentLabel(nxt);
            }
            cur = g_utf8_next_char(cur);
        }

        if (accentLabel) {
            out += accentLabel;
            out.push_back('(');
            formatVisibleBase(cp, out);
            out.push_back(')');
        } else {
            formatVisibleBase(cp, out);
        }
    }
    return out;
}

void replaceLatexCommandWord(std::string& s, const char* cmd, const char* rep) {
    const size_t klen = std::strlen(cmd);
    size_t pos = 0;
    while ((pos = s.find(cmd, pos)) != std::string::npos) {
        const size_t next = pos + klen;
        if (klen > 0 && isAsciiAlpha(cmd[klen - 1]) && next < s.size() && isAsciiAlpha(s[next])) {
            pos = next;
            continue;
        }
        s.replace(pos, klen, rep);
        pos += std::strlen(rep);
    }
}

std::string convertLatexMathToPlain(const std::string& input, int depth = 0) {
    if (depth > 8 || input.empty()) {
        return input;
    }
    std::string s = input;

    // 1. Environments: cases / aligned / align / matrix
    auto replaceEnv = [&](const char* envName, bool isCases, const char* openDelim, const char* closeDelim) {
        const std::string beginTag = std::string("\\begin{") + envName + "}";
        const std::string endTag = std::string("\\end{") + envName + "}";
        size_t pos = 0;
        while ((pos = s.find(beginTag, pos)) != std::string::npos) {
            const size_t endPos = s.find(endTag, pos + beginTag.size());
            if (endPos == std::string::npos) {
                break;
            }
            std::string body = s.substr(pos + beginTag.size(), endPos - (pos + beginTag.size()));
            // Replace \\ row breaks with newline or "; "
            size_t br = 0;
            while ((br = body.find("\\\\", br)) != std::string::npos) {
                body.replace(br, 2, isCases ? "\n    | " : "\n  ");
                br += isCases ? 7 : 3;
            }
            // Replace alignment '&' separators
            size_t amp = 0;
            while ((amp = body.find('&', amp)) != std::string::npos) {
                if (amp > 0 && body[amp - 1] == '\\') {
                    ++amp;
                    continue;
                }
                body.replace(amp, 1, isCases ? " , " : " ");
                amp += isCases ? 3 : 1;
            }
            body = trimAsciiWs(body);
            std::string rep = std::string(openDelim) + body + std::string(closeDelim);
            s.replace(pos, (endPos + endTag.size()) - pos, rep);
            pos += rep.size();
        }
    };
    replaceEnv("cases", true, "{ ", " }");
    replaceEnv("aligned", false, "", "");
    replaceEnv("align*", false, "", "");
    replaceEnv("align", false, "", "");
    replaceEnv("gather*", false, "", "");
    replaceEnv("gather", false, "", "");
    replaceEnv("equation*", false, "", "");
    replaceEnv("equation", false, "", "");
    replaceEnv("pmatrix", false, "( ", " )");
    replaceEnv("bmatrix", false, "[ ", " ]");

    // 2. Strip sizing & spacing commands
    static const std::pair<const char*, const char*> kSpacing[] = {
            {"\\left", ""},   {"\\right", ""},  {"\\bigl", ""},   {"\\bigr", ""},
            {"\\Bigl", ""},   {"\\Bigr", ""},   {"\\big", ""},    {"\\Big", ""},
            {"\\displaystyle", ""}, {"\\textstyle", ""}, {"\\scriptstyle", ""},
            {"\\qquad", "  "}, {"\\quad", " "}, {"\\,", " "},     {"\\;", " "},
            {"\\:", " "},     {"\\!", ""},      {"\\ ", " "},
    };
    for (const auto& [k, v]: kSpacing) {
        replaceLatexCommandWord(s, k, v);
    }

    // 3. Convert \mathbb{R/Z/N/Q/C}
    static const std::pair<const char*, const char*> kBb[] = {
            {"\\mathbb{R}", "ℝ"}, {"\\mathbb{Z}", "ℤ"}, {"\\mathbb{N}", "ℕ"},
            {"\\mathbb{Q}", "ℚ"}, {"\\mathbb{C}", "ℂ"}, {"\\mathbb{E}", "E"},
    };
    for (const auto& [k, v]: kBb) {
        replaceLatexCommandWord(s, k, v);
    }

    // 4. Unwrap text/font commands
    static const char* kWrappers[] = {"\\text", "\\textrm", "\\textbf", "\\textit", "\\mathrm",
                                      "\\mathbf", "\\mathit", "\\mathsf", "\\mathtt", "\\mathcal",
                                      "\\operatorname", "\\boldsymbol", "\\boxed"};
    for (int iter = 0; iter < 4; ++iter) {
        bool changed = false;
        for (const char* cmd: kWrappers) {
            const std::string cstr(cmd);
            size_t pos = 0;
            while ((pos = s.find(cstr, pos)) != std::string::npos) {
                size_t p = pos + cstr.size();
                if (p < s.size() && isAsciiAlpha(s[p])) {
                    pos = p;
                    continue;
                }
                while (p < s.size() && s[p] == ' ') ++p;
                if (p < s.size() && s[p] == '{') {
                    size_t after = p;
                    std::string inner = extractBracedArg(s, p, after);
                    s.replace(pos, after - pos, inner);
                    changed = true;
                    pos += inner.size();
                    continue;
                }
                pos += cstr.size();
            }
        }
        // 5. \frac / \dfrac / \tfrac
        for (const char* fracCmd: {"\\dfrac", "\\tfrac", "\\frac"}) {
            const std::string fstr(fracCmd);
            size_t pos = 0;
            while ((pos = s.find(fstr, pos)) != std::string::npos) {
                size_t p = pos + fstr.size();
                if (p < s.size() && isAsciiAlpha(s[p])) {
                    pos = p;
                    continue;
                }
                while (p < s.size() && s[p] == ' ') ++p;
                if (p < s.size() && s[p] == '{') {
                    size_t afterNum = p;
                    std::string num = trimAsciiWs(convertLatexMathToPlain(extractBracedArg(s, p, afterNum), depth + 1));
                    while (afterNum < s.size() && s[afterNum] == ' ') ++afterNum;
                    if (afterNum < s.size() && s[afterNum] == '{') {
                        size_t afterDen = afterNum;
                        std::string den =
                                trimAsciiWs(convertLatexMathToPlain(extractBracedArg(s, afterNum, afterDen), depth + 1));
                        const bool np = needsParensInFrac(num);
                        const bool dp = needsParensInFrac(den);
                        std::string rep = (np ? "(" + num + ")" : num) + " / " + (dp ? "(" + den + ")" : den);
                        s.replace(pos, afterDen - pos, rep);
                        changed = true;
                        pos += rep.size();
                        continue;
                    }
                }
                pos += fstr.size();
            }
        }
        // 6. \sqrt[n]{A} or \sqrt{A}
        {
            const std::string sq = "\\sqrt";
            size_t pos = 0;
            while ((pos = s.find(sq, pos)) != std::string::npos) {
                size_t p = pos + sq.size();
                if (p < s.size() && isAsciiAlpha(s[p])) {
                    pos = p;
                    continue;
                }
                while (p < s.size() && s[p] == ' ') ++p;
                std::string degree;
                if (p < s.size() && s[p] == '[') {
                    size_t afterDeg = p;
                    degree = trimAsciiWs(convertLatexMathToPlain(extractBracketArg(s, p, afterDeg), depth + 1));
                    p = afterDeg;
                    while (p < s.size() && s[p] == ' ') ++p;
                }
                if (p < s.size() && s[p] == '{') {
                    size_t after = p;
                    const std::string inner =
                            trimAsciiWs(convertLatexMathToPlain(extractBracedArg(s, p, after), depth + 1));
                    const std::string rep = degree.empty() ? ("√(" + inner + ")") : ("root(" + degree + ", " + inner + ")");
                    s.replace(pos, after - pos, rep);
                    changed = true;
                    pos += rep.size();
                    continue;
                }
                pos += sq.size();
            }
        }
        if (!changed) break;
    }

    // 7. Convert accents to ASCII-safe functional form (NO combining diacritics that turn into □/misaligned bars)
    static const std::pair<const char*, const char*> kAccents[] = {
            {"\\widehat", "hat"},   {"\\hat", "hat"},
            {"\\overline", "bar"},  {"\\bar", "bar"},
            {"\\widetilde", "tilde"}, {"\\tilde", "tilde"},
            {"\\vec", "vec"},       {"\\ddot", "ddot"},
            {"\\dot", "dot"},
    };
    for (const auto& [acmd, label]: kAccents) {
        const std::string astr(acmd);
        size_t pos = 0;
        while ((pos = s.find(astr, pos)) != std::string::npos) {
            size_t p = pos + astr.size();
            if (p < s.size() && isAsciiAlpha(s[p])) {
                pos = p;
                continue;
            }
            while (p < s.size() && s[p] == ' ') ++p;
            std::string inner;
            size_t after = p;
            if (p < s.size() && s[p] == '{') {
                inner = trimAsciiWs(convertLatexMathToPlain(extractBracedArg(s, p, after), depth + 1));
            } else if (p < s.size()) {
                const char* nextUtf8 = g_utf8_find_next_char(s.c_str() + p, s.c_str() + s.size());
                after = nextUtf8 ? static_cast<size_t>(nextUtf8 - s.c_str()) : (p + 1);
                inner = s.substr(p, after - p);
            }
            if (!inner.empty()) {
                const std::string rep = std::string(label) + "(" + inner + ")";
                s.replace(pos, after - pos, rep);
                pos += rep.size();
            } else {
                pos += astr.size();
            }
        }
    }

    // 8. Common LaTeX math symbols & Greek letters -> widely supported BMP Unicode
    static const std::pair<const char*, const char*> kMap[] = {
            {"\\Longleftrightarrow", "⇔"}, {"\\Longrightarrow", "⇒"}, {"\\Leftarrow", "⇐"},
            {"\\Rightarrow", "⇒"},         {"\\leftrightarrow", "↔"}, {"\\rightarrow", "→"},
            {"\\leftarrow", "←"},          {"\\mapsto", "→"},         {"\\iff", "⇔"},
            {"\\implies", "⇒"},            {"\\to", "→"},             {"\\neq", "≠"},
            {"\\ne", "≠"},                 {"\\leq", "≤"},            {"\\le", "≤"},
            {"\\geq", "≥"},                {"\\ge", "≥"},             {"\\approx", "≈"},
            {"\\equiv", "≡"},              {"\\sim", "~"},            {"\\propto", "∝"},
            {"\\infty", "∞"},              {"\\pm", "±"},             {"\\mp", "∓"},
            {"\\times", "×"},              {"\\div", "÷"},            {"\\cdot", "·"},
            {"\\partial", "∂"},            {"\\nabla", "∇"},          {"\\iint", "∬"},
            {"\\oint", "∮"},               {"\\int", "∫"},            {"\\sum", "∑"},
            {"\\prod", "∏"},               {"\\forall", "∀"},         {"\\exists", "∃"},
            {"\\notin", "∉"},              {"\\in", "∈"},             {"\\subseteq", "⊆"},
            {"\\subset", "⊂"},             {"\\supseteq", "⊇"},       {"\\supset", "⊃"},
            {"\\cup", "∪"},                {"\\cap", "∩"},            {"\\emptyset", "∅"},
            {"\\varnothing", "∅"},         {"\\angle", "∠"},          {"\\perp", "⊥"},
            {"\\parallel", "∥"},           {"\\because", "∵"},        {"\\therefore", "∴"},
            {"\\|", "||"},                 {"\\cdots", "..."},        {"\\ldots", "..."},
            {"\\dots", "..."},             {"\\varepsilon", "ε"},     {"\\epsilon", "ε"},
            {"\\varphi", "φ"},             {"\\phi", "φ"},            {"\\vartheta", "θ"},
            {"\\theta", "θ"},              {"\\alpha", "α"},          {"\\beta", "β"},
            {"\\gamma", "γ"},              {"\\Gamma", "Γ"},          {"\\delta", "δ"},
            {"\\Delta", "Δ"},              {"\\zeta", "ζ"},           {"\\eta", "η"},
            {"\\kappa", "κ"},              {"\\lambda", "λ"},         {"\\Lambda", "Λ"},
            {"\\mu", "μ"},                 {"\\nu", "ν"},             {"\\xi", "ξ"},
            {"\\Xi", "Ξ"},                 {"\\pi", "π"},             {"\\Pi", "Π"},
            {"\\rho", "ρ"},                {"\\sigma", "σ"},          {"\\Sigma", "Σ"},
            {"\\tau", "τ"},                {"\\upsilon", "υ"},        {"\\Phi", "Φ"},
            {"\\chi", "χ"},                {"\\psi", "ψ"},            {"\\Psi", "Ψ"},
            {"\\omega", "ω"},              {"\\Omega", "Ω"},          {"\\arg\\min", "arg min"},
            {"\\arg\\max", "arg max"},     {"\\argmin", "arg min"},   {"\\argmax", "arg max"},
            {"\\arcsin", "arcsin"},        {"\\arccos", "arccos"},    {"\\arctan", "arctan"},
            {"\\arg", "arg"},              {"\\lim", "lim"},          {"\\sin", "sin"},
            {"\\cos", "cos"},              {"\\tan", "tan"},          {"\\cot", "cot"},
            {"\\sec", "sec"},              {"\\csc", "csc"},          {"\\sinh", "sinh"},
            {"\\cosh", "cosh"},            {"\\tanh", "tanh"},        {"\\ln", "ln"},
            {"\\log", "log"},              {"\\exp", "exp"},          {"\\max", "max"},
            {"\\min", "min"},              {"\\det", "det"},          {"\\dim", "dim"},
            {"\\ker", "ker"},              {"\\deg", "deg"},          {"\\{", "{"},
            {"\\}", "}"},
    };
    for (const auto& [k, v]: kMap) {
        replaceLatexCommandWord(s, k, v);
    }

    // Remove lone line-break command '\\' left inside math
    {
        size_t pos = 0;
        while ((pos = s.find("\\\\", pos)) != std::string::npos) {
            s.replace(pos, 2, "\n  ");
            pos += 3;
        }
    }

    // 9. Safe superscript / subscript conversion (BMP digits/ops only; fallback to ^(expr) / _(expr))
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if ((s[i] == '^' || s[i] == '_') && i + 1 < s.size()) {
            const bool isSup = (s[i] == '^');
            std::string arg;
            size_t after = i + 1;
            const bool braced = (s[i + 1] == '{');
            if (braced) {
                arg = trimAsciiWs(convertLatexMathToPlain(extractBracedArg(s, i + 1, after), depth + 1));
            } else if (isAsciiAlnum(s[i + 1]) || s[i + 1] == '+' || s[i + 1] == '-') {
                arg.push_back(s[i + 1]);
                after = i + 2;
            }
            if (!arg.empty()) {
                std::string uni;
                if (isSup && tryConvertBmpSuperscript(arg, uni)) {
                    out += uni;
                } else if (!isSup && tryConvertBmpSubscript(arg, uni)) {
                    out += uni;
                } else if (braced && arg.size() > 1) {
                    out.push_back(isSup ? '^' : '_');
                    out.push_back('(');
                    out += arg;
                    out.push_back(')');
                } else {
                    out.push_back(isSup ? '^' : '_');
                    out += arg;
                }
                i = after - 1;
                continue;
            }
        }
        out.push_back(s[i]);
    }
    return out;
}

bool looksLikeInlineMathSnippet(const std::string& s) {
    if (s.empty() || s.size() > 80) return false;
    if (s.find("::") != std::string::npos || s.find("http") != std::string::npos ||
        s.find("//") != std::string::npos || s.find("->") != std::string::npos ||
        s.find(';') != std::string::npos || s.find("()") != std::string::npos) {
        return false;
    }
    return s.find('^') != std::string::npos || s.find('\\') != std::string::npos ||
           s.find('=') != std::string::npos || s.find("lim_") != std::string::npos ||
           s.find("∫") != std::string::npos || s.find("∑") != std::string::npos;
}

std::string convertInlineMarkdownToPlain(const std::string& input) {
    std::string out;
    out.reserve(input.size());
    std::string plainBuf;
    // Plain prose MUST NOT run through convertLatexMathToPlain so URLs (a_1), identifiers (foo_0, EEG_2026),
    // and bare caret/underscore expressions stay verbatim. Only explicit math spans convert.
    auto flushPlain = [&]() {
        if (!plainBuf.empty()) {
            out += plainBuf;
            plainBuf.clear();
        }
    };
    size_t i = 0;
    while (i < input.size()) {
        // Escaped punctuation (keep literal char)
        if (input[i] == '\\' && i + 1 < input.size() &&
            (input[i + 1] == '*' || input[i + 1] == '_' || input[i + 1] == '`' || input[i + 1] == '|' ||
             input[i + 1] == '[' || input[i + 1] == ']' || input[i + 1] == '$')) {
            flushPlain();
            out.push_back(input[i + 1]);
            i += 2;
            continue;
        }
        // Inline \( ... \) LaTeX
        if (i + 1 < input.size() && input[i] == '\\' && input[i + 1] == '(') {
            const size_t close = input.find("\\)", i + 2);
            if (close != std::string::npos) {
                flushPlain();
                out += convertLatexMathToPlain(input.substr(i + 2, close - (i + 2)));
                i = close + 2;
                continue;
            }
        }
        // Inline $math$ (allow up to 512 bytes, avoid matching escaped \$ or currency like "$5 and $10")
        if (input[i] == '$' && (i + 1 < input.size() && input[i + 1] != '$' && input[i + 1] != ' ' && input[i + 1] != '\t')) {
            size_t close = std::string::npos;
            for (size_t j = i + 1; j < input.size() && (j - i) <= 512; ++j) {
                if (input[j] == '\\' && j + 1 < input.size()) {
                    ++j;
                    continue;
                }
                if (input[j] == '$') {
                    if (j > i + 1 && input[j - 1] != ' ' && input[j - 1] != '\t') {
                        close = j;
                    }
                    break;
                }
            }
            if (close != std::string::npos && close > i + 1) {
                flushPlain();
                out += convertLatexMathToPlain(input.substr(i + 1, close - (i + 1)));
                i = close + 1;
                continue;
            }
        }
        // Inline `code` or `math` (keep literal code identifiers untouched!)
        if (input[i] == '`') {
            const size_t close = input.find('`', i + 1);
            if (close != std::string::npos && close > i + 1) {
                flushPlain();
                const std::string inner = input.substr(i + 1, close - (i + 1));
                out += looksLikeInlineMathSnippet(inner) ? convertLatexMathToPlain(inner) : inner;
                i = close + 1;
                continue;
            }
        }
        // Bold **...**
        if (i + 1 < input.size() && input[i] == '*' && input[i + 1] == '*') {
            const size_t close = input.find("**", i + 2);
            if (close != std::string::npos && close > i + 2) {
                flushPlain();
                out += convertInlineMarkdownToPlain(input.substr(i + 2, close - (i + 2)));
                i = close + 2;
                continue;
            }
        }
        // Bold __...__
        if (i + 1 < input.size() && input[i] == '_' && input[i + 1] == '_') {
            const size_t close = input.find("__", i + 2);
            if (close != std::string::npos && close > i + 2) {
                flushPlain();
                out += convertInlineMarkdownToPlain(input.substr(i + 2, close - (i + 2)));
                i = close + 2;
                continue;
            }
        }
        // Italic *...* (require non-space delimiters and avoid multiplying expressions like 3 * 4 * 5)
        if (input[i] == '*' && i + 1 < input.size() && input[i + 1] != '*' && input[i + 1] != ' ' &&
            input[i + 1] != '\t' && (i == 0 || !isAsciiAlnum(input[i - 1]))) {
            size_t close = std::string::npos;
            for (size_t j = i + 1; j < input.size(); ++j) {
                if (input[j] == '\\' && j + 1 < input.size()) {
                    ++j;
                    continue;
                }
                if (input[j] == '$' || input[j] == '`') {
                    break;
                }
                if (input[j] == '*') {
                    if (j > i + 1 && input[j - 1] != ' ' && input[j - 1] != '\t' &&
                        (j + 1 >= input.size() || input[j + 1] != '*')) {
                        close = j;
                    }
                    break;
                }
            }
            if (close != std::string::npos) {
                flushPlain();
                out += convertInlineMarkdownToPlain(input.substr(i + 1, close - (i + 1)));
                i = close + 1;
                continue;
            }
        }
        // Page refs [↗ P.3] / [↗ P.3](url) / [P.3] / [p.3] -> [第 3 页] (checked BEFORE generic links)
        // Markdown links [label](url) -> label (url) (never mangle URL characters)
        if (input[i] == '[') {
            const size_t closeBracket = input.find(']', i + 1);
            if (closeBracket != std::string::npos) {
                const std::string label = input.substr(i + 1, closeBracket - (i + 1));
                std::string stripped = label;
                const std::string arrow = "↗";
                size_t ap = stripped.find(arrow);
                if (ap != std::string::npos) {
                    stripped.erase(ap, arrow.size());
                }
                stripped = trimAsciiWs(stripped);
                if (stripped.size() >= 2 && (stripped[0] == 'P' || stripped[0] == 'p')) {
                    size_t p = 1;
                    if (p < stripped.size() && stripped[p] == '.') ++p;
                    while (p < stripped.size() && stripped[p] == ' ') ++p;
                    const size_t dStart = p;
                    while (p < stripped.size() && isAsciiDigit(stripped[p])) ++p;
                    if (p > dStart && p == stripped.size()) {
                        flushPlain();
                        out += "[第 " + stripped.substr(dStart) + " 页]";
                        size_t nextPos = closeBracket + 1;
                        if (nextPos < input.size() && input[nextPos] == '(') {
                            const size_t closeParen = input.find(')', nextPos + 1);
                            if (closeParen != std::string::npos) {
                                nextPos = closeParen + 1;
                            }
                        }
                        i = nextPos;
                        continue;
                    }
                }
                if (closeBracket + 1 < input.size() && input[closeBracket + 1] == '(') {
                    const size_t closeParen = input.find(')', closeBracket + 2);
                    if (closeParen != std::string::npos) {
                        flushPlain();
                        const std::string url = trimAsciiWs(input.substr(closeBracket + 2, closeParen - (closeBracket + 2)));
                        out += convertInlineMarkdownToPlain(label);
                        if (!url.empty()) {
                            out += " (" + url + ")";
                        }
                        i = closeParen + 1;
                        continue;
                    }
                }
            }
        }
        plainBuf.push_back(input[i++]);
    }
    flushPlain();
    return out;
}

bool hasUnescapedPipeOutsideInlineSpans(std::string_view line) {
    bool inCode = false;
    bool inDollarMath = false;
    bool inParenMath = false;
    for (size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (c == '\\' && i + 1 < line.size()) {
            const char nxt = line[i + 1];
            if (!inCode && !inDollarMath && nxt == '(') {
                inParenMath = true;
            } else if (!inCode && inParenMath && nxt == ')') {
                inParenMath = false;
            }
            ++i;
            continue;
        }
        if (c == '`' && !inDollarMath && !inParenMath) {
            inCode = !inCode;
            continue;
        }
        if (c == '$' && !inCode && !inParenMath) {
            inDollarMath = !inDollarMath;
            continue;
        }
        if (c == '|' && !inCode && !inDollarMath && !inParenMath) {
            return true;
        }
    }
    return false;
}

bool splitMarkdownTableCells(std::string_view line, std::vector<std::string>& outCells) {
    outCells.clear();
    std::string trimmed = trimAsciiWs(line);
    if (trimmed.empty() || !hasUnescapedPipeOutsideInlineSpans(trimmed)) {
        return false;
    }
    if (trimmed.front() == '|') {
        trimmed.erase(trimmed.begin());
    }
    if (!trimmed.empty() && trimmed.back() == '|') {
        size_t bs = 0;
        for (size_t j = trimmed.size() - 1; j > 0 && trimmed[j - 1] == '\\'; --j) {
            ++bs;
        }
        if ((bs % 2) == 0) {
            trimmed.pop_back();
        }
    }
    std::string cur;
    bool inCode = false;
    bool inDollarMath = false;
    bool inParenMath = false;
    for (size_t i = 0; i < trimmed.size(); ++i) {
        const char c = trimmed[i];
        if (c == '\\' && i + 1 < trimmed.size()) {
            const char nxt = trimmed[i + 1];
            if (nxt == '|') {
                cur.push_back('|');
            } else {
                if (!inCode && !inDollarMath && nxt == '(') {
                    inParenMath = true;
                } else if (!inCode && inParenMath && nxt == ')') {
                    inParenMath = false;
                }
                cur.push_back(c);
                cur.push_back(nxt);
            }
            ++i;
            continue;
        }
        if (c == '`' && !inDollarMath && !inParenMath) {
            inCode = !inCode;
            cur.push_back(c);
            continue;
        }
        if (c == '$' && !inCode && !inParenMath) {
            inDollarMath = !inDollarMath;
            cur.push_back(c);
            continue;
        }
        if (c == '|' && !inCode && !inDollarMath && !inParenMath) {
            outCells.push_back(trimAsciiWs(cur));
            cur.clear();
            continue;
        }
        cur.push_back(c);
    }
    outCells.push_back(trimAsciiWs(cur));
    return !outCells.empty();
}

bool isMarkdownTableDelimiterRow(std::string_view line, size_t expectedCols) {
    std::vector<std::string> cells;
    if (!splitMarkdownTableCells(line, cells) || cells.size() != expectedCols) {
        return false;
    }
    for (const auto& cell: cells) {
        if (cell.empty()) return false;
        size_t start = 0;
        size_t end = cell.size();
        if (cell[start] == ':') ++start;
        if (end > start && cell[end - 1] == ':') --end;
        if (end <= start) return false;
        for (size_t k = start; k < end; ++k) {
            if (cell[k] != '-') return false;
        }
    }
    return true;
}

bool isHorizontalRuleLine(std::string_view trimmed) {
    if (trimmed.size() < 3) return false;
    const char ch = trimmed.front();
    if (ch != '-' && ch != '*' && ch != '_') return false;
    size_t count = 0;
    for (char c: trimmed) {
        if (c == ch) {
            ++count;
        } else if (c != ' ' && c != '\t') {
            return false;
        }
    }
    return count >= 3;
}

std::string collapseBlankLinesAndTrim(const std::string& input) {
    std::istringstream iss(input);
    std::string line;
    std::string out;
    int blankRun = 0;
    bool started = false;
    while (std::getline(iss, line)) {
        line = trimRightWs(line);
        if (trimAsciiWs(line).empty()) {
            if (started) {
                ++blankRun;
            }
            continue;
        }
        if (started) {
            out += (blankRun > 0) ? "\n\n" : "\n";
        }
        started = true;
        blankRun = 0;
        out += line;
    }
    return out;
}

}  // namespace

std::string normalizePdfLf(const std::string& rawPdfText) {
    std::string out;
    out.reserve(rawPdfText.size());
    for (size_t i = 0; i < rawPdfText.size(); ++i) {
        if (rawPdfText[i] == '\r') {
            out.push_back('\n');
            if (i + 1 < rawPdfText.size() && rawPdfText[i + 1] == '\n') {
                ++i;
            }
        } else {
            out.push_back(rawPdfText[i]);
        }
    }
    return out;
}

std::string toPdfCrLf(const std::string& text) {
    const std::string lf = normalizePdfLf(text);
    std::string out;
    out.reserve(lf.size() + 32);
    for (char c: lf) {
        if (c == '\n') {
            out.push_back('\r');
            out.push_back('\n');
        } else {
            out.push_back(c);
        }
    }
    return out;
}

std::string formatUniversalPdfStickyNote(const std::string& rawNoteText, const std::string& quoteText, bool isAiNote) {
    (void)isAiNote;
    const std::string normalized = normalizePdfLf(rawNoteText);
    std::vector<std::string> lines;
    {
        std::istringstream iss(normalized);
        std::string ln;
        while (std::getline(iss, ln)) {
            lines.push_back(std::move(ln));
        }
    }

    std::string bodyOut;
    auto appendLine = [&](const std::string& s) {
        if (!bodyOut.empty()) {
            bodyOut.push_back('\n');
        }
        bodyOut += s;
    };

    bool inCode = false;
    bool inMath = false;
    std::string mathBuf;

    auto flushMathBlock = [&]() {
        const std::string converted = trimAsciiWs(convertLatexMathToPlain(mathBuf));
        mathBuf.clear();
        if (converted.empty()) return;
        std::istringstream ms(converted);
        std::string mln;
        while (std::getline(ms, mln)) {
            appendLine("  " + trimRightWs(mln));
        }
    };

    for (size_t i = 0; i < lines.size();) {
        const std::string& rawLine = lines[i];
        const std::string trimmed = trimAsciiWs(rawLine);

        // Code fences
        if (!inMath && trimmed.rfind("```", 0) == 0) {
            inCode = !inCode;
            ++i;
            continue;
        }
        if (inCode) {
            appendLine("  " + rawLine);
            ++i;
            continue;
        }

        // Display math block delimiters
        if (trimmed == "$$" || trimmed == "\\[" || trimmed == "\\]") {
            if (inMath) {
                flushMathBlock();
                inMath = false;
            } else {
                inMath = true;
                mathBuf.clear();
            }
            ++i;
            continue;
        }
        if (inMath) {
            if (!mathBuf.empty()) mathBuf.push_back('\n');
            mathBuf += rawLine;
            ++i;
            continue;
        }

        // Single-line display math $$...$$ or \[...\]
        if (trimmed.size() > 4 && trimmed.rfind("$$", 0) == 0 && trimmed.compare(trimmed.size() - 2, 2, "$$") == 0) {
            mathBuf = trimmed.substr(2, trimmed.size() - 4);
            flushMathBlock();
            ++i;
            continue;
        }
        if (trimmed.size() > 4 && trimmed.rfind("\\[", 0) == 0 && trimmed.compare(trimmed.size() - 2, 2, "\\]") == 0) {
            mathBuf = trimmed.substr(2, trimmed.size() - 4);
            flushMathBlock();
            ++i;
            continue;
        }

        // Markdown table -> narrow-popup-friendly card list
        std::vector<std::string> headers;
        if (i + 1 < lines.size() && splitMarkdownTableCells(rawLine, headers) && headers.size() >= 2 &&
            isMarkdownTableDelimiterRow(lines[i + 1], headers.size())) {
            appendLine("");
            i += 2;
            size_t rowCount = 0;
            while (i < lines.size()) {
                std::vector<std::string> cells;
                if (!splitMarkdownTableCells(lines[i], cells) || cells.empty()) {
                    break;
                }
                const std::string title = trimAsciiWs(convertInlineMarkdownToPlain(cells[0]));
                appendLine("【" + (title.empty() ? ("#" + std::to_string(rowCount + 1)) : title) + "】");
                const size_t maxCols = std::max(headers.size(), cells.size());
                for (size_t c = 1; c < maxCols; ++c) {
                    const std::string val = (c < cells.size()) ? trimAsciiWs(convertInlineMarkdownToPlain(cells[c])) : "";
                    if (val.empty()) continue;
                    std::string key = (c < headers.size()) ? trimAsciiWs(convertInlineMarkdownToPlain(headers[c])) : "";
                    if (key.empty()) {
                        key = "第 " + std::to_string(c + 1) + " 列";
                    }
                    appendLine("  • " + key + "：" + val);
                }
                ++rowCount;
                ++i;
            }
            if (rowCount == 0) {
                std::string hdrLine;
                for (size_t c = 0; c < headers.size(); ++c) {
                    if (c > 0) hdrLine += " | ";
                    hdrLine += trimAsciiWs(convertInlineMarkdownToPlain(headers[c]));
                }
                appendLine(hdrLine);
            }
            appendLine("");
            continue;
        }

        // Empty line
        if (trimmed.empty()) {
            appendLine("");
            ++i;
            continue;
        }

        // Horizontal rule
        if (isHorizontalRuleLine(trimmed)) {
            appendLine(kRuleLine);
            ++i;
            continue;
        }

        // Headings (# .. ######)
        size_t hashes = 0;
        while (hashes < trimmed.size() && hashes < 6 && trimmed[hashes] == '#') ++hashes;
        if (hashes > 0 && hashes < trimmed.size() && (trimmed[hashes] == ' ' || trimmed[hashes] == '\t')) {
            const std::string hTitle = trimAsciiWs(convertInlineMarkdownToPlain(trimmed.substr(hashes)));
            if (!hTitle.empty()) {
                appendLine("");
                appendLine("【" + hTitle + "】");
                appendLine("");
            }
            ++i;
            continue;
        }

        // Blockquote (> ...) — skip bare comparison inequalities like "> 5" or ">= 0"
        if (trimmed.front() == '>') {
            const bool hasSpace = (trimmed.size() >= 2 && (trimmed[1] == ' ' || trimmed[1] == '\t'));
            const bool isSingle = (trimmed.size() == 1);
            if (isSingle || hasSpace) {
                std::string qContent = isSingle ? "" : trimAsciiWs(trimmed.substr(2));
                const bool looksNumericCompare =
                        !qContent.empty() &&
                        (isAsciiDigit(qContent.front()) || qContent.front() == '=' || qContent.front() == '<' ||
                         (qContent.size() >= 2 && (qContent.front() == '-' || qContent.front() == '+') &&
                          isAsciiDigit(qContent[1])));
                if (!looksNumericCompare) {
                    appendLine("│ " + trimAsciiWs(convertInlineMarkdownToPlain(qContent)));
                    ++i;
                    continue;
                }
            }
        }

        // Unordered list items preserving nesting indentation
        size_t indentSpaces = 0;
        while (indentSpaces < rawLine.size() && (rawLine[indentSpaces] == ' ' || rawLine[indentSpaces] == '\t')) {
            ++indentSpaces;
        }
        const std::string afterIndent = rawLine.substr(indentSpaces);
        if (afterIndent.size() >= 2 && (afterIndent[0] == '-' || afterIndent[0] == '*') && afterIndent[1] == ' ') {
            const std::string indentPrefix(std::min<size_t>(indentSpaces, 6), ' ');
            appendLine(indentPrefix + "• " + convertInlineMarkdownToPlain(afterIndent.substr(2)));
            ++i;
            continue;
        }

        // Regular paragraph or ordered list item
        appendLine(convertInlineMarkdownToPlain(rawLine));
        ++i;
    }

    if (inMath) {
        flushMathBlock();
    }

    std::string cleanBody = collapseBlankLinesAndTrim(sanitizeForUniversalPdfFonts(bodyOut));
    const std::string header = buildCompactQuoteHeader(quoteText);
    if (!header.empty() && !cleanBody.empty()) {
        return header + cleanBody;
    }
    if (!header.empty()) {
        return collapseBlankLinesAndTrim(header);
    }
    return cleanBody;
}

std::string buildCompactQuoteHeader(const std::string& quoteText) {
    if (quoteText.empty()) return {};
    std::string q = normalizePdfLf(quoteText);
    for (char& c: q) {
        if (c == '\n' || c == '\t') c = ' ';
    }
    std::string collapsed;
    bool prevSp = false;
    for (char c: q) {
        if (c == ' ') {
            if (!prevSp) collapsed.push_back(' ');
            prevSp = true;
        } else {
            collapsed.push_back(c);
            prevSp = false;
        }
    }
    collapsed = trimAsciiWs(sanitizeForUniversalPdfFonts(collapsed));
    if (collapsed.empty()) return {};
    constexpr glong kMaxQuoteChars = 120;
    if (g_utf8_strlen(collapsed.c_str(), static_cast<gssize>(collapsed.size())) > kMaxQuoteChars) {
        const char* cut = g_utf8_offset_to_pointer(collapsed.c_str(), kMaxQuoteChars);
        if (cut) {
            collapsed.assign(collapsed.c_str(), static_cast<size_t>(cut - collapsed.c_str()));
            collapsed += "...";
        }
    }
    return std::string("原文：「") + collapsed + "」\n" + kRuleLine + "\n";
}

std::string stripAutoQuoteHeaderIfPresent(const std::string& editedPlainLf, const std::string& quoteText,
                                          const std::string& exportedHeaderSnap) {
    const std::string norm = normalizePdfLf(editedPlainLf);
    if (!exportedHeaderSnap.empty()) {
        const std::string snapNorm = normalizePdfLf(exportedHeaderSnap);
        if (!snapNorm.empty() && norm.rfind(snapNorm, 0) == 0) {
            return collapseBlankLinesAndTrim(norm.substr(snapNorm.size()));
        }
    }
    const std::string header = buildCompactQuoteHeader(quoteText);
    if (!header.empty() && norm.rfind(header, 0) == 0) {
        return collapseBlankLinesAndTrim(norm.substr(header.size()));
    }
    return norm;
}

}  // namespace UniversalPdfNoteFormat
