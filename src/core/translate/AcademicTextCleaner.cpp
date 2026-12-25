#include "AcademicTextCleaner.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <sstream>
#include <string_view>

namespace AcademicTranslate {

namespace {

bool isAsciiAlpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool isAsciiLower(char c) { return c >= 'a' && c <= 'z'; }
bool isAsciiDigit(char c) { return c >= '0' && c <= '9'; }

std::string trimSpaces(std::string_view s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) {
        ++a;
    }
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) {
        --b;
    }
    return std::string(s.substr(a, b - a));
}

std::string toLowerAscii(std::string_view s) {
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

/// Strictly expands only Unicode presentation ligatures U+FB00..U+FB06 and normalizes soft hyphen U+00AD.
/// NEVER performs global NFKC so mathematical alphabets (ℝ, 𝔼, 𝑥) and super/subscripts (x², xᵢ) remain intact.
std::string expandLigaturesOnly(const std::string& input, bool& didExpand) {
    std::string out;
    out.reserve(input.size());
    size_t i = 0;
    while (i < input.size()) {
        const auto c0 = static_cast<unsigned char>(input[i]);
        // UTF-8 for U+FB00..U+FB06: EF AC 80 .. EF AC 86
        if (c0 == 0xEF && i + 2 < input.size() && static_cast<unsigned char>(input[i + 1]) == 0xAC) {
            const auto c2 = static_cast<unsigned char>(input[i + 2]);
            switch (c2) {
                case 0x80:
                    out += "ff";
                    didExpand = true;
                    i += 3;
                    continue;
                case 0x81:
                    out += "fi";
                    didExpand = true;
                    i += 3;
                    continue;
                case 0x82:
                    out += "fl";
                    didExpand = true;
                    i += 3;
                    continue;
                case 0x83:
                    out += "ffi";
                    didExpand = true;
                    i += 3;
                    continue;
                case 0x84:
                    out += "ffl";
                    didExpand = true;
                    i += 3;
                    continue;
                case 0x85:
                case 0x86:
                    out += "st";
                    didExpand = true;
                    i += 3;
                    continue;
                default:
                    break;
            }
        }
        // UTF-8 for soft hyphen U+00AD: C2 AD -> convert to ASCII '-' for line-break handling
        if (c0 == 0xC2 && i + 1 < input.size() && static_cast<unsigned char>(input[i + 1]) == 0xAD) {
            out.push_back('-');
            i += 2;
            continue;
        }
        // UTF-8 for non-breaking space U+00A0: C2 A0 -> space
        if (c0 == 0xC2 && i + 1 < input.size() && static_cast<unsigned char>(input[i + 1]) == 0xA0) {
            out.push_back(' ');
            i += 2;
            continue;
        }
        // Normalize CRLF / CR -> LF
        if (c0 == '\r') {
            if (i + 1 < input.size() && input[i + 1] == '\n') {
                ++i;
            }
            out.push_back('\n');
            ++i;
            continue;
        }
        out.push_back(input[i]);
        ++i;
    }
    return out;
}

bool isCompoundPrefixKeepHyphen(const std::string& prevWord) {
    static constexpr const char* kKeepPrefixes[] = {
            "self", "non",   "multi", "cross", "well",  "co",   "pre",  "post",  "sub",  "quasi",
            "semi", "hyper", "inter", "intra", "meta",  "auto", "anti", "counter", "re", "un",
            "low",  "high",  "fine",  "long",  "short", "zero", "one",  "two",   "three", "real",
            "open", "full",  "end",   "state", "part",  "half", "first", "second", "third", "all",
    };
    const std::string low = toLowerAscii(prevWord);
    for (const char* p: kKeepPrefixes) {
        if (low == p) {
            return true;
        }
    }
    return false;
}

std::string trailingWordToken(const std::string& line) {
    if (line.empty()) {
        return {};
    }
    size_t end = line.size();
    while (end > 0 && std::isspace(static_cast<unsigned char>(line[end - 1]))) {
        --end;
    }
    if (end > 0 && line[end - 1] == '-') {
        --end;
    }
    size_t start = end;
    while (start > 0 && isAsciiAlpha(line[start - 1])) {
        --start;
    }
    return line.substr(start, end - start);
}

bool endsWithSentenceStop(const std::string& s) {
    if (s.empty()) {
        return false;
    }
    const char c = s.back();
    return c == '.' || c == '?' || c == '!' || c == ':' || c == ';' ||
           (s.size() >= 3 && (s.substr(s.size() - 3) == "\xe3\x80\x82" ||  // 。
                              s.substr(s.size() - 3) == "\xef\xbc\x9f" ||  // ？
                              s.substr(s.size() - 3) == "\xef\xbc\x81"));  // ！
}

bool isMostlyCjk(std::string_view s) {
    size_t cjk = 0;
    size_t alpha = 0;
    for (size_t i = 0; i < s.size();) {
        auto b = static_cast<unsigned char>(s[i]);
        if (b < 0x80) {
            if (isAsciiAlpha(static_cast<char>(b))) {
                ++alpha;
            }
            ++i;
        } else if (b >= 0xE4 && b <= 0xE9 && i + 2 < s.size()) {
            ++cjk;
            i += 3;
        } else {
            ++i;
        }
    }
    return cjk > alpha;
}

/// Uses glyph layout geometry to strip obvious trailing superscript citation runs (e.g. "method12,15")
/// while strictly protecting math symbols and exponents where base glyph is single math variable or operator.
std::string normalizeSuperscriptCitations(const std::string& text,
                                          const std::vector<XojPdfPage::GlyphLayoutItem>& layout,
                                          const XojPdfRectangle* bounds) {
    if (layout.empty() || !bounds) {
        return text;
    }
    // Compute median glyph height inside selection (ignore whitespace)
    const double bx1 = std::min(bounds->x1, bounds->x2) - 4.0;
    const double by1 = std::min(bounds->y1, bounds->y2) - 4.0;
    const double bx2 = std::max(bounds->x1, bounds->x2) + 4.0;
    const double by2 = std::max(bounds->y1, bounds->y2) + 4.0;

    std::vector<double> heights;
    std::vector<size_t> inBounds;
    for (size_t i = 0; i < layout.size(); ++i) {
        const auto& r = layout[i].rect;
        const double cx = (r.x1 + r.x2) * 0.5;
        const double cy = (r.y1 + r.y2) * 0.5;
        if (cx >= bx1 && cx <= bx2 && cy >= by1 && cy <= by2) {
            inBounds.push_back(i);
            if (!layout[i].utf8.empty() && layout[i].utf8[0] != ' ' && layout[i].utf8[0] != '\n') {
                const double h = std::abs(r.y2 - r.y1);
                if (h > 2.0 && h < 48.0) {
                    heights.push_back(h);
                }
            }
        }
    }
    if (heights.size() < 8) {
        return text;
    }
    std::sort(heights.begin(), heights.end());
    const double medianH = heights[heights.size() / 2];

    // Identify tiny superscript citation-digit sequences following a multi-letter word or sentence punctuation
    std::vector<std::string> citationRuns;
    size_t idx = 0;
    while (idx < inBounds.size()) {
        const auto& g = layout[inBounds[idx]];
        const double gh = std::abs(g.rect.y2 - g.rect.y1);
        const bool isCitChar = (g.utf8.size() == 1) && (isAsciiDigit(g.utf8[0]) || g.utf8[0] == ',' || g.utf8[0] == '-');
        if (isCitChar && gh < medianH * 0.78 && idx >= 2) {
            // Check previous non-space glyph is lower baseline and normal height
            const auto& prev = layout[inBounds[idx - 1]];
            const double prevH = std::abs(prev.rect.y2 - prev.rect.y1);
            const bool raised = (prev.rect.y2 - g.rect.y2) > medianH * 0.22;
            const bool afterWordOrPunct =
                    !prev.utf8.empty() && (prev.utf8[0] == '.' || prev.utf8[0] == ',' ||
                                           (prev.utf8.size() == 1 && isAsciiAlpha(prev.utf8[0])));
            // Protect single-letter math variable exponents like x^2 or n^k
            bool looksLikeMathVar = false;
            if (prev.utf8.size() == 1 && isAsciiAlpha(prev.utf8[0])) {
                if (idx >= 2) {
                    const auto& prev2 = layout[inBounds[idx - 2]];
                    if (prev2.utf8.empty() || prev2.utf8[0] == ' ' || prev2.utf8[0] == '(' || prev2.utf8[0] == '+' ||
                        prev2.utf8[0] == '=' || prev2.utf8[0] == '-') {
                        looksLikeMathVar = true;
                    }
                }
            }
            if (prevH >= medianH * 0.85 && raised && afterWordOrPunct && !looksLikeMathVar) {
                std::string run;
                size_t j = idx;
                while (j < inBounds.size()) {
                    const auto& gj = layout[inBounds[j]];
                    const double gjh = std::abs(gj.rect.y2 - gj.rect.y1);
                    const bool okChar = (gj.utf8.size() == 1) &&
                                        (isAsciiDigit(gj.utf8[0]) || gj.utf8[0] == ',' || gj.utf8[0] == '-');
                    if (okChar && gjh < medianH * 0.78 && (prev.rect.y2 - gj.rect.y2) > medianH * 0.20) {
                        run += gj.utf8;
                        ++j;
                    } else {
                        break;
                    }
                }
                if (!run.empty() && isAsciiDigit(run.front())) {
                    // Only wrap if it appears after a word letter/period in `text` (best-effort)
                    citationRuns.push_back(prev.utf8 + run);
                }
                idx = j;
                continue;
            }
        }
        ++idx;
    }

    // Wrap matched runs cleanly as "word [12,15]" only when uniquely found
    std::string out = text;
    for (const auto& pat: citationRuns) {
        if (pat.size() < 2) {
            continue;
        }
        const size_t pos = out.find(pat);
        if (pos != std::string::npos) {
            const std::string lead = pat.substr(0, 1);
            const std::string nums = pat.substr(1);
            // Avoid double wrapping "[12]"
            if (pos + 1 < out.size() && (pos == 0 || out[pos - 1] != '[')) {
                out.replace(pos, pat.size(), lead + " [" + nums + "]");
            }
        }
    }
    return out;
}

}  // namespace

SelectionGranularity detectGranularity(const std::string& cleanedText) {
    const std::string trimmed = trimSpaces(cleanedText);
    if (trimmed.empty()) {
        return SelectionGranularity::WordOrTerm;
    }
    if (trimmed.find('\n') != std::string::npos) {
        return SelectionGranularity::SentenceOrParagraph;
    }
    // Check CJK sentence markers & length (Chinese sentences have no spaces)
    size_t cjkCount = 0;
    for (size_t i = 0; i < trimmed.size();) {
        const auto b = static_cast<unsigned char>(trimmed[i]);
        if (b < 0x80) {
            ++i;
        } else if (i + 2 < trimmed.size()) {
            const std::string_view sv(trimmed.data() + i, 3);
            if (sv == "\xe3\x80\x82" || sv == "\xef\xbc\x8c" || sv == "\xef\xbc\x81" ||  // 。，！
                sv == "\xef\xbc\x9f" || sv == "\xef\xbc\x9b" || sv == "\xef\xbc\x9a" ||  // ？；：
                sv == "\xe3\x80\x81") {                                                  // 、
                return SelectionGranularity::SentenceOrParagraph;
            }
            if (b >= 0xE3 && b <= 0xE9) {
                ++cjkCount;
            }
            i += 3;
        } else {
            ++i;
        }
    }
    if (cjkCount > 4) {
        return SelectionGranularity::SentenceOrParagraph;
    }
    if (cjkCount > 0) {
        return SelectionGranularity::WordOrTerm;
    }
    // Check for sentence-ending punctuation inside or at end
    if (trimmed.size() > 38) {
        return SelectionGranularity::SentenceOrParagraph;
    }
    if (trimmed.find('?') != std::string::npos || trimmed.find('!') != std::string::npos ||
        trimmed.find(';') != std::string::npos) {
        return SelectionGranularity::SentenceOrParagraph;
    }
    // Count whitespace-separated words
    size_t words = 0;
    bool inWord = false;
    for (char ch: trimmed) {
        if (std::isspace(static_cast<unsigned char>(ch))) {
            inWord = false;
        } else if (!inWord) {
            inWord = true;
            ++words;
        }
    }
    if (words == 1 || (words == 2 && trimmed.size() <= 22 && trimmed.back() != '.')) {
        return SelectionGranularity::WordOrTerm;
    }
    return SelectionGranularity::SentenceOrParagraph;
}

CleanedSelection cleanAcademicText(const std::string& rawText,
                                   const std::vector<XojPdfPage::GlyphLayoutItem>& pageLayout,
                                   const XojPdfRectangle* selectionBounds) {
    CleanedSelection res;
    res.rawText = rawText;

    std::string work = expandLigaturesOnly(rawText, res.expandedLigatures);

    // Split into lines keeping track of paragraph breaks
    std::vector<std::string> lines;
    std::istringstream iss(work);
    std::string line;
    while (std::getline(iss, line)) {
        lines.push_back(trimSpaces(line));
    }

    std::string merged;
    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string& cur = lines[i];
        if (cur.empty()) {
            if (!merged.empty() && merged.back() != '\n') {
                merged += "\n\n";
            }
            continue;
        }
        if (merged.empty() || merged.back() == '\n') {
            merged += cur;
            continue;
        }

        // Decide how to join `merged` and `cur`
        if (merged.back() == '-' && merged.size() >= 2) {
            const char beforeHyphen = merged[merged.size() - 2];
            const char nextFirst = cur.front();
            // Gate: letter before '-', lowercase letter on next line, not math operator/digit
            if (isAsciiAlpha(beforeHyphen) && isAsciiLower(nextFirst)) {
                const std::string prevWord = trailingWordToken(merged);
                if (isCompoundPrefixKeepHyphen(prevWord)) {
                    // Keep genuine compound hyphen ("self-attention", "non-linear")
                    merged += cur;
                } else {
                    // Remove line-end hyphenation break ("trans-\nformer" -> "transformer")
                    merged.pop_back();
                    merged += cur;
                    res.strippedHyphens = true;
                }
                continue;
            }
        }

        // Collapse excessive spaces inside merged lines while keeping paragraph integrity
        if (isMostlyCjk(merged.substr(merged.size() > 16 ? merged.size() - 16 : 0)) && isMostlyCjk(cur)) {
            merged += cur;
        } else if (endsWithSentenceStop(merged) && cur.size() > 40 && i > 0 && lines[i - 1].size() < 36) {
            merged += "\n\n";
            merged += cur;
        } else {
            merged.push_back(' ');
            merged += cur;
        }
    }

    // Collapse multiple spaces (not newlines)
    std::string compact;
    compact.reserve(merged.size());
    bool prevSpace = false;
    for (char ch: merged) {
        if (ch == ' ' || ch == '\t') {
            if (!prevSpace) {
                compact.push_back(' ');
                prevSpace = true;
            }
        } else {
            compact.push_back(ch);
            prevSpace = false;
        }
    }

    compact = trimSpaces(compact);
    if (!pageLayout.empty() && selectionBounds) {
        compact = normalizeSuperscriptCitations(compact, pageLayout, selectionBounds);
    }

    res.cleanedText = std::move(compact);
    res.granularity = detectGranularity(res.cleanedText);
    return res;
}

}  // namespace AcademicTranslate
