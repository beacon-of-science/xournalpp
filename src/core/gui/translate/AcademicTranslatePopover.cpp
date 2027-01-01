#include "AcademicTranslatePopover.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <ctime>
#include <memory>
#include <mutex>
#include <regex>
#include <set>
#include <shared_mutex>
#include <sstream>

#include <gdk-pixbuf/gdk-pixbuf.h>
#include <gdk/gdkkeysyms.h>

#include "control/Control.h"
#include "control/ScrollHandler.h"
#include "control/actions/ActionDatabase.h"
#include "control/settings/Settings.h"
#include "control/tools/EditSelection.h"
#include "gui/DpiScale.h"
#include "gui/MainWindow.h"
#include "gui/PageView.h"
#include "gui/PdfFloatingToolbox.h"
#include "gui/XournalView.h"
#include "gui/scroll/ScrollHandling.h"
#include "gui/sidebar/Sidebar.h"
#include "model/Document.h"
#include "model/Font.h"
#include "model/Layer.h"
#include "model/Text.h"
#include "model/XojPage.h"
#include "pdf/base/XojPdfDocument.h"
#include "translate/AcpCliClient.h"
#include "translate/DocumentContextExtractor.h"
#include "translate/LocalAcademicStore.h"
#include "translate/Win32DpapiSecret.h"
#include "undo/InsertUndoAction.h"
#include "undo/StickyNoteUndoAction.h"
#include "undo/UndoRedoHandler.h"
#include "view/DocumentView.h"

namespace {

inline bool isAsciiAlpha(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}
inline bool isAsciiAlnum(char c) {
    return isAsciiAlpha(c) || (c >= '0' && c <= '9');
}
inline bool isAsciiDigit(char c) {
    return c >= '0' && c <= '9';
}

std::string makeModDateString() {
    std::time_t now = std::time(nullptr);
    auto* tm = std::gmtime(&now);
    char buf[32]{};
    if (tm && std::strftime(buf, sizeof(buf), "D:%Y%m%d%H%M%SZ", tm)) {
        return buf;
    }
    return "D:20261226000000Z";
}

std::string makeStickyNoteId(size_t pageIdx, const XojPdfRectangle& r, const char* prefix = "xopp-note") {
    std::ostringstream oss;
    oss << prefix << "-p" << pageIdx << "-" << static_cast<long long>(std::time(nullptr)) << "-"
        << static_cast<int>(r.x1) << "x" << static_cast<int>(r.y1);
    return oss.str();
}

void clearContainerChildren(GtkWidget* box) {
    if (!box || !GTK_IS_CONTAINER(box) || gtk_widget_in_destruction(box)) return;
    GList* kids = gtk_container_get_children(GTK_CONTAINER(box));
    for (GList* it = kids; it != nullptr; it = it->next) {
        gtk_widget_destroy(GTK_WIDGET(it->data));
    }
    g_list_free(kids);
}

void scrollScrolledWindowToBottom(GtkWidget* scroll) {
    if (!scroll || !GTK_IS_SCROLLED_WINDOW(scroll)) return;
    if (GtkAdjustment* vadj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroll))) {
        const double upper = gtk_adjustment_get_upper(vadj);
        const double pageSize = gtk_adjustment_get_page_size(vadj);
        gtk_adjustment_set_value(vadj, std::max(0.0, upper - pageSize));
    }
}

void drawRoundedRectPath(cairo_t* cr, double x, double y, double w, double h, double r) {
    const double rr = std::min(r, std::min(w, h) * 0.5);
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - rr, y + rr, rr, -M_PI * 0.5, 0.0);
    cairo_arc(cr, x + w - rr, y + h - rr, rr, 0.0, M_PI * 0.5);
    cairo_arc(cr, x + rr, y + h - rr, rr, M_PI * 0.5, M_PI);
    cairo_arc(cr, x + rr, y + rr, rr, M_PI, M_PI * 1.5);
    cairo_close_path(cr);
}

void replaceAllStr(std::string& s, const std::string& from, const std::string& to) {
    if (from.empty()) return;
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
}

std::string extractBracedArg(const std::string& s, size_t openBracePos, size_t& outAfterPos) {
    if (openBracePos >= s.size() || s[openBracePos] != '{') {
        outAfterPos = openBracePos;
        return {};
    }
    int depth = 0;
    size_t i = openBracePos;
    while (i < s.size()) {
        if (s[i] == '{') ++depth;
        else if (s[i] == '}') {
            --depth;
            if (depth == 0) {
                outAfterPos = i + 1;
                return s.substr(openBracePos + 1, i - openBracePos - 1);
            }
        }
        ++i;
    }
    outAfterPos = s.size();
    return s.substr(openBracePos + 1);
}

std::string toUnicodeSuperscript(const std::string& s) {
    std::string out;
    for (char c: s) {
        switch (c) {
            case '0': out += "⁰"; break;
            case '1': out += "¹"; break;
            case '2': out += "²"; break;
            case '3': out += "³"; break;
            case '4': out += "⁴"; break;
            case '5': out += "⁵"; break;
            case '6': out += "⁶"; break;
            case '7': out += "⁷"; break;
            case '8': out += "⁸"; break;
            case '9': out += "⁹"; break;
            case '+': out += "⁺"; break;
            case '-': out += "⁻"; break;
            case 'n': out += "ⁿ"; break;
            case 'i': out += "ⁱ"; break;
            default: return "^" + s;
        }
    }
    return out;
}

std::string toUnicodeSubscript(const std::string& s) {
    std::string out;
    for (char c: s) {
        switch (c) {
            case '0': out += "₀"; break;
            case '1': out += "₁"; break;
            case '2': out += "₂"; break;
            case '3': out += "₃"; break;
            case '4': out += "₄"; break;
            case '5': out += "₅"; break;
            case '6': out += "₆"; break;
            case '7': out += "₇"; break;
            case '8': out += "₈"; break;
            case '9': out += "₉"; break;
            case '+': out += "₊"; break;
            case '-': out += "₋"; break;
            case 'i': out += "ᵢ"; break;
            case 'n': out += "ₙ"; break;
            case 'x': out += "ₓ"; break;
            default: return "_" + s;
        }
    }
    return out;
}

bool needsParensInFrac(const std::string& s) {
    int parenDepth = 0;
    for (char c: s) {
        if (c == '(') ++parenDepth;
        else if (c == ')') --parenDepth;
        else if (parenDepth == 0 && (c == '+' || c == '-' || c == ' ')) return true;
    }
    return false;
}

/// Converts raw LaTeX expressions (\frac, \dfrac, \text, \quad, \ne, etc.) into clean readable math typography.
std::string prettifyLatexMathForReading(const std::string& raw) {
    std::string s = raw;
    if (s.find('\\') == std::string::npos && s.find('^') == std::string::npos && s.find('_') == std::string::npos) {
        return s;
    }

    // 1. Strip sizing/spacing noise first
    for (const char* tok: {"\\left", "\\right", "\\big", "\\Big", "\\bigg", "\\Bigg", "\\,", "\\;", "\\!", "\\:"}) {
        replaceAllStr(s, tok, "");
    }
    replaceAllStr(s, "\\qquad", "    ");
    replaceAllStr(s, "\\quad", "  ");
    replaceAllStr(s, "\\ ", " ");

    // 2. Unwrap \text{...}, \mathrm{...}, \mathbf{...}, \operatorname{...} recursively
    for (int pass = 0; pass < 4; ++pass) {
        bool changed = false;
        for (const char* cmd: {"\\text", "\\mathrm", "\\mathbf", "\\mathit", "\\operatorname", "\\boldsymbol"}) {
            const std::string cstr = cmd;
            size_t pos = 0;
            while ((pos = s.find(cstr, pos)) != std::string::npos) {
                size_t p = pos + cstr.size();
                while (p < s.size() && s[p] == ' ') ++p;
                if (p < s.size() && s[p] == '{') {
                    size_t after = p;
                    const std::string inner = extractBracedArg(s, p, after);
                    s.replace(pos, after - pos, inner);
                    changed = true;
                } else {
                    pos += cstr.size();
                }
            }
        }
        // Convert \frac{A}{B}, \dfrac{A}{B}, \tfrac{A}{B}
        for (const char* fcmd: {"\\dfrac", "\\tfrac", "\\frac"}) {
            const std::string fstr = fcmd;
            size_t pos = 0;
            while ((pos = s.find(fstr, pos)) != std::string::npos) {
                size_t p = pos + fstr.size();
                while (p < s.size() && s[p] == ' ') ++p;
                if (p < s.size() && s[p] == '{') {
                    size_t afterNum = p;
                    std::string num = prettifyLatexMathForReading(extractBracedArg(s, p, afterNum));
                    while (afterNum < s.size() && s[afterNum] == ' ') ++afterNum;
                    if (afterNum < s.size() && s[afterNum] == '{') {
                        size_t afterDen = afterNum;
                        std::string den = prettifyLatexMathForReading(extractBracedArg(s, afterNum, afterDen));
                        auto trim = [](std::string& t) {
                            while (!t.empty() && t.front() == ' ') t.erase(t.begin());
                            while (!t.empty() && t.back() == ' ') t.pop_back();
                        };
                        trim(num);
                        trim(den);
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
        // Convert \sqrt{A}
        {
            const std::string sq = "\\sqrt";
            size_t pos = 0;
            while ((pos = s.find(sq, pos)) != std::string::npos) {
                size_t p = pos + sq.size();
                while (p < s.size() && s[p] == ' ') ++p;
                if (p < s.size() && s[p] == '{') {
                    size_t after = p;
                    const std::string inner = prettifyLatexMathForReading(extractBracedArg(s, p, after));
                    const std::string rep = "√(" + inner + ")";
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

    // 3. Common LaTeX math symbols -> clean Unicode
    // Note: Keep multi-token operators (\arg\min, \argmin, \arg\max, \argmax) BEFORE \min/\max!
    static const std::pair<const char*, const char*> kMap[] = {
            {"\\Longleftrightarrow", "⟺"}, {"\\Longrightarrow", "⟹"}, {"\\Rightarrow", "⇒"},
            {"\\Leftarrow", "⇐"},           {"\\leftrightarrow", "↔"}, {"\\rightarrow", "→"},
            {"\\leftarrow", "←"},           {"\\mapsto", "↦"},         {"\\to", "→"},
            {"\\neq", "≠"},                 {"\\ne", "≠"},             {"\\leq", "≤"},
            {"\\le", "≤"},                  {"\\geq", "≥"},            {"\\ge", "≥"},
            {"\\approx", "≈"},              {"\\equiv", "≡"},          {"\\sim", "∼"},
            {"\\propto", "∝"},              {"\\infty", "∞"},          {"\\pm", "±"},
            {"\\mp", "∓"},                  {"\\times", "×"},          {"\\div", "÷"},
            {"\\cdot", "·"},                {"\\partial", "∂"},        {"\\nabla", "∇"},
            {"\\int", "∫"},                 {"\\iint", "∬"},           {"\\oint", "∮"},
            {"\\sum", "∑"},                 {"\\prod", "∏"},           {"\\forall", "∀"},
            {"\\exists", "∃"},              {"\\notin", "∉"},          {"\\in", "∈"},
            {"\\subset", "⊂"},              {"\\subseteq", "⊆"},       {"\\cup", "∪"},
            {"\\cap", "∩"},                 {"\\emptyset", "∅"},       {"\\angle", "∠"},
            {"\\perp", "⊥"},                {"\\parallel", "∥"},       {"\\because", "∵"},
            {"\\|", "‖"},                   {"\\therefore", "∴"},      {"\\dots", "…"},           {"\\cdots", "⋯"},
            {"\\ldots", "…"},               {"\\alpha", "α"},          {"\\beta", "β"},
            {"\\gamma", "γ"},               {"\\delta", "δ"},          {"\\Delta", "Δ"},
            {"\\epsilon", "ε"},             {"\\varepsilon", "ε"},     {"\\theta", "θ"},
            {"\\lambda", "λ"},              {"\\Lambda", "Λ"},         {"\\mu", "μ"},
            {"\\pi", "π"},                  {"\\rho", "ρ"},            {"\\sigma", "σ"},
            {"\\Sigma", "Σ"},               {"\\tau", "τ"},            {"\\phi", "φ"},
            {"\\varphi", "φ"},              {"\\omega", "ω"},          {"\\Omega", "Ω"},
            {"\\arg\\min", "arg min"},      {"\\arg\\max", "arg max"}, {"\\argmin", "arg min"},
            {"\\argmax", "arg max"},        {"\\arg", "arg"},
            {"\\lim", "lim"},               {"\\sin", "sin"},          {"\\cos", "cos"},
            {"\\tan", "tan"},               {"\\ln", "ln"},            {"\\log", "log"},
            {"\\exp", "exp"},               {"\\max", "max"},          {"\\min", "min"},
    };
    for (const auto& [k, v]: kMap) {
        size_t pos = 0;
        const size_t klen = std::strlen(k);
        while ((pos = s.find(k, pos)) != std::string::npos) {
            const size_t next = pos + klen;
            // Prevent \ne from partially matching \neq or \in matching \infty (only guard alphabetic commands!)
            if (klen > 0 && isAsciiAlpha(k[klen - 1]) && next < s.size() && isAsciiAlpha(s[next])) {
                pos = next;
                continue;
            }
            s.replace(pos, klen, v);
            pos += std::strlen(v);
        }
    }

    // 3b. Convert \hat{x}, \bar{x}, \tilde{x}, \vec{x}, \dot{x}, \ddot{x} (run AFTER Greek map so \hat{θ} -> θ̂)
    static const std::pair<const char*, const char*> kAccents[] = {
            {"\\widehat", "\xCC\x82"}, {"\\hat", "\xCC\x82"},   {"\\overline", "\xCC\x84"},
            {"\\bar", "\xCC\x84"},     {"\\widetilde", "\xCC\x83"}, {"\\tilde", "\xCC\x83"},
            {"\\vec", "\xE2\x83\x97"}, {"\\ddot", "\xCC\x88"},  {"\\dot", "\xCC\x87"},
    };
    for (const auto& [acmd, comb]: kAccents) {
        const std::string astr = acmd;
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
                inner = extractBracedArg(s, p, after);
            } else if (p < s.size()) {
                const char* nextUtf8 = g_utf8_find_next_char(s.c_str() + p, s.c_str() + s.size());
                after = nextUtf8 ? static_cast<size_t>(nextUtf8 - s.c_str()) : (p + 1);
                inner = s.substr(p, after - p);
            }
            if (!inner.empty()) {
                const glong nChars = g_utf8_strlen(inner.c_str(), static_cast<gssize>(inner.size()));
                std::string rep;
                if (nChars == 1) {
                    rep = inner + comb;
                } else {
                    std::string name = astr.substr(1);
                    rep = name + "(" + inner + ")";
                }
                s.replace(pos, after - pos, rep);
                pos += rep.size();
            } else {
                pos += astr.size();
            }
        }
    }

    // 4. Clean simple superscripts/subscripts like x^2, x^{12}, a_0, a_{n}
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if ((s[i] == '^' || s[i] == '_') && i + 1 < s.size()) {
            const bool isSup = (s[i] == '^');
            std::string arg;
            size_t after = i + 1;
            if (s[i + 1] == '{') {
                arg = extractBracedArg(s, i + 1, after);
            } else if (isAsciiAlnum(s[i + 1]) || s[i + 1] == '+' || s[i + 1] == '-') {
                arg.push_back(s[i + 1]);
                after = i + 2;
            }
            if (!arg.empty()) {
                out += isSup ? toUnicodeSuperscript(arg) : toUnicodeSubscript(arg);
                i = after - 1;
                continue;
            }
        }
        out.push_back(s[i]);
    }
    return out;
}

bool isMathTypographyChar(gunichar ch) {
    return (ch >= 0x2200 && ch <= 0x22FF) || (ch >= 0x2190 && ch <= 0x21FF) || (ch == 0x2016) ||
           (ch >= 0x2070 && ch <= 0x209F) || ch == 0x00B2 || ch == 0x00B3 || ch == 0x00B9 ||
           (ch >= 0x0391 && ch <= 0x03C9) || (ch >= 0x0300 && ch <= 0x036F) || ch == 0x20D7;
}

/// Normalizes noisy PDF-extracted math text (e.g. spaced underscores "_ _ _ _", detached "x 2") for clean quote display.
std::string prettifyExtractedPdfQuote(const std::string& raw) {
    std::string s = raw;
    static const std::regex reUnderscores(R"((?:_[ \t]*){3,})");
    s = std::regex_replace(s, reUnderscores, "____");
    // Detached single-digit exponent extracted by PDF text engine: "ax 2 " / "x 2 +" / "y 3 ="
    static const std::regex reDetachedPow(R"(([A-Za-z]) ([23])(?=$|[\s\+\-\*/=\)\],，。；：是与的]))");
    std::string out;
    size_t last = 0;
    for (std::sregex_iterator it(s.begin(), s.end(), reDetachedPow), end; it != end; ++it) {
        out.append(s, last, static_cast<size_t>(it->position()) - last);
        out += (*it)[1].str();
        out += ((*it)[2].str() == "2") ? "²" : "³";
        last = static_cast<size_t>(it->position() + it->length());
    }
    out.append(s, last, s.size() - last);
    return out;
}

bool looksLikeInlineMathSnippet(const std::string& s) {
    if (s.empty() || s.size() > 64) return false;
    if (s.find("::") != std::string::npos || s.find("http") != std::string::npos ||
        s.find("//") != std::string::npos || s.find("->") != std::string::npos ||
        s.find(";") != std::string::npos || s.find("()") != std::string::npos) {
        return false;
    }
    return s.find('^') != std::string::npos || s.find('\\') != std::string::npos ||
           s.find('=') != std::string::npos || s.find("lim_") != std::string::npos ||
           s.find("∫") != std::string::npos || s.find("∑") != std::string::npos;
}

void insertInlineFormatted(GtkTextBuffer* buf, const std::string& line, const char* baseTag = nullptr,
                           size_t maxDocPages = 0) {
    GtkTextIter end;
    auto put = [&](const std::string& seg, const char* extraTag) {
        if (seg.empty()) return;
        const char* p = seg.c_str();
        const char* limit = p + seg.size();
        while (p < limit) {
            const gunichar ch = g_utf8_get_char(p);
            const bool isMathSym = isMathTypographyChar(ch);
            const char* runStart = p;
            while (p < limit) {
                const gunichar c2 = g_utf8_get_char(p);
                if (isMathTypographyChar(c2) != isMathSym) break;
                p = g_utf8_next_char(p);
            }
            const gint runLen = static_cast<gint>(p - runStart);
            gtk_text_buffer_get_end_iter(buf, &end);
            const char* t1 = baseTag;
            const char* t2 = extraTag;
            const char* t3 = isMathSym ? "ai_math_sym" : nullptr;
            if (!t1) { t1 = t2; t2 = t3; t3 = nullptr; }
            if (!t1) { t1 = t2; t2 = nullptr; }
            if (!t2 && t3) { t2 = t3; t3 = nullptr; }
            if (t1 && t2 && t3) {
                gtk_text_buffer_insert_with_tags_by_name(buf, &end, runStart, runLen, t1, t2, t3, nullptr);
            } else if (t1 && t2) {
                gtk_text_buffer_insert_with_tags_by_name(buf, &end, runStart, runLen, t1, t2, nullptr);
            } else if (t1) {
                gtk_text_buffer_insert_with_tags_by_name(buf, &end, runStart, runLen, t1, nullptr);
            } else {
                gtk_text_buffer_insert(buf, &end, runStart, runLen);
            }
        }
    };

    size_t i = 0;
    std::string plain;
    auto flushPlain = [&]() {
        if (!plain.empty()) {
            put(prettifyLatexMathForReading(plain), nullptr);
            plain.clear();
        }
    };
    while (i < line.size()) {
        // Inline **bold** (recurse so nested `code`, $math$, and [P.x] render cleanly)
        if (i + 1 < line.size() && line[i] == '*' && line[i + 1] == '*') {
            const size_t close = line.find("**", i + 2);
            if (close != std::string::npos && close > i + 2) {
                flushPlain();
                insertInlineFormatted(buf, line.substr(i + 2, close - (i + 2)), "ai_bold", maxDocPages);
                i = close + 2;
                continue;
            }
        }
        // Inline `code/formula`
        if (line[i] == '`') {
            const size_t close = line.find('`', i + 1);
            if (close != std::string::npos && close > i + 1) {
                flushPlain();
                const std::string inner = line.substr(i + 1, close - (i + 1));
                if (looksLikeInlineMathSnippet(inner)) {
                    put(prettifyLatexMathForReading(inner), "ai_inline_math");
                } else {
                    put(inner, "ai_code");
                }
                i = close + 1;
                continue;
            }
        }
        // Inline \( ... \) LaTeX
        if (i + 1 < line.size() && line[i] == '\\' && line[i + 1] == '(') {
            const size_t close = line.find("\\)", i + 2);
            if (close != std::string::npos) {
                flushPlain();
                put(prettifyLatexMathForReading(line.substr(i + 2, close - (i + 2))), "ai_inline_math");
                i = close + 2;
                continue;
            }
        }
        // Inline $math$
        if (line[i] == '$' && (i + 1 >= line.size() || line[i + 1] != '$')) {
            const size_t close = line.find('$', i + 1);
            if (close != std::string::npos && close > i + 1 && close - i < 120) {
                flushPlain();
                put(prettifyLatexMathForReading(line.substr(i + 1, close - (i + 1))), "ai_inline_math");
                i = close + 1;
                continue;
            }
        }
        // Highlight [P.x] anchor tokens inline ONLY when page number is strictly within [1, maxDocPages]
        if (line[i] == '[' && i + 3 < line.size() && (line[i + 1] == 'P' || line[i + 1] == 'p')) {
            size_t p = i + 2;
            if (p < line.size() && line[p] == '.') ++p;
            size_t dStart = p;
            while (p < line.size() && isAsciiDigit(line[p])) ++p;
            if (p > dStart && p < line.size() && line[p] == ']') {
                size_t pVal = 0;
                try {
                    pVal = static_cast<size_t>(std::stoul(line.substr(dStart, p - dStart)));
                } catch (...) {
                    pVal = 0;
                }
                if (pVal >= 1 && (maxDocPages == 0 || pVal <= maxDocPages)) {
                    flushPlain();
                    put(line.substr(i, p - i + 1), "ai_page_ref");
                    i = p + 1;
                    continue;
                }
            }
        }
        plain.push_back(line[i++]);
    }
    flushPlain();
}

enum class TableColAlign {
    Left,
    Center,
    Right,
};

bool hasUnescapedPipeOutsideInlineSpans(std::string_view line) {
    bool inCode = false;
    bool inMath = false;
    for (size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (c == '\\' && i + 1 < line.size()) {
            ++i;
            continue;
        }
        if (c == '`' && !inMath) {
            inCode = !inCode;
            continue;
        }
        if (c == '$' && !inCode) {
            inMath = !inMath;
            continue;
        }
        if (c == '|' && !inCode && !inMath) {
            return true;
        }
    }
    return false;
}

std::string trimAsciiWs(std::string_view sv) {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r')) {
        sv.remove_suffix(1);
    }
    return std::string(sv);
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
        // Only strip trailing pipe when it is not escaped by an odd number of backslashes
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
    bool inMath = false;
    for (size_t i = 0; i < trimmed.size(); ++i) {
        const char c = trimmed[i];
        if (c == '\\' && i + 1 < trimmed.size()) {
            const char nxt = trimmed[i + 1];
            if (nxt == '|') {
                cur.push_back('|');
            } else {
                cur.push_back(c);
                cur.push_back(nxt);
            }
            ++i;
            continue;
        }
        if (c == '`' && !inMath) {
            inCode = !inCode;
            cur.push_back(c);
            continue;
        }
        if (c == '$' && !inCode) {
            inMath = !inMath;
            cur.push_back(c);
            continue;
        }
        if (c == '|' && !inCode && !inMath) {
            outCells.push_back(trimAsciiWs(cur));
            cur.clear();
            continue;
        }
        cur.push_back(c);
    }
    outCells.push_back(trimAsciiWs(cur));
    return !outCells.empty();
}

bool isMarkdownTableDelimiterRow(std::string_view line, std::vector<TableColAlign>* outAligns = nullptr) {
    if (outAligns) outAligns->clear();
    const std::string trimmed = trimAsciiWs(line);
    if (trimmed.empty()) return false;
    std::vector<std::string> cells;
    if (!splitMarkdownTableCells(trimmed, cells)) return false;
    const bool hasOuterPipes = (trimmed.front() == '|' && trimmed.back() == '|');
    if (cells.size() < 2 && !(hasOuterPipes && cells.size() == 1)) {
        return false;
    }
    for (const auto& cell: cells) {
        if (cell.empty()) return false;
        size_t s = 0;
        size_t e = cell.size();
        const bool leftColon = (cell[s] == ':');
        if (leftColon) ++s;
        const bool rightColon = (e > s && cell[e - 1] == ':');
        if (rightColon) --e;
        if (e <= s || (e - s) < 2) return false;
        for (size_t k = s; k < e; ++k) {
            if (cell[k] != '-') return false;
        }
        if (outAligns) {
            if (leftColon && rightColon) outAligns->push_back(TableColAlign::Center);
            else if (rightColon) outAligns->push_back(TableColAlign::Right);
            else outAligns->push_back(TableColAlign::Left);
        }
    }
    return true;
}

int utf8DisplayWidth(const std::string& s) {
    int width = 0;
    const char* p = s.c_str();
    const char* end = p + s.size();
    while (p < end) {
        const gunichar ch = g_utf8_get_char_validated(p, static_cast<gssize>(end - p));
        if (ch == static_cast<gunichar>(-1) || ch == static_cast<gunichar>(-2)) {
            ++p;
            continue;
        }
        if (g_unichar_iszerowidth(ch)) {
            width += 0;
        } else if (g_unichar_iswide(ch) || (ch >= 0x3000 && ch <= 0x303F) || (ch >= 0xFF00 && ch <= 0xFF60) ||
                   (ch >= 0x4E00 && ch <= 0x9FFF)) {
            width += 2;
        } else {
            width += 1;
        }
        p = g_utf8_next_char(p);
    }
    return width;
}

std::string stripInlineMarkdownForWidth(const std::string& cell) {
    std::string s = cell;
    replaceAllStr(s, "**", "");
    replaceAllStr(s, "`", "");
    replaceAllStr(s, "\\(", "");
    replaceAllStr(s, "\\)", "");
    replaceAllStr(s, "$", "");
    return prettifyLatexMathForReading(s);
}

void insertMarkdownTable(GtkTextBuffer* buf, const std::vector<std::string>& headers,
                         const std::vector<TableColAlign>& aligns,
                         const std::vector<std::vector<std::string>>& rows, size_t maxDocPages) {
    GtkTextIter end;
    const size_t nCols = headers.size();
    if (nCols == 0) return;

    std::vector<int> colMaxW(nCols, 0);
    for (size_t c = 0; c < nCols; ++c) {
        colMaxW[c] = std::max(colMaxW[c], utf8DisplayWidth(stripInlineMarkdownForWidth(headers[c])));
    }
    for (const auto& row: rows) {
        for (size_t c = 0; c < nCols && c < row.size(); ++c) {
            colMaxW[c] = std::max(colMaxW[c], utf8DisplayWidth(stripInlineMarkdownForWidth(row[c])));
        }
    }
    int totalVisualW = static_cast<int>(nCols > 1 ? (nCols - 1) * 3 : 0);
    for (int w: colMaxW) totalVisualW += w;

    const bool useCompactGrid = (nCols <= 4 && totalVisualW <= 44);
    if (useCompactGrid) {
        auto emitGridRow = [&](const std::vector<std::string>& cells, const char* rowTag) {
            for (size_t c = 0; c < nCols; ++c) {
                if (c > 0) {
                    gtk_text_buffer_get_end_iter(buf, &end);
                    gtk_text_buffer_insert_with_tags_by_name(buf, &end, " │ ", -1, rowTag, "ai_table_border", nullptr);
                }
                const std::string rawCell = (c < cells.size()) ? cells[c] : "";
                const int curW = utf8DisplayWidth(stripInlineMarkdownForWidth(rawCell));
                const int pad = std::max(0, colMaxW[c] - curW);
                const TableColAlign al = (c < aligns.size()) ? aligns[c] : TableColAlign::Left;
                const int leftPad =
                        (al == TableColAlign::Right) ? pad : ((al == TableColAlign::Center) ? (pad / 2) : 0);
                const int rightPad = pad - leftPad;
                if (leftPad > 0) {
                    const std::string sp(static_cast<size_t>(leftPad), ' ');
                    gtk_text_buffer_get_end_iter(buf, &end);
                    gtk_text_buffer_insert_with_tags_by_name(buf, &end, sp.c_str(), static_cast<gint>(sp.size()),
                                                             rowTag, nullptr);
                }
                insertInlineFormatted(buf, rawCell, rowTag, maxDocPages);
                if (rightPad > 0) {
                    const std::string sp(static_cast<size_t>(rightPad), ' ');
                    gtk_text_buffer_get_end_iter(buf, &end);
                    gtk_text_buffer_insert_with_tags_by_name(buf, &end, sp.c_str(), static_cast<gint>(sp.size()),
                                                             rowTag, nullptr);
                }
            }
        };
        emitGridRow(headers, "ai_table_header");
        for (size_t r = 0; r < rows.size(); ++r) {
            gtk_text_buffer_get_end_iter(buf, &end);
            gtk_text_buffer_insert(buf, &end, "\n", 1);
            emitGridRow(rows[r], (r % 2 == 0) ? "ai_table_row" : "ai_table_row_alt");
        }
        return;
    }

    // Wide or prose-heavy comparison table -> structured card per row (zero broken pipes or wrapped column soup)
    if (rows.empty()) {
        for (size_t c = 0; c < nCols; ++c) {
            if (c > 0) {
                gtk_text_buffer_get_end_iter(buf, &end);
                gtk_text_buffer_insert_with_tags_by_name(buf, &end, " │ ", -1, "ai_table_header", "ai_table_border",
                                                         nullptr);
            }
            insertInlineFormatted(buf, headers[c], "ai_table_header", maxDocPages);
        }
        return;
    }
    for (size_t r = 0; r < rows.size(); ++r) {
        if (r > 0) {
            gtk_text_buffer_get_end_iter(buf, &end);
            gtk_text_buffer_insert(buf, &end, "\n", 1);
        }
        const auto& row = rows[r];
        const std::string firstCell = (!row.empty()) ? row[0] : "";
        gtk_text_buffer_get_end_iter(buf, &end);
        gtk_text_buffer_insert_with_tags_by_name(buf, &end, "▸ ", -1, "ai_table_card_hdr", nullptr);
        if (!firstCell.empty()) {
            insertInlineFormatted(buf, firstCell, "ai_table_card_hdr", maxDocPages);
        } else {
            const std::string idxLbl = "#" + std::to_string(r + 1);
            gtk_text_buffer_get_end_iter(buf, &end);
            gtk_text_buffer_insert_with_tags_by_name(buf, &end, idxLbl.c_str(), static_cast<gint>(idxLbl.size()),
                                                     "ai_table_card_hdr", nullptr);
        }
        for (size_t c = 1; c < nCols; ++c) {
            const std::string val = (c < row.size()) ? row[c] : "";
            if (val.empty()) continue;
            gtk_text_buffer_get_end_iter(buf, &end);
            gtk_text_buffer_insert(buf, &end, "\n", 1);
            gtk_text_buffer_get_end_iter(buf, &end);
            gtk_text_buffer_insert_with_tags_by_name(buf, &end, "• ", -1, "ai_table_card_row", "ai_table_key", nullptr);
            insertInlineFormatted(buf, headers[c], "ai_table_card_row", maxDocPages);
            gtk_text_buffer_get_end_iter(buf, &end);
            gtk_text_buffer_insert_with_tags_by_name(buf, &end, "：", -1, "ai_table_card_row", "ai_table_key", nullptr);
            insertInlineFormatted(buf, val, "ai_table_card_row", maxDocPages);
        }
    }
}

std::string flattenMarkdownTablesForCanvas(const std::string& raw) {
    std::vector<std::string> lines;
    std::istringstream iss(raw);
    std::string ln;
    while (std::getline(iss, ln)) {
        if (!ln.empty() && ln.back() == '\r') ln.pop_back();
        lines.push_back(std::move(ln));
    }
    std::ostringstream oss;
    bool firstOut = true;
    auto emitLine = [&](const std::string& s) {
        if (!firstOut) oss << "\n";
        firstOut = false;
        oss << s;
    };
    for (size_t i = 0; i < lines.size();) {
        std::vector<std::string> headers;
        std::vector<TableColAlign> aligns;
        if (i + 1 < lines.size() && splitMarkdownTableCells(lines[i], headers) && headers.size() >= 2 &&
            isMarkdownTableDelimiterRow(lines[i + 1], &aligns) && aligns.size() == headers.size()) {
            i += 2;
            size_t emittedRows = 0;
            while (i < lines.size()) {
                std::vector<std::string> cells;
                if (!splitMarkdownTableCells(lines[i], cells) || cells.empty()) break;
                std::string rowOut = "▸ " + stripInlineMarkdownForWidth(cells[0]);
                for (size_t c = 1; c < headers.size() && c < cells.size(); ++c) {
                    if (cells[c].empty()) continue;
                    rowOut += "  |  " + stripInlineMarkdownForWidth(headers[c]) + "：" +
                              stripInlineMarkdownForWidth(cells[c]);
                }
                emitLine(rowOut);
                ++emittedRows;
                ++i;
            }
            if (emittedRows == 0) {
                std::string hdrOut;
                for (size_t c = 0; c < headers.size(); ++c) {
                    if (c > 0) hdrOut += "  |  ";
                    hdrOut += stripInlineMarkdownForWidth(headers[c]);
                }
                emitLine(hdrOut);
            }
            continue;
        }
        emitLine(lines[i]);
        ++i;
    }
    return oss.str();
}

void insertMarkdownBlock(GtkTextBuffer* buf, const std::string& text, size_t maxDocPages = 0) {
    GtkTextIter end;
    std::vector<std::string> lines;
    {
        std::istringstream iss(text);
        std::string ln;
        while (std::getline(iss, ln)) {
            if (!ln.empty() && ln.back() == '\r') {
                ln.pop_back();
            }
            lines.push_back(std::move(ln));
        }
    }
    bool inCode = false;
    bool inMath = false;
    bool firstLine = true;

    for (size_t idx = 0; idx < lines.size(); ++idx) {
        const std::string& line = lines[idx];
        if (!firstLine) {
            gtk_text_buffer_get_end_iter(buf, &end);
            gtk_text_buffer_insert(buf, &end, "\n", 1);
        }
        firstLine = false;

        if (line.rfind("```", 0) == 0) {
            inCode = !inCode;
            continue;
        }
        if (line == "$$" || line == "\\[" || line == "\\]") {
            inMath = !inMath;
            continue;
        }
        if (line.size() > 4 && line.rfind("$$", 0) == 0 && line.compare(line.size() - 2, 2, "$$") == 0) {
            insertInlineFormatted(buf, prettifyLatexMathForReading(line.substr(2, line.size() - 4)), "ai_math_block",
                                  maxDocPages);
            continue;
        }
        if (line.size() > 4 && line.rfind("\\[", 0) == 0 && line.compare(line.size() - 2, 2, "\\]") == 0) {
            insertInlineFormatted(buf, prettifyLatexMathForReading(line.substr(2, line.size() - 4)), "ai_math_block",
                                  maxDocPages);
            continue;
        }
        if (inCode) {
            gtk_text_buffer_get_end_iter(buf, &end);
            gtk_text_buffer_insert_with_tags_by_name(buf, &end, line.c_str(), static_cast<gint>(line.size()),
                                                     "ai_code_block", nullptr);
            continue;
        }
        if (inMath) {
            insertInlineFormatted(buf, prettifyLatexMathForReading(line), "ai_math_block", maxDocPages);
            continue;
        }

        // GFM Markdown table: header row + matching-width delimiter row (|---|---|) + body rows
        if (idx + 1 < lines.size()) {
            std::vector<std::string> headers;
            std::vector<TableColAlign> aligns;
            if (splitMarkdownTableCells(line, headers) && headers.size() >= 2 &&
                isMarkdownTableDelimiterRow(lines[idx + 1], &aligns) && aligns.size() == headers.size()) {
                std::vector<std::vector<std::string>> rows;
                size_t scan = idx + 2;
                while (scan < lines.size()) {
                    const std::string& rowLine = lines[scan];
                    if (trimAsciiWs(rowLine).empty() || !hasUnescapedPipeOutsideInlineSpans(rowLine)) {
                        break;
                    }
                    std::vector<std::string> cells;
                    if (!splitMarkdownTableCells(rowLine, cells)) {
                        break;
                    }
                    rows.push_back(std::move(cells));
                    ++scan;
                }
                insertMarkdownTable(buf, headers, aligns, rows, maxDocPages);
                idx = scan - 1;
                continue;
            }
        }

        // Horizontal rule --- or ***
        {
            std::string trimmed = line;
            while (!trimmed.empty() && trimmed.front() == ' ') trimmed.erase(trimmed.begin());
            while (!trimmed.empty() && trimmed.back() == ' ') trimmed.pop_back();
            if (trimmed == "---" || trimmed == "***" || trimmed == "___") {
                gtk_text_buffer_get_end_iter(buf, &end);
                gtk_text_buffer_insert_with_tags_by_name(buf, &end, "──────────────────", -1, "ai_rule", nullptr);
                continue;
            }
        }

        // Blockquote > ...
        if (line.rfind("> ", 0) == 0) {
            insertInlineFormatted(buf, line.substr(2), "ai_quote_block", maxDocPages);
            continue;
        }

        // Heading ### / ## / #
        if (line.rfind("### ", 0) == 0 || line.rfind("## ", 0) == 0 || line.rfind("# ", 0) == 0) {
            const size_t sp = line.find(' ');
            const std::string h = line.substr(sp + 1);
            insertInlineFormatted(buf, h, "ai_heading", maxDocPages);
            continue;
        }
        // Unordered bullet
        if (line.rfind("- ", 0) == 0 || line.rfind("* ", 0) == 0 || line.rfind("• ", 0) == 0) {
            const size_t off = (line.rfind("• ", 0) == 0) ? 4 : 2;
            gtk_text_buffer_get_end_iter(buf, &end);
            gtk_text_buffer_insert_with_tags_by_name(buf, &end, "• ", -1, "ai_bullet", nullptr);
            insertInlineFormatted(buf, line.substr(off), "ai_body", maxDocPages);
            continue;
        }
        if (line.find("\\frac") != std::string::npos || line.find("\\dfrac") != std::string::npos) {
            insertInlineFormatted(buf, prettifyLatexMathForReading(line), "ai_math_block", maxDocPages);
            continue;
        }
        insertInlineFormatted(buf, line, "ai_body", maxDocPages);
    }
}

std::string utf8SafeTailSnippet(const std::string& s, size_t maxBytes) {
    if (s.size() <= maxBytes) {
        return s;
    }
    size_t pos = s.size() - maxBytes;
    while (pos < s.size() && (static_cast<unsigned char>(s[pos]) & 0xC0U) == 0x80U) {
        ++pos;
    }
    return "…" + s.substr(pos);
}

std::string utf8SafeTruncatePrefix(const std::string& s, size_t maxBytes) {
    if (s.size() <= maxBytes) {
        return s;
    }
    size_t pos = maxBytes;
    while (pos > 0 && (static_cast<unsigned char>(s[pos]) & 0xC0U) == 0x80U) {
        --pos;
    }
    return s.substr(0, pos) + "…";
}

// Scans only the uncommitted suffix using string_view (since `prevCommit` is guaranteed outside code/math/table blocks).
size_t findSafeMarkdownCommitOffset(const std::string& draft, size_t prevCommit) {
    size_t safeCommit = std::min(prevCommit, draft.size());
    bool inCode = false;
    bool inMath = false;
    bool inPotentialTable = false;
    size_t lineStart = safeCommit;
    const std::string_view sv(draft);
    while (lineStart < sv.size()) {
        const size_t nl = sv.find('\n', lineStart);
        if (nl == std::string_view::npos) {
            break;
        }
        std::string_view line = sv.substr(lineStart, nl - lineStart);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        if (line.size() >= 3 && line.substr(0, 3) == "```") {
            inCode = !inCode;
            inPotentialTable = false;
        } else if (!inCode && (line == "$$" || line == "\\[" || line == "\\]")) {
            inMath = !inMath;
            inPotentialTable = false;
        } else if (!inCode && !inMath) {
            const bool isPipeRow = !trimAsciiWs(line).empty() && hasUnescapedPipeOutsideInlineSpans(line);
            if (isPipeRow) {
                inPotentialTable = true;
            } else {
                inPotentialTable = false;
            }
        }
        const size_t nextStart = nl + 1;
        if (!inCode && !inMath && !inPotentialTable) {
            safeCommit = nextStart;
        }
        lineStart = nextStart;
    }
    return safeCommit;
}

std::vector<size_t> extractPageAnchors(const std::string& text) {
    std::vector<size_t> out;
    std::set<size_t> seen;
    static const std::regex reP(R"(\[\s*[Pp]\.?\s*(\d{1,4})\s*\]|第\s*(\d{1,4})\s*页)");
    auto it = std::sregex_iterator(text.begin(), text.end(), reP);
    auto end = std::sregex_iterator();
    for (; it != end && out.size() < 6; ++it) {
        std::string numStr = (*it)[1].matched ? (*it)[1].str() : (*it)[2].str();
        try {
            const size_t p = static_cast<size_t>(std::stoul(numStr));
            if (p >= 1 && seen.insert(p).second) {
                out.push_back(p);
            }
        } catch (...) {
        }
    }
    return out;
}

}  // namespace

AcademicTranslatePopover::AcademicTranslatePopover(MainWindow* mainWindow, GtkOverlay* overlay, Control* control):
        mainWindow(mainWindow), overlay(overlay), control(control) {
    buildUi();
}

void AcademicTranslatePopover::prepareForShutdown() {
    if (!this->aliveToken || !*this->aliveToken) {
        return;
    }
    archiveOrSyncCurrentAiThread();
    *this->aliveToken = false;
    this->syncingUi = true;
    this->aiSpeedPresetBox = nullptr;
    this->aiProviderCombo = nullptr;
    this->aiBaseRowLabel = nullptr;
    this->aiCliLoginBtn = nullptr;
    this->aiInkToggleBtn = nullptr;
    if (this->inkPromptPad) {
        this->inkPromptPad->clear();
    }
    stopCardRevealAnim();
    if (this->tabSegTickId != 0) {
        if (this->modeSegBox && GTK_IS_WIDGET(this->modeSegBox) && !gtk_widget_in_destruction(this->modeSegBox)) {
            gtk_widget_remove_tick_callback(this->modeSegBox, this->tabSegTickId);
        }
        this->tabSegTickId = 0;
    }
    if (this->overlay && G_IS_OBJECT(this->overlay)) {
        g_signal_handlers_disconnect_by_data(this->overlay, this);
    }
    this->overlayPosHandlerId = 0;
    this->overlay = nullptr;
    cancelAiStreamFormatTimer();
    if (this->lookupDebounceId != 0) {
        g_source_remove(this->lookupDebounceId);
        this->lookupDebounceId = 0;
    }
    this->engine.cancel();
    this->ocrEngine.cancel();
    AcademicTranslate::AcpCliClient::instance().shutdown();
    AcademicTranslate::DocumentContextExtractor::instance().waitForPendingTasks();
    disconnectScrollListeners();
    this->inkPromptPad.reset();
    auto disconnectBuf = [this](GtkTextBuffer* buf) {
        if (buf && G_IS_OBJECT(buf)) {
            g_signal_handlers_disconnect_by_data(buf, this);
        }
    };
    disconnectBuf(this->resultBuffer);
    disconnectBuf(this->ocrResultBuffer);
    disconnectBuf(this->aiTranscriptBuffer);
    disconnectBuf(this->aiPromptBuffer);
    auto disconnectRecursive = [](GtkWidget* w, gpointer target, auto& selfFn) -> void {
        if (!w || !GTK_IS_WIDGET(w)) {
            return;
        }
        g_signal_handlers_disconnect_by_data(w, target);
        if (GTK_IS_CONTAINER(w)) {
            GList* children = gtk_container_get_children(GTK_CONTAINER(w));
            for (GList* it = children; it != nullptr; it = it->next) {
                selfFn(GTK_WIDGET(it->data), target, selfFn);
            }
            g_list_free(children);
        }
    };
    if (GtkWidget* cardWidget = std::exchange(this->card, nullptr); cardWidget && GTK_IS_WIDGET(cardWidget)) {
        disconnectRecursive(cardWidget, this, disconnectRecursive);
        if (!gtk_widget_in_destruction(cardWidget)) {
            gtk_widget_destroy(cardWidget);
        }
    }
    this->modeSegBox = nullptr;
    this->tabSegTickId = 0;
}

AcademicTranslatePopover::~AcademicTranslatePopover() {
    prepareForShutdown();
    if (this->aiThumbPixbuf) {
        g_object_unref(this->aiThumbPixbuf);
        this->aiThumbPixbuf = nullptr;
    }
}

bool AcademicTranslatePopover::isReduceMotionEnabled() const {
    return this->control && this->control->getSettings() && this->control->getSettings()->isReduceMotionEnabled();
}

size_t AcademicTranslatePopover::getCurrentDocPageCount() const {
    if (!this->control || !this->control->getDocument()) {
        return 0;
    }
    this->control->getDocument()->lock_shared();
    const size_t n = this->control->getDocument()->getPageCount();
    this->control->getDocument()->unlock_shared();
    return n;
}

void AcademicTranslatePopover::stopCardRevealAnim() {
    if (this->cardAnimTickId != 0) {
        if (this->card && GTK_IS_WIDGET(this->card) && !gtk_widget_in_destruction(this->card)) {
            gtk_widget_remove_tick_callback(this->card, this->cardAnimTickId);
        }
        this->cardAnimTickId = 0;
    }
}

void AcademicTranslatePopover::animateFloatingCardShow() {
    if (!this->card || this->pinnedRight) {
        return;
    }
    this->cardAnimShowing = true;
    gtk_widget_show(this->card);
    if (isReduceMotionEnabled() || !gtk_widget_get_realized(this->card)) {
        stopCardRevealAnim();
        this->cardRevealProgress = 1.0;
        this->cardRevealOpacity = 1.0;
        gtk_widget_set_opacity(this->card, 1.0);
        updateOverlayPlacement();
        return;
    }
    stopCardRevealAnim();
    this->cardRevealProgress = 0.0;
    this->cardRevealOpacity = 0.0;
    this->cardAnimFromProgress = 0.0;
    this->cardAnimFromOpacity = 0.0;
    this->cardLastOffsetPx = 0;
    gtk_widget_set_opacity(this->card, 0.0);
    this->cardAnimStartUs = g_get_monotonic_time();
    this->cardAnimTickId = gtk_widget_add_tick_callback(
            this->card,
            +[](GtkWidget* w, GdkFrameClock* clk, gpointer sp) -> gboolean {
                auto* self = static_cast<AcademicTranslatePopover*>(sp);
                if (self->pinnedRight) {
                    self->cardRevealProgress = 1.0;
                    self->cardRevealOpacity = 1.0;
                    self->cardAnimTickId = 0;
                    gtk_widget_set_opacity(w, 1.0);
                    return G_SOURCE_REMOVE;
                }
                const double ms =
                        static_cast<double>(StudioSpring::frameTimeUs(clk) - self->cardAnimStartUs) / 1000.0;
                const double sec = std::max(0.0, ms / 1000.0);
                self->cardRevealProgress = StudioSpring::sample(sec, StudioSpring::Float);
                self->cardRevealOpacity = std::clamp(ms / 120.0, 0.0, 1.0);
                gtk_widget_set_opacity(w, self->cardRevealOpacity);
                GtkWidget* wref = self->mainWindow ? self->mainWindow->getWindow() : nullptr;
                const int dir = (self->lockedPlacementSide >= 0) ? -1 : 1;
                const int offPx = dir * static_cast<int>(
                                                std::lround((1.0 - self->cardRevealProgress) *
                                                            StudioDpi::dp(7.5, wref)));
                if (offPx != self->cardLastOffsetPx) {
                    self->cardLastOffsetPx = offPx;
                    self->updateOverlayPlacement();
                }
                if (ms >= 260.0) {
                    self->cardRevealProgress = 1.0;
                    self->cardRevealOpacity = 1.0;
                    self->cardLastOffsetPx = 0;
                    gtk_widget_set_opacity(w, 1.0);
                    self->updateOverlayPlacement();
                    self->cardAnimTickId = 0;
                    return G_SOURCE_REMOVE;
                }
                return G_SOURCE_CONTINUE;
            },
            this, nullptr);
    updateOverlayPlacement();
}

void AcademicTranslatePopover::animateFloatingCardHide() {
    if (!this->card || this->pinnedRight) {
        if (this->card) gtk_widget_hide(this->card);
        return;
    }
    this->cardAnimShowing = false;
    if (isReduceMotionEnabled() || !gtk_widget_get_mapped(this->card)) {
        stopCardRevealAnim();
        this->cardRevealProgress = 0.0;
        this->cardRevealOpacity = 0.0;
        gtk_widget_set_opacity(this->card, 0.0);
        gtk_widget_hide(this->card);
        return;
    }
    stopCardRevealAnim();
    this->cardAnimFromProgress = this->cardRevealProgress;
    this->cardAnimFromOpacity = std::clamp(this->cardRevealOpacity, 0.0, 1.0);
    this->cardAnimStartUs = g_get_monotonic_time();
    this->cardAnimTickId = gtk_widget_add_tick_callback(
            this->card,
            +[](GtkWidget* w, GdkFrameClock* clk, gpointer sp) -> gboolean {
                auto* self = static_cast<AcademicTranslatePopover*>(sp);
                if (self->pinnedRight) {
                    self->cardRevealProgress = 1.0;
                    self->cardRevealOpacity = 1.0;
                    self->cardAnimTickId = 0;
                    gtk_widget_set_opacity(w, 1.0);
                    return G_SOURCE_REMOVE;
                }
                const double ms =
                        static_cast<double>(StudioSpring::frameTimeUs(clk) - self->cardAnimStartUs) / 1000.0;
                const double rawT = std::clamp(ms / 100.0, 0.0, 1.0);
                const double inv = 1.0 - rawT;
                const double ease = 1.0 - inv * inv * inv;
                self->cardRevealProgress = self->cardAnimFromProgress * (1.0 - ease);
                self->cardRevealOpacity = std::clamp(self->cardAnimFromOpacity * (1.0 - ease), 0.0, 1.0);
                gtk_widget_set_opacity(w, self->cardRevealOpacity);
                self->updateOverlayPlacement();
                if (rawT >= 1.0) {
                    self->cardRevealProgress = 0.0;
                    self->cardRevealOpacity = 0.0;
                    self->cardAnimTickId = 0;
                    gtk_widget_hide(w);
                    return G_SOURCE_REMOVE;
                }
                return G_SOURCE_CONTINUE;
            },
            this, nullptr);
}

void AcademicTranslatePopover::populateRichTextBuffer(GtkTextBuffer* buffer, const std::string& text, bool dark,
                                                      size_t maxDocPages) {
    if (!buffer) return;
    GtkTextTagTable* tt = gtk_text_buffer_get_tag_table(buffer);
    auto getOrCreate = [&](const char* name) -> GtkTextTag* {
        if (GtkTextTag* existing = gtk_text_tag_table_lookup(tt, name)) {
            return existing;
        }
        return gtk_text_buffer_create_tag(buffer, name, nullptr);
    };
    g_object_set(getOrCreate("ai_body"), "foreground", dark ? "#E2E8F0" : "#1E293B", "pixels-below-lines", 6,
                 "wrap-mode", GTK_WRAP_WORD_CHAR, nullptr);
    g_object_set(getOrCreate("ai_bold"), "weight", PANGO_WEIGHT_BOLD, nullptr);
    g_object_set(getOrCreate("ai_bullet"), "weight", PANGO_WEIGHT_BOLD, "foreground",
                 dark ? "#7AA7FF" : "#295FCF", nullptr);
    g_object_set(getOrCreate("ai_heading"), "weight", PANGO_WEIGHT_BOLD, "scale", 1.1, "pixels-above-lines", 8,
                 "pixels-below-lines", 4, "foreground", dark ? "#F8FAFC" : "#0F172A", nullptr);
    g_object_set(getOrCreate("ai_code"), "family", "Consolas", "scale", 0.94, "background",
                 dark ? "#2C3546" : "#EDF2FA", "foreground", dark ? "#BFD7FF" : "#1E40AF", nullptr);
    g_object_set(getOrCreate("ai_inline_math"), "scale", 1.03, "background", dark ? "#263044" : "#F0F5FC",
                 "foreground", dark ? "#DBEAFE" : "#1E3A8A", nullptr);
    g_object_set(getOrCreate("ai_math_sym"), "family", "Cambria Math", nullptr);
    g_object_set(getOrCreate("ai_math_block"), "scale", 1.05, "paragraph-background", dark ? "#232D3F" : "#F1F6FE",
                 "foreground", dark ? "#E0ECFF" : "#1A367A", "left-margin", 10, "right-margin", 10,
                 "pixels-above-lines", 6, "pixels-below-lines", 6, nullptr);
    g_object_set(getOrCreate("ai_quote_block"), "paragraph-background", dark ? "#232B3A" : "#F5F7FB", "foreground",
                 dark ? "#CBD5E1" : "#334155", "left-margin", 10, "right-margin", 8, nullptr);
    g_object_set(getOrCreate("ai_rule"), "scale", 0.85, "foreground", dark ? "#3B475C" : "#CFD8E6", nullptr);
    g_object_set(getOrCreate("ai_code_block"), "family", "Consolas", "scale", 0.92, "paragraph-background",
                 dark ? "#262E3D" : "#F1F5FB", "foreground", dark ? "#DBEAFE" : "#1E3A8A", "left-margin", 8,
                 "right-margin", 8, nullptr);
    g_object_set(getOrCreate("ai_page_ref"), "weight", PANGO_WEIGHT_BOLD, "scale", 0.90, "background",
                 dark ? "#263859" : "#E8F0FE", "foreground", dark ? "#93C5FD" : "#1956C3", nullptr);
    g_object_set(getOrCreate("ai_table_header"), "family", "Consolas, Microsoft YaHei UI", "weight", PANGO_WEIGHT_BOLD,
                 "scale", 0.94, "paragraph-background", dark ? "#263349" : "#E6EEF9", "foreground",
                 dark ? "#F1F5F9" : "#0F172A", "left-margin", 10, "right-margin", 10, "pixels-above-lines", 5,
                 "pixels-below-lines", 5, nullptr);
    g_object_set(getOrCreate("ai_table_row"), "family", "Consolas, Microsoft YaHei UI", "scale", 0.94,
                 "paragraph-background", dark ? "#1E2736" : "#F5F8FD", "foreground", dark ? "#E2E8F0" : "#1E293B",
                 "left-margin", 10, "right-margin", 10, "pixels-above-lines", 4, "pixels-below-lines", 4, nullptr);
    g_object_set(getOrCreate("ai_table_row_alt"), "family", "Consolas, Microsoft YaHei UI", "scale", 0.94,
                 "paragraph-background", dark ? "#232E40" : "#ECF2FB", "foreground", dark ? "#E2E8F0" : "#1E293B",
                 "left-margin", 10, "right-margin", 10, "pixels-above-lines", 4, "pixels-below-lines", 4, nullptr);
    g_object_set(getOrCreate("ai_table_border"), "foreground", dark ? "#4B5E7B" : "#94A3B8", nullptr);
    g_object_set(getOrCreate("ai_table_card_hdr"), "weight", PANGO_WEIGHT_BOLD, "scale", 0.98, "paragraph-background",
                 dark ? "#253247" : "#E8EFFA", "foreground", dark ? "#93C5FD" : "#1E40AF", "left-margin", 10,
                 "right-margin", 10, "pixels-above-lines", 6, "pixels-below-lines", 3, nullptr);
    g_object_set(getOrCreate("ai_table_card_row"), "scale", 0.96, "paragraph-background", dark ? "#1E2736" : "#F4F7FC",
                 "foreground", dark ? "#E2E8F0" : "#1E293B", "left-margin", 16, "right-margin", 10,
                 "pixels-above-lines", 3, "pixels-below-lines", 3, "wrap-mode", GTK_WRAP_WORD_CHAR, nullptr);
    g_object_set(getOrCreate("ai_table_key"), "weight", PANGO_WEIGHT_BOLD, "foreground",
                 dark ? "#94A3B8" : "#475569", nullptr);
    gtk_text_buffer_set_text(buffer, "", 0);
    insertMarkdownBlock(buffer, text, maxDocPages);
}

void AcademicTranslatePopover::setOnNoteSaved(std::function<void()> cb) { this->onNoteSaved = std::move(cb); }

void AcademicTranslatePopover::ensureAiTextTags(GtkTextBuffer* buffer) {
    if (!buffer) return;
    bool dark = this->mainWindow && this->mainWindow->isDarkTheme();
    if (!dark && this->card) {
        GtkWidget* top = gtk_widget_get_toplevel(this->card);
        if (top && gtk_style_context_has_class(gtk_widget_get_style_context(top), "darkMode")) {
            dark = true;
        }
    }
    GtkWidget* wref = this->mainWindow ? this->mainWindow->getWindow() : nullptr;
    GtkTextTagTable* tt = gtk_text_buffer_get_tag_table(buffer);

    GtkTextTag* bodyTag = gtk_text_tag_table_lookup(tt, "ai_body");
    const bool created = (bodyTag == nullptr);
    const int lastState = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(buffer), "ai-tag-dark"));
    const int curState = (dark ? 2 : 1) + (this->aiFontScaleTier * 10);
    if (!created && lastState == curState) {
        return;
    }
    g_object_set_data(G_OBJECT(buffer), "ai-tag-dark", GINT_TO_POINTER(curState));
    const double fs = (this->aiFontScaleTier == 2) ? 1.24 : ((this->aiFontScaleTier == 1) ? 1.12 : 1.0);

    auto getOrCreate = [&](const char* name) -> GtkTextTag* {
        if (GtkTextTag* existing = gtk_text_tag_table_lookup(tt, name)) {
            return existing;
        }
        return gtk_text_buffer_create_tag(buffer, name, nullptr);
    };

    g_object_set(getOrCreate("ai_body"),
                 "scale", fs,
                 "pixels-below-lines", StudioDpi::dp(8, wref),
                 "pixels-inside-wrap", StudioDpi::dp(4, wref),
                 "foreground", dark ? "#E2E8F0" : "#1E293B",
                 "wrap-mode", GTK_WRAP_WORD_CHAR, nullptr);
    g_object_set(getOrCreate("ai_bold"),
                 "weight", PANGO_WEIGHT_BOLD, nullptr);
    g_object_set(getOrCreate("ai_bullet"),
                 "scale", fs,
                 "weight", PANGO_WEIGHT_BOLD,
                 "foreground", dark ? "#7AA7FF" : "#295FCF", nullptr);
    g_object_set(getOrCreate("ai_heading"),
                 "weight", PANGO_WEIGHT_BOLD,
                 "scale", 1.13 * fs,
                 "pixels-above-lines", StudioDpi::dp(13, wref),
                 "pixels-below-lines", StudioDpi::dp(6, wref),
                 "foreground", dark ? "#F8FAFC" : "#0F172A", nullptr);
    g_object_set(getOrCreate("ai_code"),
                 "family", "Consolas",
                 "scale", 0.94 * fs,
                 "background", dark ? "#2C3546" : "#EDF2FA",
                 "foreground", dark ? "#BFD7FF" : "#1E40AF", nullptr);
    g_object_set(getOrCreate("ai_inline_math"),
                 "scale", 1.04 * fs,
                 "background", dark ? "#263044" : "#F0F5FC",
                 "foreground", dark ? "#DBEAFE" : "#1E3A8A", nullptr);
    g_object_set(getOrCreate("ai_math_sym"),
                 "family", "Cambria Math", nullptr);
    g_object_set(getOrCreate("ai_math_block"),
                 "scale", 1.08 * fs,
                 "paragraph-background", dark ? "#232D3F" : "#F1F6FE",
                 "foreground", dark ? "#E0ECFF" : "#1A367A",
                 "left-margin", StudioDpi::dp(14, wref),
                 "right-margin", StudioDpi::dp(14, wref),
                 "pixels-above-lines", StudioDpi::dp(8, wref),
                 "pixels-below-lines", StudioDpi::dp(8, wref),
                 "pixels-inside-wrap", StudioDpi::dp(4, wref), nullptr);
    g_object_set(getOrCreate("ai_quote_block"),
                 "scale", 0.97 * fs,
                 "paragraph-background", dark ? "#232B3A" : "#F5F7FB",
                 "foreground", dark ? "#CBD5E1" : "#334155",
                 "left-margin", StudioDpi::dp(12, wref),
                 "right-margin", StudioDpi::dp(10, wref),
                 "pixels-above-lines", StudioDpi::dp(4, wref),
                 "pixels-below-lines", StudioDpi::dp(5, wref), nullptr);
    g_object_set(getOrCreate("ai_rule"),
                 "scale", 0.85,
                 "foreground", dark ? "#3B475C" : "#CFD8E6",
                 "pixels-above-lines", StudioDpi::dp(3, wref),
                 "pixels-below-lines", StudioDpi::dp(3, wref), nullptr);
    g_object_set(getOrCreate("ai_code_block"),
                 "family", "Consolas",
                 "scale", 0.93 * fs,
                 "paragraph-background", dark ? "#262E3D" : "#F1F5FB",
                 "foreground", dark ? "#DBEAFE" : "#1E3A8A",
                 "left-margin", StudioDpi::dp(10, wref),
                 "right-margin", StudioDpi::dp(10, wref),
                 "pixels-above-lines", StudioDpi::dp(4, wref),
                 "pixels-below-lines", StudioDpi::dp(4, wref), nullptr);
    g_object_set(getOrCreate("ai_page_ref"),
                 "weight", PANGO_WEIGHT_BOLD,
                 "scale", 0.90 * fs,
                 "background", dark ? "#263859" : "#E8F0FE",
                 "foreground", dark ? "#93C5FD" : "#1956C3", nullptr);
    g_object_set(getOrCreate("ai_user_badge"),
                 "weight", PANGO_WEIGHT_BOLD,
                 "scale", 0.90 * fs,
                 "foreground", dark ? "#93C5FD" : "#1D4ED8",
                 "pixels-above-lines", StudioDpi::dp(8, wref),
                 "pixels-below-lines", StudioDpi::dp(3, wref), nullptr);
    g_object_set(getOrCreate("ai_user_text"),
                 "scale", fs,
                 "paragraph-background", dark ? "#252F42" : "#EEF4FD",
                 "foreground", dark ? "#E2E8F0" : "#1E293B",
                 "left-margin", StudioDpi::dp(10, wref),
                 "right-margin", StudioDpi::dp(10, wref),
                 "pixels-above-lines", StudioDpi::dp(5, wref),
                 "pixels-below-lines", StudioDpi::dp(6, wref), nullptr);
    g_object_set(getOrCreate("ai_assistant_badge"),
                 "weight", PANGO_WEIGHT_BOLD,
                 "scale", 0.88 * fs,
                 "foreground", dark ? "#94A3B8" : "#64748B",
                 "pixels-above-lines", StudioDpi::dp(9, wref),
                 "pixels-below-lines", StudioDpi::dp(4, wref), nullptr);
    g_object_set(getOrCreate("ai_reasoning_live"),
                 "scale", 0.91 * fs,
                 "foreground", dark ? "#94A3B8" : "#64748B",
                 "paragraph-background", dark ? "#1E2634" : "#F4F7FB",
                 "left-margin", StudioDpi::dp(10, wref),
                 "right-margin", StudioDpi::dp(10, wref),
                 "pixels-above-lines", StudioDpi::dp(3, wref),
                 "pixels-below-lines", StudioDpi::dp(4, wref),
                 "pixels-inside-wrap", StudioDpi::dp(2, wref), nullptr);
    g_object_set(getOrCreate("ai_table_header"),
                 "family", "Consolas, Microsoft YaHei UI",
                 "weight", PANGO_WEIGHT_BOLD,
                 "scale", 0.94 * fs,
                 "paragraph-background", dark ? "#263349" : "#E6EEF9",
                 "foreground", dark ? "#F1F5F9" : "#0F172A",
                 "left-margin", StudioDpi::dp(10, wref),
                 "right-margin", StudioDpi::dp(10, wref),
                 "pixels-above-lines", StudioDpi::dp(5, wref),
                 "pixels-below-lines", StudioDpi::dp(5, wref), nullptr);
    g_object_set(getOrCreate("ai_table_row"),
                 "family", "Consolas, Microsoft YaHei UI",
                 "scale", 0.94 * fs,
                 "paragraph-background", dark ? "#1E2736" : "#F5F8FD",
                 "foreground", dark ? "#E2E8F0" : "#1E293B",
                 "left-margin", StudioDpi::dp(10, wref),
                 "right-margin", StudioDpi::dp(10, wref),
                 "pixels-above-lines", StudioDpi::dp(4, wref),
                 "pixels-below-lines", StudioDpi::dp(4, wref), nullptr);
    g_object_set(getOrCreate("ai_table_row_alt"),
                 "family", "Consolas, Microsoft YaHei UI",
                 "scale", 0.94 * fs,
                 "paragraph-background", dark ? "#232E40" : "#ECF2FB",
                 "foreground", dark ? "#E2E8F0" : "#1E293B",
                 "left-margin", StudioDpi::dp(10, wref),
                 "right-margin", StudioDpi::dp(10, wref),
                 "pixels-above-lines", StudioDpi::dp(4, wref),
                 "pixels-below-lines", StudioDpi::dp(4, wref), nullptr);
    g_object_set(getOrCreate("ai_table_border"),
                 "foreground", dark ? "#4B5E7B" : "#94A3B8", nullptr);
    g_object_set(getOrCreate("ai_table_card_hdr"),
                 "weight", PANGO_WEIGHT_BOLD,
                 "scale", 0.98 * fs,
                 "paragraph-background", dark ? "#253247" : "#E8EFFA",
                 "foreground", dark ? "#93C5FD" : "#1E40AF",
                 "left-margin", StudioDpi::dp(10, wref),
                 "right-margin", StudioDpi::dp(10, wref),
                 "pixels-above-lines", StudioDpi::dp(6, wref),
                 "pixels-below-lines", StudioDpi::dp(3, wref), nullptr);
    g_object_set(getOrCreate("ai_table_card_row"),
                 "scale", 0.96 * fs,
                 "paragraph-background", dark ? "#1E2736" : "#F4F7FC",
                 "foreground", dark ? "#E2E8F0" : "#1E293B",
                 "left-margin", StudioDpi::dp(16, wref),
                 "right-margin", StudioDpi::dp(10, wref),
                 "pixels-above-lines", StudioDpi::dp(3, wref),
                 "pixels-below-lines", StudioDpi::dp(3, wref),
                 "wrap-mode", GTK_WRAP_WORD_CHAR, nullptr);
    g_object_set(getOrCreate("ai_table_key"),
                 "weight", PANGO_WEIGHT_BOLD,
                 "foreground", dark ? "#94A3B8" : "#475569", nullptr);
}

void AcademicTranslatePopover::refreshThemeColors() {
    ensureAiTextTags(this->aiTranscriptBuffer);
    ensureAiTextTags(this->dockedAiBuffer);
    if (this->inkPromptPad) {
        const bool dark = this->mainWindow && this->mainWindow->isDarkTheme();
        this->inkPromptPad->setDarkMode(dark);
    }
    if (this->aiTranscriptView) gtk_widget_queue_draw(this->aiTranscriptView);
    if (this->dockedAiView) gtk_widget_queue_draw(this->dockedAiView);
    if (this->aiVisionThumbArea) gtk_widget_queue_draw(this->aiVisionThumbArea);
    if (this->dockedAiVisionThumbArea) gtk_widget_queue_draw(this->dockedAiVisionThumbArea);
    if (this->btnPin) gtk_widget_queue_draw(this->btnPin);
    if (this->btnAiHistory) gtk_widget_queue_draw(this->btnAiHistory);
}

gboolean AcademicTranslatePopover::onCardDraw(GtkWidget* widget, cairo_t* cr, gpointer userData) {
    auto* self = static_cast<AcademicTranslatePopover*>(userData);
    if (!self || self->pinnedRight) {
        return FALSE;  // Docked right drawer uses flat CSS surface & hairline border
    }
    const double w = gtk_widget_get_allocated_width(widget);
    const double h = gtk_widget_get_allocated_height(widget);
    if (w <= 16.0 || h <= 16.0) {
        return FALSE;
    }
    const bool dark = self->mainWindow && self->mainWindow->isDarkTheme();
    const double uiS = StudioDpi::getUiDpiScale(widget);
    const double pad = std::round(6.0 * uiS);
    const double rx = pad;
    const double ry = pad - uiS;
    const double rw = w - pad * 2.0;
    const double rh = h - pad * 2.0;
    const double radius = 14.0 * uiS;

    // Multi-step soft drop shadow rendered strictly inside allocation (zero Win32 GtkOverlay box artifacts)
    cairo_save(cr);
    for (int i = 4; i >= 1; --i) {
        const double sp = static_cast<double>(i) * 1.15;
        drawRoundedRectPath(cr, rx - sp * 0.6, ry + 1.0 + sp * 0.6, rw + sp * 1.2, rh + sp * 0.7,
                            radius + sp * 0.5);
        const double alpha = dark ? (0.14 / i) : (0.042 / i);
        cairo_set_source_rgba(cr, dark ? 0.0 : 0.059, dark ? 0.0 : 0.090, dark ? 0.0 : 0.165, alpha);
        cairo_fill(cr);
    }
    drawRoundedRectPath(cr, rx, ry, rw, rh, radius);
    if (dark) {
        cairo_set_source_rgb(cr, 0x1E / 255.0, 0x24 / 255.0, 0x2E / 255.0);
    } else {
        cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
    }
    cairo_fill_preserve(cr);
    if (dark) {
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.13);
    } else {
        cairo_set_source_rgb(cr, 0xD5 / 255.0, 0xDF / 255.0, 0xEC / 255.0);
    }
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);
    cairo_restore(cr);
    return FALSE;
}

void AcademicTranslatePopover::setAiFontScaleTierForTest(int tier) {
    this->aiFontScaleTier = std::clamp(tier, 0, 2);
    ensureAiTextTags(this->aiTranscriptBuffer);
    ensureAiTextTags(this->dockedAiBuffer);
    renderAndPreserveTranscriptScroll(this->aiTranscriptScroll, this->aiTranscriptView, this->aiTranscriptBuffer,
                                      this->aiStreaming);
    if (this->btnFontScale) {
        static const char* kTips[3] = {"字号：标准（点击切换大字）", "字号：大字（点击切换特大）", "字号：特大（点击恢复标准）"};
        static const char* kLbls[3] = {"Aa", "Aa+", "Aa++"};
        gtk_button_set_label(GTK_BUTTON(this->btnFontScale), kLbls[this->aiFontScaleTier]);
        gtk_widget_set_tooltip_text(this->btnFontScale, kTips[this->aiFontScaleTier]);
    }
}

void AcademicTranslatePopover::cycleAiFontScale() {
    setAiFontScaleTierForTest((this->aiFontScaleTier + 1) % 3);
}

void AcademicTranslatePopover::buildUi() {
    GtkWidget* refWin = this->mainWindow ? this->mainWindow->getWindow() : nullptr;

    this->card = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(6, refWin));
    g_signal_connect(this->card, "destroy",
                     G_CALLBACK(+[](GtkWidget*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         self->card = nullptr;
                         self->cardAnimTickId = 0;
                     }),
                     this);
    gtk_widget_set_name(this->card, "academicTranslateCard");
    gtk_widget_set_app_paintable(this->card, TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->card), "translate-popover-card");
    g_signal_connect(this->card, "draw", G_CALLBACK(AcademicTranslatePopover::onCardDraw), this);

    // 1. Minimal single-row header (draggable) with [译 速查 | ✦ AI 助手] segmented switcher
    GtkWidget* dragHandle = gtk_event_box_new();
    gtk_event_box_set_visible_window(GTK_EVENT_BOX(dragHandle), FALSE);
    gtk_widget_add_events(dragHandle, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK);
    g_signal_connect(dragHandle, "button-press-event", G_CALLBACK(onDragPress), this);
    g_signal_connect(dragHandle, "motion-notify-event", G_CALLBACK(onDragMotion), this);
    g_signal_connect(dragHandle, "button-release-event", G_CALLBACK(onDragRelease), this);

    GtkWidget* header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(5, refWin));
    this->headerRow = header;

    this->modeSegBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    g_signal_connect(this->modeSegBox, "destroy",
                     G_CALLBACK(+[](GtkWidget*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         self->modeSegBox = nullptr;
                         self->tabSegTickId = 0;
                     }),
                     this);
    gtk_widget_set_app_paintable(this->modeSegBox, TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->modeSegBox), "panel-mode-seg");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->modeSegBox), "spring-pill-ready");
    auto onTabSegDraw = +[](GtkWidget* box, cairo_t* cr, gpointer sp) -> gboolean {
        auto* self = static_cast<AcademicTranslatePopover*>(sp);
        if (!self || !box) return FALSE;
        GtkWidget* activeBtn =
                (self->panelMode == PanelMode::AiAssistant) ? self->btnTabAi : self->btnTabTranslate;
        if (!activeBtn || !gtk_widget_get_visible(activeBtn)) return FALSE;
        GtkAllocation alloc{};
        gtk_widget_get_allocation(activeBtn, &alloc);
        int tx = 0, ty = 0;
        if (alloc.width <= 4 || alloc.height <= 4 ||
            !gtk_widget_translate_coordinates(activeBtn, box, 0, 0, &tx, &ty)) {
            return FALSE;
        }
        const double ncx = tx + alloc.width * 0.5;
        const double ncy = ty + alloc.height * 0.5;
        const double nw = static_cast<double>(alloc.width);
        const double nh = static_cast<double>(alloc.height);
        const bool reduce = self->isReduceMotionEnabled();
        if (!self->tabSegInitialized || reduce) {
            self->tabSegInitialized = true;
            self->tabSegCenterX.snap(ncx);
            self->tabSegCenterY.snap(ncy);
            self->tabSegW.snap(nw);
            self->tabSegH.snap(nh);
            if (reduce && self->tabSegTickId != 0) {
                gtk_widget_remove_tick_callback(box, self->tabSegTickId);
                self->tabSegTickId = 0;
            }
        } else {
            const bool changed = std::abs(ncx - self->tabSegCenterX.target) > 0.4 ||
                                 std::abs(ncy - self->tabSegCenterY.target) > 0.4 ||
                                 std::abs(nw - self->tabSegW.target) > 0.4 ||
                                 std::abs(nh - self->tabSegH.target) > 0.4;
            self->tabSegCenterX.retarget(ncx);
            self->tabSegCenterY.retarget(ncy);
            self->tabSegW.retarget(nw);
            self->tabSegH.retarget(nh);
            if ((changed || !self->tabSegCenterX.settled(0.12, 3.0) || !self->tabSegCenterY.settled(0.12, 3.0) ||
                 !self->tabSegW.settled(0.15, 4.0) || !self->tabSegH.settled(0.15, 4.0)) &&
                self->tabSegTickId == 0) {
                self->tabSegLastUs = 0;
                self->tabSegTickId = gtk_widget_add_tick_callback(
                        box,
                        +[](GtkWidget* w, GdkFrameClock* clk, gpointer ptr) -> gboolean {
                            auto* p = static_cast<AcademicTranslatePopover*>(ptr);
                            const double dt = StudioSpring::computeDt(p->tabSegLastUs, clk);
                            if (dt <= 0.0) return G_SOURCE_CONTINUE;
                            p->tabSegCenterX.step(dt, StudioSpring::Glide);
                            p->tabSegCenterY.step(dt, StudioSpring::Glide);
                            p->tabSegW.step(dt, StudioSpring::Glide);
                            p->tabSegH.step(dt, StudioSpring::Glide);
                            gtk_widget_queue_draw(w);
                            if (p->tabSegCenterX.settled(0.12, 3.0) && p->tabSegW.settled(0.15, 4.0) &&
                                p->tabSegCenterY.settled(0.12, 3.0) && p->tabSegH.settled(0.15, 4.0)) {
                                p->tabSegCenterX.snap(p->tabSegCenterX.target);
                                p->tabSegCenterY.snap(p->tabSegCenterY.target);
                                p->tabSegW.snap(p->tabSegW.target);
                                p->tabSegH.snap(p->tabSegH.target);
                                p->tabSegTickId = 0;
                                return G_SOURCE_REMOVE;
                            }
                            return G_SOURCE_CONTINUE;
                        },
                        self, nullptr);
            }
        }

        const double bw = std::max(8.0, self->tabSegW.x);
        const double bh = std::max(8.0, self->tabSegH.x);
        const double speed = std::abs(self->tabSegCenterX.v) / std::max(bw, 16.0);
        const double energy = reduce ? 0.0 : std::tanh(speed / 11.0);
        const double dw = bw + bw * 0.07 * energy;
        const double dh = bh * (1.0 - 0.025 * energy);
        const int boxW = gtk_widget_get_allocated_width(box);
        const double minCx = 2.0 + dw * 0.5;
        const double maxCx = std::max(minCx, static_cast<double>(boxW) - 2.0 - dw * 0.5);
        const double uiS = StudioDpi::getUiDpiScale(box);
        const double cx = StudioSpring::softClamp(self->tabSegCenterX.x, minCx, maxCx, 1.5 * uiS);
        const double x = cx - dw * 0.5;
        const double y = self->tabSegCenterY.x - dh * 0.5;
        const double r = std::min({8.0 * uiS, dw * 0.5, dh * 0.5});

        auto rr = [&](double rx, double ry, double rw, double rh, double rad) {
            cairo_new_sub_path(cr);
            cairo_arc(cr, rx + rw - rad, ry + rad, rad, -M_PI * 0.5, 0.0);
            cairo_arc(cr, rx + rw - rad, ry + rh - rad, rad, 0.0, M_PI * 0.5);
            cairo_arc(cr, rx + rad, ry + rh - rad, rad, M_PI * 0.5, M_PI);
            cairo_arc(cr, rx + rad, ry + rad, rad, M_PI, M_PI * 1.5);
            cairo_close_path(cr);
        };
        const bool dark = self->mainWindow && self->mainWindow->isDarkTheme();
        cairo_save(cr);
        rr(x, y + 0.8 * uiS, dw, dh, r);
        cairo_set_source_rgba(cr, dark ? 0.0 : 0.059, dark ? 0.0 : 0.090, dark ? 0.0 : 0.165,
                              dark ? 0.34 : 0.10);
        cairo_fill(cr);
        rr(x, y, dw, dh, r);
        if (dark) {
            cairo_set_source_rgb(cr, 0x1B / 255.0, 0x21 / 255.0, 0x2B / 255.0);
        } else {
            cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
        }
        cairo_fill(cr);
        cairo_restore(cr);
        return FALSE;
    };
    g_signal_connect(this->modeSegBox, "draw", G_CALLBACK(onTabSegDraw), this);

    this->btnTabTranslate = gtk_toggle_button_new_with_label("译 速查");
    gtk_button_set_relief(GTK_BUTTON(this->btnTabTranslate), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnTabTranslate, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnTabTranslate), "panel-mode-seg-btn");
    g_signal_connect(this->btnTabTranslate, "toggled",
                     G_CALLBACK(+[](GtkToggleButton* tb, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         if (self->syncingUi) return;
                         if (!gtk_toggle_button_get_active(tb)) {
                             self->syncingUi = true;
                             gtk_toggle_button_set_active(tb, self->panelMode == PanelMode::Translate);
                             self->syncingUi = false;
                             return;
                         }
                         self->configOpenedFromTranslate = false;
                         self->panelMode = PanelMode::Translate;
                         self->applyPanelModeUi();
                     }),
                     this);

    this->btnTabAi = gtk_toggle_button_new_with_label("✦ AI 助手");
    gtk_button_set_relief(GTK_BUTTON(this->btnTabAi), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnTabAi, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnTabAi), "panel-mode-seg-btn");
    auto onTabAiToggled = +[](GtkToggleButton* tb, gpointer sp) {
        auto* self = static_cast<AcademicTranslatePopover*>(sp);
        if (self->syncingUi) return;
        if (!gtk_toggle_button_get_active(tb)) {
            self->syncingUi = true;
            gtk_toggle_button_set_active(tb, self->panelMode == PanelMode::AiAssistant);
            self->syncingUi = false;
            return;
        }
        self->ensureDocumentSessionSynced();
        self->configOpenedFromTranslate = false;
        self->panelMode = PanelMode::AiAssistant;
        self->syncAiConfigUiFromSettings();
        self->updateAiProviderChip();
        // Show clean onboarding welcome card instead of raw API form when unconfigured
        self->aiConfigOpen = false;
        self->aiEditingConfig = false;
        const bool wasAlreadyOpen = self->visible && !self->dockedClosing;
        self->dockedClosing = false;
        if (self->card) gtk_widget_set_sensitive(self->card, TRUE);
        if (!self->pinnedRight && !self->userPrefersFloatingAi) {
            self->prepareDockedStyleBeforeOpen();
            self->applyPanelModeUi(wasAlreadyOpen);
            self->setDockedMode(true, false);
        } else {
            self->lockedPlacementSide = 0;
            self->applyPanelModeUi(wasAlreadyOpen);
        }
        if (!self->aiConfigOpen && !self->aiHistoryOpen && self->hasUsableAiConfig(nullptr)) {
            self->focusAiPromptInput();
        }
    };
    g_signal_connect(this->btnTabAi, "toggled", G_CALLBACK(onTabAiToggled), this);

    gtk_box_pack_start(GTK_BOX(this->modeSegBox), this->btnTabTranslate, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->modeSegBox), this->btnTabAi, FALSE, FALSE, 0);

    this->headerTitleLabel = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(this->headerTitleLabel), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(this->headerTitleLabel), PANGO_ELLIPSIZE_END);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->headerTitleLabel), "translate-head-title");

    this->btnModeChip = gtk_button_new_with_label("允许联网");
    gtk_button_set_relief(GTK_BUTTON(this->btnModeChip), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnModeChip, FALSE);
    gtk_widget_set_tooltip_text(this->btnModeChip, "点击切换：允许联网（保留原通道） ↔ 仅本地（词块释义/词库）");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnModeChip), "translate-mode-chip");
    auto onModeChipClick = +[](GtkButton*, gpointer selfPtr) {
        auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
        if (!self->control || !self->control->getSettings()) return;
        Settings* s = self->control->getSettings();
        auto cfg = s->getTranslateConfig();
        const bool toOffline = (cfg.provider != "offline_local");
        if (toOffline) {
            if (!cfg.provider.empty() && cfg.provider != "offline_local") {
                cfg.lastOnlineProvider = cfg.provider;
            }
            cfg.provider = "offline_local";
        } else {
            cfg.provider = (!cfg.lastOnlineProvider.empty() && cfg.lastOnlineProvider != "offline_local")
                                   ? cfg.lastOnlineProvider
                                   : "smart_free";
        }
        if (cfg.domainGlossary.empty()) {
            cfg.domainGlossary = "all_science";
        }
        s->setTranslateConfig(cfg);
        self->syncModeAndTogglesFromSettings();
        if (!self->currentCleanedText.empty()) {
            self->executeCurrentTranslation(/*bypassCache=*/false, /*fetchOnlineDictExtra=*/false);
        } else {
            self->setSourceMeta(toOffline ? "当前通道：仅本地（词块释义 / 词库）" : "当前通道：允许联网");
        }
    };
    g_signal_connect(this->btnModeChip, "clicked", G_CALLBACK(onModeChipClick), this);

    this->btnAiProviderChip = gtk_button_new();
    gtk_button_set_relief(GTK_BUTTON(this->btnAiProviderChip), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnAiProviderChip, FALSE);
    gtk_widget_set_tooltip_text(this->btnAiProviderChip, "点击配置大模型服务商、API Key 与文本/视觉模型");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnAiProviderChip), "ai-provider-chip");
    GtkWidget* chipBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(5, refWin));
    this->aiProviderChipIcon = gtk_drawing_area_new();
    const int chipIcoSz = StudioDpi::dp(14, refWin);
    gtk_widget_set_size_request(this->aiProviderChipIcon, chipIcoSz, chipIcoSz);
    gtk_widget_set_valign(this->aiProviderChipIcon, GTK_ALIGN_CENTER);
    auto onChipGearDraw = +[](GtkWidget* w, cairo_t* cr, gpointer sp) -> gboolean {
        auto* self = static_cast<AcademicTranslatePopover*>(sp);
        const double ww = gtk_widget_get_allocated_width(w);
        const double hh = gtk_widget_get_allocated_height(w);
        const double cx = ww * 0.5;
        const double cy = hh * 0.5;
        const double sc = std::min(ww, hh) / 18.0;
        const bool dark = self->mainWindow && self->mainWindow->isDarkTheme();
        const bool needsKey = !self->hasUsableAiConfig(nullptr);
        cairo_save(cr);
        cairo_translate(cr, cx, cy);
        cairo_scale(cr, sc, sc);
        if (needsKey) {
            cairo_set_source_rgb(cr, dark ? 0xFC / 255.0 : 0xB4 / 255.0,
                                 dark ? 0xA5 / 255.0 : 0x53 / 255.0,
                                 dark ? 0xA5 / 255.0 : 0x09 / 255.0);
        } else if (dark) {
            cairo_set_source_rgb(cr, 0xCC / 255.0, 0xD5 / 255.0, 0xE3 / 255.0);
        } else {
            cairo_set_source_rgb(cr, 0x33 / 255.0, 0x41 / 255.0, 0x55 / 255.0);
        }
        cairo_set_line_width(cr, 1.75);
        cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
        const double outerR = 7.4;
        const double rootR = 5.3;
        const double toothHalf = 0.21;
        const double slope = 0.10;
        cairo_new_path(cr);
        for (int i = 0; i < 8; ++i) {
            const double a = i * (M_PI * 0.25);
            const double p1x = std::cos(a - toothHalf - slope) * rootR;
            const double p1y = std::sin(a - toothHalf - slope) * rootR;
            const double p2x = std::cos(a - toothHalf) * outerR;
            const double p2y = std::sin(a - toothHalf) * outerR;
            const double p3x = std::cos(a + toothHalf) * outerR;
            const double p3y = std::sin(a + toothHalf) * outerR;
            const double p4x = std::cos(a + toothHalf + slope) * rootR;
            const double p4y = std::sin(a + toothHalf + slope) * rootR;
            if (i == 0) cairo_move_to(cr, p1x, p1y);
            else cairo_line_to(cr, p1x, p1y);
            cairo_line_to(cr, p2x, p2y);
            cairo_line_to(cr, p3x, p3y);
            cairo_line_to(cr, p4x, p4y);
        }
        cairo_close_path(cr);
        cairo_stroke(cr);
        cairo_arc(cr, 0.0, 0.0, 2.3, 0.0, 2.0 * M_PI);
        cairo_stroke(cr);
        cairo_restore(cr);
        return FALSE;
    };
    g_signal_connect(this->aiProviderChipIcon, "draw", G_CALLBACK(onChipGearDraw), this);
    this->aiProviderChipLabel = gtk_label_new("配置 API");
    gtk_box_pack_start(GTK_BOX(chipBox), this->aiProviderChipIcon, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(chipBox), this->aiProviderChipLabel, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(this->btnAiProviderChip), chipBox);
    g_signal_connect(this->btnAiProviderChip, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         if (self->panelMode == PanelMode::Translate) {
                             self->configOpenedFromTranslate = true;
                             self->panelMode = PanelMode::AiAssistant;
                             self->setAiConfigDrawerVisible(true);
                         } else if (self->aiConfigOpen && self->configOpenedFromTranslate) {
                             self->configOpenedFromTranslate = false;
                             self->aiConfigOpen = false;
                             self->panelMode = PanelMode::Translate;
                             self->applyPanelModeUi();
                         } else {
                             self->setAiConfigDrawerVisible(!self->aiConfigOpen);
                         }
                     }),
                     this);

    this->btnAiHistory = gtk_button_new();
    gtk_button_set_relief(GTK_BUTTON(this->btnAiHistory), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnAiHistory, FALSE);
    gtk_widget_set_tooltip_text(this->btnAiHistory, "历史解答记录（所有生成结果已自动保存）");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnAiHistory), "ai-history-btn");
    GtkWidget* histIco = gtk_drawing_area_new();
    gtk_widget_set_size_request(histIco, 16, 16);
    gtk_widget_set_halign(histIco, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(histIco, GTK_ALIGN_CENTER);
    g_signal_connect(
            histIco, "draw",
            G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer sp) -> gboolean {
                auto* self = static_cast<AcademicTranslatePopover*>(sp);
                const bool dark = self && self->mainWindow && self->mainWindow->isDarkTheme();
                const bool active = self && self->aiHistoryOpen;
                const double cw = gtk_widget_get_allocated_width(w);
                const double ch = gtk_widget_get_allocated_height(w);
                const double cx = cw * 0.5;
                const double cy = ch * 0.5;
                const double r = std::min(cw, ch) * 0.36;
                if (active) {
                    cairo_set_source_rgb(cr, dark ? 0x93 / 255.0 : 0x1D / 255.0, dark ? 0xC5 / 255.0 : 0x4E / 255.0,
                                         dark ? 0xFD / 255.0 : 0xD8 / 255.0);
                } else {
                    cairo_set_source_rgb(cr, dark ? 0xCB / 255.0 : 0x47 / 255.0, dark ? 0xD5 / 255.0 : 0x55 / 255.0,
                                         dark ? 0xE1 / 255.0 : 0x69 / 255.0);
                }
                cairo_set_line_width(cr, 1.5);
                cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
                cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
                // Counter-clockwise arc arrow + clock hands
                cairo_arc(cr, cx + 0.5, cy, r, -M_PI * 0.72, M_PI * 0.85);
                cairo_stroke(cr);
                const double ax = cx + 0.5 + r * std::cos(-M_PI * 0.72);
                const double ay = cy + r * std::sin(-M_PI * 0.72);
                cairo_move_to(cr, ax - 3.2, ay - 0.6);
                cairo_line_to(cr, ax, ay);
                cairo_line_to(cr, ax + 0.9, ay - 3.2);
                cairo_stroke(cr);
                cairo_move_to(cr, cx + 0.5, cy - r * 0.45);
                cairo_line_to(cr, cx + 0.5, cy + 0.4);
                cairo_line_to(cr, cx + 0.5 + r * 0.45, cy + r * 0.25);
                cairo_stroke(cr);
                return FALSE;
            }),
            this);
    gtk_container_add(GTK_CONTAINER(this->btnAiHistory), histIco);
    g_signal_connect(this->btnAiHistory, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         self->openAiHistoryView(!self->aiHistoryOpen);
                     }),
                     this);

    this->btnFontScale = gtk_button_new_with_label("Aa");
    gtk_button_set_relief(GTK_BUTTON(this->btnFontScale), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnFontScale, FALSE);
    gtk_widget_set_tooltip_text(this->btnFontScale, "字号：标准（点击切换大字 / 特大）");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnFontScale), "ai-font-scale-btn");
    g_signal_connect(this->btnFontScale, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         static_cast<AcademicTranslatePopover*>(sp)->cycleAiFontScale();
                     }),
                     this);

    this->btnPin = gtk_toggle_button_new();
    gtk_button_set_relief(GTK_BUTTON(this->btnPin), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnPin, FALSE);
    gtk_widget_set_tooltip_text(this->btnPin, "切换：停靠右侧宽幅伴读栏 / 恢复浮动卡片");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnPin), "translate-mini-btn");
    GtkWidget* pinIco = gtk_drawing_area_new();
    gtk_widget_set_size_request(pinIco, 16, 16);
    g_signal_connect(
            pinIco, "draw",
            G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer selfPtr) -> gboolean {
                auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                const double ww = gtk_widget_get_allocated_width(w);
                const double hh = gtk_widget_get_allocated_height(w);
                const double sc = std::min(ww, hh) / 24.0;
                const bool dark = self->mainWindow && self->mainWindow->isDarkTheme();
                cairo_save(cr);
                cairo_translate(cr, (ww - 24.0 * sc) * 0.5, (hh - 24.0 * sc) * 0.5);
                cairo_scale(cr, sc, sc);
                if (self->pinnedRight) {
                    cairo_set_source_rgb(cr, dark ? 0x99 / 255.0 : 0x29 / 255.0,
                                         dark ? 0xBC / 255.0 : 0x5F / 255.0, dark ? 1.0 : 0xCF / 255.0);
                } else if (dark) {
                    cairo_set_source_rgb(cr, 0xCC / 255.0, 0xD5 / 255.0, 0xE3 / 255.0);
                } else {
                    cairo_set_source_rgb(cr, 0x3F / 255.0, 0x51 / 255.0, 0x6A / 255.0);
                }
                cairo_set_line_width(cr, 1.8);
                cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
                cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
                cairo_move_to(cr, 13, 3);
                cairo_line_to(cr, 21, 11);
                cairo_move_to(cr, 14, 4);
                cairo_line_to(cr, 8, 9);
                cairo_line_to(cr, 4, 10);
                cairo_line_to(cr, 14, 20);
                cairo_line_to(cr, 15, 16);
                cairo_line_to(cr, 20, 10);
                cairo_move_to(cr, 9, 15);
                cairo_line_to(cr, 3, 21);
                cairo_stroke(cr);
                cairo_restore(cr);
                return FALSE;
            }),
            this);
    gtk_container_add(GTK_CONTAINER(this->btnPin), pinIco);
    g_signal_connect(this->btnPin, "toggled",
                     G_CALLBACK(+[](GtkToggleButton* tb, gpointer selfPtr) {
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         if (self->syncingUi) return;
                         const bool dock = gtk_toggle_button_get_active(tb) != FALSE;
                         if (self->panelMode == PanelMode::AiAssistant) {
                             self->userPrefersFloatingAi = !dock;
                         }
                         self->setDockedMode(dock, true);
                     }),
                     this);

    GtkWidget* btnClose = gtk_button_new();
    gtk_button_set_relief(GTK_BUTTON(btnClose), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(btnClose, FALSE);
    gtk_widget_set_tooltip_text(btnClose, "关闭 (Esc)");
    gtk_style_context_add_class(gtk_widget_get_style_context(btnClose), "translate-close-btn");
    GtkWidget* closeIco = gtk_drawing_area_new();
    const int closeIcoSz = StudioDpi::dp(16, refWin);
    gtk_widget_set_size_request(closeIco, closeIcoSz, closeIcoSz);
    gtk_widget_set_halign(closeIco, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(closeIco, GTK_ALIGN_CENTER);
    g_signal_connect(
            closeIco, "draw",
            G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer sp) -> gboolean {
                auto* self = static_cast<AcademicTranslatePopover*>(sp);
                const double ww = gtk_widget_get_allocated_width(w);
                const double hh = gtk_widget_get_allocated_height(w);
                const double cx = ww * 0.5;
                const double cy = hh * 0.5;
                const double d = std::min(ww, hh) * 0.26;
                const bool dark = self && self->mainWindow && self->mainWindow->isDarkTheme();
                cairo_save(cr);
                if (dark) {
                    cairo_set_source_rgb(cr, 0xCB / 255.0, 0xD5 / 255.0, 0xE1 / 255.0);
                } else {
                    cairo_set_source_rgb(cr, 0x52 / 255.0, 0x62 / 255.0, 0x7A / 255.0);
                }
                cairo_set_line_width(cr, 1.75);
                cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
                cairo_move_to(cr, cx - d, cy - d);
                cairo_line_to(cr, cx + d, cy + d);
                cairo_move_to(cr, cx + d, cy - d);
                cairo_line_to(cr, cx - d, cy + d);
                cairo_stroke(cr);
                cairo_restore(cr);
                return FALSE;
            }),
            this);
    gtk_container_add(GTK_CONTAINER(btnClose), closeIco);
    g_signal_connect(btnClose, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         static_cast<AcademicTranslatePopover*>(selfPtr)->hide();
                     }),
                     this);

    this->btnBackToDoc = gtk_button_new_with_label("← 返回文档");
    gtk_button_set_relief(GTK_BUTTON(this->btnBackToDoc), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnBackToDoc, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnBackToDoc), "ai-chip-btn");
    gtk_widget_set_no_show_all(this->btnBackToDoc, TRUE);
    gtk_widget_hide(this->btnBackToDoc);
    auto onBackDocClick = +[](GtkButton*, gpointer sp) {
        static_cast<AcademicTranslatePopover*>(sp)->hide();
    };
    g_signal_connect(this->btnBackToDoc, "clicked", G_CALLBACK(onBackDocClick), this);

    for (GtkWidget* hw: {this->modeSegBox, this->btnModeChip, this->btnAiProviderChip, this->btnAiHistory,
                         this->btnFontScale, this->btnPin, btnClose, this->btnBackToDoc}) {
        if (hw) {
            gtk_widget_set_valign(hw, GTK_ALIGN_CENTER);
        }
    }

    GtkWidget* spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_box_pack_start(GTK_BOX(header), this->btnBackToDoc, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(header), this->modeSegBox, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(header), spacer, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(header), this->btnModeChip, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(header), this->btnAiProviderChip, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(header), this->btnAiHistory, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(header), this->btnFontScale, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(header), this->btnPin, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(header), btnClose, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(dragHandle), header);
    gtk_box_pack_start(GTK_BOX(this->card), dragHandle, FALSE, FALSE, 0);

    // Subtle word/status title row (only shown when non-empty in Translate mode)
    gtk_widget_set_no_show_all(this->headerTitleLabel, TRUE);
    gtk_widget_hide(this->headerTitleLabel);
    gtk_box_pack_start(GTK_BOX(this->card), this->headerTitleLabel, FALSE, FALSE, 0);

    // =========================================================================
    // TRANSLATE PAGE BODY
    // =========================================================================
    this->translateBodyBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(6, refWin));

    this->sourceMetaLabel = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(this->sourceMetaLabel), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(this->sourceMetaLabel), PANGO_ELLIPSIZE_END);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->sourceMetaLabel), "translate-source-meta");
    gtk_widget_set_no_show_all(this->sourceMetaLabel, TRUE);
    gtk_widget_hide(this->sourceMetaLabel);
    gtk_box_pack_start(GTK_BOX(this->translateBodyBox), this->sourceMetaLabel, FALSE, FALSE, 0);

    this->selectionActionBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(5, refWin));
    gtk_style_context_add_class(gtk_widget_get_style_context(this->selectionActionBox), "translate-sel-action-bar");

    this->btnSelHighlight = gtk_button_new();
    gtk_button_set_relief(GTK_BUTTON(this->btnSelHighlight), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnSelHighlight, FALSE);
    gtk_widget_set_tooltip_text(this->btnSelHighlight, "高亮选中文字（右键更换高亮颜色）");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnSelHighlight), "translate-sel-btn");
    GtkWidget* hlInner = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(4, refWin));
    this->selHlDot = gtk_drawing_area_new();
    const int dotSz = StudioDpi::dp(10, refWin);
    gtk_widget_set_size_request(this->selHlDot, dotSz, dotSz);
    gtk_widget_set_valign(this->selHlDot, GTK_ALIGN_CENTER);
    g_signal_connect(
            this->selHlDot, "draw",
            G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer p) -> gboolean {
                auto* self = static_cast<AcademicTranslatePopover*>(p);
                uint32_t argb = 0xFFFFDC33U;
                if (self && self->control && self->control->getSettings()) {
                    argb = self->control->getSettings()->getPdfTextMarkupColor();
                }
                const double ww = gtk_widget_get_allocated_width(w);
                const double hh = gtk_widget_get_allocated_height(w);
                cairo_arc(cr, ww * 0.5, hh * 0.5, std::min(ww, hh) * 0.44, 0.0, 2.0 * M_PI);
                cairo_set_source_rgb(cr, ((argb >> 16) & 0xFFU) / 255.0, ((argb >> 8) & 0xFFU) / 255.0,
                                     (argb & 0xFFU) / 255.0);
                cairo_fill_preserve(cr);
                cairo_set_source_rgba(cr, 0.1, 0.14, 0.22, 0.28);
                cairo_set_line_width(cr, 1.0);
                cairo_stroke(cr);
                return FALSE;
            }),
            this);
    gtk_box_pack_start(GTK_BOX(hlInner), this->selHlDot, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(hlInner), gtk_label_new("高亮"), FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(this->btnSelHighlight), hlInner);
    g_signal_connect(this->btnSelHighlight, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         if (self->mainWindow && self->mainWindow->getPdfToolbox() &&
                             self->mainWindow->getPdfToolbox()->applySelectionMarkup(PdfMarkupKind::Highlight)) {
                             self->setSourceMeta("已添加高亮");
                             gtk_widget_hide(self->selectionActionBox);
                             self->updateOverlayPlacement();
                         }
                     }),
                     this);
    gtk_widget_add_events(this->btnSelHighlight, GDK_BUTTON_PRESS_MASK);
    g_signal_connect(this->btnSelHighlight, "button-press-event",
                     G_CALLBACK(+[](GtkWidget* w, GdkEventButton* ev, gpointer selfPtr) -> gboolean {
                         if (!ev || ev->button != 3) return FALSE;
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         if (self->mainWindow && self->mainWindow->getPdfToolbox()) {
                             self->mainWindow->getPdfToolbox()->openHighlightColorMenu(
                                     w, reinterpret_cast<const GdkEvent*>(ev));
                             if (self->selHlDot) gtk_widget_queue_draw(self->selHlDot);
                             return TRUE;
                         }
                         return FALSE;
                     }),
                     this);

    this->btnSelUnderline = gtk_button_new_with_label("下划线");
    gtk_button_set_relief(GTK_BUTTON(this->btnSelUnderline), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnSelUnderline, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnSelUnderline), "translate-sel-btn");
    g_signal_connect(this->btnSelUnderline, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         if (self->mainWindow && self->mainWindow->getPdfToolbox() &&
                             self->mainWindow->getPdfToolbox()->applySelectionMarkup(PdfMarkupKind::Underline)) {
                             self->setSourceMeta("已添加下划线");
                             gtk_widget_hide(self->selectionActionBox);
                             self->updateOverlayPlacement();
                         }
                     }),
                     this);

    this->btnSelStrikeout = gtk_button_new_with_label("删除线");
    gtk_button_set_relief(GTK_BUTTON(this->btnSelStrikeout), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnSelStrikeout, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnSelStrikeout), "translate-sel-btn");
    g_signal_connect(this->btnSelStrikeout, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         if (self->mainWindow && self->mainWindow->getPdfToolbox() &&
                             self->mainWindow->getPdfToolbox()->applySelectionMarkup(PdfMarkupKind::StrikeOut)) {
                             self->setSourceMeta("已添加删除线");
                             gtk_widget_hide(self->selectionActionBox);
                             self->updateOverlayPlacement();
                         }
                     }),
                     this);

    this->btnSelCopy = gtk_button_new_with_label("复制原文");
    gtk_button_set_relief(GTK_BUTTON(this->btnSelCopy), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnSelCopy, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnSelCopy), "translate-sel-btn");
    g_signal_connect(this->btnSelCopy, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         const std::string src =
                                 !self->currentRawText.empty() ? self->currentRawText : self->currentCleanedText;
                         if (!src.empty()) {
                             gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), src.c_str(),
                                                    static_cast<gint>(src.size()));
                             self->setSourceMeta("已复制原文");
                         }
                     }),
                     this);

    gtk_box_pack_start(GTK_BOX(this->selectionActionBox), this->btnSelHighlight, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->selectionActionBox), this->btnSelUnderline, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->selectionActionBox), this->btnSelStrikeout, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->selectionActionBox), this->btnSelCopy, FALSE, FALSE, 0);
    gtk_widget_show_all(this->selectionActionBox);
    gtk_widget_set_no_show_all(this->selectionActionBox, TRUE);
    gtk_widget_hide(this->selectionActionBox);
    gtk_box_pack_start(GTK_BOX(this->translateBodyBox), this->selectionActionBox, FALSE, FALSE, 0);

    // Quick lookup box
    this->lookupBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(5, refWin));
    this->lookupEntry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(this->lookupEntry), "输入单词、物理/医学术语或句子回车即译…");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->lookupEntry), "translate-cfg-entry");
    g_signal_connect(this->lookupEntry, "activate",
                     G_CALLBACK(+[](GtkEntry* entry, gpointer selfPtr) {
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         if (self->lookupDebounceId != 0) {
                             g_source_remove(self->lookupDebounceId);
                             self->lookupDebounceId = 0;
                         }
                         const char* raw = gtk_entry_get_text(entry);
                         if (!raw || !*raw) return;
                         self->currentRawText = raw;
                         auto cleaned = AcademicTranslate::cleanAcademicText(raw);
                         self->currentCleanedText = cleaned.cleanedText;
                         self->currentGranularity = cleaned.granularity;
                         self->executeCurrentTranslation();
                     }),
                     this);
    auto onLookupChanged = +[](GtkEditable* ed, gpointer selfPtr) {
        auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
        if (self->syncingUi || !self->visible) return;
        if (self->lookupDebounceId != 0) {
            g_source_remove(self->lookupDebounceId);
            self->lookupDebounceId = 0;
        }
        const char* raw = gtk_entry_get_text(GTK_ENTRY(ed));
        if (!raw || !*raw) {
            self->engine.cancel();
            self->currentCleanedText.clear();
            self->currentRawText.clear();
            self->setResultText("");
            gtk_widget_hide(self->resultScroll);
            gtk_widget_hide(self->footerBox);
            self->setHeaderBadge("", false, false);
            self->updateOverlayPlacement();
            return;
        }
        struct DebounceCtx {
            AcademicTranslatePopover* self;
            std::weak_ptr<bool> weakAlive;
        };
        auto* dctx = new DebounceCtx{self, self->aliveToken};
        self->lookupDebounceId = g_timeout_add_full(
                G_PRIORITY_DEFAULT, 360,
                +[](gpointer ptr) -> gboolean {
                    auto* c = static_cast<DebounceCtx*>(ptr);
                    auto alive = c->weakAlive.lock();
                    if (!alive || !*alive) return G_SOURCE_REMOVE;
                    auto* s = c->self;
                    s->lookupDebounceId = 0;
                    if (!s->visible || !s->lookupEntry) return G_SOURCE_REMOVE;
                    const char* curRaw = gtk_entry_get_text(GTK_ENTRY(s->lookupEntry));
                    if (!curRaw || !*curRaw) return G_SOURCE_REMOVE;
                    auto cleaned = AcademicTranslate::cleanAcademicText(curRaw);
                    if (!cleaned.cleanedText.empty()) {
                        s->currentRawText = curRaw;
                        s->currentCleanedText = cleaned.cleanedText;
                        s->currentGranularity = cleaned.granularity;
                        s->executeCurrentTranslation();
                    }
                    return G_SOURCE_REMOVE;
                },
                dctx, +[](gpointer ptr) { delete static_cast<DebounceCtx*>(ptr); });
    };
    g_signal_connect(this->lookupEntry, "changed", G_CALLBACK(onLookupChanged), this);

    this->chkAutoTranslate = gtk_check_button_new_with_label("阅读模式下划词松手即翻");
    gtk_widget_set_can_focus(this->chkAutoTranslate, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->chkAutoTranslate), "translate-privacy-chk");
    g_signal_connect(this->chkAutoTranslate, "toggled",
                     G_CALLBACK(+[](GtkToggleButton* tb, gpointer selfPtr) {
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         if (self->syncingUi || !self->control || !self->control->getSettings()) return;
                         auto cfg = self->control->getSettings()->getTranslateConfig();
                         cfg.autoTranslateOnSelect = gtk_toggle_button_get_active(tb) != FALSE;
                         self->control->getSettings()->setTranslateConfig(cfg);
                     }),
                     this);

    gtk_box_pack_start(GTK_BOX(this->lookupBox), this->lookupEntry, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->lookupBox), this->chkAutoTranslate, FALSE, FALSE, 0);
    gtk_widget_show_all(this->lookupBox);
    gtk_widget_set_no_show_all(this->chkAutoTranslate, TRUE);
    gtk_widget_hide(this->chkAutoTranslate);
    gtk_widget_set_no_show_all(this->lookupBox, TRUE);
    gtk_widget_hide(this->lookupBox);
    gtk_box_pack_start(GTK_BOX(this->translateBodyBox), this->lookupBox, FALSE, FALSE, 0);

    this->resultScroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(this->resultScroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(this->resultScroll), StudioDpi::dp(76, refWin));
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(this->resultScroll), StudioDpi::dp(220, refWin));
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(this->resultScroll), TRUE);

    this->resultTextView = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(this->resultTextView), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(this->resultTextView), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(this->resultTextView), FALSE);
    gtk_text_view_set_pixels_above_lines(GTK_TEXT_VIEW(this->resultTextView), StudioDpi::dp(2, refWin));
    gtk_text_view_set_pixels_below_lines(GTK_TEXT_VIEW(this->resultTextView), StudioDpi::dp(2, refWin));
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(this->resultTextView), StudioDpi::dp(2, refWin));
    gtk_text_view_set_right_margin(GTK_TEXT_VIEW(this->resultTextView), StudioDpi::dp(4, refWin));
    gtk_style_context_add_class(gtk_widget_get_style_context(this->resultTextView), "translate-result-view");
    this->resultBuffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(this->resultTextView));
    gtk_container_add(GTK_CONTAINER(this->resultScroll), this->resultTextView);
    gtk_box_pack_start(GTK_BOX(this->translateBodyBox), this->resultScroll, TRUE, TRUE, 0);

    this->footerBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(4, refWin));
    gtk_widget_set_margin_top(this->footerBox, StudioDpi::dp(2, refWin));

    this->btnCopy = gtk_button_new_with_label("复制");
    gtk_button_set_relief(GTK_BUTTON(this->btnCopy), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnCopy, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnCopy), "translate-footer-btn");
    g_signal_connect(this->btnCopy, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         if (!self->currentResultText.empty()) {
                             gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD),
                                                    self->currentResultText.c_str(),
                                                    static_cast<gint>(self->currentResultText.size()));
                             self->setHeaderBadge("已复制", false, true);
                         }
                     }),
                     this);

    this->btnPinTerm = gtk_button_new_with_label("固定术语");
    gtk_button_set_relief(GTK_BUTTON(this->btnPinTerm), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnPinTerm, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnPinTerm), "translate-footer-btn");
    auto onPinTermClicked = +[](GtkButton* btn, gpointer selfPtr) {
        auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
        if (self->currentCleanedText.empty() || !self->control || !self->control->getSettings()) return;
        const std::string cleanTerm =
                AcademicTranslate::LocalAcademicStore::stripOuterPunct(self->currentCleanedText);
        if (cleanTerm.empty()) return;
        const std::string prefill =
                AcademicTranslate::LocalAcademicStore::instance().extractCleanTermMeaning(
                        cleanTerm, "all_science", self->currentResultText);
        GtkWidget* wref = self->mainWindow ? self->mainWindow->getWindow() : nullptr;
        GtkWidget* pop = gtk_popover_new(GTK_WIDGET(btn));
        gtk_popover_set_position(GTK_POPOVER(pop), GTK_POS_TOP);
        gtk_style_context_add_class(gtk_widget_get_style_context(pop), "highlighter-opacity-popover");
        GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(5, wref));
        gtk_widget_set_size_request(box, StudioDpi::dp(186, wref), -1);
        gtk_container_set_border_width(GTK_CONTAINER(box), StudioDpi::dp(8, wref));
        GtkWidget* lbl = gtk_label_new(("固定术语：" + cleanTerm).c_str());
        gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
        gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);
        GtkWidget* entry = gtk_entry_new();
        gtk_entry_set_text(GTK_ENTRY(entry), prefill.c_str());
        gtk_style_context_add_class(gtk_widget_get_style_context(entry), "translate-cfg-entry");
        GtkWidget* btnOk = gtk_button_new_with_label("保存");
        gtk_style_context_add_class(gtk_widget_get_style_context(btnOk), "translate-primary-btn");
        struct PinCtx {
            AcademicTranslatePopover* self;
            GtkWidget* pop;
            GtkWidget* entry;
            std::string term;
        };
        auto* pctx = new PinCtx{self, pop, entry, cleanTerm};
        auto doSavePin = +[](GtkWidget*, gpointer cp) {
            auto* c = static_cast<PinCtx*>(cp);
            const std::string zh = gtk_entry_get_text(GTK_ENTRY(c->entry));
            if (zh.empty()) return;
            const std::string docKey = AcademicTranslate::DocumentContextExtractor::computeDocKey(
                    c->self->control->getDocument());
            AcademicTranslate::DocumentContextExtractor::instance().pinTerm(docKey, c->term, zh);
            AcademicTranslate::LocalAcademicStore::instance().pinPersistentTerm("all_science", c->term, zh);
            c->self->setHeaderBadge("已固定：" + zh, false, true);
            gtk_popover_popdown(GTK_POPOVER(c->pop));
        };
        auto freePinCtx = +[](GtkWidget*, gpointer cp) { delete static_cast<PinCtx*>(cp); };
        g_signal_connect(btnOk, "clicked", G_CALLBACK(doSavePin), pctx);
        g_signal_connect(entry, "activate", G_CALLBACK(doSavePin), pctx);
        g_signal_connect(pop, "destroy", G_CALLBACK(freePinCtx), pctx);
        gtk_box_pack_start(GTK_BOX(box), lbl, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(box), entry, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(box), btnOk, FALSE, FALSE, 0);
        gtk_container_add(GTK_CONTAINER(pop), box);
        gtk_widget_show_all(pop);
        gtk_popover_popup(GTK_POPOVER(pop));
        gtk_widget_grab_focus(entry);
    };
    g_signal_connect(this->btnPinTerm, "clicked", G_CALLBACK(onPinTermClicked), this);

    this->btnMoreOnlineDict = gtk_button_new_with_label("↻ 重译");
    gtk_button_set_relief(GTK_BUTTON(this->btnMoreOnlineDict), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnMoreOnlineDict, FALSE);
    gtk_widget_set_no_show_all(this->btnMoreOnlineDict, TRUE);
    gtk_widget_hide(this->btnMoreOnlineDict);
    gtk_widget_set_tooltip_text(this->btnMoreOnlineDict, "使用当前 AI 模型重新翻译（忽略本地缓存）");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnMoreOnlineDict), "translate-footer-btn");
    g_signal_connect(this->btnMoreOnlineDict, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         gtk_widget_hide(self->btnMoreOnlineDict);
                         self->executeCurrentTranslation(true, false);
                     }),
                     this);

    this->btnAskAiFromTranslate = gtk_button_new_with_label("✦ 深入问 AI");
    gtk_button_set_relief(GTK_BUTTON(this->btnAskAiFromTranslate), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnAskAiFromTranslate, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnAskAiFromTranslate), "ai-link-btn");
    g_signal_connect(this->btnAskAiFromTranslate, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         const std::string text = !self->currentRawText.empty() ? self->currentRawText : self->currentCleanedText;
                         if (!text.empty()) {
                             self->showAiForSelection(self->currentPageIdx, self->currentPdfPageNr, text,
                                                      self->currentAnchorRect, self->anchorWidgetX, self->anchorWidgetY,
                                                      true);
                         } else {
                             self->showAiHome();
                         }
                     }),
                     this);

    this->btnSaveNote = gtk_button_new_with_label("存为便签");
    gtk_widget_set_can_focus(this->btnSaveNote, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnSaveNote), "translate-primary-btn");
    g_signal_connect(this->btnSaveNote, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         self->saveTextToStickyNote(self->currentResultText, self->currentCleanedText, "添加译注便签",
                                                    true);
                     }),
                     this);

    gtk_box_pack_start(GTK_BOX(this->footerBox), this->btnCopy, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->footerBox), this->btnPinTerm, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->footerBox), this->btnMoreOnlineDict, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->footerBox), this->btnAskAiFromTranslate, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(this->footerBox), this->btnSaveNote, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->translateBodyBox), this->footerBox, FALSE, FALSE, 0);

    gtk_widget_show_all(this->translateBodyBox);
    gtk_widget_set_no_show_all(this->resultScroll, TRUE);
    gtk_widget_set_no_show_all(this->footerBox, TRUE);

    // =========================================================================
    // AI ASSISTANT PAGE BODY
    // =========================================================================
    buildAiUi(refWin);

    // Unified crossfade GtkStack between Translate <-> AI Assistant (eliminates height snap jumps)
    this->bodyModeStack = gtk_stack_new();
    gtk_stack_set_transition_type(GTK_STACK(this->bodyModeStack), GTK_STACK_TRANSITION_TYPE_CROSSFADE);
    gtk_stack_set_transition_duration(GTK_STACK(this->bodyModeStack), 130);
    gtk_stack_set_hhomogeneous(GTK_STACK(this->bodyModeStack), FALSE);
    gtk_stack_set_vhomogeneous(GTK_STACK(this->bodyModeStack), FALSE);
    gtk_stack_set_interpolate_size(GTK_STACK(this->bodyModeStack), TRUE);
    gtk_stack_add_named(GTK_STACK(this->bodyModeStack), this->translateBodyBox, "translate");
    gtk_stack_add_named(GTK_STACK(this->bodyModeStack), this->aiBodyBox, "ai");
    gtk_widget_show(this->bodyModeStack);
    gtk_box_pack_start(GTK_BOX(this->card), this->bodyModeStack, TRUE, TRUE, 0);

    gtk_widget_show_all(this->card);
    gtk_widget_set_no_show_all(this->card, TRUE);
    gtk_widget_hide(this->card);
    gtk_overlay_add_overlay(this->overlay, this->card);
    gtk_overlay_set_overlay_pass_through(this->overlay, this->card, FALSE);
    this->overlayPosHandlerId =
            g_signal_connect(this->overlay, "get-child-position", G_CALLBACK(onOverlayPosition), this);
    g_signal_connect(this->overlay, "destroy",
                     G_CALLBACK(+[](GtkWidget*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         self->overlay = nullptr;
                         self->overlayPosHandlerId = 0;
                     }),
                     this);

    syncModeAndTogglesFromSettings();
    syncAiConfigUiFromSettings();
    updateAiProviderChip();
    applyPanelModeUi();
}

void AcademicTranslatePopover::buildAiUi(GtkWidget* refWin) {
    this->aiBodyBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(7, refWin));
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiBodyBox), "ai-body-box");

    // Crossfade stack switching smoothly between Welcome / Settings / Active Chat
    this->aiSubViewStack = gtk_stack_new();
    gtk_stack_set_transition_type(GTK_STACK(this->aiSubViewStack), GTK_STACK_TRANSITION_TYPE_CROSSFADE);
    gtk_stack_set_transition_duration(GTK_STACK(this->aiSubViewStack), 130);
    gtk_stack_set_hhomogeneous(GTK_STACK(this->aiSubViewStack), FALSE);
    gtk_stack_set_vhomogeneous(GTK_STACK(this->aiSubViewStack), FALSE);
    gtk_stack_set_interpolate_size(GTK_STACK(this->aiSubViewStack), TRUE);
    gtk_box_pack_start(GTK_BOX(this->aiBodyBox), this->aiSubViewStack, TRUE, TRUE, 0);

    this->aiMainChatBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(7, refWin));

    // 0. Friendly first-run welcome card (shown when API key is not configured yet)
    this->aiWelcomeBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(12, refWin));
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiWelcomeBox), "ai-welcome-card");
    GtkWidget* wTitle = gtk_label_new("✦  让 AI 帮你读懂这篇论文");
    gtk_label_set_xalign(GTK_LABEL(wTitle), 0.0f);
    gtk_label_set_line_wrap(GTK_LABEL(wTitle), TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(wTitle), "ai-welcome-title");
    gtk_box_pack_start(GTK_BOX(this->aiWelcomeBox), wTitle, FALSE, FALSE, 0);

    GtkWidget* wItemsBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(8, refWin));
    for (const char* itemText: {"✦  总结研究背景与核心结论", "✦  解释复杂公式和图表", "✦  检查手写推导过程"}) {
        GtkWidget* itLbl = gtk_label_new(itemText);
        gtk_label_set_xalign(GTK_LABEL(itLbl), 0.0f);
        gtk_style_context_add_class(gtk_widget_get_style_context(itLbl), "ai-welcome-item");
        gtk_box_pack_start(GTK_BOX(wItemsBox), itLbl, FALSE, FALSE, 0);
    }
    gtk_box_pack_start(GTK_BOX(this->aiWelcomeBox), wItemsBox, FALSE, FALSE, 0);

    GtkWidget* wSubHint = gtk_label_new("支持本地豆包 CLI（免 Key）、硅基流动、DeepSeek、通义千问、Gemini 或本地 Ollama。");
    gtk_label_set_xalign(GTK_LABEL(wSubHint), 0.0f);
    gtk_label_set_line_wrap(GTK_LABEL(wSubHint), TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(wSubHint), "ai-cfg-hint");
    gtk_box_pack_start(GTK_BOX(this->aiWelcomeBox), wSubHint, FALSE, FALSE, 0);

    GtkWidget* wCfgBtn = gtk_button_new_with_label("配置 AI 服务");
    gtk_widget_set_can_focus(wCfgBtn, FALSE);
    gtk_widget_set_halign(wCfgBtn, GTK_ALIGN_START);
    gtk_style_context_add_class(gtk_widget_get_style_context(wCfgBtn), "translate-primary-btn");
    auto onWelcomeCfgClick = +[](GtkButton*, gpointer sp) {
        auto* self = static_cast<AcademicTranslatePopover*>(sp);
        self->aiEditingConfig = true;
        self->aiConfigOpen = true;
        self->aiAdvancedOpen = false;
        self->syncAiConfigUiFromSettings();
        self->applyPanelModeUi();
        if (self->aiKeyEntry) {
            gtk_widget_grab_focus(self->aiKeyEntry);
        }
    };
    g_signal_connect(wCfgBtn, "clicked", G_CALLBACK(onWelcomeCfgClick), this);
    gtk_box_pack_start(GTK_BOX(this->aiWelcomeBox), wCfgBtn, FALSE, FALSE, 0);
    gtk_widget_show_all(this->aiWelcomeBox);
    gtk_stack_add_named(GTK_STACK(this->aiSubViewStack), this->aiWelcomeBox, "welcome");

    // 1. Inline collapsible API configuration drawer
    this->aiConfigBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(8, refWin));
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiConfigBox), "ai-config-drawer");

    GtkWidget* cfgHdrRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(6, refWin));
    GtkWidget* cfgTitle = gtk_label_new("AI 服务设置");
    gtk_label_set_xalign(GTK_LABEL(cfgTitle), 0.0f);
    gtk_style_context_add_class(gtk_widget_get_style_context(cfgTitle), "ai-cfg-title");
    GtkWidget* cfgBackBtn = gtk_button_new_with_label("返回");
    gtk_button_set_relief(GTK_BUTTON(cfgBackBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(cfgBackBtn, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(cfgBackBtn), "translate-footer-btn");
    auto onCfgBackClick = +[](GtkButton*, gpointer sp) {
        auto* self = static_cast<AcademicTranslatePopover*>(sp);
        self->aiConfigOpen = false;
        self->aiEditingConfig = false;
        if (self->configOpenedFromTranslate) {
            self->configOpenedFromTranslate = false;
            self->panelMode = PanelMode::Translate;
        }
        self->applyPanelModeUi();
    };
    g_signal_connect(cfgBackBtn, "clicked", G_CALLBACK(onCfgBackClick), this);
    gtk_box_pack_start(GTK_BOX(cfgHdrRow), cfgTitle, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(cfgHdrRow), cfgBackBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->aiConfigBox), cfgHdrRow, FALSE, FALSE, 0);

    GtkWidget* provRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(6, refWin));
    GtkWidget* provLbl = gtk_label_new("服务商");
    gtk_style_context_add_class(gtk_widget_get_style_context(provLbl), "ai-cfg-lbl");
    this->aiProviderCombo = gtk_combo_box_text_new();
    g_signal_connect(this->aiProviderCombo, "destroy",
                     G_CALLBACK(+[](GtkWidget*, gpointer sp) {
                         static_cast<AcademicTranslatePopover*>(sp)->aiProviderCombo = nullptr;
                     }),
                     this);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiProviderCombo), "ai-provider-combo");
    for (const auto& p: AcademicTranslate::getAiProviderPresets()) {
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(this->aiProviderCombo), p.id, p.displayName);
    }
    g_signal_connect(this->aiProviderCombo, "changed",
                     G_CALLBACK(+[](GtkComboBox* cb, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         if (self->syncingUi) return;
                         const char* id = gtk_combo_box_get_active_id(cb);
                         if (!id) return;
                         const auto& p = AcademicTranslate::findAiProviderPreset(id);
                         const std::string newId = p.id ? p.id : "";
                         if (self->lastShownAiProvider != newId) {
                             const bool wasCli = (self->lastShownAiProvider == "local_acp");
                             const bool nowCli = (newId == "local_acp");
                             if (!self->lastShownAiProvider.empty()) {
                                 const std::string curBase =
                                         self->aiBaseEntry ? gtk_entry_get_text(GTK_ENTRY(self->aiBaseEntry)) : "";
                                 const std::string curText =
                                         self->aiTextModelEntry
                                                 ? gtk_entry_get_text(GTK_ENTRY(self->aiTextModelEntry))
                                                 : "";
                                 const std::string curVision =
                                         self->aiVisionModelEntry
                                                 ? gtk_entry_get_text(GTK_ENTRY(self->aiVisionModelEntry))
                                                 : "";
                                 if (wasCli) {
                                     self->draftCliCommand = curBase;
                                     self->draftCliTextModel = curText;
                                     self->draftCliVisionModel = curVision;
                                 } else {
                                     self->draftHttpBase = curBase;
                                     self->draftHttpTextModel = curText;
                                     self->draftHttpVisionModel = curVision;
                                 }
                             }
                             if (wasCli != nowCli) {
                                 self->syncingUi = true;
                                 if (self->aiBaseEntry) {
                                     gtk_entry_set_text(
                                             GTK_ENTRY(self->aiBaseEntry),
                                             nowCli ? self->draftCliCommand.c_str() : self->draftHttpBase.c_str());
                                 }
                                 if (self->aiTextModelEntry) {
                                     gtk_entry_set_text(
                                             GTK_ENTRY(self->aiTextModelEntry),
                                             nowCli ? self->draftCliTextModel.c_str()
                                                    : self->draftHttpTextModel.c_str());
                                 }
                                 if (self->aiVisionModelEntry) {
                                     gtk_entry_set_text(
                                             GTK_ENTRY(self->aiVisionModelEntry),
                                             nowCli ? self->draftCliVisionModel.c_str()
                                                    : self->draftHttpVisionModel.c_str());
                                 }
                                 self->syncingUi = false;
                             }
                             self->lastShownAiProvider = newId;
                         }
                         self->applyAiProviderConfigUi(p);
                         if (std::string(p.id) == "custom_openai") {
                             self->aiAdvancedOpen = true;
                             gtk_widget_show(self->aiAdvancedBox);
                         }
                         if (self->aiTestStatusLabel) {
                             gtk_label_set_text(GTK_LABEL(self->aiTestStatusLabel), "");
                             gtk_widget_hide(self->aiTestStatusLabel);
                         }
                         self->refreshAiSpeedPresetsForProvider(p.id);
                         self->updateOverlayPlacement();
                     }),
                     this);
    gtk_box_pack_start(GTK_BOX(provRow), provLbl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(provRow), this->aiProviderCombo, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(this->aiConfigBox), provRow, FALSE, FALSE, 0);

    this->aiKeyRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(5, refWin));
    GtkWidget* keyLbl = gtk_label_new("API Key");
    gtk_style_context_add_class(gtk_widget_get_style_context(keyLbl), "ai-cfg-lbl");
    this->aiKeyEntry = gtk_entry_new();
    gtk_entry_set_visibility(GTK_ENTRY(this->aiKeyEntry), FALSE);
    gtk_entry_set_placeholder_text(GTK_ENTRY(this->aiKeyEntry), "粘贴 sk-... 密钥");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiKeyEntry), "translate-cfg-entry");
    g_signal_connect(this->aiKeyEntry, "changed",
                     G_CALLBACK(+[](GtkEditable*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         if (self->syncingUi) return;
                         if (self->aiTestStatusLabel) {
                             gtk_label_set_text(GTK_LABEL(self->aiTestStatusLabel), "");
                             gtk_widget_hide(self->aiTestStatusLabel);
                         }
                     }),
                     this);
    this->aiKeyToggleBtn = gtk_button_new_with_label("显示");
    gtk_button_set_relief(GTK_BUTTON(this->aiKeyToggleBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->aiKeyToggleBtn, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiKeyToggleBtn), "ai-chip-btn");
    g_signal_connect(this->aiKeyToggleBtn, "clicked",
                     G_CALLBACK(+[](GtkButton* b, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         self->aiKeyVisible = !self->aiKeyVisible;
                         gtk_entry_set_visibility(GTK_ENTRY(self->aiKeyEntry), self->aiKeyVisible);
                         gtk_button_set_label(b, self->aiKeyVisible ? "隐藏" : "显示");
                     }),
                     this);
    gtk_box_pack_start(GTK_BOX(this->aiKeyRow), keyLbl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->aiKeyRow), this->aiKeyEntry, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(this->aiKeyRow), this->aiKeyToggleBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->aiConfigBox), this->aiKeyRow, FALSE, FALSE, 0);

    this->aiKeyHintLabel = gtk_label_new("密钥采用 Windows DPAPI 本机加密保存，绝不明文落盘。");
    gtk_label_set_xalign(GTK_LABEL(this->aiKeyHintLabel), 0.0f);
    gtk_label_set_line_wrap(GTK_LABEL(this->aiKeyHintLabel), TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiKeyHintLabel), "ai-cfg-hint");
    gtk_box_pack_start(GTK_BOX(this->aiConfigBox), this->aiKeyHintLabel, FALSE, FALSE, 0);

    // One-click speed/quality model preset chips (fills entries explicitly; user clicks Save to apply)
    this->aiSpeedPresetBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(5, refWin));
    g_signal_connect(this->aiSpeedPresetBox, "destroy",
                     G_CALLBACK(+[](GtkWidget*, gpointer sp) {
                         static_cast<AcademicTranslatePopover*>(sp)->aiSpeedPresetBox = nullptr;
                     }),
                     this);
    gtk_widget_set_no_show_all(this->aiSpeedPresetBox, TRUE);
    gtk_widget_hide(this->aiSpeedPresetBox);
    gtk_box_pack_start(GTK_BOX(this->aiConfigBox), this->aiSpeedPresetBox, FALSE, FALSE, 0);

    this->aiAdvancedToggleBtn = gtk_button_new_with_label("高级参数（地址 / 双模型覆盖）▸");
    gtk_button_set_relief(GTK_BUTTON(this->aiAdvancedToggleBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->aiAdvancedToggleBtn, FALSE);
    gtk_widget_set_halign(this->aiAdvancedToggleBtn, GTK_ALIGN_START);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiAdvancedToggleBtn), "ai-adv-toggle");
    auto onAdvToggle = +[](GtkButton* b, gpointer sp) {
        auto* self = static_cast<AcademicTranslatePopover*>(sp);
        self->aiAdvancedOpen = !self->aiAdvancedOpen;
        gtk_button_set_label(b, self->aiAdvancedOpen ? "高级参数（地址 / 双模型覆盖）▾"
                                                     : "高级参数（地址 / 双模型覆盖）▸");
        gtk_widget_set_visible(self->aiAdvancedBox, self->aiAdvancedOpen);
        self->updateOverlayPlacement();
    };
    g_signal_connect(this->aiAdvancedToggleBtn, "clicked", G_CALLBACK(onAdvToggle), this);
    gtk_box_pack_start(GTK_BOX(this->aiConfigBox), this->aiAdvancedToggleBtn, FALSE, FALSE, 0);

    this->aiAdvancedBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(4, refWin));
    auto makeAdvRow = [&](const char* lblText, GtkWidget*& entryOut, const char* placeholder) -> GtkWidget* {
        GtkWidget* r = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(5, refWin));
        GtkWidget* l = gtk_label_new(lblText);
        gtk_label_set_xalign(GTK_LABEL(l), 0.0f);
        gtk_widget_set_size_request(l, StudioDpi::dp(58, refWin), -1);
        gtk_style_context_add_class(gtk_widget_get_style_context(l), "ai-cfg-lbl");
        entryOut = gtk_entry_new();
        gtk_entry_set_placeholder_text(GTK_ENTRY(entryOut), placeholder);
        gtk_style_context_add_class(gtk_widget_get_style_context(entryOut), "translate-cfg-entry");
        gtk_box_pack_start(GTK_BOX(r), l, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(r), entryOut, TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(this->aiAdvancedBox), r, FALSE, FALSE, 0);
        return l;
    };
    this->aiBaseRowLabel = makeAdvRow("API 地址", this->aiBaseEntry, "留空使用预设默认地址");
    g_signal_connect(this->aiBaseRowLabel, "destroy",
                     G_CALLBACK(+[](GtkWidget*, gpointer sp) {
                         static_cast<AcademicTranslatePopover*>(sp)->aiBaseRowLabel = nullptr;
                     }),
                     this);
    makeAdvRow("文本模型", this->aiTextModelEntry, "留空使用预设默认文本模型");
    makeAdvRow("视觉模型", this->aiVisionModelEntry, "留空使用预设默认视觉模型");
    gtk_widget_show_all(this->aiAdvancedBox);
    gtk_widget_set_no_show_all(this->aiAdvancedBox, TRUE);
    gtk_widget_hide(this->aiAdvancedBox);
    gtk_box_pack_start(GTK_BOX(this->aiConfigBox), this->aiAdvancedBox, FALSE, FALSE, 0);

    GtkWidget* cfgActRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(6, refWin));
    this->aiTestBtn = gtk_button_new_with_label("测试连接");
    gtk_button_set_relief(GTK_BUTTON(this->aiTestBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->aiTestBtn, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiTestBtn), "ai-chip-btn");
    g_signal_connect(this->aiTestBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         static_cast<AcademicTranslatePopover*>(sp)->testAiConnectionNow();
                     }),
                     this);

    this->aiCliLoginBtn = gtk_button_new_with_label("扫码登录");
    gtk_button_set_relief(GTK_BUTTON(this->aiCliLoginBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->aiCliLoginBtn, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiCliLoginBtn), "ai-chip-btn");
    gtk_widget_set_tooltip_text(this->aiCliLoginBtn, "打开终端启动豆包 CLI 扫码登录");
    g_signal_connect(this->aiCliLoginBtn, "destroy",
                     G_CALLBACK(+[](GtkWidget*, gpointer sp) {
                         static_cast<AcademicTranslatePopover*>(sp)->aiCliLoginBtn = nullptr;
                     }),
                     this);
    g_signal_connect(this->aiCliLoginBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         const std::string customCmd =
                                 self->aiBaseEntry ? gtk_entry_get_text(GTK_ENTRY(self->aiBaseEntry)) : "";
                         std::string err;
                         const bool ok = AcademicTranslate::AcpCliClient::launchInteractiveLogin(customCmd, err);
                         if (self->aiTestStatusLabel) {
                             GtkStyleContext* sc = gtk_widget_get_style_context(self->aiTestStatusLabel);
                             if (ok) {
                                 gtk_style_context_remove_class(sc, "status-err");
                                 gtk_style_context_add_class(sc, "status-ok");
                                 gtk_label_set_text(GTK_LABEL(self->aiTestStatusLabel),
                                                    "已打开终端窗口，请用豆包 App 扫码登录后点击「测试连接」。");
                                 gtk_widget_set_tooltip_text(self->aiTestStatusLabel, nullptr);
                             } else {
                                 gtk_style_context_remove_class(sc, "status-ok");
                                 gtk_style_context_add_class(sc, "status-err");
                                 const std::string msg = err.empty() ? "无法启动扫码登录终端。" : err;
                                 gtk_label_set_text(GTK_LABEL(self->aiTestStatusLabel), msg.c_str());
                                 gtk_widget_set_tooltip_text(self->aiTestStatusLabel, msg.c_str());
                             }
                             gtk_widget_show(self->aiTestStatusLabel);
                         }
                         self->updateOverlayPlacement();
                     }),
                     this);
    gtk_widget_set_no_show_all(this->aiCliLoginBtn, TRUE);
    gtk_widget_hide(this->aiCliLoginBtn);

    this->aiTestStatusLabel = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(this->aiTestStatusLabel), 0.0f);
    gtk_label_set_line_wrap(GTK_LABEL(this->aiTestStatusLabel), TRUE);
    gtk_label_set_line_wrap_mode(GTK_LABEL(this->aiTestStatusLabel), PANGO_WRAP_WORD_CHAR);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiTestStatusLabel), "ai-test-status");

    this->aiSaveCfgBtn = gtk_button_new_with_label("保存配置");
    gtk_widget_set_can_focus(this->aiSaveCfgBtn, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiSaveCfgBtn), "translate-primary-btn");
    g_signal_connect(this->aiSaveCfgBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         self->saveAiConfigFromUi();
                         std::string miss;
                         if (self->hasUsableAiConfig(&miss)) {
                             const bool backToTrans = self->configOpenedFromTranslate;
                             self->configOpenedFromTranslate = false;
                             if (backToTrans) {
                                 self->panelMode = PanelMode::Translate;
                             }
                             self->setAiConfigDrawerVisible(false);
                             self->aiStatusText = "配置已加密保存";
                             if (self->aiStatusLabel) {
                                 gtk_label_set_text(GTK_LABEL(self->aiStatusLabel), self->aiStatusText.c_str());
                                 gtk_widget_show(self->aiStatusLabel);
                             }
                             if (backToTrans && !self->currentCleanedText.empty()) {
                                 self->executeCurrentTranslation(/*bypassCache=*/true, /*fetchOnlineDictExtra=*/false);
                             }
                         } else if (self->aiTestStatusLabel) {
                             gtk_label_set_text(GTK_LABEL(self->aiTestStatusLabel), miss.c_str());
                             gtk_widget_show(self->aiTestStatusLabel);
                         }
                     }),
                     this);

    gtk_box_pack_start(GTK_BOX(cfgActRow), this->aiTestBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(cfgActRow), this->aiCliLoginBtn, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(cfgActRow), this->aiSaveCfgBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->aiConfigBox), cfgActRow, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->aiConfigBox), this->aiTestStatusLabel, FALSE, FALSE, 0);

    gtk_widget_show_all(this->aiConfigBox);
    if (this->aiCliLoginBtn) {
        gtk_widget_hide(this->aiCliLoginBtn);
    }
    gtk_widget_set_no_show_all(this->aiTestStatusLabel, TRUE);
    gtk_widget_hide(this->aiTestStatusLabel);
    gtk_stack_add_named(GTK_STACK(this->aiSubViewStack), this->aiConfigBox, "config");

    // 2. Context card (coverage spectrum strip + home chips / selection quote + chips / vision thumbnail + chips)
    this->aiContextBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(5, refWin));

    // 2.0 Interactive page coverage & annotation spectrum heatmap strip
    this->aiCoverageStripBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(3, refWin));
    GtkWidget* stripHdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(4, refWin));
    GtkWidget* stripLbl = gtk_label_new("文档光谱 · 蓝=AI已读  琥珀=有批注");
    gtk_label_set_xalign(GTK_LABEL(stripLbl), 0.0f);
    gtk_style_context_add_class(gtk_widget_get_style_context(stripLbl), "translate-source-meta");
    this->aiCoverageSummaryLbl = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(this->aiCoverageSummaryLbl), 1.0f);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiCoverageSummaryLbl), "translate-source-meta");
    gtk_box_pack_start(GTK_BOX(stripHdr), stripLbl, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(stripHdr), this->aiCoverageSummaryLbl, FALSE, FALSE, 0);

    this->aiCoverageStripArea = gtk_drawing_area_new();
    gtk_widget_set_size_request(this->aiCoverageStripArea, -1, StudioDpi::dp(16, refWin));
    gtk_widget_add_events(this->aiCoverageStripArea, GDK_BUTTON_PRESS_MASK | GDK_POINTER_MOTION_MASK |
                                                             GDK_LEAVE_NOTIFY_MASK);
    g_signal_connect(
            this->aiCoverageStripArea, "draw",
            G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer sp) -> gboolean {
                auto* self = static_cast<AcademicTranslatePopover*>(sp);
                if (!self || !self->control || !self->control->getDocument()) return FALSE;
                Document* doc = self->control->getDocument();
                const double ww = gtk_widget_get_allocated_width(w);
                const double hh = gtk_widget_get_allocated_height(w);
                if (ww < 16.0 || hh < 6.0) return FALSE;
                const bool dark = self->mainWindow && self->mainWindow->isDarkTheme();

                std::vector<bool> hasAnnot;
                doc->lock_shared();
                const size_t nPages = doc->getPageCount();
                hasAnnot.reserve(nPages);
                for (size_t i = 0; i < nPages; ++i) {
                    auto pg = doc->getPage(i);
                    hasAnnot.push_back(pg && (pg->isAnnotated() || !pg->getTextMarkups().empty() ||
                                              !pg->getStickyNotes().empty()));
                }
                doc->unlock_shared();
                if (nPages == 0) return FALSE;

                const size_t curIdx = (self->mainWindow && self->mainWindow->getXournal())
                                              ? self->mainWindow->getXournal()->getCurrentPage()
                                              : self->currentPageIdx;
                const size_t buckets = std::min<size_t>(nPages, 60);
                const double gap = (buckets > 30) ? 1.0 : 2.0;
                const double barH = std::max(6.0, hh - 6.0);
                const double barY = 1.0;
                const double segW =
                        std::max(1.5, (ww - gap * static_cast<double>(buckets - 1)) / static_cast<double>(buckets));

                for (size_t b = 0; b < buckets; ++b) {
                    const size_t sIdx = (b * nPages) / buckets;
                    const size_t eIdx = std::max(sIdx + 1, ((b + 1) * nPages) / buckets);
                    bool bAi = false;
                    bool bAnn = false;
                    bool bCur = false;
                    for (size_t p = sIdx; p < eIdx && p < nPages; ++p) {
                        if (self->aiAnalyzedPages1Based.count(p + 1) != 0) bAi = true;
                        if (hasAnnot[p]) bAnn = true;
                        if (p == curIdx) bCur = true;
                    }
                    const double bx = static_cast<double>(b) * (segW + gap);
                    drawRoundedRectPath(cr, bx, barY, segW, barH, std::min(2.5, segW * 0.4));
                    if (bAi) {
                        cairo_set_source_rgb(cr, dark ? 0x5E / 255.0 : 0x29 / 255.0,
                                             dark ? 0x97 / 255.0 : 0x5F / 255.0,
                                             dark ? 1.0 : 0xCF / 255.0);
                    } else if (bAnn) {
                        cairo_set_source_rgb(cr, 0xF5 / 255.0, 0x9E / 255.0, 0x0B / 255.0);
                    } else {
                        cairo_set_source_rgb(cr, dark ? 0x2C / 255.0 : 0xE2 / 255.0,
                                             dark ? 0x35 / 255.0 : 0xE8 / 255.0,
                                             dark ? 0x45 / 255.0 : 0xF0 / 255.0);
                    }
                    cairo_fill(cr);

                    // Amber crown strip when a page is BOTH AI-analyzed and user-annotated
                    if (bAi && bAnn) {
                        cairo_rectangle(cr, bx, barY, segW, 2.5);
                        cairo_set_source_rgb(cr, 0xF5 / 255.0, 0x9E / 255.0, 0x0B / 255.0);
                        cairo_fill(cr);
                    }
                    // Current page indicator triangle below segment
                    if (bCur) {
                        const double mx = bx + segW * 0.5;
                        cairo_move_to(cr, mx, barY + barH + 1.0);
                        cairo_line_to(cr, mx - 3.0, hh);
                        cairo_line_to(cr, mx + 3.0, hh);
                        cairo_close_path(cr);
                        cairo_set_source_rgb(cr, dark ? 0x93 / 255.0 : 0x1E / 255.0,
                                             dark ? 0xC5 / 255.0 : 0x3A / 255.0,
                                             dark ? 1.0 : 0x8A / 255.0);
                        cairo_fill(cr);
                    }
                }
                return FALSE;
            }),
            this);
    g_signal_connect(this->aiCoverageStripArea, "motion-notify-event",
                     G_CALLBACK(+[](GtkWidget* w, GdkEventMotion* ev, gpointer sp) -> gboolean {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         if (!self || !ev || !self->control || !self->control->getDocument()) return FALSE;
                         const double ww = std::max(1.0, static_cast<double>(gtk_widget_get_allocated_width(w)));
                         Document* doc = self->control->getDocument();
                         doc->lock_shared();
                         const size_t nPages = doc->getPageCount();
                         size_t p1 = 0;
                         bool ann = false;
                         if (nPages > 0) {
                             const size_t idx = std::min<size_t>(
                                     nPages - 1, static_cast<size_t>(std::clamp(ev->x / ww, 0.0, 0.9999) *
                                                                     static_cast<double>(nPages)));
                             p1 = idx + 1;
                             if (auto pg = doc->getPage(idx)) {
                                 ann = pg->isAnnotated() || !pg->getTextMarkups().empty() ||
                                       !pg->getStickyNotes().empty();
                             }
                         }
                         doc->unlock_shared();
                         if (p1 >= 1) {
                             const bool aiDone = self->aiAnalyzedPages1Based.count(p1) != 0;
                             std::string tip = "第 " + std::to_string(p1) + " 页";
                             if (ann) tip += " · 含批注";
                             if (aiDone) tip += " · AI 已读";
                             tip += "（点击跳转）";
                             gtk_widget_set_tooltip_text(w, tip.c_str());
                         }
                         return FALSE;
                     }),
                     this);
    g_signal_connect(this->aiCoverageStripArea, "button-press-event",
                     G_CALLBACK(+[](GtkWidget* w, GdkEventButton* ev, gpointer sp) -> gboolean {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         if (!self || !ev || ev->button != 1) return FALSE;
                         const size_t nPages = self->getCurrentDocPageCount();
                         const double ww = std::max(1.0, static_cast<double>(gtk_widget_get_allocated_width(w)));
                         if (nPages == 0) return FALSE;
                         const size_t p1 = std::min<size_t>(
                                 nPages, static_cast<size_t>(std::clamp(ev->x / ww, 0.0, 0.9999) *
                                                             static_cast<double>(nPages)) +
                                                 1);
                         const size_t targetIdx = p1 - 1;
                         const bool alreadyOnVisiblePage =
                                 self->mainWindow && self->mainWindow->getXournal() &&
                                 self->mainWindow->getXournal()->getCurrentPage() == targetIdx &&
                                 self->mainWindow->getXournal()->isPageVisible(targetIdx, nullptr);
                         if (!alreadyOnVisiblePage) {
                             self->jumpToDocumentPage(p1);
                         }
                         gtk_widget_queue_draw(w);
                         return TRUE;
                     }),
                     this);

    gtk_widget_set_margin_bottom(this->aiCoverageStripBox, StudioDpi::dp(4, refWin));
    gtk_box_pack_start(GTK_BOX(this->aiCoverageStripBox), stripHdr, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->aiCoverageStripBox), this->aiCoverageStripArea, FALSE, FALSE, 0);
    gtk_widget_show_all(this->aiCoverageStripBox);
    gtk_box_pack_start(GTK_BOX(this->aiContextBox), this->aiCoverageStripBox, FALSE, FALSE, 0);

    auto makeChip = [&](const char* label, bool primary, GCallback cb, gpointer data) -> GtkWidget* {
        GtkWidget* b = gtk_button_new_with_label(label);
        gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(b, FALSE);
        gtk_style_context_add_class(gtk_widget_get_style_context(b), primary ? "ai-chip-primary" : "ai-chip-btn");
        g_signal_connect(b, "clicked", cb, data);
        return b;
    };

    // 2a. Home chips (Fast Summary + Deep Map-Reduce Summary + Page Explain + Region Capture)
    this->aiHomeChipsBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(5, refWin));
    gtk_box_pack_start(
            GTK_BOX(this->aiHomeChipsBox),
            makeChip("✦ 快速导读", true,
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         static_cast<AcademicTranslatePopover*>(sp)->triggerAiDocSummary();
                     }),
                     this),
            TRUE, TRUE, 0);
    gtk_box_pack_start(
            GTK_BOX(this->aiHomeChipsBox),
            makeChip("深度导读", false,
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         static_cast<AcademicTranslatePopover*>(sp)->triggerAiDeepDocSummary();
                     }),
                     this),
            TRUE, TRUE, 0);
    gtk_box_pack_start(
            GTK_BOX(this->aiHomeChipsBox),
            makeChip("本页精讲", false,
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         static_cast<AcademicTranslatePopover*>(sp)->triggerAiPageSummary();
                     }),
                     this),
            TRUE, TRUE, 0);
    gtk_box_pack_start(
            GTK_BOX(this->aiHomeChipsBox),
            makeChip("框选提问", false,
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         if (self->mainWindow) {
                             self->dismissPanelForRegionCaptureIfBlocking();
                             self->mainWindow->startAiRegionCaptureMode();
                         }
                     }),
                     this),
            TRUE, TRUE, 0);
    gtk_widget_show_all(this->aiHomeChipsBox);
    gtk_widget_set_no_show_all(this->aiHomeChipsBox, TRUE);
    gtk_box_pack_start(GTK_BOX(this->aiContextBox), this->aiHomeChipsBox, FALSE, FALSE, 0);

    // 2b. Selection quote strip + quick chips
    this->aiSelQuoteBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(4, refWin));
    this->aiSelQuoteLabel = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(this->aiSelQuoteLabel), 0.0f);
    gtk_label_set_line_wrap(GTK_LABEL(this->aiSelQuoteLabel), TRUE);
    gtk_label_set_line_wrap_mode(GTK_LABEL(this->aiSelQuoteLabel), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_lines(GTK_LABEL(this->aiSelQuoteLabel), 2);
    gtk_label_set_ellipsize(GTK_LABEL(this->aiSelQuoteLabel), PANGO_ELLIPSIZE_END);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiSelQuoteLabel), "ai-quote-strip");
    gtk_box_pack_start(GTK_BOX(this->aiSelQuoteBox), this->aiSelQuoteLabel, FALSE, FALSE, 0);

    this->aiSelChipsBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(5, refWin));
    gtk_box_pack_start(
            GTK_BOX(this->aiSelChipsBox),
            makeChip("✦ 直接解答", true,
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         self->sendAiUserPrompt("请直接解答或深入解析这段内容，给出清晰步骤与结论。",
                                                AcademicTranslate::AiTaskKind::SelectionExplain, {},
                                                "直接解答选中内容");
                     }),
                     this),
            TRUE, TRUE, 0);
    gtk_box_pack_start(
            GTK_BOX(this->aiSelChipsBox),
            makeChip("∑ 推导逻辑", false,
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         self->sendAiUserPrompt("请补充这段内容省略的推导步骤或内在逻辑链条。",
                                                AcademicTranslate::AiTaskKind::SelectionExplain, {},
                                                "补充推导步骤与逻辑");
                     }),
                     this),
            TRUE, TRUE, 0);
    gtk_box_pack_start(
            GTK_BOX(this->aiSelChipsBox),
            makeChip("讲通俗点", false,
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         self->sendAiUserPrompt("请用通俗直白的大白话解释这段话的核心意思，去掉晦涩表述。",
                                                AcademicTranslate::AiTaskKind::SelectionExplain, {},
                                                "用通俗语言解释");
                     }),
                     this),
            TRUE, TRUE, 0);
    gtk_box_pack_start(
            GTK_BOX(this->aiSelChipsBox),
            makeChip("🔍 符号溯源", false,
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         static_cast<AcademicTranslatePopover*>(sp)->triggerAiSymbolGenealogy();
                     }),
                     this),
            TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(this->aiSelQuoteBox), this->aiSelChipsBox, FALSE, FALSE, 0);
    gtk_widget_show_all(this->aiSelQuoteBox);
    gtk_widget_set_no_show_all(this->aiSelQuoteBox, TRUE);
    gtk_widget_hide(this->aiSelQuoteBox);
    gtk_box_pack_start(GTK_BOX(this->aiContextBox), this->aiSelQuoteBox, FALSE, FALSE, 0);

    // 2c. Vision thumbnail preview + action chips
    this->aiVisionPreviewBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(5, refWin));
    GtkWidget* thumbOverlay = gtk_overlay_new();
    GtkWidget* thumbWrap = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(thumbWrap), "ai-thumb-card");
    this->aiVisionThumbArea = gtk_drawing_area_new();
    gtk_widget_set_size_request(this->aiVisionThumbArea, StudioDpi::dp(150, refWin), StudioDpi::dp(88, refWin));
    gtk_widget_set_hexpand(this->aiVisionThumbArea, TRUE);
    g_signal_connect(
            this->aiVisionThumbArea, "draw",
            G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer sp) -> gboolean {
                auto* self = static_cast<AcademicTranslatePopover*>(sp);
                const double ww = gtk_widget_get_allocated_width(w);
                const double hh = gtk_widget_get_allocated_height(w);
                if (!self->aiThumbPixbuf) return FALSE;
                const int pw = gdk_pixbuf_get_width(self->aiThumbPixbuf);
                const int ph = gdk_pixbuf_get_height(self->aiThumbPixbuf);
                if (pw <= 0 || ph <= 0) return FALSE;
                const double sc = std::min((ww - 6.0) / pw, (hh - 6.0) / ph);
                const double dw = pw * sc;
                const double dh = ph * sc;
                const double dx = (ww - dw) * 0.5;
                const double dy = (hh - dh) * 0.5;
                cairo_save(cr);
                drawRoundedRectPath(cr, dx, dy, dw, dh, 6.0);
                cairo_clip(cr);
                cairo_translate(cr, dx, dy);
                cairo_scale(cr, sc, sc);
                gdk_cairo_set_source_pixbuf(cr, self->aiThumbPixbuf, 0.0, 0.0);
                cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
                cairo_paint(cr);
                cairo_restore(cr);
                drawRoundedRectPath(cr, dx, dy, dw, dh, 6.0);
                cairo_set_source_rgba(cr, 0.16, 0.27, 0.45, 0.16);
                cairo_set_line_width(cr, 1.0);
                cairo_stroke(cr);
                return FALSE;
            }),
            this);
    gtk_box_pack_start(GTK_BOX(thumbWrap), this->aiVisionThumbArea, TRUE, TRUE, 0);
    gtk_container_add(GTK_CONTAINER(thumbOverlay), thumbWrap);
    GtkWidget* recaptureBtn = makeChip("↻ 重框", false,
                                       G_CALLBACK(+[](GtkButton*, gpointer sp) {
                                           auto* self = static_cast<AcademicTranslatePopover*>(sp);
                                           if (self->mainWindow) {
                                               self->dismissPanelForRegionCaptureIfBlocking();
                                               self->mainWindow->startAiRegionCaptureMode();
                                           }
                                       }),
                                       this);
    gtk_widget_set_halign(recaptureBtn, GTK_ALIGN_END);
    gtk_widget_set_valign(recaptureBtn, GTK_ALIGN_START);
    gtk_widget_set_margin_top(recaptureBtn, StudioDpi::dp(6, refWin));
    gtk_widget_set_margin_end(recaptureBtn, StudioDpi::dp(6, refWin));
    gtk_overlay_add_overlay(GTK_OVERLAY(thumbOverlay), recaptureBtn);
    gtk_box_pack_start(GTK_BOX(this->aiVisionPreviewBox), thumbOverlay, FALSE, FALSE, 0);

    this->aiVisionChipsBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(4, refWin));
    gtk_box_pack_start(
            GTK_BOX(this->aiVisionChipsBox),
            makeChip("⛶ OCR", true,
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         std::string pendingImg = self->aiPendingImageB64;
                         std::string fallbackTxt = self->currentRawText;
                         const size_t pIdx = self->currentPageIdx;
                         const size_t pdfNr = self->currentPdfPageNr;
                         const XojPdfRectangle rect = self->currentAnchorRect;
                         self->aiPendingImageB64.clear();
                         self->updateAiThumbPixbuf("");
                         self->refreshAiContextUi();
                         self->startIndependentOcr(pIdx, pdfNr, pendingImg, fallbackTxt, rect);
                     }),
                     this),
            TRUE, TRUE, 0);
    gtk_box_pack_start(
            GTK_BOX(this->aiVisionChipsBox),
            makeChip("∑ 公式", false,
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         std::string pendingImg = self->aiPendingImageB64;
                         self->sendAiUserPrompt("请清晰解析截图中的公式或图表，说明各项含义与核心结论。",
                                                AcademicTranslate::AiTaskKind::VisionAsk, pendingImg,
                                                "解析截图中的公式与图表");
                     }),
                     this),
            TRUE, TRUE, 0);
    gtk_box_pack_start(
            GTK_BOX(this->aiVisionChipsBox),
            makeChip("检查手写", false,
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         std::string pendingImg = self->aiPendingImageB64;
                         self->sendAiUserPrompt(
                                 "请结合原题检查截图中的手写演算步骤：如果有错请直接指出哪一行出错、原因以及正确解法；若全对请给出肯定与简要复核。",
                                 AcademicTranslate::AiTaskKind::VisionAsk, pendingImg,
                                 "结合原题检查手写演算步骤");
                     }),
                     this),
            TRUE, TRUE, 0);
    gtk_box_pack_start(
            GTK_BOX(this->aiVisionChipsBox),
            makeChip("LaTeX", false,
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         std::string pendingImg = self->aiPendingImageB64;
                         self->sendAiUserPrompt("请把截图里的公式或文字准确识别并输出为干净的 LaTeX 源码（用 $$ 包裹公式块）。",
                                                AcademicTranslate::AiTaskKind::VisionAsk, pendingImg,
                                                "识别并提取 LaTeX 源码");
                     }),
                     this),
            TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(this->aiVisionPreviewBox), this->aiVisionChipsBox, FALSE, FALSE, 0);
    gtk_widget_show_all(this->aiVisionPreviewBox);
    gtk_widget_set_no_show_all(this->aiVisionPreviewBox, TRUE);
    gtk_widget_hide(this->aiVisionPreviewBox);
    gtk_box_pack_start(GTK_BOX(this->aiContextBox), this->aiVisionPreviewBox, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(this->aiMainChatBox), this->aiContextBox, FALSE, FALSE, 0);

    // 2.5 Independent OCR result card (never clears or interrupts ongoing AI multi-turn chat)
    this->ocrCardBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(5, refWin));
    gtk_style_context_add_class(gtk_widget_get_style_context(this->ocrCardBox), "ai-sel-quote-box");

    GtkWidget* ocrHdrRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(4, refWin));
    GtkWidget* ocrTitleLbl = gtk_label_new("⛶ OCR 提取结果");
    gtk_label_set_xalign(GTK_LABEL(ocrTitleLbl), 0.0f);
    gtk_style_context_add_class(gtk_widget_get_style_context(ocrTitleLbl), "ai-user-badge");
    gtk_box_pack_start(GTK_BOX(ocrHdrRow), ocrTitleLbl, FALSE, FALSE, 0);

    this->ocrStatusLabel = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(this->ocrStatusLabel), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(this->ocrStatusLabel), PANGO_ELLIPSIZE_END);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->ocrStatusLabel), "translate-source-meta");
    gtk_box_pack_start(GTK_BOX(ocrHdrRow), this->ocrStatusLabel, TRUE, TRUE, 0);

    this->ocrReflowBtn = gtk_button_new_with_label("整理断行");
    gtk_button_set_relief(GTK_BUTTON(this->ocrReflowBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->ocrReflowBtn, FALSE);
    gtk_widget_set_tooltip_text(this->ocrReflowBtn, "按需合并 PDF 跨行断句，或切回保留原始换行");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->ocrReflowBtn), "translate-footer-btn");
    auto onOcrReflow = +[](GtkButton*, gpointer sp) {
        auto* self = static_cast<AcademicTranslatePopover*>(sp);
        if (self->ocrRawText.empty()) return;
        self->ocrShowingCleaned = !self->ocrShowingCleaned;
        self->ocrResultText = self->ocrShowingCleaned
                                      ? AcademicTranslate::cleanAcademicText(self->ocrRawText).cleanedText
                                      : self->ocrRawText;
        self->refreshOcrCardUi();
    };
    g_signal_connect(this->ocrReflowBtn, "clicked", G_CALLBACK(onOcrReflow), this);
    gtk_box_pack_end(GTK_BOX(ocrHdrRow), this->ocrReflowBtn, FALSE, FALSE, 0);

    GtkWidget* ocrCloseBtn = gtk_button_new_with_label("×");
    gtk_button_set_relief(GTK_BUTTON(ocrCloseBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(GTK_WIDGET(ocrCloseBtn), FALSE);
    gtk_widget_set_tooltip_text(ocrCloseBtn, "关闭 OCR 结果卡片（不影响下方 AI 对话）");
    gtk_style_context_add_class(gtk_widget_get_style_context(ocrCloseBtn), "translate-footer-btn");
    auto onOcrClose = +[](GtkButton*, gpointer sp) {
        auto* self = static_cast<AcademicTranslatePopover*>(sp);
        self->ocrEngine.cancel();
        self->ocrActive = false;
        self->ocrRunning = false;
        self->ocrSourcePage.reset();
        self->ocrPendingImageB64.clear();
        self->ocrStatusTooltip.clear();
        self->applyPanelModeUi();
        self->refreshOcrCardUi();
        self->updateOverlayPlacement();
    };
    g_signal_connect(ocrCloseBtn, "clicked", G_CALLBACK(onOcrClose), this);
    gtk_box_pack_end(GTK_BOX(ocrHdrRow), ocrCloseBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->ocrCardBox), ocrHdrRow, FALSE, FALSE, 0);

    GtkWidget* ocrScroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(ocrScroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(ocrScroll), StudioDpi::dp(58, refWin));
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(ocrScroll), StudioDpi::dp(150, refWin));
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(ocrScroll), TRUE);
    this->ocrResultView = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(this->ocrResultView), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(this->ocrResultView), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(this->ocrResultView), FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->ocrResultView), "ai-transcript-view");
    this->ocrResultBuffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(this->ocrResultView));
    gtk_container_add(GTK_CONTAINER(ocrScroll), this->ocrResultView);
    gtk_box_pack_start(GTK_BOX(this->ocrCardBox), ocrScroll, FALSE, FALSE, 0);

    GtkWidget* ocrBtnRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(4, refWin));
    this->ocrCopyBtn = gtk_button_new_with_label("复制");
    gtk_button_set_relief(GTK_BUTTON(this->ocrCopyBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->ocrCopyBtn, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->ocrCopyBtn), "translate-footer-btn");
    auto onOcrCopy = +[](GtkButton*, gpointer sp) {
        auto* self = static_cast<AcademicTranslatePopover*>(sp);
        if (!self->ocrResultText.empty()) {
            gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), self->ocrResultText.c_str(),
                                   static_cast<gint>(self->ocrResultText.size()));
            self->ocrStatusText = "已复制 OCR 文本";
            self->refreshOcrCardUi();
        }
    };
    g_signal_connect(this->ocrCopyBtn, "clicked", G_CALLBACK(onOcrCopy), this);
    gtk_box_pack_start(GTK_BOX(ocrBtnRow), this->ocrCopyBtn, FALSE, FALSE, 0);

    this->ocrSendToAiBtn = gtk_button_new_with_label("发往 AI 追问");
    gtk_button_set_relief(GTK_BUTTON(this->ocrSendToAiBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->ocrSendToAiBtn, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->ocrSendToAiBtn), "translate-footer-btn");
    auto onOcrSendToAi = +[](GtkButton*, gpointer sp) {
        auto* self = static_cast<AcademicTranslatePopover*>(sp);
        if (self->aiStreaming || self->ocrResultText.empty()) {
            return;
        }
        const std::string body = self->ocrResultText;
        self->currentPageIdx = self->ocrPageIdx;
        self->currentPdfPageNr = self->ocrPdfPageNr;
        self->currentAnchorRect = self->ocrAnchorRect;
        self->currentRawText = body;
        self->currentCleanedText = AcademicTranslate::cleanAcademicText(body).cleanedText;
        self->aiContextSnippet.clear();
        self->aiPendingImageB64.clear();
        self->updateAiThumbPixbuf("");
        self->refreshAiContextUi();
        self->sendAiUserPrompt("请解析以下提取出的文字内容：\n" + body,
                               AcademicTranslate::AiTaskKind::SelectionExplain, {}, "解析 OCR 提取内容");
    };
    g_signal_connect(this->ocrSendToAiBtn, "clicked", G_CALLBACK(onOcrSendToAi), this);
    gtk_box_pack_start(GTK_BOX(ocrBtnRow), this->ocrSendToAiBtn, FALSE, FALSE, 0);

    this->ocrCloudBtn = gtk_button_new_with_label("云端重识");
    gtk_button_set_relief(GTK_BUTTON(this->ocrCloudBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->ocrCloudBtn, FALSE);
    gtk_widget_set_tooltip_text(this->ocrCloudBtn, "当 PDF 内嵌公式或文字层有乱码时，改用云端视觉模型重新识别");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->ocrCloudBtn), "translate-footer-btn");
    auto onOcrCloudRetry = +[](GtkButton*, gpointer sp) {
        auto* self = static_cast<AcademicTranslatePopover*>(sp);
        if (self->ocrRunning) return;
        Document* doc = self->control ? self->control->getDocument() : nullptr;
        PageRef livePage;
        size_t liveIdx = npos;
        size_t livePdfNr = npos;
        if (doc) {
            std::shared_lock<Document> docLock(*doc);
            livePage = self->ocrSourcePage.lock();
            if (livePage) {
                liveIdx = doc->indexOf(livePage);
                if (liveIdx != npos) {
                    livePdfNr = livePage->getPdfPageNr();
                }
            }
        }
        if (!livePage || liveIdx == npos) {
            self->ocrPendingImageB64.clear();
            self->ocrStatusText = "原选区所在页面已删除或已变更，请重新框选识别。";
            self->ocrStatusTooltip = self->ocrStatusText;
            self->refreshOcrCardUi();
            return;
        }
        self->ocrPageIdx = liveIdx;
        self->ocrPdfPageNr = livePdfNr;
        std::string b64 = self->renderOcrRegionPng(livePage, self->ocrAnchorRect);
        if (b64.empty()) {
            self->ocrStatusText = "选区截图失败，请重新框选后再试。";
            self->ocrStatusTooltip = self->ocrStatusText;
            self->refreshOcrCardUi();
            return;
        }
        self->startIndependentOcr(liveIdx, livePdfNr, b64, self->ocrRawText, self->ocrAnchorRect);
    };
    g_signal_connect(this->ocrCloudBtn, "clicked", G_CALLBACK(onOcrCloudRetry), this);
    gtk_box_pack_start(GTK_BOX(ocrBtnRow), this->ocrCloudBtn, FALSE, FALSE, 0);

    this->ocrInsertBtn = gtk_button_new_with_label("插入画布");
    gtk_widget_set_can_focus(this->ocrInsertBtn, FALSE);
    gtk_widget_set_tooltip_text(this->ocrInsertBtn, "按测算包围盒与背景亮度插入当前页并自动选中（Ctrl+Z 可撤销）");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->ocrInsertBtn), "translate-primary-btn");
    auto onOcrInsert = +[](GtkButton*, gpointer sp) {
        auto* self = static_cast<AcademicTranslatePopover*>(sp);
        if (self->ocrResultText.empty()) {
            return;
        }
        Document* doc = self->control ? self->control->getDocument() : nullptr;
        size_t targetIdx = npos;
        if (doc) {
            std::shared_lock<Document> docLock(*doc);
            if (PageRef livePage = self->ocrSourcePage.lock()) {
                targetIdx = doc->indexOf(livePage);
            }
        }
        if (targetIdx == npos) {
            self->ocrStatusText = "原选区所在页面已删除或已变更，无法插入画布。";
            self->ocrStatusTooltip = self->ocrStatusText;
            self->refreshOcrCardUi();
            if (self->mainWindow) {
                self->mainWindow->showQuickToolToast("原选区所在页面已删除，无法插入文本框", Color{0xFFF59E0BU}, false);
            }
            return;
        }
        self->insertTextToCanvas(self->ocrResultText, targetIdx, self->ocrAnchorRect, true, &self->ocrSourcePage);
    };
    g_signal_connect(this->ocrInsertBtn, "clicked", G_CALLBACK(onOcrInsert), this);
    gtk_box_pack_end(GTK_BOX(ocrBtnRow), this->ocrInsertBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->ocrCardBox), ocrBtnRow, FALSE, FALSE, 0);

    gtk_widget_show_all(this->ocrCardBox);
    gtk_widget_set_no_show_all(this->ocrCardBox, TRUE);
    gtk_widget_hide(this->ocrCardBox);
    gtk_box_pack_start(GTK_BOX(this->aiMainChatBox), this->ocrCardBox, FALSE, FALSE, 0);

    // 3. Status line (model / streaming state)
    this->aiStatusLabel = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(this->aiStatusLabel), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(this->aiStatusLabel), PANGO_ELLIPSIZE_END);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiStatusLabel), "translate-source-meta");
    gtk_widget_set_no_show_all(this->aiStatusLabel, TRUE);
    gtk_widget_hide(this->aiStatusLabel);
    gtk_box_pack_start(GTK_BOX(this->aiMainChatBox), this->aiStatusLabel, FALSE, FALSE, 0);

    // 4. Rich formatted multi-turn transcript
    this->aiTranscriptScroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(this->aiTranscriptScroll), GTK_POLICY_NEVER,
                                   GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(this->aiTranscriptScroll),
                                               StudioDpi::dp(210, refWin));
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(this->aiTranscriptScroll),
                                               StudioDpi::dp(420, refWin));
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(this->aiTranscriptScroll), TRUE);

    this->aiTranscriptView = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(this->aiTranscriptView), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(this->aiTranscriptView), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(this->aiTranscriptView), FALSE);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(this->aiTranscriptView), StudioDpi::dp(2, refWin));
    gtk_text_view_set_right_margin(GTK_TEXT_VIEW(this->aiTranscriptView), StudioDpi::dp(4, refWin));
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiTranscriptView), "ai-transcript-view");
    this->aiTranscriptBuffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(this->aiTranscriptView));
    ensureAiTextTags(this->aiTranscriptBuffer);
    // Allow clicking inline [P.x] citations directly in the AI reply to jump + pulse-highlight!
    gtk_widget_add_events(this->aiTranscriptView, GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK);
    auto onTranscriptRelease = +[](GtkWidget* tv, GdkEventButton* ev, gpointer sp) -> gboolean {
        auto* self = static_cast<AcademicTranslatePopover*>(sp);
        if (!self || !ev || ev->button != 1) return FALSE;
        GtkTextBuffer* buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(tv));
        if (!buf) return FALSE;
        // Don't hijack drag text selections
        if (gtk_text_buffer_get_has_selection(buf)) return FALSE;
        gint bx = 0;
        gint by = 0;
        gtk_text_view_window_to_buffer_coords(GTK_TEXT_VIEW(tv), GTK_TEXT_WINDOW_WIDGET,
                                              static_cast<gint>(ev->x), static_cast<gint>(ev->y), &bx, &by);
        GtkTextIter iter;
        if (!gtk_text_view_get_iter_at_location(GTK_TEXT_VIEW(tv), &iter, bx, by)) return FALSE;
        GtkTextTag* refTag = gtk_text_tag_table_lookup(gtk_text_buffer_get_tag_table(buf), "ai_page_ref");
        if (!refTag || !gtk_text_iter_has_tag(&iter, refTag)) return FALSE;
        GtkTextIter st = iter;
        GtkTextIter en = iter;
        if (!gtk_text_iter_starts_tag(&st, refTag)) gtk_text_iter_backward_to_tag_toggle(&st, refTag);
        if (!gtk_text_iter_ends_tag(&en, refTag)) gtk_text_iter_forward_to_tag_toggle(&en, refTag);
        gchar* tok = gtk_text_buffer_get_text(buf, &st, &en, FALSE);
        if (tok) {
            std::string s(tok);
            g_free(tok);
            std::string digits;
            for (char c: s) {
                if (isAsciiDigit(c)) digits.push_back(c);
            }
            if (!digits.empty()) {
                try {
                    const size_t p1 = static_cast<size_t>(std::stoul(digits));
                    if (p1 >= 1) {
                        self->jumpToDocumentPage(p1);
                        return TRUE;
                    }
                } catch (...) {
                }
            }
        }
        return FALSE;
    };
    g_signal_connect(this->aiTranscriptView, "button-release-event", G_CALLBACK(onTranscriptRelease), this);
    gtk_container_add(GTK_CONTAINER(this->aiTranscriptScroll), this->aiTranscriptView);
    connectTranscriptScrollWatcher(this->aiTranscriptScroll);
    gtk_box_pack_start(GTK_BOX(this->aiMainChatBox), this->aiTranscriptScroll, TRUE, TRUE, 0);

    // 5. Clickable [↗ P.x] jump chip row
    this->aiPageJumpBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(4, refWin));
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiPageJumpBox), "ai-page-jump-row");
    gtk_widget_set_no_show_all(this->aiPageJumpBox, TRUE);
    gtk_widget_hide(this->aiPageJumpBox);
    gtk_box_pack_start(GTK_BOX(this->aiMainChatBox), this->aiPageJumpBox, FALSE, FALSE, 0);

    // 5.5 Hand-drawn multimodal ink prompt pad (packed right above the text input row)
    this->inkPromptPad = std::make_unique<AcademicTranslate::InkPromptPad>(refWin);
    this->inkPromptPad->setDarkMode(this->mainWindow && this->mainWindow->isDarkTheme());
    this->inkPromptPad->setOnInkChanged([this](bool /*hasInkNow*/) {
        if (!this->aliveToken || !*this->aliveToken) return;
        this->syncAiInkToggleButtonUi();
    });
    this->inkPromptPad->setOnSubmitRequested([this]() {
        if (!this->aliveToken || !*this->aliveToken || this->aiStreaming) return;
        this->submitAiPromptFromUi();
    });
    this->inkPromptPad->setOnCloseRequested([this]() {
        if (!this->aliveToken || !*this->aliveToken) return;
        if (this->inkPromptPad) {
            this->inkPromptPad->setVisible(false);
        }
        this->syncAiInkToggleButtonUi();
        if (this->mainWindow) {
            this->mainWindow->ensureRightAiDrawerHealthyWidth();
        }
        this->updateOverlayPlacement();
    });
    this->inkPromptPad->setOnToolModeChanged([this](bool isEraser) {
        if (!this->aliveToken || !*this->aliveToken || !this->mainWindow) return;
        if (this->mainWindow->isReaderMode()) {
            const ToolType next = isEraser ? TOOL_ERASER : this->mainWindow->getLastSmartInkDrawTool();
            this->mainWindow->setSmartInkToolType(next);
        } else if (this->control && this->control->getToolHandler() && this->control->getActionDatabase()) {
            ToolHandler* th = this->control->getToolHandler();
            ToolType next = TOOL_ERASER;
            if (!isEraser) {
                next = th->getLastWritingToolType();
                if (next != TOOL_PEN && next != TOOL_HIGHLIGHTER) {
                    next = TOOL_PEN;
                }
            }
            this->control->getActionDatabase()->fireChangeActionState(Action::SELECT_TOOL, next);
        }
    });
    gtk_box_pack_start(GTK_BOX(this->aiMainChatBox), this->inkPromptPad->getWidget(), FALSE, FALSE, 0);

    // 6. Follow-up input bar + Ink toggle + Send / Stop button
    this->aiInputRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(6, refWin));
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiInputRow), "ai-input-row");
    this->aiInkToggleBtn = gtk_button_new_with_label("✍");
    gtk_widget_set_can_focus(this->aiInkToggleBtn, FALSE);
    gtk_widget_set_tooltip_text(this->aiInkToggleBtn, "手写提问板（直接用数位笔书写问题与公式）");
    {
        GtkStyleContext* inkSc = gtk_widget_get_style_context(this->aiInkToggleBtn);
        gtk_style_context_add_class(inkSc, "ai-chip-btn");
        gtk_style_context_add_class(inkSc, "ai-ink-toggle-btn");
    }
    g_signal_connect(this->aiInkToggleBtn, "destroy",
                     G_CALLBACK(+[](GtkWidget*, gpointer sp) {
                         static_cast<AcademicTranslatePopover*>(sp)->aiInkToggleBtn = nullptr;
                     }),
                     this);
    g_signal_connect(this->aiInkToggleBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         if (!self->aliveToken || !*self->aliveToken) return;
                         if (self->currentProviderSupportsVision()) {
                             if (self->inkPromptPad) {
                                 const bool nextVis = !self->inkPromptPad->isVisible();
                                 if (nextVis && self->mainWindow) {
                                     const bool isEr = self->mainWindow->isReaderMode()
                                                               ? (self->mainWindow->getSmartInkToolType() == TOOL_ERASER)
                                                               : (self->control && self->control->getToolHandler() &&
                                                                  self->control->getToolHandler()->getToolType() ==
                                                                          TOOL_ERASER);
                                     self->inkPromptPad->setEraserMode(isEr);
                                 }
                                 self->inkPromptPad->setVisible(nextVis);
                                 self->syncAiInkToggleButtonUi();
                                 if (self->mainWindow) {
                                     self->mainWindow->ensureRightAiDrawerHealthyWidth();
                                 }
                                 self->updateOverlayPlacement();
                             }
                         } else {
                             const bool openedKb = AcademicTranslate::InkPromptPad::tryToggleWindowsTouchKeyboard();
                             self->focusAiPromptInput();
                             if (!openedKb) {
                                 self->aiStatusText =
                                         "当前为纯文本模型，切至本地豆包 CLI / 硅基流动 / 千问 / Gemini 可启用公式手写提问板。";
                                 self->refreshAiStreamingControls();
                                 self->updateOverlayPlacement();
                             }
                         }
                     }),
                     this);

    // Adaptive 1..4-line wrapped composer (never scrolls horizontally, never inflates GtkPaned min width)
    this->aiPromptWrap = gtk_overlay_new();
    gtk_widget_set_hexpand(this->aiPromptWrap, TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiPromptWrap), "ai-prompt-wrap");

    this->aiPromptScroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(this->aiPromptScroll), GTK_POLICY_EXTERNAL, GTK_POLICY_EXTERNAL);
    gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(this->aiPromptScroll), FALSE);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(this->aiPromptScroll), FALSE);
    gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(this->aiPromptScroll), GTK_SHADOW_NONE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiPromptScroll), "ai-prompt-scroll");

    this->aiPromptView = gtk_text_view_new();
    this->aiPromptBuffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(this->aiPromptView));
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(this->aiPromptView), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_accepts_tab(GTK_TEXT_VIEW(this->aiPromptView), FALSE);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(this->aiPromptView), StudioDpi::dp(9, refWin));
    gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(this->aiPromptView), StudioDpi::dp(9, refWin));
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(this->aiPromptView), StudioDpi::dp(12, refWin));
    gtk_text_view_set_right_margin(GTK_TEXT_VIEW(this->aiPromptView), StudioDpi::dp(12, refWin));
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiPromptView), "ai-prompt-textview");
    gtk_container_add(GTK_CONTAINER(this->aiPromptScroll), this->aiPromptView);
    gtk_container_add(GTK_CONTAINER(this->aiPromptWrap), this->aiPromptScroll);

    this->aiPromptPlaceholderLbl = gtk_label_new("输入追问，回车发送（Shift+回车换行）");
    gtk_label_set_xalign(GTK_LABEL(this->aiPromptPlaceholderLbl), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(this->aiPromptPlaceholderLbl), PANGO_ELLIPSIZE_END);
    gtk_widget_set_halign(this->aiPromptPlaceholderLbl, GTK_ALIGN_FILL);
    gtk_widget_set_valign(this->aiPromptPlaceholderLbl, GTK_ALIGN_CENTER);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiPromptPlaceholderLbl), "ai-prompt-placeholder");
    gtk_overlay_add_overlay(GTK_OVERLAY(this->aiPromptWrap), this->aiPromptPlaceholderLbl);
    gtk_overlay_set_overlay_pass_through(GTK_OVERLAY(this->aiPromptWrap), this->aiPromptPlaceholderLbl, TRUE);

    this->lastAiPromptReqH = StudioDpi::dp(36, refWin);
    gtk_widget_set_size_request(this->aiPromptScroll, -1, this->lastAiPromptReqH);

    g_signal_connect(this->aiPromptBuffer, "changed",
                     G_CALLBACK(+[](GtkTextBuffer*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         if (!self->aliveToken || !*self->aliveToken) return;
                         self->updateAiPromptPlaceholderVisibility();
                         self->updateAiPromptHeight();
                     }),
                     this);
    g_signal_connect(this->aiPromptView, "preedit-changed",
                     G_CALLBACK(+[](GtkTextView*, gchar* preedit, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         if (!self->aliveToken || !*self->aliveToken) return;
                         self->aiPromptImePreeditActive = (preedit != nullptr && *preedit != '\0');
                         self->updateAiPromptPlaceholderVisibility();
                         self->updateAiPromptHeight();
                     }),
                     this);
    g_signal_connect(this->aiPromptView, "size-allocate",
                     G_CALLBACK(+[](GtkWidget*, GdkRectangle* alloc, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         if (!self->aliveToken || !*self->aliveToken || !alloc) return;
                         if (std::abs(alloc->width - self->lastAiPromptAllocW) >= 4) {
                             self->lastAiPromptAllocW = alloc->width;
                             self->updateAiPromptHeight();
                         }
                     }),
                     this);
    g_signal_connect(this->aiPromptView, "focus-in-event",
                     G_CALLBACK(+[](GtkWidget*, GdkEventFocus*, gpointer sp) -> gboolean {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         if (self->aiPromptWrap) {
                             gtk_style_context_add_class(gtk_widget_get_style_context(self->aiPromptWrap), "focused");
                         }
                         return FALSE;
                     }),
                     this);
    g_signal_connect(this->aiPromptView, "focus-out-event",
                     G_CALLBACK(+[](GtkWidget*, GdkEventFocus*, gpointer sp) -> gboolean {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         self->aiPromptImePreeditActive = false;
                         self->updateAiPromptPlaceholderVisibility();
                         if (self->aiPromptWrap) {
                             gtk_style_context_remove_class(gtk_widget_get_style_context(self->aiPromptWrap),
                                                            "focused");
                         }
                         return FALSE;
                     }),
                     this);
    g_signal_connect(this->aiPromptView, "key-press-event",
                     G_CALLBACK(+[](GtkWidget*, GdkEventKey* ev, gpointer sp) -> gboolean {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         if (!ev || !self->aliveToken || !*self->aliveToken) return FALSE;
                         // Never intercept Enter while IME composition preedit is active.
                         if (self->aiPromptImePreeditActive) {
                             return FALSE;
                         }
                         if (ev->keyval == GDK_KEY_Return || ev->keyval == GDK_KEY_KP_Enter) {
                             if ((ev->state & GDK_SHIFT_MASK) != 0) {
                                 return FALSE;
                             }
                             if (!self->aiStreaming) {
                                 self->submitAiPromptFromUi();
                             }
                             return TRUE;
                         }
                         return FALSE;
                     }),
                     this);

    this->aiSendStopBtn = gtk_button_new_with_label("发送");
    gtk_widget_set_can_focus(this->aiSendStopBtn, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiSendStopBtn), "translate-primary-btn");
    g_signal_connect(this->aiSendStopBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         if (self->aiStreaming) {
                             self->engine.cancel();
                             self->cancelAiStreamFormatTimer();
                             self->aiStreaming = false;
                             self->aiStreamingReasoning.clear();
                             std::string stoppedText;
                             if (!self->aiStreamingDraft.empty()) {
                                 stoppedText = self->aiStreamingDraft + "\n（已停止）";
                                 self->aiHistory.push_back({"assistant", stoppedText, {}, {}});
                                 self->aiLastResponseText = self->aiStreamingDraft;
                                 self->aiStreamingDraft.clear();
                                 self->aiHistoryDirtyForArchive = true;
                                 self->archiveOrSyncCurrentAiThread();
                             }
                             self->aiStatusText = "已停止生成";
                             self->refreshAiStreamingControls();
                             self->applyPanelModeUi();
                             if (!stoppedText.empty()) {
                                 self->finalizeAiStreamingTranscript(self->aiTranscriptBuffer, stoppedText);
                             } else {
                                 self->aiStreamBufferPrimed = false;
                                 self->renderFormattedAiTranscript(self->aiTranscriptBuffer, false);
                             }
                             if (self->dockedAiBuffer) {
                                 self->renderFormattedAiTranscript(self->dockedAiBuffer, false);
                             }
                             return;
                         }
                         self->submitAiPromptFromUi();
                     }),
                     this);
    gtk_widget_set_valign(this->aiInkToggleBtn, GTK_ALIGN_END);
    gtk_widget_set_valign(this->aiSendStopBtn, GTK_ALIGN_END);
    gtk_box_pack_start(GTK_BOX(this->aiInputRow), this->aiInkToggleBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->aiInputRow), this->aiPromptWrap, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(this->aiInputRow), this->aiSendStopBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->aiMainChatBox), this->aiInputRow, FALSE, FALSE, 0);

    // 7. Action footer
    this->aiFooterBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(4, refWin));
    this->aiCopyBtn = gtk_button_new_with_label("复制");
    gtk_button_set_relief(GTK_BUTTON(this->aiCopyBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->aiCopyBtn, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiCopyBtn), "translate-footer-btn");
    g_signal_connect(this->aiCopyBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         if (!self->aiLastResponseText.empty()) {
                             gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD),
                                                    self->aiLastResponseText.c_str(),
                                                    static_cast<gint>(self->aiLastResponseText.size()));
                             if (self->aiStatusLabel) {
                                 gtk_label_set_text(GTK_LABEL(self->aiStatusLabel), "已复制最新回答");
                                 gtk_widget_show(self->aiStatusLabel);
                             }
                         }
                     }),
                     this);

    this->aiClearBtn = gtk_button_new_with_label("清空对话");
    gtk_button_set_relief(GTK_BUTTON(this->aiClearBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->aiClearBtn, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiClearBtn), "translate-footer-btn");
    g_signal_connect(this->aiClearBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         static_cast<AcademicTranslatePopover*>(sp)->resetAiConversation(true);
                     }),
                     this);

    this->aiSaveNoteBtn = gtk_button_new_with_label("✦ 钉在页边");
    gtk_widget_set_can_focus(this->aiSaveNoteBtn, FALSE);
    gtk_widget_set_tooltip_text(this->aiSaveNoteBtn, "将当前 AI 解析钉为对应公式/题目的页边星光锚点");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiSaveNoteBtn), "translate-primary-btn");
    g_signal_connect(this->aiSaveNoteBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         if (!self->aiLastResponseText.empty()) {
                             self->saveTextToStickyNote(self->aiLastResponseText, self->currentCleanedText,
                                                        "添加 AI 页边锚点", false);
                             if (self->aiStatusLabel) {
                                 gtk_label_set_text(GTK_LABEL(self->aiStatusLabel), "已钉为本页星光锚点 ✦");
                                 gtk_widget_show(self->aiStatusLabel);
                             }
                             self->refreshAiCoverageStrip();
                         }
                     }),
                     this);

    this->aiInsertCanvasBtn = gtk_button_new_with_label("插入画布");
    gtk_button_set_relief(GTK_BUTTON(this->aiInsertCanvasBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->aiInsertCanvasBtn, FALSE);
    gtk_widget_set_tooltip_text(this->aiInsertCanvasBtn, "将最新识别/回答内容作为可编辑文本框插入当前页（Ctrl+Z 可撤销）");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiInsertCanvasBtn), "translate-footer-btn");
    g_signal_connect(this->aiInsertCanvasBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         if (!self->aiLastResponseText.empty()) {
                             self->insertTextToCanvas(self->aiLastResponseText);
                         }
                     }),
                     this);

    gtk_box_pack_start(GTK_BOX(this->aiFooterBox), this->aiCopyBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->aiFooterBox), this->aiClearBtn, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(this->aiFooterBox), this->aiSaveNoteBtn, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(this->aiFooterBox), this->aiInsertCanvasBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->aiMainChatBox), this->aiFooterBox, FALSE, FALSE, 0);

    gtk_widget_show_all(this->aiMainChatBox);
    gtk_widget_set_no_show_all(this->aiStatusLabel, TRUE);
    gtk_widget_set_no_show_all(this->aiPageJumpBox, TRUE);
    gtk_stack_add_named(GTK_STACK(this->aiSubViewStack), this->aiMainChatBox, "chat");
    buildAiHistoryPage(refWin);
    gtk_widget_show(this->aiSubViewStack);
    gtk_widget_show(this->aiBodyBox);
}

void AcademicTranslatePopover::buildDockedPanel() {
    // Legacy separate dockedPanel retired in V10: single unified card handles both floating & docked modes.
}

void AcademicTranslatePopover::applyPanelModeUi(bool allowTransition) {
    const bool isAi = (this->panelMode == PanelMode::AiAssistant);
    this->syncingUi = true;
    if (this->btnTabTranslate) gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(this->btnTabTranslate), !isAi);
    if (this->btnTabAi) gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(this->btnTabAi), isAi);
    if (this->dockedTabTranslate) gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(this->dockedTabTranslate), !isAi);
    if (this->dockedTabAi) gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(this->dockedTabAi), isAi);
    this->syncingUi = false;

    const bool isOffline = this->control && this->control->getSettings() &&
                           this->control->getSettings()->getTranslateConfig().provider == "offline_local";
    if (this->btnModeChip) gtk_widget_set_visible(this->btnModeChip, !isAi && isOffline);
    if (this->btnAiProviderChip) gtk_widget_set_visible(this->btnAiProviderChip, isAi || !isOffline);
    if (this->btnFontScale) gtk_widget_set_visible(this->btnFontScale, isAi);
    if (this->btnAiHistory) {
        gtk_widget_set_visible(this->btnAiHistory, isAi);
        GtkStyleContext* hsc = gtk_widget_get_style_context(this->btnAiHistory);
        if (isAi && this->aiHistoryOpen) gtk_style_context_add_class(hsc, "active");
        else gtk_style_context_remove_class(hsc, "active");
        gtk_widget_queue_draw(this->btnAiHistory);
    }
    if (this->headerTitleLabel) {
        const char* cur = gtk_label_get_text(GTK_LABEL(this->headerTitleLabel));
        gtk_widget_set_visible(this->headerTitleLabel, !isAi && cur && *cur);
    }
    const int stackDur = (!allowTransition || isReduceMotionEnabled()) ? 0 : 130;
    if (this->bodyModeStack) {
        gtk_stack_set_transition_duration(GTK_STACK(this->bodyModeStack), stackDur);
        gtk_stack_set_visible_child_name(GTK_STACK(this->bodyModeStack), isAi ? "ai" : "translate");
    }
    if (this->translateBodyBox) gtk_widget_set_visible(this->translateBodyBox, TRUE);
    if (this->aiBodyBox) gtk_widget_set_visible(this->aiBodyBox, TRUE);
    if (isAi) {
        const bool hasKey = hasUsableAiConfig(nullptr);
        const bool showConfig = this->aiConfigOpen;
        const bool showHistory = !showConfig && this->aiHistoryOpen;
        const bool showWelcome =
                !showConfig && !showHistory && !hasKey && this->aiHistory.empty() && !this->aiStreaming &&
                !this->ocrActive;
        const bool hideBody = showConfig || showHistory || showWelcome;
        const bool hasTurns = !this->aiHistory.empty() || this->aiStreaming;
        const bool showTranscript = !hideBody && (this->pinnedRight || hasTurns);
        const bool showFooter = !hideBody && !this->aiStreaming && !this->aiHistory.empty();
        if (this->aiSubViewStack) {
            gtk_stack_set_transition_duration(GTK_STACK(this->aiSubViewStack), stackDur);
            const char* pageName =
                    showConfig ? "config" : (showHistory ? "history" : (showWelcome ? "welcome" : "chat"));
            gtk_stack_set_visible_child_name(GTK_STACK(this->aiSubViewStack), pageName);
        }
        if (this->aiContextBox) gtk_widget_set_visible(this->aiContextBox, !hideBody);
        if (this->ocrCardBox) gtk_widget_set_visible(this->ocrCardBox, !showConfig && this->ocrActive);
        if (this->aiTranscriptScroll) gtk_widget_set_visible(this->aiTranscriptScroll, showTranscript);
        if (this->aiPageJumpBox) {
            gtk_widget_set_visible(this->aiPageJumpBox, !hideBody && !this->aiLastResponseText.empty() &&
                                                                !extractPageAnchors(this->aiLastResponseText).empty());
        }
        if (this->aiInputRow) gtk_widget_set_visible(this->aiInputRow, !hideBody);
        if (this->aiFooterBox) gtk_widget_set_visible(this->aiFooterBox, showFooter);
        if (this->aiStatusLabel) {
            gtk_widget_set_visible(this->aiStatusLabel, !hideBody && !this->aiStatusText.empty());
        }
        refreshAiContextUi();
        refreshAiCoverageStrip();
        // Preserve scroll anchor & avoid interrupting an active incremental stream when toggling panel UI.
        if (!this->aiStreaming || !this->aiStreamBufferPrimed) {
            renderAndPreserveTranscriptScroll(this->aiTranscriptScroll, this->aiTranscriptView,
                                              this->aiTranscriptBuffer, this->aiStreaming);
        }
    }
    if (this->dockedTranslateBox) gtk_widget_set_visible(this->dockedTranslateBox, !isAi);
    if (this->dockedAiBox) gtk_widget_set_visible(this->dockedAiBox, isAi);
    if (isAi) {
        refreshAiContextUi();
        if (this->dockedAiBuffer) {
            renderFormattedAiTranscript(this->dockedAiBuffer, this->aiStreaming);
        }
    }
    updateAiProviderChip();
    refreshAiStreamingControls();
    updateOverlayPlacement();
}

void AcademicTranslatePopover::applyAiProviderConfigUi(const AcademicTranslate::AiProviderPreset& p) {
    const std::string pid = p.id ? p.id : "";
    const bool isLocalAcp = (pid == "local_acp");
    const bool keySens = !isLocalAcp && (p.requiresKey || pid == "custom_openai");

    if (this->aiKeyEntry) {
        gtk_widget_set_sensitive(this->aiKeyEntry, keySens);
    }
    if (this->aiKeyToggleBtn) {
        gtk_widget_set_sensitive(this->aiKeyToggleBtn, keySens);
    }

    if (isLocalAcp) {
        if (this->aiKeyHintLabel) {
            gtk_label_set_text(
                    GTK_LABEL(this->aiKeyHintLabel),
                    "免填 API Key · 自动调用本机已登录的豆包 CLI（或兼容 ACP v1 的本地 CLI），直接消耗账号额度。");
            gtk_widget_show(this->aiKeyHintLabel);
        }
        if (this->aiBaseRowLabel) {
            gtk_label_set_text(GTK_LABEL(this->aiBaseRowLabel), "CLI 路径");
        }
        if (this->aiBaseEntry) {
            gtk_entry_set_placeholder_text(GTK_ENTRY(this->aiBaseEntry),
                                           "留空自动探测本机 doubao CLI；可填自定义 ACP 命令");
        }
        if (this->aiTextModelEntry) {
            gtk_entry_set_placeholder_text(GTK_ENTRY(this->aiTextModelEntry),
                                           "留空自动路由（快槽 DeepSeek Flash / 推理 DeepSeek Pro）");
        }
        if (this->aiVisionModelEntry) {
            gtk_entry_set_placeholder_text(GTK_ENTRY(this->aiVisionModelEntry),
                                           "留空自动路由（Qwen 4 Max 多模态）");
        }
        if (this->aiCliLoginBtn) {
            gtk_widget_show(this->aiCliLoginBtn);
        }
    } else {
        if (this->aiBaseRowLabel) {
            gtk_label_set_text(GTK_LABEL(this->aiBaseRowLabel), "API 地址");
        }
        if (this->aiBaseEntry) {
            gtk_entry_set_placeholder_text(GTK_ENTRY(this->aiBaseEntry), p.defaultBaseUrl);
        }
        if (this->aiTextModelEntry) {
            gtk_entry_set_placeholder_text(GTK_ENTRY(this->aiTextModelEntry), p.defaultTextModel);
        }
        if (this->aiVisionModelEntry) {
            gtk_entry_set_placeholder_text(GTK_ENTRY(this->aiVisionModelEntry),
                                           p.supportsVision ? p.defaultVisionModel : "此预设仅支持纯文本");
        }
        if (this->aiKeyHintLabel) {
            if (!p.requiresKey && pid == "ollama") {
                gtk_label_set_text(GTK_LABEL(this->aiKeyHintLabel),
                                   "本地 Ollama 端口免填 Key，需本机已启动 Ollama 服务。");
            } else if (!p.supportsVision) {
                gtk_label_set_text(GTK_LABEL(this->aiKeyHintLabel),
                                   "提示：DeepSeek 官方接口暂不支持看图；框选公式建议选硅基流动。");
            } else {
                gtk_label_set_text(GTK_LABEL(this->aiKeyHintLabel),
                                   "密钥采用 Windows DPAPI 本机加密保存，绝不明文落盘。");
            }
            gtk_widget_show(this->aiKeyHintLabel);
        }
        if (this->aiCliLoginBtn) {
            gtk_widget_hide(this->aiCliLoginBtn);
        }
    }
}

void AcademicTranslatePopover::syncAiConfigUiFromSettings() {
    if (!this->control || !this->control->getSettings()) return;
    const auto& cfg = this->control->getSettings()->getTranslateConfig();
    const auto& preset = AcademicTranslate::findAiProviderPreset(cfg.aiProvider);

    this->syncingUi = true;
    this->draftHttpBase = cfg.aiApiBase;
    this->draftHttpTextModel = cfg.aiTextModel;
    this->draftHttpVisionModel = cfg.aiVisionModel;
    this->draftCliCommand = cfg.aiCliCommand;
    this->draftCliTextModel = cfg.aiCliTextModel;
    this->draftCliVisionModel = cfg.aiCliVisionModel;
    this->lastShownAiProvider = preset.id ? preset.id : "";
    const bool isLocalAcp = (this->lastShownAiProvider == "local_acp");

    gtk_combo_box_set_active_id(GTK_COMBO_BOX(this->aiProviderCombo), preset.id);
    gtk_entry_set_text(GTK_ENTRY(this->aiBaseEntry),
                       isLocalAcp ? this->draftCliCommand.c_str() : this->draftHttpBase.c_str());
    gtk_entry_set_text(GTK_ENTRY(this->aiTextModelEntry),
                       isLocalAcp ? this->draftCliTextModel.c_str() : this->draftHttpTextModel.c_str());
    gtk_entry_set_text(GTK_ENTRY(this->aiVisionModelEntry),
                       isLocalAcp ? this->draftCliVisionModel.c_str() : this->draftHttpVisionModel.c_str());

    std::string plainKey;
    if (!cfg.aiApiKeyEnc.empty() && TranslateCrypto::decryptSecret(cfg.aiApiKeyEnc, plainKey)) {
        gtk_entry_set_text(GTK_ENTRY(this->aiKeyEntry), plainKey.c_str());
        TranslateCrypto::secureZero(plainKey);
    } else {
        gtk_entry_set_text(GTK_ENTRY(this->aiKeyEntry), "");
        if (this->aiTestStatusLabel) {
            gtk_label_set_text(GTK_LABEL(this->aiTestStatusLabel), "");
            gtk_widget_hide(this->aiTestStatusLabel);
        }
    }
    applyAiProviderConfigUi(preset);
    if (std::string(preset.id) == "custom_openai") {
        this->aiAdvancedOpen = true;
    }
    gtk_widget_set_visible(this->aiAdvancedBox, this->aiAdvancedOpen);
    if (this->aiAdvancedToggleBtn) {
        gtk_button_set_label(GTK_BUTTON(this->aiAdvancedToggleBtn),
                             this->aiAdvancedOpen ? "高级参数（地址 / 双模型覆盖）▾"
                                                  : "高级参数（地址 / 双模型覆盖）▸");
    }
    this->syncingUi = false;
    refreshAiSpeedPresetsForProvider(preset.id);
}

void AcademicTranslatePopover::refreshAiSpeedPresetsForProvider(const std::string& providerId) {
    if (!this->aliveToken || !*this->aliveToken || !this->aiSpeedPresetBox ||
        !GTK_IS_CONTAINER(this->aiSpeedPresetBox) || gtk_widget_in_destruction(this->aiSpeedPresetBox)) {
        return;
    }
    clearContainerChildren(this->aiSpeedPresetBox);
    struct SpeedPresetDef {
        std::string label;
        std::string textModel;
        std::string visionModel;
        std::string tip;
    };
    std::vector<SpeedPresetDef> defs;
    if (providerId == "local_acp") {
        const auto cachedModels = AcademicTranslate::AcpCliClient::instance().getCachedModels();
        auto matchModelName = [&cachedModels](const std::vector<const char*>& keywords,
                                              const char* fallback) -> std::string {
            for (const auto& m: cachedModels) {
                const std::string& candidate = !m.name.empty() ? m.name : m.id;
                if (candidate.empty()) continue;
                std::string lower;
                lower.reserve(candidate.size());
                for (unsigned char c: candidate) {
                    lower.push_back(static_cast<char>(std::tolower(c)));
                }
                bool allMatch = true;
                for (const char* kw: keywords) {
                    if (lower.find(kw) == std::string::npos) {
                        allMatch = false;
                        break;
                    }
                }
                if (allMatch) {
                    return candidate;
                }
            }
            return fallback;
        };
        const std::string flashModel = matchModelName({"deepseek", "flash"}, "DeepSeek V4.1 Flash");
        const std::string proModel = matchModelName({"deepseek", "pro"}, "DeepSeek V4 Pro");
        const std::string visionModel = matchModelName({"qwen", "max"}, "Qwen 4 Max");
        defs = {
                {"⚖ 智能自动", "", "", "按任务三槽自动分流，推荐（点「保存配置」生效）"},
                {"⚡ 极速省流", flashModel, visionModel, "极速响应并节省额度（点「保存配置」生效）"},
                {"🧠 深度满血", proModel, visionModel, "更强复杂推理与分析（点「保存配置」生效）"},
        };
    } else if (providerId == "siliconflow") {
        defs = {
                {"⚡ 极速秒回", "Qwen/Qwen2.5-72B-Instruct", "Qwen/Qwen2.5-VL-7B-Instruct",
                 "低延迟高吞吐日常问答与极速 OCR（点「保存配置」生效）"},
                {"⚖ 均衡学术", "Qwen/Qwen2.5-72B-Instruct", "Qwen/Qwen3-VL-32B-Instruct",
                 "快文本 + 高精度公式/手写识别（点「保存配置」生效）"},
                {"🧠 深度旗舰", "deepseek-ai/DeepSeek-V3", "Qwen/Qwen3-VL-32B-Instruct",
                 "更强复杂推理，首字略慢（点「保存配置」生效）"},
        };
    } else if (providerId == "qwen") {
        defs = {
                {"⚡ 极速秒回", "qwen-turbo", "qwen-vl-plus", "极速响应（点「保存配置」生效）"},
                {"🧠 均衡主力", "qwen-plus", "qwen-vl-max", "更高质量学术解析与识图（点「保存配置」生效）"},
        };
    } else if (providerId == "gemini") {
        defs = {
                {"⚡ 极速秒回", "gemini-2.5-flash-lite", "gemini-2.5-flash-lite",
                 "超低首字延迟（点「保存配置」生效）"},
                {"🧠 均衡主力", "gemini-2.5-flash", "gemini-2.5-flash", "综合推理与多模态均衡（点「保存配置」生效）"},
        };
    }
    if (defs.empty()) {
        gtk_widget_hide(this->aiSpeedPresetBox);
        return;
    }
    GtkWidget* lbl = gtk_label_new("速度");
    gtk_style_context_add_class(gtk_widget_get_style_context(lbl), "ai-cfg-lbl");
    gtk_box_pack_start(GTK_BOX(this->aiSpeedPresetBox), lbl, FALSE, FALSE, 0);
    gtk_widget_show(lbl);
    for (const auto& d: defs) {
        GtkWidget* b = gtk_button_new_with_label(d.label.c_str());
        gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(b, FALSE);
        gtk_widget_set_tooltip_text(b, d.tip.c_str());
        gtk_style_context_add_class(gtk_widget_get_style_context(b), "ai-chip-btn");
        struct PresetClickCtx {
            AcademicTranslatePopover* self;
            std::weak_ptr<bool> weakAlive;
            std::string label;
            std::string textModel;
            std::string visionModel;
        };
        auto* ctx = new PresetClickCtx{this, this->aliveToken, d.label, d.textModel, d.visionModel};
        g_signal_connect_data(
                b, "clicked",
                G_CALLBACK(+[](GtkButton*, gpointer cp) {
                    auto* c = static_cast<PresetClickCtx*>(cp);
                    auto alive = c->weakAlive.lock();
                    if (!alive || !*alive) {
                        return;
                    }
                    if (c->self->aiTextModelEntry) {
                        gtk_entry_set_text(GTK_ENTRY(c->self->aiTextModelEntry), c->textModel.c_str());
                    }
                    if (c->self->aiVisionModelEntry) {
                        gtk_entry_set_text(GTK_ENTRY(c->self->aiVisionModelEntry), c->visionModel.c_str());
                    }
                    if (c->self->aiTestStatusLabel) {
                        GtkStyleContext* sc = gtk_widget_get_style_context(c->self->aiTestStatusLabel);
                        gtk_style_context_remove_class(sc, "status-err");
                        gtk_style_context_add_class(sc, "status-ok");
                        const std::string detail = c->textModel.empty() ? "自动三槽路由" : c->textModel;
                        const std::string msg = "已填入「" + c->label + "」预设（" + detail +
                                                "），点击「保存配置」生效。";
                        gtk_label_set_text(GTK_LABEL(c->self->aiTestStatusLabel), msg.c_str());
                        gtk_widget_show(c->self->aiTestStatusLabel);
                    }
                    if (!c->self->pinnedRight) {
                        c->self->updateOverlayPlacement();
                    }
                }),
                ctx, [](gpointer p, GClosure*) { delete static_cast<PresetClickCtx*>(p); }, GConnectFlags(0));
        gtk_box_pack_start(GTK_BOX(this->aiSpeedPresetBox), b, TRUE, TRUE, 0);
        gtk_widget_show(b);
    }
    gtk_widget_show(this->aiSpeedPresetBox);
}

void AcademicTranslatePopover::saveAiConfigFromUi() {
    if (!this->control || !this->control->getSettings()) return;
    Settings* s = this->control->getSettings();
    auto cfg = s->getTranslateConfig();
    if (const char* pid = gtk_combo_box_get_active_id(GTK_COMBO_BOX(this->aiProviderCombo))) {
        cfg.aiProvider = pid;
    }
    const bool isLocalAcp = (cfg.aiProvider == "local_acp");
    const std::string curBase = this->aiBaseEntry ? gtk_entry_get_text(GTK_ENTRY(this->aiBaseEntry)) : "";
    const std::string curText =
            this->aiTextModelEntry ? gtk_entry_get_text(GTK_ENTRY(this->aiTextModelEntry)) : "";
    const std::string curVision =
            this->aiVisionModelEntry ? gtk_entry_get_text(GTK_ENTRY(this->aiVisionModelEntry)) : "";
    if (isLocalAcp) {
        this->draftCliCommand = curBase;
        this->draftCliTextModel = curText;
        this->draftCliVisionModel = curVision;
        cfg.aiCliCommand = curBase;
        cfg.aiCliTextModel = curText;
        cfg.aiCliVisionModel = curVision;
    } else {
        this->draftHttpBase = curBase;
        this->draftHttpTextModel = curText;
        this->draftHttpVisionModel = curVision;
        cfg.aiApiBase = curBase;
        cfg.aiTextModel = curText;
        cfg.aiVisionModel = curVision;
    }
    this->lastShownAiProvider = cfg.aiProvider;
    const std::string rawKey = gtk_entry_get_text(GTK_ENTRY(this->aiKeyEntry));
    if (rawKey.empty()) {
        cfg.aiApiKeyEnc.clear();
    } else {
        const std::string enc = TranslateCrypto::encryptSecret(rawKey);
        if (!enc.empty()) {
            cfg.aiApiKeyEnc = enc;
        }
    }
    s->setTranslateConfig(cfg);
    updateAiProviderChip();
}

bool AcademicTranslatePopover::hasUsableAiConfig(std::string* outMissingReason) const {
    if (!this->control || !this->control->getSettings()) {
        if (outMissingReason) *outMissingReason = "设置未就绪";
        return false;
    }
    const auto& cfg = this->control->getSettings()->getTranslateConfig();
    const auto& preset = AcademicTranslate::findAiProviderPreset(cfg.aiProvider);
    if (!preset.requiresKey) {
        return true;
    }
    std::string key;
    const bool ok = (!cfg.aiApiKeyEnc.empty() && TranslateCrypto::decryptSecret(cfg.aiApiKeyEnc, key) && !key.empty()) ||
                    (!cfg.llmApiKeyEnc.empty() && cfg.aiProvider == cfg.provider &&
                     TranslateCrypto::decryptSecret(cfg.llmApiKeyEnc, key) && !key.empty());
    TranslateCrypto::secureZero(key);
    if (!ok && outMissingReason) {
        *outMissingReason = std::string("请先填写 ") + preset.shortLabel + " 的 API Key";
    }
    return ok;
}

void AcademicTranslatePopover::updateAiProviderChip() {
    if (!this->control || !this->control->getSettings()) return;
    const auto& cfg = this->control->getSettings()->getTranslateConfig();
    const auto& preset = AcademicTranslate::findAiProviderPreset(cfg.aiProvider);
    const bool ready = hasUsableAiConfig(nullptr);
    const std::string label = ready ? std::string(preset.shortLabel) : "配置 API";
    if (this->aiProviderChipLabel) {
        gtk_label_set_text(GTK_LABEL(this->aiProviderChipLabel), label.c_str());
    }
    if (this->aiProviderChipIcon) {
        gtk_widget_queue_draw(this->aiProviderChipIcon);
    }
    if (this->btnAiProviderChip) {
        GtkStyleContext* sc = gtk_widget_get_style_context(this->btnAiProviderChip);
        if (ready) gtk_style_context_remove_class(sc, "needs-key");
        else gtk_style_context_add_class(sc, "needs-key");
    }
    if (this->dockedAiChip) {
        gtk_button_set_label(GTK_BUTTON(this->dockedAiChip), label.c_str());
        GtkStyleContext* sc = gtk_widget_get_style_context(this->dockedAiChip);
        if (ready) gtk_style_context_remove_class(sc, "needs-key");
        else gtk_style_context_add_class(sc, "needs-key");
    }
}

void AcademicTranslatePopover::setAiConfigDrawerVisible(bool show) {
    this->aiConfigOpen = show;
    if (show) {
        this->aiHistoryOpen = false;
        syncAiConfigUiFromSettings();
        if (this->aiTestStatusLabel) {
            gtk_label_set_text(GTK_LABEL(this->aiTestStatusLabel), "");
            gtk_widget_hide(this->aiTestStatusLabel);
        }
    }
    applyPanelModeUi();
}

void AcademicTranslatePopover::testAiConnectionNow() {
    saveAiConfigFromUi();
    if (!this->control || !this->control->getSettings()) return;
    if (this->aiTestStatusLabel) {
        GtkStyleContext* sc = gtk_widget_get_style_context(this->aiTestStatusLabel);
        gtk_style_context_remove_class(sc, "status-ok");
        gtk_style_context_remove_class(sc, "status-err");
        gtk_label_set_text(GTK_LABEL(this->aiTestStatusLabel), "正在测试连接…");
        gtk_widget_show(this->aiTestStatusLabel);
    }
    AcademicTranslate::AiChatRequest req;
    req.config = this->control->getSettings()->getTranslateConfig();
    req.taskKind = AcademicTranslate::AiTaskKind::ConnectionTest;

    std::weak_ptr<bool> weakAlive = this->aliveToken;
    AcademicTranslate::TranslationCallbackBundle cbs;
    cbs.onDone = [this, weakAlive](const std::string& full, bool) {
        auto alive = weakAlive.lock();
        if (!alive || !*alive) return;
        if (this->aiTestStatusLabel) {
            gtk_label_set_text(GTK_LABEL(this->aiTestStatusLabel), full.c_str());
            gtk_widget_set_tooltip_text(this->aiTestStatusLabel, full.c_str());
            GtkStyleContext* sc = gtk_widget_get_style_context(this->aiTestStatusLabel);
            gtk_style_context_remove_class(sc, "status-err");
            gtk_style_context_add_class(sc, "status-ok");
            gtk_widget_show(this->aiTestStatusLabel);
        }
        updateOverlayPlacement();
    };
    cbs.onError = [this, weakAlive](const std::string& err, bool) {
        auto alive = weakAlive.lock();
        if (!alive || !*alive) return;
        std::string firstLine = err;
        if (size_t nl = firstLine.find('\n'); nl != std::string::npos) {
            firstLine = firstLine.substr(0, nl);
        }
        if (this->aiTestStatusLabel) {
            gtk_label_set_text(GTK_LABEL(this->aiTestStatusLabel), firstLine.c_str());
            gtk_widget_set_tooltip_text(this->aiTestStatusLabel, err.c_str());
            GtkStyleContext* sc = gtk_widget_get_style_context(this->aiTestStatusLabel);
            gtk_style_context_remove_class(sc, "status-ok");
            gtk_style_context_add_class(sc, "status-err");
            gtk_widget_show(this->aiTestStatusLabel);
        }
        updateOverlayPlacement();
    };
    this->engine.startAiChat(std::move(req), std::move(cbs));
}

void AcademicTranslatePopover::updateAiThumbPixbuf(const std::string& pngBase64) {
    if (this->aiThumbPixbuf) {
        g_object_unref(this->aiThumbPixbuf);
        this->aiThumbPixbuf = nullptr;
    }
    if (pngBase64.empty()) {
        if (this->aiVisionThumbArea) gtk_widget_queue_draw(this->aiVisionThumbArea);
        if (this->dockedAiVisionThumbArea) gtk_widget_queue_draw(this->dockedAiVisionThumbArea);
        return;
    }
    gsize rawLen = 0;
    guchar* rawBytes = g_base64_decode(pngBase64.c_str(), &rawLen);
    if (rawBytes && rawLen > 0) {
        GdkPixbufLoader* loader = gdk_pixbuf_loader_new();
        if (gdk_pixbuf_loader_write(loader, rawBytes, rawLen, nullptr) &&
            gdk_pixbuf_loader_close(loader, nullptr)) {
            if (GdkPixbuf* pb = gdk_pixbuf_loader_get_pixbuf(loader)) {
                this->aiThumbPixbuf = static_cast<GdkPixbuf*>(g_object_ref(pb));
            }
        }
        g_object_unref(loader);
    }
    g_free(rawBytes);
    if (this->aiVisionThumbArea) gtk_widget_queue_draw(this->aiVisionThumbArea);
    if (this->dockedAiVisionThumbArea) gtk_widget_queue_draw(this->dockedAiVisionThumbArea);
}

void AcademicTranslatePopover::refreshAiContextUi() {
    const bool hasVision = !this->aiPendingImageB64.empty();
    const bool hasSel = !hasVision && !this->currentCleanedText.empty() && !this->lastWasLookupOnly;
    const bool hasTurns = !this->aiHistory.empty() || this->aiStreaming;
    if (this->aiHomeChipsBox) gtk_widget_set_visible(this->aiHomeChipsBox, !hasVision && !hasSel);
    if (this->aiSelQuoteBox) {
        gtk_widget_set_visible(this->aiSelQuoteBox, hasSel);
        if (hasSel && this->aiSelQuoteLabel) {
            const std::string niceQuote = prettifyExtractedPdfQuote(this->currentCleanedText);
            gtk_label_set_text(GTK_LABEL(this->aiSelQuoteLabel), niceQuote.c_str());
            gtk_widget_set_tooltip_text(this->aiSelQuoteLabel, niceQuote.c_str());
            // Collapse quote to 1 crisp line once conversation starts to maximize reading space
            gtk_label_set_lines(GTK_LABEL(this->aiSelQuoteLabel), hasTurns ? 1 : 2);
        }
        if (this->aiSelChipsBox) {
            gtk_widget_set_visible(this->aiSelChipsBox, !hasTurns);
        }
    }
    if (this->aiVisionPreviewBox) {
        gtk_widget_set_visible(this->aiVisionPreviewBox, hasVision);
        if (this->aiVisionChipsBox) {
            gtk_widget_set_visible(this->aiVisionChipsBox, !hasTurns);
        }
    }
    const char* ph = (hasSel || hasVision) ? "输入问题，或直接回车解答选中内容…" : "输入问题，回车发送（Shift+回车换行）";
    setAiPromptPlaceholder(ph);
    if (this->dockedAiQuoteLabel) {
        gtk_widget_set_visible(this->dockedAiQuoteLabel, hasSel);
        if (hasSel) {
            gtk_label_set_text(GTK_LABEL(this->dockedAiQuoteLabel),
                               prettifyExtractedPdfQuote(this->currentCleanedText).c_str());
        }
    }
    if (this->dockedAiVisionWrap) {
        gtk_widget_set_visible(this->dockedAiVisionWrap, hasVision);
    }
}

void AcademicTranslatePopover::refreshAiCoverageStrip() {
    if (this->aiCoverageSummaryLbl) {
        const size_t nPages = getCurrentDocPageCount();
        if (nPages == 0) {
            gtk_label_set_text(GTK_LABEL(this->aiCoverageSummaryLbl), "");
        } else {
            size_t aiCount = 0;
            for (size_t p1: this->aiAnalyzedPages1Based) {
                if (p1 >= 1 && p1 <= nPages) ++aiCount;
            }
            gtk_label_set_text(GTK_LABEL(this->aiCoverageSummaryLbl),
                               ("已读 " + std::to_string(aiCount) + "/" + std::to_string(nPages)).c_str());
        }
    }
    if (this->aiCoverageStripArea) {
        gtk_widget_queue_draw(this->aiCoverageStripArea);
    }
}

void AcademicTranslatePopover::recordAnalyzedPage1(size_t page1Based) {
    if (page1Based == 0) return;
    const size_t nPages = getCurrentDocPageCount();
    if (nPages > 0 && page1Based > nPages) return;
    this->aiAnalyzedPages1Based.insert(page1Based);
    refreshAiCoverageStrip();
}

void AcademicTranslatePopover::recordAnalyzedPages1(const std::vector<size_t>& pages1Based) {
    const size_t nPages = getCurrentDocPageCount();
    for (size_t p1: pages1Based) {
        if (p1 >= 1 && (nPages == 0 || p1 <= nPages)) {
            this->aiAnalyzedPages1Based.insert(p1);
        }
    }
    refreshAiCoverageStrip();
}

void AcademicTranslatePopover::renderFormattedAiTranscript(GtkTextBuffer* buffer, bool streaming) {
    if (!buffer) return;
    ensureAiTextTags(buffer);
    if (buffer == this->aiTranscriptBuffer) {
        this->aiStreamBufferPrimed = false;
    }
    gtk_text_buffer_set_text(buffer, "", 0);
    const size_t maxDocPages = getCurrentDocPageCount();

    GtkTextIter end;
    if (this->aiHistory.empty() && !streaming) {
        const std::string emptyHint =
                !this->aiPendingImageB64.empty()
                        ? "已截取选区（含 PDF 与手写笔迹）。点击上方芯片或直接输入你的问题。"
                        : (!this->currentCleanedText.empty() && !this->lastWasLookupOnly
                                   ? "已附上原文与上下文，点击上方芯片或直接追问。"
                                   : "点击「全文导读」生成带页码跳转的摘要，或「本页精讲」/「框选提问」解析难题与公式。");
        gtk_text_buffer_get_end_iter(buffer, &end);
        gtk_text_buffer_insert_with_tags_by_name(buffer, &end, emptyHint.c_str(), static_cast<gint>(emptyHint.size()),
                                                 "ai_assistant_badge", nullptr);
        return;
    }

    for (size_t i = 0; i < this->aiHistory.size(); ++i) {
        const auto& turn = this->aiHistory[i];
        if (i > 0) {
            gtk_text_buffer_get_end_iter(buffer, &end);
            gtk_text_buffer_insert(buffer, &end, "\n", 1);
        }
        if (turn.role == "user") {
            const bool hasImg = !turn.imagePngBase64.empty() || turn.hadImageAttachment;
            const std::string hdr = !hasImg ? "提问" : "提问（附选区截图）";
            const std::string& shown = turn.displayText.empty() ? turn.text : turn.displayText;
            gtk_text_buffer_get_end_iter(buffer, &end);
            gtk_text_buffer_insert_with_tags_by_name(buffer, &end, hdr.c_str(), static_cast<gint>(hdr.size()),
                                                     "ai_user_badge", nullptr);
            gtk_text_buffer_get_end_iter(buffer, &end);
            gtk_text_buffer_insert(buffer, &end, "\n", 1);
            gtk_text_buffer_get_end_iter(buffer, &end);
            gtk_text_buffer_insert_with_tags_by_name(buffer, &end, shown.c_str(),
                                                     static_cast<gint>(shown.size()), "ai_user_text", nullptr);
            gtk_text_buffer_get_end_iter(buffer, &end);
            gtk_text_buffer_insert(buffer, &end, "\n", 1);
        } else {
            gtk_text_buffer_get_end_iter(buffer, &end);
            gtk_text_buffer_insert_with_tags_by_name(buffer, &end, "✦ 回答", -1, "ai_assistant_badge", nullptr);
            gtk_text_buffer_get_end_iter(buffer, &end);
            gtk_text_buffer_insert(buffer, &end, "\n", 1);
            insertMarkdownBlock(buffer, turn.text, maxDocPages);
            gtk_text_buffer_get_end_iter(buffer, &end);
            gtk_text_buffer_insert(buffer, &end, "\n", 1);
        }
    }

    if (streaming) {
        if (!this->aiHistory.empty()) {
            gtk_text_buffer_get_end_iter(buffer, &end);
            gtk_text_buffer_insert(buffer, &end, "\n", 1);
        }
        gtk_text_buffer_get_end_iter(buffer, &end);
        GtkTextMark* hdrMark = gtk_text_buffer_get_mark(buffer, "ai_stream_hdr_start");
        if (!hdrMark) {
            gtk_text_buffer_create_mark(buffer, "ai_stream_hdr_start", &end, TRUE);
        } else {
            gtk_text_buffer_move_mark(buffer, hdrMark, &end);
        }
        gtk_text_buffer_insert_with_tags_by_name(buffer, &end, "✦ 生成中…", -1, "ai_assistant_badge", nullptr);
        gtk_text_buffer_get_end_iter(buffer, &end);
        gtk_text_buffer_insert(buffer, &end, "\n", 1);
        gtk_text_buffer_get_end_iter(buffer, &end);
        GtkTextMark* reasonMark = gtk_text_buffer_get_mark(buffer, "ai_stream_reason_start");
        if (!reasonMark) {
            gtk_text_buffer_create_mark(buffer, "ai_stream_reason_start", &end, TRUE);
        } else {
            gtk_text_buffer_move_mark(buffer, reasonMark, &end);
        }
        GtkTextMark* bodyMark = gtk_text_buffer_get_mark(buffer, "ai_stream_body_start");
        if (!bodyMark) {
            gtk_text_buffer_create_mark(buffer, "ai_stream_body_start", &end, TRUE);
        } else {
            gtk_text_buffer_move_mark(buffer, bodyMark, &end);
        }
        if (buffer == this->aiTranscriptBuffer) {
            this->aiStreamCommittedOffset = 0;
            this->aiReasoningCollapsed = false;
            if (!this->aiStreamingReasoning.empty() && this->aiStreamingDraft.empty()) {
                std::string snip = "💭 " + utf8SafeTailSnippet(this->aiStreamingReasoning, 320);
                std::replace(snip.begin(), snip.end(), '\n', ' ');
                gtk_text_buffer_get_end_iter(buffer, &end);
                gtk_text_buffer_insert_with_tags_by_name(buffer, &end, snip.c_str(), static_cast<gint>(snip.size()),
                                                         "ai_reasoning_live", nullptr);
                gtk_text_buffer_get_end_iter(buffer, &end);
                gtk_text_buffer_insert(buffer, &end, "\n", 1);
                gtk_text_buffer_get_end_iter(buffer, &end);
                if (GtkTextMark* bm = gtk_text_buffer_get_mark(buffer, "ai_stream_body_start")) {
                    gtk_text_buffer_move_mark(buffer, bm, &end);
                }
            } else if (!this->aiStreamingReasoning.empty()) {
                this->aiReasoningCollapsed = true;
                const double sec = (this->aiRequestStartUs > 0)
                                           ? std::max(0.1, static_cast<double>(g_get_monotonic_time() - this->aiRequestStartUs) / 1000000.0)
                                           : 0.1;
                char rBuf[64];
                std::snprintf(rBuf, sizeof(rBuf), "💭 已完成深度思考（%.1fs）\n", sec);
                gtk_text_buffer_get_end_iter(buffer, &end);
                gtk_text_buffer_insert_with_tags_by_name(buffer, &end, rBuf, -1, "ai_assistant_badge", nullptr);
                gtk_text_buffer_get_end_iter(buffer, &end);
                if (GtkTextMark* bm = gtk_text_buffer_get_mark(buffer, "ai_stream_body_start")) {
                    gtk_text_buffer_move_mark(buffer, bm, &end);
                }
            }
        }
        gtk_text_buffer_get_end_iter(buffer, &end);
        GtkTextMark* tailMark = gtk_text_buffer_get_mark(buffer, "ai_stream_tail_start");
        if (!tailMark) {
            gtk_text_buffer_create_mark(buffer, "ai_stream_tail_start", &end, TRUE);
        } else {
            gtk_text_buffer_move_mark(buffer, tailMark, &end);
        }
        if (!this->aiStreamingDraft.empty()) {
            const size_t maxPages = maxDocPages;
            if (buffer == this->aiTranscriptBuffer) {
                const size_t commitEnd = findSafeMarkdownCommitOffset(this->aiStreamingDraft, 0);
                if (commitEnd > 0) {
                    insertMarkdownBlock(buffer, this->aiStreamingDraft.substr(0, commitEnd), maxPages);
                    gtk_text_buffer_get_end_iter(buffer, &end);
                    gtk_text_buffer_insert(buffer, &end, "\n", 1);
                    gtk_text_buffer_get_end_iter(buffer, &end);
                    if (GtkTextMark* tm = gtk_text_buffer_get_mark(buffer, "ai_stream_tail_start")) {
                        gtk_text_buffer_move_mark(buffer, tm, &end);
                    }
                    this->aiStreamCommittedOffset = commitEnd;
                }
                if (this->aiStreamCommittedOffset < this->aiStreamingDraft.size()) {
                    insertMarkdownBlock(buffer, this->aiStreamingDraft.substr(this->aiStreamCommittedOffset), maxPages);
                }
            } else {
                insertMarkdownBlock(buffer, this->aiStreamingDraft, maxPages);
            }
        }
        if (buffer == this->aiTranscriptBuffer) {
            this->aiStreamBufferPrimed = true;
            this->lastAiStreamFormatUs = g_get_monotonic_time();
        }
    }
}

void AcademicTranslatePopover::cancelAiStreamFormatTimer() {
    if (this->aiStreamFormatTimerId != 0) {
        g_source_remove(this->aiStreamFormatTimerId);
        this->aiStreamFormatTimerId = 0;
    }
}

void AcademicTranslatePopover::scheduleAiStreamFormatFlush() {
    if (this->aiStreamFormatTimerId != 0) {
        return;
    }
    struct FlushCtx {
        AcademicTranslatePopover* self;
        std::weak_ptr<bool> weakAlive;
    };
    auto* ctx = new FlushCtx{this, this->aliveToken};
    this->aiStreamFormatTimerId = g_timeout_add_full(
            G_PRIORITY_DEFAULT, 36,
            +[](gpointer ptr) -> gboolean {
                auto* c = static_cast<FlushCtx*>(ptr);
                auto alive = c->weakAlive.lock();
                if (!alive || !*alive) return G_SOURCE_REMOVE;
                auto* s = c->self;
                s->aiStreamFormatTimerId = 0;
                if (s->aiStreaming && s->aiTranscriptBuffer) {
                    s->appendAiStreamingDelta(s->aiTranscriptBuffer, {}, true);
                }
                return G_SOURCE_REMOVE;
            },
            ctx, +[](gpointer ptr) { delete static_cast<FlushCtx*>(ptr); });
}

void AcademicTranslatePopover::scrollTranscriptToEndIfPinned(GtkWidget* scroll, GtkWidget* view,
                                                             GtkTextBuffer* buffer) {
    if (!this->aiAutoScrollPinned) {
        return;
    }
    this->suppressTranscriptScrollSignal = true;
    if (view && GTK_IS_TEXT_VIEW(view) && buffer) {
        GtkTextIter endIter;
        gtk_text_buffer_get_end_iter(buffer, &endIter);
        GtkTextMark* mark = gtk_text_buffer_get_mark(buffer, "ai_end_mark");
        if (!mark) {
            mark = gtk_text_buffer_create_mark(buffer, "ai_end_mark", &endIter, FALSE);
        } else {
            gtk_text_buffer_move_mark(buffer, mark, &endIter);
        }
        gtk_text_view_scroll_mark_onscreen(GTK_TEXT_VIEW(view), mark);
    }
    scrollScrolledWindowToBottom(scroll);
    this->suppressTranscriptScrollSignal = false;
}

void AcademicTranslatePopover::beginAiStreamingTranscript(GtkTextBuffer* buffer) {
    if (!buffer) return;
    cancelAiStreamFormatTimer();
    this->lastAiStreamFormatUs = 0;
    renderAndPreserveTranscriptScroll(this->aiTranscriptScroll, this->aiTranscriptView, buffer, true);
}

void AcademicTranslatePopover::appendAiReasoningDelta(GtkTextBuffer* buffer, const std::string& reasoningDelta) {
    if (!buffer || reasoningDelta.empty() || !this->aiStreamingDraft.empty()) {
        return;
    }
    ensureAiTextTags(buffer);
    if (!this->aiStreamBufferPrimed) {
        beginAiStreamingTranscript(buffer);
        return;
    }
    const gint64 nowUs = g_get_monotonic_time();
    if (this->lastAiReasoningFormatUs != 0 && (nowUs - this->lastAiReasoningFormatUs) < 40000) {
        return;
    }
    this->lastAiReasoningFormatUs = nowUs;
    GtkTextMark* reasonMark = gtk_text_buffer_get_mark(buffer, "ai_stream_reason_start");
    GtkTextMark* bodyMark = gtk_text_buffer_get_mark(buffer, "ai_stream_body_start");
    if (!reasonMark || !bodyMark) {
        return;
    }
    this->suppressTranscriptScrollSignal = true;
    GtkTextIter rStart;
    GtkTextIter bStart;
    gtk_text_buffer_get_iter_at_mark(buffer, &rStart, reasonMark);
    gtk_text_buffer_get_iter_at_mark(buffer, &bStart, bodyMark);
    gtk_text_buffer_delete(buffer, &rStart, &bStart);
    std::string snip = "💭 " + utf8SafeTailSnippet(this->aiStreamingReasoning, 320);
    std::replace(snip.begin(), snip.end(), '\n', ' ');
    gtk_text_buffer_get_iter_at_mark(buffer, &rStart, reasonMark);
    gtk_text_buffer_insert_with_tags_by_name(buffer, &rStart, snip.c_str(), static_cast<gint>(snip.size()),
                                             "ai_reasoning_live", nullptr);
    gtk_text_buffer_insert(buffer, &rStart, "\n", 1);
    gtk_text_buffer_move_mark(buffer, bodyMark, &rStart);
    if (GtkTextMark* tm = gtk_text_buffer_get_mark(buffer, "ai_stream_tail_start")) {
        gtk_text_buffer_move_mark(buffer, tm, &rStart);
    }
    this->suppressTranscriptScrollSignal = false;
    scrollTranscriptToEndIfPinned(this->aiTranscriptScroll, this->aiTranscriptView, buffer);
}

void AcademicTranslatePopover::collapseAiReasoningPreview(GtkTextBuffer* buffer) {
    if (!buffer || this->aiReasoningCollapsed || this->aiStreamingReasoning.empty()) {
        return;
    }
    this->aiReasoningCollapsed = true;
    GtkTextMark* reasonMark = gtk_text_buffer_get_mark(buffer, "ai_stream_reason_start");
    GtkTextMark* bodyMark = gtk_text_buffer_get_mark(buffer, "ai_stream_body_start");
    if (!reasonMark || !bodyMark) {
        return;
    }
    const double sec = (this->aiRequestStartUs > 0)
                               ? std::max(0.1, static_cast<double>(g_get_monotonic_time() - this->aiRequestStartUs) / 1000000.0)
                               : 0.1;
    char badge[64];
    std::snprintf(badge, sizeof(badge), "💭 已完成深度思考（%.1fs）\n", sec);
    this->suppressTranscriptScrollSignal = true;
    GtkTextIter rStart;
    GtkTextIter bStart;
    gtk_text_buffer_get_iter_at_mark(buffer, &rStart, reasonMark);
    gtk_text_buffer_get_iter_at_mark(buffer, &bStart, bodyMark);
    gtk_text_buffer_delete(buffer, &rStart, &bStart);
    gtk_text_buffer_get_iter_at_mark(buffer, &rStart, reasonMark);
    gtk_text_buffer_insert_with_tags_by_name(buffer, &rStart, badge, -1, "ai_assistant_badge", nullptr);
    gtk_text_buffer_move_mark(buffer, bodyMark, &rStart);
    if (GtkTextMark* tm = gtk_text_buffer_get_mark(buffer, "ai_stream_tail_start")) {
        gtk_text_buffer_move_mark(buffer, tm, &rStart);
    }
    this->suppressTranscriptScrollSignal = false;
}

void AcademicTranslatePopover::appendAiStreamingDelta(GtkTextBuffer* buffer, const std::string& delta,
                                                      bool forceFormat) {
    if (!buffer) return;
    ensureAiTextTags(buffer);
    GtkTextMark* tailMark = gtk_text_buffer_get_mark(buffer, "ai_stream_tail_start");
    if (!this->aiStreamBufferPrimed || !tailMark) {
        // Fallback once if buffer was cleared or rebuilt externally (e.g. theme/font toggle mid-stream).
        beginAiStreamingTranscript(buffer);
        return;
    }

    if (!this->aiStreamingReasoning.empty() && !this->aiReasoningCollapsed && !this->aiStreamingDraft.empty()) {
        collapseAiReasoningPreview(buffer);
    }

    const gint64 nowUs = g_get_monotonic_time();
    const bool shouldFormat = forceFormat || (this->lastAiStreamFormatUs == 0) ||
                              ((nowUs - this->lastAiStreamFormatUs) >= 32000);
    if (!shouldFormat) {
        if (!delta.empty()) {
            this->suppressTranscriptScrollSignal = true;
            GtkTextIter endIter;
            gtk_text_buffer_get_end_iter(buffer, &endIter);
            gtk_text_buffer_insert_with_tags_by_name(buffer, &endIter, delta.c_str(),
                                                     static_cast<gint>(delta.size()), "ai_body", nullptr);
            this->suppressTranscriptScrollSignal = false;
            scrollTranscriptToEndIfPinned(this->aiTranscriptScroll, this->aiTranscriptView, buffer);
        }
        scheduleAiStreamFormatFlush();
        return;
    }

    cancelAiStreamFormatTimer();
    this->lastAiStreamFormatUs = nowUs;
    this->suppressTranscriptScrollSignal = true;

    const size_t maxPages = getCurrentDocPageCount();
    GtkTextIter startIter;
    GtkTextIter endIter;
    gtk_text_buffer_get_iter_at_mark(buffer, &startIter, tailMark);
    gtk_text_buffer_get_end_iter(buffer, &endIter);
    gtk_text_buffer_delete(buffer, &startIter, &endIter);

    // O(1) incremental Markdown streaming: permanently commit closed lines/blocks, only re-render the live tail.
    const size_t newCommit = findSafeMarkdownCommitOffset(this->aiStreamingDraft, this->aiStreamCommittedOffset);
    if (newCommit > this->aiStreamCommittedOffset) {
        const std::string committedChunk =
                this->aiStreamingDraft.substr(this->aiStreamCommittedOffset, newCommit - this->aiStreamCommittedOffset);
        insertMarkdownBlock(buffer, committedChunk, maxPages);
        gtk_text_buffer_get_end_iter(buffer, &endIter);
        gtk_text_buffer_insert(buffer, &endIter, "\n", 1);
        gtk_text_buffer_get_end_iter(buffer, &endIter);
        gtk_text_buffer_move_mark(buffer, tailMark, &endIter);
        this->aiStreamCommittedOffset = newCommit;
    }
    if (this->aiStreamCommittedOffset < this->aiStreamingDraft.size()) {
        insertMarkdownBlock(buffer, this->aiStreamingDraft.substr(this->aiStreamCommittedOffset), maxPages);
    }

    this->suppressTranscriptScrollSignal = false;
    scrollTranscriptToEndIfPinned(this->aiTranscriptScroll, this->aiTranscriptView, buffer);

    // Never trigger expensive overlay relayout while docked in the right GtkPaned drawer.
    if (!this->pinnedRight && (this->lastAiOverlayRelayoutUs == 0 || (nowUs - this->lastAiOverlayRelayoutUs) >= 120000)) {
        this->lastAiOverlayRelayoutUs = nowUs;
        updateOverlayPlacement();
    }
}

void AcademicTranslatePopover::finalizeAiStreamingTranscript(GtkTextBuffer* buffer,
                                                             const std::string& finalAssistantText) {
    if (!buffer) return;
    cancelAiStreamFormatTimer();
    GtkTextMark* hdrMark = gtk_text_buffer_get_mark(buffer, "ai_stream_hdr_start");
    if (!this->aiStreamBufferPrimed || !hdrMark) {
        renderAndPreserveTranscriptScroll(this->aiTranscriptScroll, this->aiTranscriptView, buffer, false);
        return;
    }

    ensureAiTextTags(buffer);
    this->aiStreamBufferPrimed = false;
    this->aiStreamCommittedOffset = 0;
    this->aiReasoningCollapsed = false;
    this->lastAiStreamFormatUs = 0;
    this->lastAiReasoningFormatUs = 0;

    GtkAdjustment* vadj = (this->aiTranscriptScroll && GTK_IS_SCROLLED_WINDOW(this->aiTranscriptScroll))
                                  ? gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(this->aiTranscriptScroll))
                                  : nullptr;
    const double prevVal = vadj ? gtk_adjustment_get_value(vadj) : 0.0;
    const bool followBottom = this->aiAutoScrollPinned;

    this->suppressTranscriptScrollSignal = true;
    GtkTextIter startIter;
    GtkTextIter endIter;
    gtk_text_buffer_get_iter_at_mark(buffer, &startIter, hdrMark);
    gtk_text_buffer_get_end_iter(buffer, &endIter);
    gtk_text_buffer_delete(buffer, &startIter, &endIter);
    gtk_text_buffer_get_end_iter(buffer, &endIter);
    gtk_text_buffer_insert_with_tags_by_name(buffer, &endIter, "✦ 回答", -1, "ai_assistant_badge", nullptr);
    gtk_text_buffer_get_end_iter(buffer, &endIter);
    gtk_text_buffer_insert(buffer, &endIter, "\n", 1);
    insertMarkdownBlock(buffer, finalAssistantText, getCurrentDocPageCount());
    gtk_text_buffer_get_end_iter(buffer, &endIter);
    gtk_text_buffer_insert(buffer, &endIter, "\n", 1);
    this->suppressTranscriptScrollSignal = false;

    if (followBottom) {
        scrollTranscriptToEndIfPinned(this->aiTranscriptScroll, this->aiTranscriptView, buffer);
    } else if (vadj) {
        const double maxVal = std::max(0.0, gtk_adjustment_get_upper(vadj) - gtk_adjustment_get_page_size(vadj));
        gtk_adjustment_set_value(vadj, std::clamp(prevVal, 0.0, maxVal));
    }
}

void AcademicTranslatePopover::refreshAiPageJumpChips(const std::string& latestText) {
    size_t maxDocPages = 0;
    if (this->control && this->control->getDocument()) {
        this->control->getDocument()->lock_shared();
        maxDocPages = this->control->getDocument()->getPageCount();
        this->control->getDocument()->unlock_shared();
    }
    const auto rawPages = extractPageAnchors(latestText);
    std::vector<size_t> pages;
    for (size_t p1: rawPages) {
        if (p1 >= 1 && (maxDocPages == 0 || p1 <= maxDocPages)) {
            pages.push_back(p1);
        }
    }
    for (GtkWidget* box: {this->aiPageJumpBox, this->dockedAiPageJumpBox}) {
        if (!box) continue;
        clearContainerChildren(box);
        if (pages.empty()) {
            gtk_widget_hide(box);
            continue;
        }
        GtkWidget* lbl = gtk_label_new("跳转");
        gtk_style_context_add_class(gtk_widget_get_style_context(lbl), "ai-jump-lbl");
        gtk_box_pack_start(GTK_BOX(box), lbl, FALSE, FALSE, 0);
        gtk_widget_show(lbl);
        for (size_t p1: pages) {
            GtkWidget* btn = gtk_button_new_with_label(("↗ P." + std::to_string(p1)).c_str());
            gtk_button_set_relief(GTK_BUTTON(btn), GTK_RELIEF_NONE);
            gtk_widget_set_can_focus(btn, FALSE);
            gtk_style_context_add_class(gtk_widget_get_style_context(btn), "ai-page-jump-chip");
            struct JumpCtx {
                AcademicTranslatePopover* self;
                size_t p1;
            };
            auto* jctx = new JumpCtx{this, p1};
            g_signal_connect(btn, "clicked",
                             G_CALLBACK(+[](GtkButton*, gpointer cp) {
                                 auto* c = static_cast<JumpCtx*>(cp);
                                 c->self->jumpToDocumentPage(c->p1);
                             }),
                             jctx);
            g_signal_connect(btn, "destroy",
                             G_CALLBACK(+[](GtkWidget*, gpointer cp) { delete static_cast<JumpCtx*>(cp); }), jctx);
            gtk_box_pack_start(GTK_BOX(box), btn, FALSE, FALSE, 0);
            gtk_widget_show(btn);
        }
        // Explicitly show container because no_show_all=TRUE suppresses gtk_widget_show_all()
        if (box != this->aiPageJumpBox || !this->aiConfigOpen) {
            gtk_widget_show(box);
        }
    }
}

void AcademicTranslatePopover::jumpToDocumentPage(size_t page1Based) {
    if (page1Based == 0 || !this->control || !this->control->getDocument()) return;
    const size_t targetIdx = page1Based - 1;
    const size_t prevIdx = this->mainWindow && this->mainWindow->getXournal()
                                   ? this->mainWindow->getXournal()->getCurrentPage()
                                   : this->currentPageIdx;
    this->control->getDocument()->lock_shared();
    const size_t total = this->control->getDocument()->getPageCount();
    this->control->getDocument()->unlock_shared();
    if (targetIdx >= total) return;
    if (auto* sh = this->control->getScrollHandler()) {
        sh->scrollToPage(targetIdx);
        if (this->mainWindow && prevIdx != targetIdx) {
            this->mainWindow->showJumpBackChip(prevIdx);
        }
        // Pulse-highlight the traced symbol or selection keyword on the destination page if found
        if (this->mainWindow && this->mainWindow->getXournal() && !this->lastTracedSymbol.empty()) {
            XojPdfRectangle matchRect{};
            size_t occ = 0;
            if (this->mainWindow->getXournal()->searchTextOnPage(this->lastTracedSymbol, targetIdx, 0, &occ,
                                                                 &matchRect, false) &&
                matchRect.x2 > matchRect.x1 && matchRect.y2 > matchRect.y1) {
                this->mainWindow->flashTargetRect(targetIdx, matchRect);
            }
        }
    }
    refreshAiCoverageStrip();
}

void AcademicTranslatePopover::refreshAiStreamingControls() {
    auto updateBtn = [&](GtkWidget* btn) {
        if (!btn) return;
        gtk_button_set_label(GTK_BUTTON(btn), this->aiStreaming ? "■ 停止" : "发送");
        GtkStyleContext* sc = gtk_widget_get_style_context(btn);
        if (this->aiStreaming) {
            gtk_style_context_add_class(sc, "ai-stop-btn");
        } else {
            gtk_style_context_remove_class(sc, "ai-stop-btn");
        }
    };
    updateBtn(this->aiSendStopBtn);
    updateBtn(this->dockedAiSendStopBtn);
    if (this->aiStatusLabel) {
        if (this->aiStatusText.empty() || this->aiConfigOpen) {
            gtk_widget_hide(this->aiStatusLabel);
        } else {
            gtk_label_set_text(GTK_LABEL(this->aiStatusLabel), this->aiStatusText.c_str());
            gtk_widget_set_tooltip_text(this->aiStatusLabel, this->aiSourceBadge.c_str());
            gtk_widget_show(this->aiStatusLabel);
        }
    }
    if (this->dockedAiStatusLabel) {
        std::string dockShort = this->aiStatusText.empty() ? "学术 AI 助手" : this->aiStatusText;
        if (size_t mid = dockShort.find(" · "); mid != std::string::npos) {
            std::string modelPart = dockShort.substr(mid + std::string(" · ").size());
            if (size_t slash = modelPart.rfind('/'); slash != std::string::npos && slash + 1 < modelPart.size()) {
                modelPart = modelPart.substr(slash + 1);
            }
            dockShort = modelPart;
        }
        gtk_label_set_text(GTK_LABEL(this->dockedAiStatusLabel), dockShort.c_str());
        gtk_widget_set_tooltip_text(this->dockedAiStatusLabel, this->aiSourceBadge.c_str());
    }
    const bool hasKey = hasUsableAiConfig(nullptr);
    const bool hideBody =
            this->aiConfigOpen || (!hasKey && this->aiHistory.empty() && !this->aiStreaming && !this->ocrActive);
    const bool hasTurns = !this->aiHistory.empty() || this->aiStreaming;
    if (this->aiTranscriptScroll && this->panelMode == PanelMode::AiAssistant && !hideBody) {
        gtk_widget_set_visible(this->aiTranscriptScroll, this->pinnedRight || hasTurns);
    }
    if (this->aiFooterBox && this->panelMode == PanelMode::AiAssistant && !hideBody) {
        gtk_widget_set_visible(this->aiFooterBox, !this->aiStreaming && !this->aiHistory.empty());
    }
    refreshAiContextUi();
    if (this->ocrActive) {
        refreshOcrCardUi();
    }
    const bool hasResp = !this->aiLastResponseText.empty();
    if (this->aiCopyBtn) gtk_widget_set_sensitive(this->aiCopyBtn, hasResp);
    if (this->aiInsertCanvasBtn) gtk_widget_set_sensitive(this->aiInsertCanvasBtn, hasResp);
    if (this->aiSaveNoteBtn) gtk_widget_set_sensitive(this->aiSaveNoteBtn, hasResp);
    if (this->aiClearBtn) gtk_widget_set_sensitive(this->aiClearBtn, !this->aiHistory.empty() || this->aiStreaming);
    syncAiInkToggleButtonUi();
}

bool AcademicTranslatePopover::currentProviderSupportsVision() const {
    if (!this->control || !this->control->getSettings()) {
        return false;
    }
    const auto cfg = this->control->getSettings()->getTranslateConfig();
    const auto& preset = AcademicTranslate::findAiProviderPreset(cfg.aiProvider);
    return preset.supportsVision || !cfg.aiVisionModel.empty();
}

void AcademicTranslatePopover::dismissPanelForRegionCaptureIfBlocking() {
    if (!this->mainWindow) {
        this->hide();
        return;
    }
    const auto tier = this->mainWindow->getRightAiLayoutTier();
    const bool isSplitNonBlocking =
            this->pinnedRight && (tier == MainWindow::RightAiLayoutTier::SplitDualSidebar ||
                                  tier == MainWindow::RightAiLayoutTier::SplitAutoCollapseLeft);
    if (isSplitNonBlocking) {
        // Keep the docked split drawer mounted so the canvas never resizes/reflows/jumps on capture.
        this->mainWindow->ensureRightAiDrawerHealthyWidth();
        return;
    }
    this->hide();
}

void AcademicTranslatePopover::syncAiInkToggleButtonUi() {
    const bool padVisible = this->inkPromptPad && this->inkPromptPad->isVisible();
    const bool padHasInk = padVisible && this->inkPromptPad->hasInk();
    if (this->aiInkToggleBtn) {
        GtkStyleContext* sc = gtk_widget_get_style_context(this->aiInkToggleBtn);
        if (padVisible) {
            gtk_style_context_add_class(sc, "active");
        } else {
            gtk_style_context_remove_class(sc, "active");
        }
        const char* tip = padHasInk
                                  ? "手写提问板已包含笔迹（点击发送即可识别并作答）"
                                  : "手写提问板（直接用数位笔书写问题与公式）";
        gtk_widget_set_tooltip_text(this->aiInkToggleBtn, tip);
    }
    if (this->aiSendStopBtn && !this->aiStreaming) {
        gtk_widget_set_tooltip_text(this->aiSendStopBtn,
                                    padHasInk ? "发送手写提问（可附带输入框补充文字）" : "发送提问");
    }
}

void AcademicTranslatePopover::submitAiPromptFromUi() {
    if (this->aiStreaming) return;
    std::string typedQ = getAiPromptText();
    // Trim leading/trailing blank lines/whitespace while preserving internal newlines
    while (!typedQ.empty() && (typedQ.front() == ' ' || typedQ.front() == '\t' || typedQ.front() == '\r' ||
                               typedQ.front() == '\n')) {
        typedQ.erase(typedQ.begin());
    }
    while (!typedQ.empty() && (typedQ.back() == ' ' || typedQ.back() == '\t' || typedQ.back() == '\r' ||
                               typedQ.back() == '\n')) {
        typedQ.pop_back();
    }

    if (this->inkPromptPad && this->inkPromptPad->isVisible() && this->inkPromptPad->hasInk()) {
        std::string missReason;
        if (!hasUsableAiConfig(&missReason)) {
            this->aiStatusText = missReason;
            this->aiConfigOpen = true;
            applyPanelModeUi();
            if (this->aiTestStatusLabel) {
                gtk_label_set_text(GTK_LABEL(this->aiTestStatusLabel), missReason.c_str());
                gtk_widget_show(this->aiTestStatusLabel);
            }
            updateOverlayPlacement();
            return;
        }
        if (!currentProviderSupportsVision()) {
            const auto cfg = this->control->getSettings()->getTranslateConfig();
            const auto& preset = AcademicTranslate::findAiProviderPreset(cfg.aiProvider);
            const std::string errText =
                    std::string(preset.shortLabel) +
                    " 官方接口暂不支持图片识别，请在模型设置中切换至「本地豆包 CLI」「硅基流动」「通义千问」或「Google Gemini」。";
            this->aiStatusText = errText;
            this->aiConfigOpen = true;
            applyPanelModeUi();
            if (this->aiTestStatusLabel) {
                GtkStyleContext* sc = gtk_widget_get_style_context(this->aiTestStatusLabel);
                gtk_style_context_remove_class(sc, "status-ok");
                gtk_style_context_add_class(sc, "status-err");
                gtk_label_set_text(GTK_LABEL(this->aiTestStatusLabel), errText.c_str());
                gtk_widget_show(this->aiTestStatusLabel);
            }
            updateOverlayPlacement();
            return;
        }

        const bool hasCtxImg = !this->aiPendingImageB64.empty();
        const std::string b64 = hasCtxImg ? this->inkPromptPad->renderCompositeWithContextBase64(this->aiPendingImageB64)
                                          : this->inkPromptPad->renderTightHandwritingBase64();
        if (b64.empty()) {
            this->aiStatusText = "手写图像生成失败，请重试（笔迹已保留）。";
            refreshAiStreamingControls();
            updateOverlayPlacement();
            return;
        }

        std::ostringstream oss;
        if (hasCtxImg) {
            oss << "图片上部是原题/文档截图（含已有笔记），下部横幅下方是用户的手写提问与公式。\n"
                << "请先准确辨认下部手写区的问题与公式，**第一行必须严格输出**：\n"
                << "> 📝 识别问题：<识别出的手写问题原文与公式>\n"
                << "然后换行针对上部截图直接给出清晰解答与推导步骤。";
        } else {
            oss << "图片是用户手写的问题或公式追问。\n"
                << "请先准确辨认图片中的手写问题与公式，**第一行必须严格输出**：\n"
                << "> 📝 识别问题：<识别出的手写问题原文与公式>\n"
                << "然后换行直接给出清晰解答与推导步骤。";
        }
        if (!typedQ.empty()) {
            oss << "\n补充文字说明：" << typedQ;
        }

        const char* displayLbl = hasCtxImg ? "✍ 手写提问" : "✍ 手写追问";
        const bool sent = sendAiUserPrompt(oss.str(), AcademicTranslate::AiTaskKind::VisionAsk, b64, displayLbl,
                                           /*isInkPromptTurn=*/true, typedQ);
        if (sent) {
            this->inkPromptPad->clear();
            clearAiPromptText();
            syncAiInkToggleButtonUi();
        }
        return;
    }

    if (typedQ.empty()) {
        if (!this->aiPendingImageB64.empty()) {
            std::string pendingImg = this->aiPendingImageB64;
            sendAiUserPrompt("请识别并解答截图中的题目、公式或手写演算。",
                             AcademicTranslate::AiTaskKind::VisionAsk, pendingImg, "解答截图内容");
        } else if (!this->currentCleanedText.empty() && !this->lastWasLookupOnly) {
            sendAiUserPrompt("请直接解答或深入解析这段内容，给出清晰步骤与结论。",
                             AcademicTranslate::AiTaskKind::SelectionExplain, {}, "直接解答选中内容");
        }
        return;
    }

    const std::string pendingImg = this->aiPendingImageB64;
    const bool sent = sendAiUserPrompt(typedQ, !pendingImg.empty() ? AcademicTranslate::AiTaskKind::VisionAsk
                                                                   : AcademicTranslate::AiTaskKind::FreeChat,
                                       pendingImg);
    if (sent) {
        clearAiPromptText();
    }
}

void AcademicTranslatePopover::resetAiConversation(bool keepContext) {
    archiveOrSyncCurrentAiThread();
    ++this->aiSessionEpoch;
    this->activeAiThreadClientKey = ++this->nextAiThreadClientKey;
    this->activeAiThreadId = 0;
    this->aiHistoryDirtyForArchive = false;
    this->engine.cancel();
    cancelAiStreamFormatTimer();
    this->aiStreaming = false;
    this->aiStreamBufferPrimed = false;
    this->aiStreamCommittedOffset = 0;
    this->aiReasoningCollapsed = false;
    this->lastAiStreamFormatUs = 0;
    this->lastAiReasoningFormatUs = 0;
    this->aiHistory.clear();
    this->aiStreamingDraft.clear();
    this->aiStreamingReasoning.clear();
    this->aiLastResponseText.clear();
    this->aiStatusText.clear();
    if (this->aiTestStatusLabel) {
        gtk_label_set_text(GTK_LABEL(this->aiTestStatusLabel), "");
        gtk_widget_hide(this->aiTestStatusLabel);
    }
    if (!keepContext) {
        this->aiPendingImageB64.clear();
        updateAiThumbPixbuf("");
        this->aiContextOverview.clear();
        this->aiContextSnippet.clear();
    }
    refreshAiPageJumpChips("");
    refreshAiStreamingControls();
    renderFormattedAiTranscript(this->aiTranscriptBuffer, false);
    if (this->dockedAiBuffer) {
        renderFormattedAiTranscript(this->dockedAiBuffer, false);
    }
    updateOverlayPlacement();
}

std::string AcademicTranslatePopover::computeActiveDocSessionKey() const {
    if (!this->control || !this->control->getDocument()) {
        return "untitled#" + std::to_string(this->untitledDocSeq);
    }
    Document* doc = this->control->getDocument();
    doc->lock_shared();
    const fs::path p = !doc->getFilepath().empty() ? doc->getFilepath() : doc->getPdfFilepath();
    const size_t nPages = doc->getPageCount();
    doc->unlock_shared();
    if (p.empty()) {
        return "untitled#" + std::to_string(this->untitledDocSeq);
    }
    auto u8 = p.u8string();
    std::string key(reinterpret_cast<const char*>(u8.data()), u8.size());
    std::replace(key.begin(), key.end(), '\\', '/');
    return key + "|pages=" + std::to_string(nPages);
}

void AcademicTranslatePopover::onResponsiveTierChanged(int tierInt) {
    this->responsiveTierInt = tierInt;
    const bool isCompactDrawer = (tierInt >= 2);  // OverlayDrawer or FullHeightSheet
    const bool isSheet = (tierInt == 3);          // MainWindow::RightAiLayoutTier::FullHeightSheet
    if (this->card) {
        GtkStyleContext* sc = gtk_widget_get_style_context(this->card);
        if (isCompactDrawer) gtk_style_context_add_class(sc, "ai-drawer-compact");
        else gtk_style_context_remove_class(sc, "ai-drawer-compact");
    }
    if (this->btnBackToDoc) {
        gtk_widget_set_visible(this->btnBackToDoc, isSheet && this->pinnedRight);
    }
    if (this->btnPin) {
        gtk_widget_set_visible(this->btnPin, !isSheet);
    }
}

void AcademicTranslatePopover::connectTranscriptScrollWatcher(GtkWidget* scroll) {
    if (!scroll || !GTK_IS_SCROLLED_WINDOW(scroll)) return;
    GtkAdjustment* vadj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroll));
    if (!vadj) return;
    auto onValChanged = +[](GtkAdjustment* adj, gpointer sp) {
        auto* self = static_cast<AcademicTranslatePopover*>(sp);
        if (!self || self->suppressTranscriptScrollSignal) return;
        const double maxVal = std::max(0.0, gtk_adjustment_get_upper(adj) - gtk_adjustment_get_page_size(adj));
        GtkWidget* wref = self->mainWindow ? self->mainWindow->getWindow() : nullptr;
        self->aiAutoScrollPinned = (maxVal - gtk_adjustment_get_value(adj)) <= StudioDpi::dp(32.0, wref);
    };
    g_signal_connect(vadj, "value-changed", G_CALLBACK(onValChanged), this);
}

void AcademicTranslatePopover::renderAndPreserveTranscriptScroll(GtkWidget* scroll, GtkWidget* view,
                                                                 GtkTextBuffer* buffer, bool streaming) {
    if (!buffer) return;
    GtkAdjustment* vadj =
            (scroll && GTK_IS_SCROLLED_WINDOW(scroll)) ? gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroll))
                                                       : nullptr;
    const double prevVal = vadj ? gtk_adjustment_get_value(vadj) : 0.0;
    const bool followBottom = this->aiAutoScrollPinned;

    // Keep suppression armed across GTK's async TextView relayout so temporary buffer clear (upper -> 0)
    // never tricks the value-changed watcher into flipping aiAutoScrollPinned back to true.
    this->suppressTranscriptScrollSignal = true;
    renderFormattedAiTranscript(buffer, streaming);
    this->aiAutoScrollPinned = followBottom;

    struct RestoreCtx {
        AcademicTranslatePopover* self;
        std::weak_ptr<bool> weakAlive;
        GtkWidget* scroll;
        GtkWidget* view;
        GtkTextBuffer* buffer;
        double prevVal;
        bool followBottom;
    };
    auto* rctx = new RestoreCtx{this, this->aliveToken, scroll, view, buffer, prevVal, followBottom};
    auto onIdleRestore = +[](gpointer ptr) -> gboolean {
        auto* c = static_cast<RestoreCtx*>(ptr);
        auto alive = c->weakAlive.lock();
        if (!alive || !*alive) return G_SOURCE_REMOVE;
        if (c->followBottom) {
            if (c->view && GTK_IS_TEXT_VIEW(c->view) && c->buffer) {
                GtkTextIter endIter;
                gtk_text_buffer_get_end_iter(c->buffer, &endIter);
                GtkTextMark* mark = gtk_text_buffer_get_mark(c->buffer, "ai_end_mark");
                if (!mark) {
                    mark = gtk_text_buffer_create_mark(c->buffer, "ai_end_mark", &endIter, FALSE);
                } else {
                    gtk_text_buffer_move_mark(c->buffer, mark, &endIter);
                }
                gtk_text_view_scroll_mark_onscreen(GTK_TEXT_VIEW(c->view), mark);
            }
            scrollScrolledWindowToBottom(c->scroll);
        } else if (c->scroll && GTK_IS_SCROLLED_WINDOW(c->scroll)) {
            if (GtkAdjustment* adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(c->scroll))) {
                const double maxVal =
                        std::max(0.0, gtk_adjustment_get_upper(adj) - gtk_adjustment_get_page_size(adj));
                gtk_adjustment_set_value(adj, std::clamp(c->prevVal, 0.0, maxVal));
            }
        }
        c->self->aiAutoScrollPinned = c->followBottom;
        c->self->suppressTranscriptScrollSignal = false;
        return G_SOURCE_REMOVE;
    };
    if (followBottom) {
        scrollScrolledWindowToBottom(scroll);
    } else if (vadj) {
        const double maxVal = std::max(0.0, gtk_adjustment_get_upper(vadj) - gtk_adjustment_get_page_size(vadj));
        gtk_adjustment_set_value(vadj, std::clamp(prevVal, 0.0, maxVal));
    }
    g_idle_add_full(G_PRIORITY_LOW, onIdleRestore, rctx,
                    +[](gpointer ptr) { delete static_cast<RestoreCtx*>(ptr); });
}

void AcademicTranslatePopover::ensureDocumentSessionSynced() {
    const std::string newKey = computeActiveDocSessionKey();
    if (this->activeDocSessionKey.empty()) {
        this->activeDocSessionKey = newKey;
        this->activeDocDisplayName = computeActiveDocDisplayName();
        return;
    }
    if (newKey == this->activeDocSessionKey) {
        return;
    }

    // Cancel any in-flight HTTP request belonging to the previous document immediately
    this->engine.cancel();
    this->ocrEngine.cancel();
    cancelAiStreamFormatTimer();
    this->aiStreaming = false;
    this->aiStreamBufferPrimed = false;
    this->aiStreamCommittedOffset = 0;
    this->aiReasoningCollapsed = false;
    this->lastAiStreamFormatUs = 0;
    this->lastAiReasoningFormatUs = 0;
    this->aiStreamingDraft.clear();
    this->aiStreamingReasoning.clear();
    this->ocrActive = false;
    this->ocrRunning = false;
    this->ocrShowingCleaned = false;
    this->ocrSourcePage.reset();
    this->ocrRawText.clear();
    this->ocrResultText.clear();
    this->ocrStreamingDraft.clear();
    this->ocrStatusText.clear();
    this->ocrPendingImageB64.clear();
    this->lastInsertedCanvasPageIdx = static_cast<size_t>(-1);
    this->consecutiveInsertCount = 0;
    ++this->ocrRequestEpoch;
    ++this->docSwitchEpoch;
    ++this->aiSessionEpoch;

    // Persist completed session for named documents only (capped at 6 recent docs)
    archiveOrSyncCurrentAiThread();
    const std::string oldKey = this->activeDocSessionKey;
    if (!oldKey.empty() && oldKey.rfind("untitled#", 0) != 0 &&
        (!this->aiHistory.empty() || !this->aiAnalyzedPages1Based.empty())) {
        std::vector<AcademicTranslate::AiChatTurn> compactHistory = this->aiHistory;
        for (auto& turn: compactHistory) {
            if (!turn.imagePngBase64.empty()) {
                turn.hadImageAttachment = true;
                std::string{}.swap(turn.imagePngBase64);
            }
        }
        this->savedDocSessions[oldKey] = PerDocAiSession{
                std::move(compactHistory), this->aiLastResponseText, this->aiSourceBadge, this->aiContextOverview,
                this->aiAnalyzedPages1Based};
        this->savedDocOrder.erase(std::remove(this->savedDocOrder.begin(), this->savedDocOrder.end(), oldKey),
                                  this->savedDocOrder.end());
        this->savedDocOrder.push_back(oldKey);
        while (this->savedDocOrder.size() > 6) {
            this->savedDocSessions.erase(this->savedDocOrder.front());
            this->savedDocOrder.erase(this->savedDocOrder.begin());
        }
    }

    // Hard-clear all transient selection, vision, and cross-document context state
    this->aiHistory.clear();
    this->activeAiThreadClientKey = ++this->nextAiThreadClientKey;
    this->activeAiThreadId = 0;
    this->aiHistoryDirtyForArchive = false;
    this->aiHistoryOpen = false;
    this->aiAnalyzedPages1Based.clear();
    this->lastTracedSymbol.clear();
    this->aiLastResponseText.clear();
    this->aiSourceBadge.clear();
    this->aiStatusText.clear();
    this->aiContextOverview.clear();
    this->aiContextSnippet.clear();
    this->aiPendingImageB64.clear();
    updateAiThumbPixbuf("");
    if (this->inkPromptPad) {
        this->inkPromptPad->clear();
    }
    syncAiInkToggleButtonUi();
    this->currentRawText.clear();
    this->currentCleanedText.clear();
    this->currentResultText.clear();
    this->currentPageIdx = 0;
    this->currentPdfPageNr = 0;
    this->lastWasLookupOnly = true;
    this->aiAutoScrollPinned = true;

    this->activeDocSessionKey = newKey;
    this->activeDocDisplayName = computeActiveDocDisplayName();
    if (auto it = this->savedDocSessions.find(newKey); it != this->savedDocSessions.end()) {
        this->aiHistory = it->second.history;
        this->aiLastResponseText = it->second.lastResponseText;
        this->aiSourceBadge = it->second.sourceBadge;
        this->aiContextOverview = it->second.contextOverview;
        this->aiAnalyzedPages1Based = it->second.analyzedPages1Based;
    } else if (this->control && this->control->getDocument()) {
        this->aiContextOverview =
                AcademicTranslate::DocumentContextExtractor::instance().getOrExtractOverview(
                        this->control->getDocument());
    }

    setResultText("");
    refreshAiPageJumpChips(this->aiLastResponseText);
    refreshAiStreamingControls();
    renderFormattedAiTranscript(this->aiTranscriptBuffer, false);
    if (this->dockedAiBuffer) {
        renderFormattedAiTranscript(this->dockedAiBuffer, false);
    }
    if (this->panelMode == PanelMode::AiAssistant) {
        applyPanelModeUi();
    }
}

void AcademicTranslatePopover::onDocumentChanged() {
    ++this->untitledDocSeq;
    const std::string prevKey = this->activeDocSessionKey;
    ensureDocumentSessionSynced();
    // Dismiss dangling unpinned floating selection popovers when switching documents
    if (this->activeDocSessionKey != prevKey && this->visible && !this->pinnedRight) {
        hide();
    }
}

void AcademicTranslatePopover::injectStreamingDeltaForTest(const std::string& delta) {
    const bool starting = !this->aiStreaming;
    if (starting) {
        this->aiStreaming = true;
    }
    this->aiStreamingDraft.append(delta);
    if (starting || !this->aiStreamBufferPrimed) {
        beginAiStreamingTranscript(this->aiTranscriptBuffer);
    } else {
        appendAiStreamingDelta(this->aiTranscriptBuffer, delta);
    }
    if (this->dockedAiBuffer) {
        renderAndPreserveTranscriptScroll(this->dockedAiScroll, this->dockedAiView, this->dockedAiBuffer, true);
    }
}

void AcademicTranslatePopover::setAiHistoryTurnForTest(const std::string& role, const std::string& text) {
    this->aiHistory.push_back({role, text, {}, {}});
    if (role == "assistant") {
        this->aiLastResponseText = text;
    }
    refreshAiStreamingControls();
    renderAndPreserveTranscriptScroll(this->aiTranscriptScroll, this->aiTranscriptView, this->aiTranscriptBuffer, false);
}

bool AcademicTranslatePopover::sendAiUserPrompt(const std::string& promptText,
                                                AcademicTranslate::AiTaskKind taskKind,
                                                const std::string& imageB64Override,
                                                const std::string& displayTextOverride,
                                                bool isInkPromptTurn,
                                                const std::string& inkTypedSupplement) {
    ensureDocumentSessionSynced();
    if (promptText.empty() || !this->control || !this->control->getSettings()) return false;
    std::string missReason;
    if (!hasUsableAiConfig(&missReason)) {
        this->aiStatusText = missReason;
        this->aiConfigOpen = true;
        applyPanelModeUi();
        if (this->aiTestStatusLabel) {
            gtk_label_set_text(GTK_LABEL(this->aiTestStatusLabel), missReason.c_str());
            gtk_widget_show(this->aiTestStatusLabel);
        }
        updateOverlayPlacement();
        return false;
    }

    const uint64_t reqEpoch = this->aiSessionEpoch;
    const std::string reqDocKey = this->activeDocSessionKey;
    const std::string img = !imageB64Override.empty() ? imageB64Override : std::string();
    // Validate vision model capability BEFORE clearing aiPendingImageB64 so users can switch model and retry.
    if (!img.empty()) {
        const auto cfg = this->control->getSettings()->getTranslateConfig();
        const auto& preset = AcademicTranslate::findAiProviderPreset(cfg.aiProvider);
        if (!preset.supportsVision && cfg.aiVisionModel.empty()) {
            const std::string errText = std::string(preset.shortLabel) +
                                        " 官方接口暂不支持图片识别，请在模型设置中切换至「硅基流动」「Google Gemini」或「通义千问」。";
            this->aiStatusText = errText;
            this->aiConfigOpen = true;
            applyPanelModeUi();
            if (this->aiTestStatusLabel) {
                GtkStyleContext* sc = gtk_widget_get_style_context(this->aiTestStatusLabel);
                gtk_style_context_remove_class(sc, "status-ok");
                gtk_style_context_add_class(sc, "status-err");
                gtk_label_set_text(GTK_LABEL(this->aiTestStatusLabel), errText.c_str());
                gtk_widget_show(this->aiTestStatusLabel);
            }
            updateOverlayPlacement();
            return false;
        }
    }

    this->aiHistory.push_back({"user", promptText, displayTextOverride, img});
    const size_t userTurnIdx = this->aiHistory.size() - 1;
    // Always clear pending screenshot after validation passes (even on text-only turns like symbol genealogy)
    // so stale captures never leak into follow-up questions.
    if (!this->aiPendingImageB64.empty() || !img.empty()) {
        this->aiPendingImageB64.clear();
        updateAiThumbPixbuf("");
        refreshAiContextUi();
    }
    this->aiStreamingDraft.clear();
    this->aiStreamingReasoning.clear();
    this->aiReasoningCollapsed = false;
    this->aiStreamCommittedOffset = 0;
    this->aiRequestStartUs = g_get_monotonic_time();
    this->lastAiReasoningFormatUs = 0;
    this->lastAiOverlayRelayoutUs = 0;
    this->aiStreaming = true;
    this->aiAutoScrollPinned = true;
    this->aiStatusText = "正在连接模型…";
    refreshAiStreamingControls();
    beginAiStreamingTranscript(this->aiTranscriptBuffer);
    updateOverlayPlacement();

    AcademicTranslate::AiChatRequest req;
    req.config = this->control->getSettings()->getTranslateConfig();
    req.taskKind = taskKind;
    // Privacy minimization: VisionOcr must never transmit off-box document overview or context snippets.
    if (taskKind != AcademicTranslate::AiTaskKind::VisionOcr) {
        req.paperOverview = this->aiContextOverview;
        req.contextSnippet = this->aiContextSnippet;
    }
    req.history = this->aiHistory;

    std::weak_ptr<bool> weakAlive = this->aliveToken;
    AcademicTranslate::TranslationCallbackBundle cbs;
    cbs.onSourceInfo = [this, weakAlive, reqEpoch, reqDocKey](const std::string& badge) {
        auto alive = weakAlive.lock();
        if (!alive || !*alive || badge.empty()) return;
        if (this->aiSessionEpoch != reqEpoch || this->activeDocSessionKey != reqDocKey) return;
        this->aiSourceBadge = badge;
        this->aiStatusText = badge;
        refreshAiStreamingControls();
    };
    cbs.onReasoningDelta = [this, weakAlive, reqEpoch, reqDocKey](const std::string& rDelta) {
        auto alive = weakAlive.lock();
        if (!alive || !*alive || rDelta.empty()) return;
        if (this->aiSessionEpoch != reqEpoch || this->activeDocSessionKey != reqDocKey) return;
        this->aiStreamingReasoning.append(rDelta);
        if (this->aiStreamingDraft.empty()) {
            if (this->aiStatusText != "💭 思考推理中…") {
                this->aiStatusText = "💭 思考推理中…";
                refreshAiStreamingControls();
            }
            appendAiReasoningDelta(this->aiTranscriptBuffer, rDelta);
        }
    };
    cbs.onDelta = [this, weakAlive, reqEpoch, reqDocKey](const std::string& delta) {
        auto alive = weakAlive.lock();
        if (!alive || !*alive) return;
        if (this->aiSessionEpoch != reqEpoch || this->activeDocSessionKey != reqDocKey) return;
        this->aiStreamingDraft.append(delta);
        if (this->aiStatusText == "正在连接模型…" || this->aiStatusText == "思考推理中…" ||
            this->aiStatusText == "💭 思考推理中…") {
            this->aiStatusText = "正在流式回复…";
            refreshAiStreamingControls();
        }
        appendAiStreamingDelta(this->aiTranscriptBuffer, delta);
    };
    cbs.onDone = [this, weakAlive, reqEpoch, reqDocKey, isInkPromptTurn, userTurnIdx, inkTypedSupplement](
                         const std::string& full, bool) {
        auto alive = weakAlive.lock();
        if (!alive || !*alive) return;
        if (this->aiSessionEpoch != reqEpoch || this->activeDocSessionKey != reqDocKey) return;
        this->aiStreaming = false;
        this->aiStreamingDraft.clear();
        this->aiStreamingReasoning.clear();
        this->aiLastResponseText = full;
        if (isInkPromptTurn && userTurnIdx < this->aiHistory.size() && this->aiHistory[userTurnIdx].role == "user") {
            const std::string recognizedQ = AcademicTranslate::InkPromptPad::extractEchoedQuestionFirstLine(full);
            if (!recognizedQ.empty()) {
                this->aiHistory[userTurnIdx].displayText = "✍ " + utf8SafeTruncatePrefix(recognizedQ, 180);
                this->aiHistory[userTurnIdx].text =
                        inkTypedSupplement.empty() ? recognizedQ : (recognizedQ + "\n" + inkTypedSupplement);
            }
        }
        // Release base64 screenshot buffers for completed turns immediately (failures keep bytes for retry).
        for (size_t i = 0; i <= userTurnIdx && i < this->aiHistory.size(); ++i) {
            if (!this->aiHistory[i].imagePngBase64.empty()) {
                this->aiHistory[i].hadImageAttachment = true;
                std::string{}.swap(this->aiHistory[i].imagePngBase64);
            }
        }
        this->aiHistory.push_back({"assistant", full, {}, {}});
        this->aiHistoryDirtyForArchive = true;
        archiveOrSyncCurrentAiThread();
        this->aiStatusText = this->aiSourceBadge.empty() ? "完成" : ("来源：" + this->aiSourceBadge);
        refreshAiStreamingControls();
        finalizeAiStreamingTranscript(this->aiTranscriptBuffer, full);
        refreshAiPageJumpChips(full);
        updateOverlayPlacement();
        schedulePostLayoutRelocate();
    };
    cbs.onError = [this, weakAlive, reqEpoch, reqDocKey](const std::string& err, bool needsCfg) {
        auto alive = weakAlive.lock();
        if (!alive || !*alive) return;
        if (this->aiSessionEpoch != reqEpoch || this->activeDocSessionKey != reqDocKey) return;
        this->aiStreaming = false;
        this->aiStreamingDraft.clear();
        this->aiStreamingReasoning.clear();
        const std::string errBody = "提示：" + err;
        this->aiHistory.push_back({"assistant", errBody, {}, {}});
        this->aiStatusText = "请求未完成";
        if (needsCfg && !this->pinnedRight) {
            this->aiConfigOpen = true;
            applyPanelModeUi();
            if (this->aiTestStatusLabel) {
                std::string firstLine = err;
                if (size_t nl = firstLine.find('\n'); nl != std::string::npos) {
                    firstLine = firstLine.substr(0, nl);
                }
                GtkStyleContext* sc = gtk_widget_get_style_context(this->aiTestStatusLabel);
                gtk_style_context_remove_class(sc, "status-ok");
                gtk_style_context_add_class(sc, "status-err");
                gtk_label_set_text(GTK_LABEL(this->aiTestStatusLabel), firstLine.c_str());
                gtk_widget_set_tooltip_text(this->aiTestStatusLabel, err.c_str());
                gtk_widget_show(this->aiTestStatusLabel);
            }
        }
        refreshAiStreamingControls();
        finalizeAiStreamingTranscript(this->aiTranscriptBuffer, errBody);
        updateOverlayPlacement();
        schedulePostLayoutRelocate();
    };

    this->engine.startAiChat(std::move(req), std::move(cbs));
    return true;
}

void AcademicTranslatePopover::triggerAiDocSummary() {
    ensureDocumentSessionSynced();
    if (!this->control || !this->control->getDocument()) return;
    resetAiConversation(false);
    Document* doc = this->control->getDocument();
    const uint64_t reqEpoch = this->aiSessionEpoch;
    const std::string reqDocKey = this->activeDocSessionKey;
    std::weak_ptr<bool> weakAlive = this->aliveToken;
    this->aiStatusText = "正在后台提取文档内容…";
    refreshAiStreamingControls();

    AcademicTranslate::DocumentContextExtractor::instance().buildFastSummaryDigestAsync(
            doc, [this, weakAlive, reqEpoch, reqDocKey, doc](AcademicTranslate::DocSummaryDigest d) {
                struct DigestPayload {
                    AcademicTranslatePopover* self;
                    std::weak_ptr<bool> weakAlive;
                    uint64_t reqEpoch;
                    std::string reqDocKey;
                    Document* expectedDoc;
                    AcademicTranslate::DocSummaryDigest digest;
                };
                auto* pl = new DigestPayload{this, weakAlive, reqEpoch, reqDocKey, doc, std::move(d)};
                g_idle_add_full(
                        G_PRIORITY_DEFAULT_IDLE,
                        +[](gpointer ptr) -> gboolean {
                            auto* p = static_cast<DigestPayload*>(ptr);
                            auto alive = p->weakAlive.lock();
                            if (!alive || !*alive) return G_SOURCE_REMOVE;
                            auto* self = p->self;
                            if (self->aiSessionEpoch != p->reqEpoch || self->activeDocSessionKey != p->reqDocKey ||
                                !self->control || self->control->getDocument() != p->expectedDoc) {
                                return G_SOURCE_REMOVE;
                            }
                            const auto& dg = p->digest;
                            // Scanned / image-only PDF automatic vision collage fallback (async PNG encoding!)
                            if (dg.totalPages > 0 && dg.analyzedPages == 0) {
                                self->aiStatusText = "正在生成扫描页拼图…";
                                self->refreshAiStreamingControls();
                                AcademicTranslate::DocumentContextExtractor::instance().encodeVisionGridPngAsync(
                                        p->expectedDoc, 4,
                                        [self, weakAlive = p->weakAlive, reqEpoch = p->reqEpoch,
                                         reqDocKey = p->reqDocKey](std::string gridB64, std::vector<size_t> sampled) {
                                            struct GridPayload {
                                                AcademicTranslatePopover* self;
                                                std::weak_ptr<bool> weakAlive;
                                                uint64_t reqEpoch;
                                                std::string reqDocKey;
                                                std::string gridB64;
                                                std::vector<size_t> sampled;
                                            };
                                            auto* gp = new GridPayload{self, weakAlive, reqEpoch, reqDocKey,
                                                                       std::move(gridB64), std::move(sampled)};
                                            g_idle_add_full(
                                                    G_PRIORITY_DEFAULT_IDLE,
                                                    +[](gpointer gptr) -> gboolean {
                                                        auto* g = static_cast<GridPayload*>(gptr);
                                                        auto al = g->weakAlive.lock();
                                                        if (!al || !*al) return G_SOURCE_REMOVE;
                                                        auto* s = g->self;
                                                        if (s->aiSessionEpoch != g->reqEpoch ||
                                                            s->activeDocSessionKey != g->reqDocKey) {
                                                            return G_SOURCE_REMOVE;
                                                        }
                                                        if (!g->gridB64.empty() && !g->sampled.empty()) {
                                                            s->recordAnalyzedPages1(g->sampled);
                                                            std::string pageList;
                                                            for (size_t i = 0; i < g->sampled.size(); ++i) {
                                                                if (i > 0) pageList += ", ";
                                                                pageList += "P." + std::to_string(g->sampled[i]);
                                                            }
                                                            const std::string disp =
                                                                    "扫描卷视觉导读（抽样 " + pageList + "）";
                                                            s->sendAiUserPrompt(
                                                                    "这是无文字层扫描文档的关键页拼图（" + pageList +
                                                                            "），请识别印刷与手写内容，生成精炼导读并引用 `[P.x]`。",
                                                                    AcademicTranslate::AiTaskKind::ScannedDocVisionSummary,
                                                                    g->gridB64, disp);
                                                        } else {
                                                            s->aiStatusText = "当前文档未提取到可分析的文字或图像";
                                                            s->refreshAiStreamingControls();
                                                        }
                                                        return G_SOURCE_REMOVE;
                                                    },
                                                    gp, +[](gpointer gptr) { delete static_cast<GridPayload*>(gptr); });
                                        });
                                return G_SOURCE_REMOVE;
                            }
                            self->recordAnalyzedPages1(dg.analyzedPages1Based);
                            if (dg.digestText.size() > 1400) {
                                size_t cut = 1400;
                                while (cut > 0 && (static_cast<unsigned char>(dg.digestText[cut]) & 0xC0U) == 0x80U) {
                                    --cut;
                                }
                                self->aiContextOverview = dg.digestText.substr(0, cut);
                            } else {
                                self->aiContextOverview = dg.digestText;
                            }
                            const std::string displayPrompt =
                                    (dg.totalPages > 0)
                                            ? ("快速导读（已分析 " + std::to_string(dg.analyzedPages) + " / " +
                                               std::to_string(dg.totalPages) + " 页" +
                                               (dg.analyzedPages < dg.totalPages ? "，代表性采样" : "，全覆盖") + "）")
                                            : "生成快速导读";
                            const std::string payloadPrompt =
                                    "请为当前文档（总 " + std::to_string(dg.totalPages) + " 页，本次实际提供 " +
                                    std::to_string(dg.analyzedPages) +
                                    " 页）生成精炼的「全文快速导读」，并标注文中真实出现的 `[P.x]`：\n\n" +
                                    dg.digestText;
                            self->sendAiUserPrompt(payloadPrompt, AcademicTranslate::AiTaskKind::DocSummary, {},
                                                   displayPrompt);
                            return G_SOURCE_REMOVE;
                        },
                        pl, +[](gpointer ptr) { delete static_cast<DigestPayload*>(ptr); });
            });
}

void AcademicTranslatePopover::triggerAiDeepDocSummary() {
    ensureDocumentSessionSynced();
    if (!this->control || !this->control->getDocument()) return;
    std::string missReason;
    if (!hasUsableAiConfig(&missReason)) {
        this->aiStatusText = missReason;
        this->aiConfigOpen = true;
        applyPanelModeUi();
        return;
    }
    resetAiConversation(false);
    Document* doc = this->control->getDocument();
    const uint64_t reqEpoch = this->aiSessionEpoch;
    const std::string reqDocKey = this->activeDocSessionKey;
    std::weak_ptr<bool> weakAlive = this->aliveToken;
    this->aiStatusText = "深度导读：正在后台提取章节文本…";
    refreshAiStreamingControls();

    AcademicTranslate::DocumentContextExtractor::instance().buildDeepSummaryChunksAsync(
            doc, [this, weakAlive, reqEpoch, reqDocKey, doc](AcademicTranslate::DeepSummaryChunksResult res) {
                struct DeepPayload {
                    AcademicTranslatePopover* self;
                    std::weak_ptr<bool> weakAlive;
                    uint64_t reqEpoch;
                    std::string reqDocKey;
                    Document* expectedDoc;
                    AcademicTranslate::DeepSummaryChunksResult res;
                };
                auto* pl = new DeepPayload{this, weakAlive, reqEpoch, reqDocKey, doc, std::move(res)};
                g_idle_add_full(
                        G_PRIORITY_DEFAULT_IDLE,
                        +[](gpointer ptr) -> gboolean {
                            auto* p = static_cast<DeepPayload*>(ptr);
                            auto alive = p->weakAlive.lock();
                            if (!alive || !*alive) return G_SOURCE_REMOVE;
                            auto* self = p->self;
                            if (self->aiSessionEpoch != p->reqEpoch || self->activeDocSessionKey != p->reqDocKey ||
                                !self->control || self->control->getDocument() != p->expectedDoc ||
                                !self->control->getSettings()) {
                                return G_SOURCE_REMOVE;
                            }
                            auto chunks = std::move(p->res.chunks);
                            const size_t totalPages = p->res.totalPages;
                            const size_t analyzedPages = p->res.analyzedPages;
                            std::string outlineText = std::move(p->res.outlineText);
                            std::vector<size_t> analyzedPageList = std::move(p->res.analyzedPageList);

                            if (chunks.empty()) {
                                self->aiStatusText = "正在生成扫描页拼图…";
                                self->refreshAiStreamingControls();
                                AcademicTranslate::DocumentContextExtractor::instance().encodeVisionGridPngAsync(
                                        p->expectedDoc, 4,
                                        [self, weakAlive = p->weakAlive, reqEpoch = p->reqEpoch,
                                         reqDocKey = p->reqDocKey](std::string gridB64, std::vector<size_t> sampled) {
                                            struct GridPayload {
                                                AcademicTranslatePopover* self;
                                                std::weak_ptr<bool> weakAlive;
                                                uint64_t reqEpoch;
                                                std::string reqDocKey;
                                                std::string gridB64;
                                                std::vector<size_t> sampled;
                                            };
                                            auto* gp = new GridPayload{self, weakAlive, reqEpoch, reqDocKey,
                                                                       std::move(gridB64), std::move(sampled)};
                                            g_idle_add_full(
                                                    G_PRIORITY_DEFAULT_IDLE,
                                                    +[](gpointer gptr) -> gboolean {
                                                        auto* g = static_cast<GridPayload*>(gptr);
                                                        auto al = g->weakAlive.lock();
                                                        if (!al || !*al) return G_SOURCE_REMOVE;
                                                        auto* s = g->self;
                                                        if (s->aiSessionEpoch != g->reqEpoch ||
                                                            s->activeDocSessionKey != g->reqDocKey) {
                                                            return G_SOURCE_REMOVE;
                                                        }
                                                        if (!g->gridB64.empty() && !g->sampled.empty()) {
                                                            s->recordAnalyzedPages1(g->sampled);
                                                            std::string pageList;
                                                            for (size_t i = 0; i < g->sampled.size(); ++i) {
                                                                if (i > 0) pageList += ", ";
                                                                pageList += "P." + std::to_string(g->sampled[i]);
                                                            }
                                                            s->sendAiUserPrompt(
                                                                    "这是无文字层扫描文档的关键页拼图（" + pageList +
                                                                            "），请识别印刷与手写内容并梳理全文脉络，标注对应 `[P.x]`。",
                                                                    AcademicTranslate::AiTaskKind::ScannedDocVisionSummary,
                                                                    g->gridB64,
                                                                    "扫描卷视觉导读（抽样 " + pageList + "）");
                                                            return G_SOURCE_REMOVE;
                                                        }
                                                        s->aiStatusText = "当前文档未提取到可分析的文字或便签内容";
                                                        s->refreshAiStreamingControls();
                                                        return G_SOURCE_REMOVE;
                                                    },
                                                    gp, +[](gpointer gptr) { delete static_cast<GridPayload*>(gptr); });
                                        });
                                return G_SOURCE_REMOVE;
                            }
                            self->recordAnalyzedPages1(analyzedPageList);
                            if (chunks.size() == 1) {
                                self->aiContextOverview = chunks.front().text;
                                const std::string displayPrompt =
                                        "深度导读（已分析 " + std::to_string(analyzedPages) + " / " +
                                        std::to_string(totalPages) + " 页）";
                                self->sendAiUserPrompt("请对以下全文内容做深度导读并保留 `[P.x]`：\n\n" +
                                                               chunks.front().text,
                                                       AcademicTranslate::AiTaskKind::DocSummary, {}, displayPrompt);
                                return G_SOURCE_REMOVE;
                            }

                            const uint64_t deepEpoch = self->aiSessionEpoch;
                            const std::string deepDocKey = self->activeDocSessionKey;
                            const std::string displayPrompt = "深度导读（分段精读 " + std::to_string(analyzedPages) +
                                                              " / " + std::to_string(totalPages) + " 页，共 " +
                                                              std::to_string(chunks.size()) + " 部分）";
                            self->aiHistory.push_back({"user", displayPrompt, displayPrompt, {}});
                            self->aiStreamingDraft.clear();
                            self->aiStreamingReasoning.clear();
                            self->aiReasoningCollapsed = false;
                            self->aiStreamCommittedOffset = 0;
                            self->aiRequestStartUs = g_get_monotonic_time();
                            self->lastAiReasoningFormatUs = 0;
                            self->lastAiOverlayRelayoutUs = 0;
                            self->aiStreaming = true;
                            self->aiAutoScrollPinned = true;
                            self->aiStatusText = "深度导读：准备分段研读…";
                            self->refreshAiStreamingControls();
                            self->beginAiStreamingTranscript(self->aiTranscriptBuffer);

                            AcademicTranslate::AiChatRequest req;
                            req.config = self->control->getSettings()->getTranslateConfig();
                            req.taskKind = AcademicTranslate::AiTaskKind::DocDeepSummary;
                            req.paperOverview = outlineText;
                            req.deepChunks = std::move(chunks);
                            req.docTotalPages = totalPages;
                            req.docAnalyzedPages = analyzedPages;

                            std::weak_ptr<bool> deepAlive = self->aliveToken;
                            AcademicTranslate::TranslationCallbackBundle cbs;
                            cbs.onSourceInfo = [self, deepAlive, deepEpoch, deepDocKey](const std::string& badge) {
                                auto al = deepAlive.lock();
                                if (!al || !*al || badge.empty()) return;
                                if (self->aiSessionEpoch != deepEpoch || self->activeDocSessionKey != deepDocKey) return;
                                self->aiSourceBadge = badge;
                                self->aiStatusText = badge;
                                self->refreshAiStreamingControls();
                            };
                            cbs.onReasoningDelta = [self, deepAlive, deepEpoch, deepDocKey](const std::string& rDelta) {
                                auto al = deepAlive.lock();
                                if (!al || !*al || rDelta.empty()) return;
                                if (self->aiSessionEpoch != deepEpoch || self->activeDocSessionKey != deepDocKey) return;
                                self->aiStreamingReasoning.append(rDelta);
                                if (self->aiStreamingDraft.empty()) {
                                    if (self->aiStatusText != "💭 思考推理中…") {
                                        self->aiStatusText = "💭 思考推理中…";
                                        self->refreshAiStreamingControls();
                                    }
                                    self->appendAiReasoningDelta(self->aiTranscriptBuffer, rDelta);
                                }
                            };
                            cbs.onDelta = [self, deepAlive, deepEpoch, deepDocKey](const std::string& delta) {
                                auto al = deepAlive.lock();
                                if (!al || !*al) return;
                                if (self->aiSessionEpoch != deepEpoch || self->activeDocSessionKey != deepDocKey) return;
                                self->aiStreamingDraft.append(delta);
                                self->appendAiStreamingDelta(self->aiTranscriptBuffer, delta);
                            };
                            cbs.onDone = [self, deepAlive, deepEpoch, deepDocKey](const std::string& full, bool) {
                                auto al = deepAlive.lock();
                                if (!al || !*al) return;
                                if (self->aiSessionEpoch != deepEpoch || self->activeDocSessionKey != deepDocKey) return;
                                self->aiStreaming = false;
                                self->aiStreamingDraft.clear();
                                self->aiStreamingReasoning.clear();
                                self->aiLastResponseText = full;
                                self->aiHistory.push_back({"assistant", full, {}, {}});
                                self->aiHistoryDirtyForArchive = true;
                                self->archiveOrSyncCurrentAiThread();
                                self->aiStatusText =
                                        self->aiSourceBadge.empty() ? "完成" : ("来源：" + self->aiSourceBadge);
                                self->refreshAiStreamingControls();
                                self->finalizeAiStreamingTranscript(self->aiTranscriptBuffer, full);
                                self->refreshAiPageJumpChips(full);
                                self->updateOverlayPlacement();
                            };
                            cbs.onError = [self, deepAlive, deepEpoch, deepDocKey](const std::string& err, bool) {
                                auto al = deepAlive.lock();
                                if (!al || !*al) return;
                                if (self->aiSessionEpoch != deepEpoch || self->activeDocSessionKey != deepDocKey) return;
                                self->aiStreaming = false;
                                self->aiStreamingDraft.clear();
                                self->aiStreamingReasoning.clear();
                                const std::string errBody = "提示：" + err;
                                self->aiHistory.push_back({"assistant", errBody, {}, {}});
                                self->aiStatusText = "深度导读未完成";
                                self->refreshAiStreamingControls();
                                self->finalizeAiStreamingTranscript(self->aiTranscriptBuffer, errBody);
                                self->updateOverlayPlacement();
                            };
                            self->engine.startAiChat(std::move(req), std::move(cbs));
                            return G_SOURCE_REMOVE;
                        },
                        pl, +[](gpointer ptr) { delete static_cast<DeepPayload*>(ptr); });
            });
}

void AcademicTranslatePopover::triggerAiSymbolGenealogy() {
    ensureDocumentSessionSynced();
    if (!this->control || !this->control->getDocument() || this->currentCleanedText.empty()) {
        return;
    }
    Document* doc = this->control->getDocument();
    const uint64_t reqEpoch = this->aiSessionEpoch;
    const std::string reqDocKey = this->activeDocSessionKey;
    const std::string rawSym = this->currentCleanedText;
    const size_t pageIdx = this->currentPageIdx;
    std::weak_ptr<bool> weakAlive = this->aliveToken;
    this->aiStatusText = "符号溯源：正在后台扫描全篇定义…";
    refreshAiStreamingControls();

    AcademicTranslate::DocumentContextExtractor::instance().traceSymbolGenealogyAsync(
            doc, rawSym, pageIdx,
            [this, weakAlive, reqEpoch, reqDocKey, doc](AcademicTranslate::SymbolGenealogyBundle bundle) {
                struct SymPayload {
                    AcademicTranslatePopover* self;
                    std::weak_ptr<bool> weakAlive;
                    uint64_t reqEpoch;
                    std::string reqDocKey;
                    Document* expectedDoc;
                    AcademicTranslate::SymbolGenealogyBundle bundle;
                };
                auto* pl = new SymPayload{this, weakAlive, reqEpoch, reqDocKey, doc, std::move(bundle)};
                g_idle_add_full(
                        G_PRIORITY_DEFAULT_IDLE,
                        +[](gpointer ptr) -> gboolean {
                            auto* p = static_cast<SymPayload*>(ptr);
                            auto alive = p->weakAlive.lock();
                            if (!alive || !*alive) return G_SOURCE_REMOVE;
                            auto* self = p->self;
                            if (self->aiSessionEpoch != p->reqEpoch || self->activeDocSessionKey != p->reqDocKey ||
                                !self->control || self->control->getDocument() != p->expectedDoc) {
                                return G_SOURCE_REMOVE;
                            }
                            const auto& b = p->bundle;
                            if (b.totalMatchedPages == 0) {
                                self->aiStatusText = "未在文档其他页找到「" + b.cleanSymbol + "」的文字层定义";
                                self->refreshAiStreamingControls();
                                return G_SOURCE_REMOVE;
                            }
                            self->lastTracedSymbol = b.cleanSymbol;
                            self->recordAnalyzedPages1(b.allPages1Based);
                            const std::string disp = "符号溯源：" + b.cleanSymbol + "（命中 " +
                                                     std::to_string(b.totalMatchedPages) + " 页）";
                            self->aiStatusText = "符号溯源：已在全篇定位 " +
                                                 std::to_string(b.totalMatchedPages) + " 页相关上下文…";
                            self->sendAiUserPrompt(b.formattedEvidence,
                                                   AcademicTranslate::AiTaskKind::SymbolGenealogy, {}, disp);
                            return G_SOURCE_REMOVE;
                        },
                        pl, +[](gpointer ptr) { delete static_cast<SymPayload*>(ptr); });
            });
}

void AcademicTranslatePopover::resumeFromMarginAnchor(size_t pageIdx, const std::string& quote,
                                                      const std::string& noteBody,
                                                      const XojPdfRectangle& anchorRect) {
    ensureDocumentSessionSynced();
    ensureScrollListeners();
    this->panelMode = PanelMode::AiAssistant;
    this->lastWasLookupOnly = quote.empty();
    this->hasManualPos = false;
    this->currentPageIdx = pageIdx;
    this->currentAnchorRect = anchorRect;
    this->currentRawText = quote;
    this->currentCleanedText = quote;
    archiveOrSyncCurrentAiThread();
    this->engine.cancel();
    cancelAiStreamFormatTimer();
    this->aiStreaming = false;
    this->aiStreamingDraft.clear();
    this->aiStreamingReasoning.clear();
    // Invalidate any in-flight same-doc async summary/chunk/page callbacks before restoring margin anchor.
    ++this->aiSessionEpoch;
    this->activeAiThreadClientKey = ++this->nextAiThreadClientKey;
    this->activeAiThreadId = 0;
    this->aiHistoryDirtyForArchive = false;
    this->aiHistoryOpen = false;
    this->aiPendingImageB64.clear();
    updateAiThumbPixbuf("");
    this->aiHistory.clear();
    if (!quote.empty()) {
        this->aiHistory.push_back({"user", quote, "引用锚点原文", {}});
    }
    this->aiHistory.push_back({"assistant", noteBody, {}, {}});
    this->aiLastResponseText = noteBody;
    this->aiConfigOpen = false;
    this->aiEditingConfig = false;
    const bool wasAlreadyOpen = this->visible && !this->dockedClosing;
    this->visible = true;
    this->dockedClosing = false;
    if (this->card) gtk_widget_set_sensitive(this->card, TRUE);
    recordAnalyzedPage1(pageIdx + 1);
    if (!this->userPrefersFloatingAi) {
        prepareDockedStyleBeforeOpen();
        applyPanelModeUi(wasAlreadyOpen);
        setDockedMode(true, false);
    } else {
        if (this->pinnedRight) {
            setDockedMode(false, false);
        }
        applyPanelModeUi(wasAlreadyOpen);
        animateFloatingCardShow();
    }
    refreshAiPageJumpChips(noteBody);
    focusAiPromptInput();
}

void AcademicTranslatePopover::triggerAiPageSummary() {
    ensureDocumentSessionSynced();
    if (!this->control || !this->control->getDocument()) return;
    const size_t pageIdx = (this->mainWindow && this->mainWindow->getXournal())
                                   ? this->mainWindow->getXournal()->getCurrentPage()
                                   : this->currentPageIdx;
    this->currentPageIdx = pageIdx;
    recordAnalyzedPage1(pageIdx + 1);
    resetAiConversation(false);
    Document* doc = this->control->getDocument();
    const uint64_t reqEpoch = this->aiSessionEpoch;
    const std::string reqDocKey = this->activeDocSessionKey;
    std::weak_ptr<bool> weakAlive = this->aliveToken;
    this->aiStatusText = "正在后台提取本页内容…";
    refreshAiStreamingControls();

    AcademicTranslate::DocumentContextExtractor::instance().extractPageTextAsync(
            doc, pageIdx, [this, weakAlive, reqEpoch, reqDocKey, doc, pageIdx](std::string pageTxt) {
                struct PagePayload {
                    AcademicTranslatePopover* self;
                    std::weak_ptr<bool> weakAlive;
                    uint64_t reqEpoch;
                    std::string reqDocKey;
                    Document* expectedDoc;
                    size_t pageIdx;
                    std::string pageTxt;
                };
                auto* pl = new PagePayload{this, weakAlive, reqEpoch, reqDocKey, doc, pageIdx, std::move(pageTxt)};
                g_idle_add_full(
                        G_PRIORITY_DEFAULT_IDLE,
                        +[](gpointer ptr) -> gboolean {
                            auto* p = static_cast<PagePayload*>(ptr);
                            auto alive = p->weakAlive.lock();
                            if (!alive || !*alive) return G_SOURCE_REMOVE;
                            auto* self = p->self;
                            if (self->aiSessionEpoch != p->reqEpoch || self->activeDocSessionKey != p->reqDocKey ||
                                !self->control || self->control->getDocument() != p->expectedDoc) {
                                return G_SOURCE_REMOVE;
                            }
                            const std::string p1 = std::to_string(p->pageIdx + 1);
                            if (p->pageTxt.size() < 32) {
                                self->aiStatusText = "正在生成本页图像渲染…";
                                self->refreshAiStreamingControls();
                                AcademicTranslate::DocumentContextExtractor::instance().encodePageFallbackPngAsync(
                                        p->expectedDoc, p->pageIdx,
                                        [self, weakAlive = p->weakAlive, reqEpoch = p->reqEpoch,
                                         reqDocKey = p->reqDocKey, p1, pageTxt = p->pageTxt](std::string renderedB64) {
                                            struct ImgPayload {
                                                AcademicTranslatePopover* self;
                                                std::weak_ptr<bool> weakAlive;
                                                uint64_t reqEpoch;
                                                std::string reqDocKey;
                                                std::string p1;
                                                std::string pageTxt;
                                                std::string renderedB64;
                                            };
                                            auto* ip = new ImgPayload{self, weakAlive, reqEpoch, reqDocKey, p1,
                                                                      pageTxt, std::move(renderedB64)};
                                            g_idle_add_full(
                                                    G_PRIORITY_DEFAULT_IDLE,
                                                    +[](gpointer iptr) -> gboolean {
                                                        auto* ig = static_cast<ImgPayload*>(iptr);
                                                        auto al = ig->weakAlive.lock();
                                                        if (!al || !*al) return G_SOURCE_REMOVE;
                                                        auto* s = ig->self;
                                                        if (s->aiSessionEpoch != ig->reqEpoch ||
                                                            s->activeDocSessionKey != ig->reqDocKey) {
                                                            return G_SOURCE_REMOVE;
                                                        }
                                                        if (!ig->renderedB64.empty()) {
                                                            s->sendAiUserPrompt(
                                                                    "这是第 " + ig->p1 +
                                                                            " 页的完整页面渲染（含印刷与手写笔迹），请用清晰的要点讲透本页内容。",
                                                                    AcademicTranslate::AiTaskKind::PageSummary,
                                                                    ig->renderedB64,
                                                                    "精讲第 " + ig->p1 + " 页（含手写渲染）");
                                                        } else {
                                                            s->sendAiUserPrompt(
                                                                    "请精讲当前第 " + ig->p1 +
                                                                            " 页的核心概念、推导主线与易错点：\n\n" +
                                                                            ig->pageTxt,
                                                                    AcademicTranslate::AiTaskKind::PageSummary, {},
                                                                    "精讲第 " + ig->p1 + " 页核心内容");
                                                        }
                                                        return G_SOURCE_REMOVE;
                                                    },
                                                    ip, +[](gpointer iptr) { delete static_cast<ImgPayload*>(iptr); });
                                        });
                                return G_SOURCE_REMOVE;
                            }
                            self->sendAiUserPrompt(
                                    "请精讲当前第 " + p1 + " 页的核心概念、推导主线与易错点：\n\n" + p->pageTxt,
                                    AcademicTranslate::AiTaskKind::PageSummary, {}, "精讲第 " + p1 + " 页核心内容");
                            return G_SOURCE_REMOVE;
                        },
                        pl, +[](gpointer ptr) { delete static_cast<PagePayload*>(ptr); });
            });
}

void AcademicTranslatePopover::saveTextToStickyNote(const std::string& noteBody, const std::string& quoteOverride,
                                                    const std::string& undoLabel, bool isTranslation) {
    if (noteBody.empty() || !this->control || !this->control->getDocument()) return;
    Document* doc = this->control->getDocument();
    PageRef targetPage;
    std::optional<PdfStickyNote> prevNote;
    std::optional<PdfStickyNote> newNote;
    doc->lock();
    if (this->currentPageIdx < doc->getPageCount()) {
        targetPage = doc->getPage(this->currentPageIdx);
        PdfStickyNote note;
        note.id = makeStickyNoteId(this->currentPageIdx, this->currentAnchorRect,
                                   isTranslation ? "xopp-note" : "xopp-ai");
        if (const auto* existing = targetPage->findStickyNoteById(note.id)) {
            prevNote = *existing;
        }
        note.anchorX1 = this->currentAnchorRect.x1;
        note.anchorY1 = this->currentAnchorRect.y1;
        note.anchorX2 = this->currentAnchorRect.x2;
        note.anchorY2 = this->currentAnchorRect.y2;
        const double maxRightX = std::max(10.0, targetPage->getWidth() - 28.0);
        const double maxBotY = std::max(10.0, targetPage->getHeight() - 28.0);
        if (!isTranslation) {
            // Margin AI sparkle anchor: place cleanly in the right page margin corridor & avoid stacking overlap
            note.x = std::clamp(std::max(std::max(this->currentAnchorRect.x1, this->currentAnchorRect.x2) + 12.0,
                                         targetPage->getWidth() - 30.0),
                                10.0, maxRightX);
            double candY = std::clamp(std::min(this->currentAnchorRect.y1, this->currentAnchorRect.y2), 10.0, maxBotY);
            for (int iter = 0; iter < 8; ++iter) {
                bool clash = false;
                for (const auto& ex: targetPage->getStickyNotes()) {
                    if (std::abs(ex.x - note.x) < 18.0 && std::abs(ex.y - candY) < 22.0) {
                        clash = true;
                        break;
                    }
                }
                if (!clash) break;
                candY = std::min(maxBotY, candY + 24.0);
            }
            note.y = candY;
        } else {
            note.x = std::clamp(std::max(this->currentAnchorRect.x1, this->currentAnchorRect.x2) + 8.0, 10.0,
                                maxRightX);
            note.y = std::clamp(std::min(this->currentAnchorRect.y1, this->currentAnchorRect.y2), 10.0, maxBotY);
        }
        note.quoteText = quoteOverride;
        note.noteText = noteBody;
        note.author = isTranslation ? "Xournal++ Studio" : "Xournal++ Studio AI";
        note.color = Color{isTranslation ? 0xFFFFDC33U : 0xFF295FCFU};
        note.modDate = makeModDateString();
        note.isTranslationNote = isTranslation;
        note.dirty = true;
        targetPage->addOrUpdateStickyNote(note);
        newNote = note;
    }
    doc->unlock();
    if (targetPage && newNote) {
        this->control->getUndoRedoHandler()->addUndoAction(
                std::make_unique<StickyNoteUndoAction>(targetPage, prevNote, newNote, undoLabel));
    }
    if (this->control->getWindow() && this->control->getWindow()->getXournal()) {
        gtk_widget_queue_draw(this->control->getWindow()->getXournal()->getWidget());
    }
    if (this->onNoteSaved) {
        this->onNoteSaved();
    }
    if (isTranslation) {
        setHeaderBadge("已存为便签", false, true);
    }
}

void AcademicTranslatePopover::openAiConfigInDrawer() {
    ensureScrollListeners();
    const bool wasAlreadyOpen = this->visible && !this->dockedClosing;
    this->panelMode = PanelMode::AiAssistant;
    this->lastWasLookupOnly = true;
    this->aiConfigOpen = true;
    this->aiHistoryOpen = false;
    this->visible = true;
    this->dockedClosing = false;
    if (this->card) gtk_widget_set_sensitive(this->card, TRUE);
    syncAiConfigUiFromSettings();
    updateAiProviderChip();
    prepareDockedStyleBeforeOpen();
    applyPanelModeUi(wasAlreadyOpen);
    setDockedMode(true, false);
    // Avoid jarring full-text blue selection highlight on pre-filled encrypted API key
    if (this->aiKeyEntry) {
        const char* cur = gtk_entry_get_text(GTK_ENTRY(this->aiKeyEntry));
        if (cur && *cur) {
            gtk_editable_select_region(GTK_EDITABLE(this->aiKeyEntry), 0, 0);
            if (this->aiTestBtn) gtk_widget_grab_focus(this->aiTestBtn);
        } else {
            gtk_widget_grab_focus(this->aiKeyEntry);
        }
    }
}

void AcademicTranslatePopover::showAiHome() {
    ensureDocumentSessionSynced();
    ensureScrollListeners();
    this->panelMode = PanelMode::AiAssistant;
    this->lastWasLookupOnly = true;
    this->hasManualPos = false;
    this->lockedPlacementSide = 0;
    this->currentCleanedText.clear();
    this->currentRawText.clear();
    this->aiPendingImageB64.clear();
    updateAiThumbPixbuf("");
    if (this->control && this->control->getDocument()) {
        this->currentPageIdx = (this->mainWindow && this->mainWindow->getXournal())
                                       ? this->mainWindow->getXournal()->getCurrentPage()
                                       : 0;
        this->aiContextOverview =
                AcademicTranslate::DocumentContextExtractor::instance().getOrExtractOverview(
                        this->control->getDocument());
    }
    syncAiConfigUiFromSettings();
    updateAiProviderChip();
    // Never dump raw API key form on first open; show friendly onboarding welcome card instead
    this->aiConfigOpen = false;
    this->aiHistoryOpen = false;
    this->aiEditingConfig = false;
    const bool wasAlreadyOpen = this->visible && !this->dockedClosing;
    this->visible = true;
    this->dockedClosing = false;
    if (this->card) gtk_widget_set_sensitive(this->card, TRUE);
    if (!this->userPrefersFloatingAi) {
        prepareDockedStyleBeforeOpen();
        applyPanelModeUi(wasAlreadyOpen);
        setDockedMode(true, false);
    } else {
        if (this->pinnedRight) {
            setDockedMode(false, false);
        }
        applyPanelModeUi(wasAlreadyOpen);
        if (this->card) {
            animateFloatingCardShow();
        }
    }
    if (hasUsableAiConfig(nullptr)) {
        focusAiPromptInput();
    }
}

void AcademicTranslatePopover::showAiForSelection(size_t pageIdx, size_t pdfPageNr, const std::string& rawText,
                                                  const XojPdfRectangle& anchorRect, int widgetX, int widgetY,
                                                  bool autoSendDefault) {
    ensureDocumentSessionSynced();
    ensureScrollListeners();
    this->panelMode = PanelMode::AiAssistant;
    this->lastWasLookupOnly = false;
    this->hasManualPos = false;
    this->currentPageIdx = pageIdx;
    this->currentPdfPageNr = pdfPageNr;
    this->currentAnchorRect = anchorRect;
    this->currentRawText = rawText;
    this->anchorWidgetX = widgetX;
    this->anchorWidgetY = widgetY;
    this->aiPendingImageB64.clear();
    updateAiThumbPixbuf("");

    std::vector<XojPdfPage::GlyphLayoutItem> layout;
    if (this->control && this->control->getDocument() && pdfPageNr != npos) {
        Document* doc = this->control->getDocument();
        doc->lock_shared();
        if (auto pg = doc->getPdfPage(pdfPageNr)) {
            layout = pg->getTextLayout();
        }
        doc->unlock_shared();
    }
    auto cleaned = AcademicTranslate::cleanAcademicText(rawText, layout, &anchorRect);
    this->currentCleanedText = cleaned.cleanedText;
    this->currentGranularity = cleaned.granularity;

    if (this->control && this->control->getDocument()) {
        auto snap = AcademicTranslate::DocumentContextExtractor::instance().buildSnapshot(
                this->control->getDocument(), pdfPageNr, this->currentCleanedText);
        this->aiContextOverview = snap.paperOverview;
        this->aiContextSnippet = snap.surroundingParagraph;
    }

    resetAiConversation(true);
    syncAiConfigUiFromSettings();
    updateAiProviderChip();
    this->aiConfigOpen = false;
    this->aiHistoryOpen = false;
    this->aiEditingConfig = false;
    const bool hasKey = hasUsableAiConfig(nullptr);
    const bool wasAlreadyOpen = this->visible && !this->dockedClosing;
    this->visible = true;
    this->dockedClosing = false;
    if (this->card) gtk_widget_set_sensitive(this->card, TRUE);
    this->lockedPlacementSide = 0;
    recordAnalyzedPage1(pageIdx + 1);
    if (!this->userPrefersFloatingAi) {
        prepareDockedStyleBeforeOpen();
        applyPanelModeUi(wasAlreadyOpen);
        setDockedMode(true, false);
    } else {
        if (this->pinnedRight) {
            setDockedMode(false, false);
        }
        applyPanelModeUi(wasAlreadyOpen);
        if (this->card) {
            animateFloatingCardShow();
        }
    }

    if (autoSendDefault && hasKey && !this->currentCleanedText.empty()) {
        sendAiUserPrompt("请结合上下文简要解释这段内容的核心意思与关键点：\n> " + this->currentCleanedText,
                         AcademicTranslate::AiTaskKind::SelectionExplain, {},
                         "解释选中内容的核心意思与关键点");
    }
}

void AcademicTranslatePopover::refreshOcrCardUi() {
    if (this->ocrCardBox) {
        gtk_widget_set_visible(this->ocrCardBox, this->panelMode == PanelMode::AiAssistant && !this->aiConfigOpen &&
                                                         this->ocrActive);
    }
    if (this->ocrStatusLabel) {
        gtk_label_set_text(GTK_LABEL(this->ocrStatusLabel), this->ocrStatusText.c_str());
        gtk_widget_set_tooltip_text(this->ocrStatusLabel,
                                    this->ocrStatusTooltip.empty() ? nullptr : this->ocrStatusTooltip.c_str());
    }
    if (this->ocrResultBuffer) {
        const std::string& shown = this->ocrRunning && !this->ocrStreamingDraft.empty()
                                           ? this->ocrStreamingDraft
                                           : (!this->ocrResultText.empty() ? this->ocrResultText : this->ocrRawText);
        gtk_text_buffer_set_text(this->ocrResultBuffer, shown.c_str(), static_cast<gint>(shown.size()));
    }
    bool hasVisionCap = false;
    if (hasUsableAiConfig(nullptr) && this->control && this->control->getSettings()) {
        const auto cfg = this->control->getSettings()->getTranslateConfig();
        const auto& preset = AcademicTranslate::findAiProviderPreset(cfg.aiProvider);
        hasVisionCap = preset.supportsVision || !cfg.aiVisionModel.empty();
    }
    const bool hasText = !this->ocrResultText.empty() && !this->ocrRunning;
    if (this->ocrCopyBtn) gtk_widget_set_sensitive(this->ocrCopyBtn, hasText);
    if (this->ocrInsertBtn) gtk_widget_set_sensitive(this->ocrInsertBtn, hasText);
    if (this->ocrSendToAiBtn) gtk_widget_set_sensitive(this->ocrSendToAiBtn, hasText && !this->aiStreaming);
    if (this->ocrCloudBtn) {
        const bool canRetryCloud =
                !this->ocrRunning && hasVisionCap &&
                (!this->ocrPendingImageB64.empty() ||
                 (this->ocrAnchorRect.x2 > this->ocrAnchorRect.x1 && this->ocrAnchorRect.y2 > this->ocrAnchorRect.y1));
        gtk_widget_set_visible(this->ocrCloudBtn, hasVisionCap);
        gtk_widget_set_sensitive(this->ocrCloudBtn, canRetryCloud);
    }
    if (this->ocrReflowBtn) {
        const bool canReflow = !this->ocrRawText.empty() && !this->ocrRunning;
        gtk_widget_set_sensitive(this->ocrReflowBtn, canReflow);
        gtk_button_set_label(GTK_BUTTON(this->ocrReflowBtn), this->ocrShowingCleaned ? "原换行" : "整理断行");
    }
}

std::string AcademicTranslatePopover::renderOcrRegionPng(const PageRef& targetPage,
                                                         const XojPdfRectangle& anchorRect) const {
    if (!this->control || !this->control->getDocument() || !targetPage) {
        return {};
    }
    Document* doc = this->control->getDocument();
    std::string pngBytes;
    {
        std::shared_lock<Document> docLock(*doc);
        if (doc->indexOf(targetPage) == npos) {
            return {};
        }
        const double pageW = std::max(10.0, targetPage->getWidth());
        const double pageH = std::max(10.0, targetPage->getHeight());
        const double rx1 = std::clamp(std::min(anchorRect.x1, anchorRect.x2), 0.0, pageW);
        const double ry1 = std::clamp(std::min(anchorRect.y1, anchorRect.y2), 0.0, pageH);
        const double rx2 = std::clamp(std::max(anchorRect.x1, anchorRect.x2), 0.0, pageW);
        const double ry2 = std::clamp(std::max(anchorRect.y1, anchorRect.y2), 0.0, pageH);
        const double selW = rx2 - rx1;
        const double selH = ry2 - ry1;
        if (selW < 2.0 || selH < 2.0) {
            return {};
        }
        const size_t pdfPageNr = targetPage->getPdfPageNr();
        auto pdfPg = (pdfPageNr != npos) ? doc->getPdfPage(pdfPageNr) : nullptr;
        const double maxDim = std::max({selW, selH, 1.0});
        const double effScale = std::min(2.0, 1152.0 / maxDim);
        const int cropPxW = std::max(1, static_cast<int>(std::ceil(selW * effScale)));
        const int cropPxH = std::max(1, static_cast<int>(std::ceil(selH * effScale)));
        const int imgW = std::clamp(cropPxW, 24, 1152);
        const int imgH = std::clamp(cropPxH, 24, 1152);
        const double padOffX = std::max(0.0, (imgW - selW * effScale) * 0.5);
        const double padOffY = std::max(0.0, (imgH - selH * effScale) * 0.5);
        cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_RGB24, imgW, imgH);
        if (cairo_surface_status(surf) == CAIRO_STATUS_SUCCESS) {
            cairo_t* cr = cairo_create(surf);
            cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
            cairo_paint(cr);
            cairo_save(cr);
            cairo_translate(cr, padOffX, padOffY);
            cairo_scale(cr, effScale, effScale);
            cairo_translate(cr, -rx1, -ry1);
            cairo_rectangle(cr, rx1, ry1, selW, selH);
            cairo_clip(cr);
            if (pdfPg) {
                pdfPg->render(cr);
            }
            DocumentView localView;
            xoj::view::BackgroundFlags noPdf = {xoj::view::HIDE_PDF_BACKGROUND, xoj::view::SHOW_IMAGE_BACKGROUND,
                                                xoj::view::SHOW_RULING_BACKGROUND,
                                                xoj::view::DONT_FORCE_BACKGROUND_COLOR,
                                                xoj::view::USE_DOCUMENT_VISIBILITY};
            localView.drawPage(targetPage, cr, true, noPdf);
            cairo_restore(cr);
            cairo_destroy(cr);

            pngBytes = AcademicTranslate::DocumentContextExtractor::encodeSurfaceToFastImageBase64AndDestroy(surf, 90);
        } else {
            cairo_surface_destroy(surf);
        }
    }
    return pngBytes;
}

void AcademicTranslatePopover::startIndependentOcr(size_t pageIdx, size_t pdfPageNr, const std::string& pngBase64,
                                                   const std::string& fallbackText,
                                                   const XojPdfRectangle& anchorRect) {
    this->ocrEngine.cancel();
    ++this->ocrRequestEpoch;
    const uint64_t ocrEpoch = this->ocrRequestEpoch;
    const uint64_t docEpoch = this->docSwitchEpoch;
    const std::string docKey = this->activeDocSessionKey;

    this->ocrActive = true;
    this->ocrRunning = false;
    this->ocrShowingCleaned = false;
    this->ocrPageIdx = pageIdx;
    this->ocrPdfPageNr = pdfPageNr;
    if (this->control && this->control->getDocument()) {
        Document* doc = this->control->getDocument();
        std::shared_lock<Document> docLock(*doc);
        auto locked = this->ocrSourcePage.lock();
        if (locked && doc->indexOf(locked) == pageIdx) {
            this->ocrPdfPageNr = locked->getPdfPageNr();
        } else if (pageIdx < doc->getPageCount()) {
            PageRef page = doc->getPage(pageIdx);
            this->ocrSourcePage = page;
            if (page) {
                this->ocrPdfPageNr = page->getPdfPageNr();
            }
        } else {
            this->ocrSourcePage.reset();
        }
    } else {
        this->ocrSourcePage.reset();
    }
    this->ocrAnchorRect = anchorRect;
    this->ocrRawText = fallbackText;
    this->ocrResultText.clear();
    this->ocrStreamingDraft.clear();
    this->ocrStatusTooltip.clear();
    this->ocrPendingImageB64 = pngBase64;
    applyPanelModeUi();

    const bool hasKey = hasUsableAiConfig(nullptr);
    bool hasVisionCap = false;
    if (hasKey && this->control && this->control->getSettings()) {
        const auto cfg = this->control->getSettings()->getTranslateConfig();
        const auto& preset = AcademicTranslate::findAiProviderPreset(cfg.aiProvider);
        hasVisionCap = preset.supportsVision || !cfg.aiVisionModel.empty();
    }

    if (hasVisionCap && !pngBase64.empty()) {
        this->ocrRunning = true;
        if (!fallbackText.empty()) {
            this->ocrResultText = fallbackText;
            this->ocrStatusText = "云端视觉识别中（暂显 PDF 底层文字）…";
        } else {
            this->ocrStatusText = "正在识别截图文字…";
        }
        refreshOcrCardUi();
        updateOverlayPlacement();

        AcademicTranslate::AiChatRequest req;
        req.config = this->control->getSettings()->getTranslateConfig();
        req.taskKind = AcademicTranslate::AiTaskKind::VisionOcr;
        // Strict privacy boundary: send ONLY the cropped image and OCR instruction (no overview/history/context).
        req.paperOverview.clear();
        req.contextSnippet.clear();
        req.history.push_back(
                {"user",
                 "请忠实提取截图中的全部印刷与手写文字，保持原始段落换行，不要添加任何开场白或多余解释。",
                 "OCR 提取文字", pngBase64});

        std::weak_ptr<bool> weakAlive = this->aliveToken;
        AcademicTranslate::TranslationCallbackBundle cbs;
        cbs.onDelta = [this, weakAlive, ocrEpoch, docEpoch, docKey](const std::string& delta) {
            auto alive = weakAlive.lock();
            if (!alive || !*alive) return;
            if (this->ocrRequestEpoch != ocrEpoch || this->docSwitchEpoch != docEpoch ||
                this->activeDocSessionKey != docKey) {
                return;
            }
            this->ocrStreamingDraft.append(delta);
            this->ocrStatusText = "正在输出…";
            refreshOcrCardUi();
        };
        cbs.onDone = [this, weakAlive, ocrEpoch, docEpoch, docKey](const std::string& full, bool) {
            auto alive = weakAlive.lock();
            if (!alive || !*alive) return;
            if (this->ocrRequestEpoch != ocrEpoch || this->docSwitchEpoch != docEpoch ||
                this->activeDocSessionKey != docKey) {
                return;
            }
            this->ocrRunning = false;
            this->ocrRawText = full;
            this->ocrResultText = full;
            this->ocrStreamingDraft.clear();
            this->ocrPendingImageB64.clear();
            this->ocrStatusText = "识别完成（独立于 AI 对话）";
            this->ocrStatusTooltip.clear();
            refreshOcrCardUi();
            updateOverlayPlacement();
        };
        cbs.onError = [this, weakAlive, ocrEpoch, docEpoch, docKey](const std::string& err, bool) {
            auto alive = weakAlive.lock();
            if (!alive || !*alive) return;
            if (this->ocrRequestEpoch != ocrEpoch || this->docSwitchEpoch != docEpoch ||
                this->activeDocSessionKey != docKey) {
                return;
            }
            this->ocrRunning = false;
            this->ocrStreamingDraft.clear();
            if (!this->ocrRawText.empty()) {
                this->ocrResultText = this->ocrRawText;
                this->ocrStatusText = "云端 OCR 失败（" + err + "），已保留 PDF 文字层";
                this->ocrStatusTooltip = err;
            } else {
                this->ocrResultText.clear();
                this->ocrStatusText = err;
                this->ocrStatusTooltip = err;
            }
            refreshOcrCardUi();
            updateOverlayPlacement();
        };
        this->ocrEngine.startAiChat(std::move(req), std::move(cbs));
        return;
    }

    // Local PDF text-layer instant path (0 ms): preserve original line breaks by default.
    if (!fallbackText.empty()) {
        this->ocrPendingImageB64.clear();
        this->ocrResultText = fallbackText;
        this->ocrStatusText = hasVisionCap
                                      ? "已秒提 PDF 原生文字（若有公式乱码可点「云端重识」）"
                                      : (hasKey && !hasVisionCap
                                                 ? "当前模型不支持视觉，已直提 PDF 原生文字"
                                                 : "已直提 PDF 原生文字（配视觉模型可识别手写）");
        refreshOcrCardUi();
        updateOverlayPlacement();
        return;
    }

    this->ocrResultText.clear();
    this->ocrStatusText = pngBase64.empty()
                                  ? "选区截图失败，请重新框选后再试。"
                                  : (hasKey && !hasVisionCap
                                             ? "无文字层且当前模型不支持视觉，请切换支持图片的模型。"
                                             : "无文字层，请先配置视觉大模型（硅基流动 / Gemini / 通义千问）。");
    this->ocrStatusTooltip = this->ocrStatusText;
    refreshOcrCardUi();
    if (hasVisionCap && pngBase64.empty() && this->mainWindow) {
        this->mainWindow->showQuickToolToast("选区截图失败，请重新框选", Color{0xFFDC2626U}, false);
    }
    updateOverlayPlacement();
}

void AcademicTranslatePopover::insertTextToCanvas(const std::string& bodyText) {
    insertTextToCanvas(bodyText, this->currentPageIdx, this->currentAnchorRect, true);
}

void AcademicTranslatePopover::insertTextToCanvas(const std::string& bodyText, size_t targetPageIdx,
                                                  const XojPdfRectangle& anchorRect, bool useTargetAnchor,
                                                  const std::weak_ptr<XojPage>* requiredSourcePage) {
    if (bodyText.empty() || !this->control || !this->control->getDocument()) {
        return;
    }
    Document* doc = this->control->getDocument();
    const size_t curPageIdx = this->control->getCurrentPageNo();

    PageRef page;
    Layer* layer = nullptr;
    Text* rawPtr = nullptr;
    size_t idx = 0;
    bool overflowedPage = false;

    {
        std::unique_lock<Document> docLock(*doc);
        if (requiredSourcePage != nullptr) {
            PageRef reqPage = requiredSourcePage->lock();
            const size_t reqIdx = reqPage ? doc->indexOf(reqPage) : npos;
            if (!reqPage || reqIdx == npos) {
                docLock.unlock();
                this->ocrStatusText = "原选区所在页面已删除或已变更，无法插入画布。";
                this->ocrStatusTooltip = this->ocrStatusText;
                refreshOcrCardUi();
                if (this->mainWindow) {
                    this->mainWindow->showQuickToolToast("原选区所在页面已删除，无法插入文本框", Color{0xFFF59E0BU},
                                                         false);
                }
                return;
            }
            idx = reqIdx;
            page = reqPage;
            targetPageIdx = reqIdx;
        } else {
            const size_t pc = doc->getPageCount();
            idx = (pc == 0) ? 0 : std::min(curPageIdx, pc - 1);
            page = (pc > 0) ? doc->getPage(idx) : nullptr;
            if (!page) {
                return;
            }
        }
        layer = page->getSelectedLayer();
        if (!layer || layer->isLocked() || !page->isLayerVisible(page->getSelectedLayerId())) {
            docLock.unlock();
            if (this->mainWindow) {
                this->mainWindow->showQuickToolToast("当前图层已锁定或隐藏，无法插入文本框", Color{0xFFF59E0BU}, false);
            }
            return;
        }

        auto textElem = std::make_unique<Text>();
        XojFont font = this->control->getSettings() ? this->control->getSettings()->getFont() : XojFont{};
        if (font.getSize() < 8.0) {
            font.setSize(12.0);
        }
        textElem->setFont(font);
        textElem->setText(flattenMarkdownTablesForCanvas(bodyText));

        const double pw = std::max(100.0, page->getWidth());
        const double ph = std::max(100.0, page->getHeight());
        constexpr double kMargin = 16.0;
        constexpr double kGap = 12.0;
        const double maxWrapW = std::clamp(pw - 2.0 * kMargin, 120.0, 460.0);

        // Measure true rendered text extents via getBoundingBox() (createPangoLayout() alone does not set text).
        textElem->setWrap(Text::NO_WRAP);
        auto bb = textElem->getBoundingBox();
        if (bb.width > maxWrapW) {
            textElem->setWrap(maxWrapW);
            bb = textElem->getBoundingBox();
        }
        const double boxW = std::max(24.0, std::min(pw - 2.0 * kMargin, bb.width));
        overflowedPage = (bb.height > ph - 2.0 * kMargin);
        const double boxH = std::max(18.0, std::min(ph - 2.0 * kMargin, bb.height));

        const bool samePageAnchor = useTargetAnchor && (idx == targetPageIdx) && (anchorRect.x2 > anchorRect.x1);
        double tx = std::clamp(pw * 0.14, kMargin, std::max(kMargin, pw - boxW - kMargin));
        double ty = overflowedPage ? kMargin : std::clamp(ph * 0.22, kMargin, std::max(kMargin, ph - boxH - kMargin));
        if (samePageAnchor && !overflowedPage) {
            const double maxX = std::max(kMargin, pw - boxW - kMargin);
            const double maxY = std::max(kMargin, ph - boxH - kMargin);
            const bool fitsBelow = (anchorRect.y2 + kGap + boxH <= ph - kMargin);
            const bool fitsAbove = (anchorRect.y1 - kGap - boxH >= kMargin);
            const bool fitsRight = (anchorRect.x2 + kGap + boxW <= pw - kMargin);
            const bool fitsLeft = (anchorRect.x1 - kGap - boxW >= kMargin);
            if (fitsBelow) {
                tx = std::clamp(anchorRect.x1, kMargin, maxX);
                ty = std::clamp(anchorRect.y2 + kGap, kMargin, maxY);
            } else if (fitsAbove) {
                tx = std::clamp(anchorRect.x1, kMargin, maxX);
                ty = std::clamp(anchorRect.y1 - kGap - boxH, kMargin, maxY);
            } else if (fitsRight) {
                tx = std::clamp(anchorRect.x2 + kGap, kMargin, maxX);
                ty = std::clamp(anchorRect.y1, kMargin, maxY);
            } else if (fitsLeft) {
                tx = std::clamp(anchorRect.x1 - kGap - boxW, kMargin, maxX);
                ty = std::clamp(anchorRect.y1, kMargin, maxY);
            } else {
                tx = std::clamp(anchorRect.x1, kMargin, maxX);
                ty = std::clamp(anchorRect.y2 + kGap, kMargin, maxY);
            }
        } else if (samePageAnchor && overflowedPage) {
            tx = std::clamp(anchorRect.x1, kMargin, std::max(kMargin, pw - boxW - kMargin));
        }

        // Stair-step offset consecutive insertions at the same landing position to avoid overlapping copies.
        if (this->lastInsertedCanvasPageIdx == idx && std::abs(this->lastInsertedCanvasX - tx) < 1.0 &&
            std::abs(this->lastInsertedCanvasY - ty) < 1.0) {
            ++this->consecutiveInsertCount;
            const double step = static_cast<double>(this->consecutiveInsertCount % 6) * 16.0;
            tx = std::clamp(tx + step, kMargin, std::max(kMargin, pw - boxW - kMargin));
            ty = std::clamp(ty + step, kMargin, std::max(kMargin, ph - boxH - kMargin));
        } else {
            this->lastInsertedCanvasPageIdx = idx;
            this->lastInsertedCanvasX = tx;
            this->lastInsertedCanvasY = ty;
            this->consecutiveInsertCount = 0;
        }

        // Sample local background luminance (including PDF pages) so inserted text stays legible on dark pages.
        double lum = 255.0;
        if (page->getBackgroundType().isPdfPage()) {
            const size_t pdfPageNr = page->getPdfPageNr();
            if (pdfPageNr != npos) {
                if (auto pdfPg = doc->getPdfPage(pdfPageNr)) {
                    constexpr int kSampleSz = 24;
                    cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_RGB24, kSampleSz, kSampleSz);
                    if (cairo_surface_status(surf) == CAIRO_STATUS_SUCCESS) {
                        cairo_t* cr = cairo_create(surf);
                        cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
                        cairo_paint(cr);
                        const double sw = std::max(16.0, boxW);
                        const double sh = std::max(16.0, boxH);
                        cairo_scale(cr, static_cast<double>(kSampleSz) / sw, static_cast<double>(kSampleSz) / sh);
                        cairo_translate(cr, -tx, -ty);
                        pdfPg->render(cr);
                        cairo_destroy(cr);
                        cairo_surface_flush(surf);
                        const unsigned char* data = cairo_image_surface_get_data(surf);
                        const int stride = cairo_image_surface_get_stride(surf);
                        double sumLum = 0.0;
                        for (int y = 0; y < kSampleSz; ++y) {
                            const uint32_t* row = reinterpret_cast<const uint32_t*>(data + y * stride);
                            for (int x = 0; x < kSampleSz; ++x) {
                                const uint32_t px = row[x];
                                const double r = static_cast<double>((px >> 16U) & 0xFFU);
                                const double g = static_cast<double>((px >> 8U) & 0xFFU);
                                const double b = static_cast<double>(px & 0xFFU);
                                sumLum += 0.299 * r + 0.587 * g + 0.114 * b;
                            }
                        }
                        lum = sumLum / static_cast<double>(kSampleSz * kSampleSz);
                    }
                    cairo_surface_destroy(surf);
                }
            }
        } else {
            const Color bg = page->getBackgroundColor();
            lum = 0.299 * static_cast<double>(bg.red) + 0.587 * static_cast<double>(bg.green) +
                  0.114 * static_cast<double>(bg.blue);
        }
        textElem->setColor(lum < 120.0 ? Color{0xFFF1F5F9U} : Color{0xFF1F2937U});
        textElem->move(tx, ty);

        rawPtr = textElem.get();
        layer->addElement(std::move(textElem));
    }

    if (auto* undo = this->control->getUndoRedoHandler()) {
        undo->addUndoAction(std::make_unique<InsertUndoAction>(page, layer, rawPtr));
    }
    page->fireElementChanged(rawPtr);

    if (this->mainWindow && this->mainWindow->getXournal()) {
        if (XojPageView* view = this->mainWindow->getXournal()->getViewFor(idx)) {
            if (auto sel = SelectionFactory::createFromElementOnActiveLayer(this->control, page, view, rawPtr)) {
                this->mainWindow->getXournal()->setSelection(sel.release());
            }
        }
    }
    if (this->mainWindow) {
        this->mainWindow->showQuickToolToast(
                overflowedPage ? "文本较长已顶格插入并选中，可缩放字号或拆分 (Ctrl+Z 可撤销)"
                               : "已作为可编辑文本框插入当前页并选中 (Ctrl+Z 可撤销)",
                overflowedPage ? Color{0xFFF59E0BU} : Color{0xFF295FCFU}, false);
    }
}

void AcademicTranslatePopover::showVisionSelection(size_t pageIdx, size_t pdfPageNr, const std::string& pngBase64,
                                                   const std::string& fallbackText, const XojPdfRectangle& anchorRect,
                                                   int widgetX, int widgetY, bool autoSendDefault, bool autoOcr) {
    ensureDocumentSessionSynced();
    ensureScrollListeners();
    this->panelMode = PanelMode::AiAssistant;
    this->lastWasLookupOnly = false;
    this->hasManualPos = false;
    this->anchorWidgetX = widgetX;
    this->anchorWidgetY = widgetY;
    const bool wasAlreadyOpen = this->visible && !this->dockedClosing;
    this->visible = true;
    this->dockedClosing = false;
    if (this->card) gtk_widget_set_sensitive(this->card, TRUE);
    this->lockedPlacementSide = 0;

    if (autoOcr) {
        // Independent OCR path: NEVER call getOrExtractOverview(), NEVER reset/cancel ongoing AI chat!
        this->aiConfigOpen = false;
        this->aiHistoryOpen = false;
        this->aiEditingConfig = false;
        this->ocrActive = true;
        if (!this->userPrefersFloatingAi) {
            prepareDockedStyleBeforeOpen();
            applyPanelModeUi(wasAlreadyOpen);
            setDockedMode(true, false);
        } else {
            if (this->pinnedRight) {
                setDockedMode(false, false);
            }
            applyPanelModeUi(wasAlreadyOpen);
            if (this->card) {
                animateFloatingCardShow();
            }
        }
        startIndependentOcr(pageIdx, pdfPageNr, pngBase64, fallbackText, anchorRect);
        return;
    }

    this->currentPageIdx = pageIdx;
    this->currentPdfPageNr = pdfPageNr;
    this->currentAnchorRect = anchorRect;
    this->currentRawText = fallbackText;
    this->currentCleanedText = AcademicTranslate::cleanAcademicText(fallbackText).cleanedText;
    this->aiPendingImageB64 = pngBase64;
    updateAiThumbPixbuf(pngBase64);
    if (this->control && this->control->getDocument()) {
        this->aiContextOverview = AcademicTranslate::DocumentContextExtractor::instance().getOrExtractOverview(
                this->control->getDocument());
    }
    resetAiConversation(true);
    syncAiConfigUiFromSettings();
    updateAiProviderChip();
    this->aiConfigOpen = false;
    this->aiHistoryOpen = false;
    this->aiEditingConfig = false;
    const bool hasKey = hasUsableAiConfig(nullptr);
    recordAnalyzedPage1(pageIdx + 1);
    if (!this->userPrefersFloatingAi) {
        prepareDockedStyleBeforeOpen();
        applyPanelModeUi(wasAlreadyOpen);
        setDockedMode(true, false);
    } else {
        if (this->pinnedRight) {
            setDockedMode(false, false);
        }
        applyPanelModeUi(wasAlreadyOpen);
        if (this->card) {
            animateFloatingCardShow();
        }
    }

    if (autoSendDefault && hasKey && !pngBase64.empty()) {
        sendAiUserPrompt("请识别并解析截图中的公式、图表或手写演算内容。", AcademicTranslate::AiTaskKind::VisionAsk,
                         pngBase64);
    } else {
        bool fromPen = false;
        if (GdkEvent* curEv = gtk_get_current_event()) {
            if (GdkDevice* dev = gdk_event_get_source_device(curEv)) {
                const GdkInputSource src = gdk_device_get_source(dev);
                fromPen = (src == GDK_SOURCE_PEN || src == GDK_SOURCE_ERASER);
            }
            gdk_event_free(curEv);
        }
        if (fromPen && currentProviderSupportsVision() && this->inkPromptPad) {
            this->inkPromptPad->clear();
            if (this->mainWindow) {
                const bool isEr = this->mainWindow->isReaderMode()
                                          ? (this->mainWindow->getSmartInkToolType() == TOOL_ERASER)
                                          : (this->control && this->control->getToolHandler() &&
                                             this->control->getToolHandler()->getToolType() == TOOL_ERASER);
                this->inkPromptPad->setEraserMode(isEr);
            }
            this->inkPromptPad->setVisible(true);
            syncAiInkToggleButtonUi();
            if (this->mainWindow) {
                this->mainWindow->ensureRightAiDrawerHealthyWidth();
            }
            updateOverlayPlacement();
        } else if (hasKey) {
            focusAiPromptInput();
        }
    }
}

void AcademicTranslatePopover::syncDockedPanelContent() {
    if (!this->dockedPanel) return;
    if (this->dockedPageLabel) {
        std::string pgTxt = this->lastWasLookupOnly
                                    ? "速查输入"
                                    : ("第 " + std::to_string(this->currentPageIdx + 1) + " 页 · 原文");
        gtk_label_set_text(GTK_LABEL(this->dockedPageLabel), pgTxt.c_str());
    }
    if (this->dockedSourceLabel) {
        const std::string src = !this->currentRawText.empty() ? this->currentRawText : this->currentCleanedText;
        gtk_label_set_text(GTK_LABEL(this->dockedSourceLabel),
                           src.empty() ? "在文档中划选英文或中文即可在此实时对照翻译。" : src.c_str());
        gtk_label_set_selectable(GTK_LABEL(this->dockedSourceLabel), !src.empty());
        if (!src.empty()) {
            gtk_label_select_region(GTK_LABEL(this->dockedSourceLabel), 0, 0);
        }
    }
    if (this->dockedSourceMeta && this->sourceMetaLabel) {
        gtk_label_set_text(GTK_LABEL(this->dockedSourceMeta),
                           gtk_label_get_text(GTK_LABEL(this->sourceMetaLabel)));
    }
    if (this->dockedResultBuffer) {
        gtk_text_buffer_set_text(this->dockedResultBuffer, this->currentResultText.c_str(),
                                 static_cast<gint>(this->currentResultText.size()));
    }
    if (this->dockedModeChip && this->control && this->control->getSettings()) {
        const bool isOffline = (this->control->getSettings()->getTranslateConfig().provider == "offline_local");
        gtk_button_set_label(GTK_BUTTON(this->dockedModeChip), isOffline ? "仅本地" : "允许联网");
        GtkStyleContext* sc = gtk_widget_get_style_context(this->dockedModeChip);
        if (isOffline) gtk_style_context_add_class(sc, "local-offline");
        else gtk_style_context_remove_class(sc, "local-offline");
    }
    updateAiProviderChip();
}

void AcademicTranslatePopover::prepareDockedStyleBeforeOpen() {
    this->pinnedRight = true;
    this->dockedClosing = false;
    if (!this->card) {
        return;
    }
    gtk_widget_set_sensitive(this->card, TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->card), "docked-right-drawer");
    if (this->aiTranscriptScroll) {
        gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(this->aiTranscriptScroll), FALSE);
        gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(this->aiTranscriptScroll), -1);
        gtk_widget_set_vexpand(this->aiTranscriptScroll, TRUE);
    }
    if (this->resultScroll) {
        gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(this->resultScroll), FALSE);
        gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(this->resultScroll), -1);
        gtk_widget_set_vexpand(this->resultScroll, TRUE);
    }
}

void AcademicTranslatePopover::detachDockedCardToOverlay() {
    if (!this->card) {
        return;
    }
    gtk_style_context_remove_class(gtk_widget_get_style_context(this->card), "docked-right-drawer");
    gtk_widget_set_sensitive(this->card, TRUE);
    if (this->overlay && gtk_widget_get_parent(this->card) != GTK_WIDGET(this->overlay)) {
        g_object_ref(this->card);
        if (GtkWidget* oldParent = gtk_widget_get_parent(this->card)) {
            gtk_container_remove(GTK_CONTAINER(oldParent), this->card);
        }
        gtk_overlay_add_overlay(this->overlay, this->card);
        gtk_overlay_set_overlay_pass_through(this->overlay, this->card, FALSE);
        g_object_unref(this->card);
    }
    GtkWidget* wref = this->mainWindow ? this->mainWindow->getWindow() : nullptr;
    if (this->aiTranscriptScroll) {
        gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(this->aiTranscriptScroll), TRUE);
        gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(this->aiTranscriptScroll),
                                                   StudioDpi::dp(160.0, wref));
        gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(this->aiTranscriptScroll),
                                                   StudioDpi::dp(380.0, wref));
        gtk_widget_set_vexpand(this->aiTranscriptScroll, FALSE);
    }
    if (this->resultScroll) {
        gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(this->resultScroll), TRUE);
        gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(this->resultScroll),
                                                   StudioDpi::dp(72.0, wref));
        gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(this->resultScroll),
                                                   StudioDpi::dp(240.0, wref));
        gtk_widget_set_vexpand(this->resultScroll, FALSE);
    }
}

void AcademicTranslatePopover::onDockedCloseAnimationFinished() {
    if (!this->dockedClosing || this->visible) {
        this->dockedClosing = false;
        if (this->card) {
            gtk_widget_set_sensitive(this->card, TRUE);
        }
        return;
    }
    this->dockedClosing = false;
    this->pinnedRight = false;
    this->syncingUi = true;
    if (this->btnPin) {
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(this->btnPin), FALSE);
        gtk_widget_set_tooltip_text(this->btnPin, "停靠右侧宽幅伴读栏");
        gtk_widget_queue_draw(this->btnPin);
    }
    this->syncingUi = false;
    stopCardRevealAnim();
    if (this->card) {
        gtk_widget_hide(this->card);
    }
    detachDockedCardToOverlay();
}

void AcademicTranslatePopover::setDockedMode(bool dock, bool reopenFloating) {
    if (!this->mainWindow || !this->card) {
        this->pinnedRight = dock;
        return;
    }
    this->pinnedRight = dock;
    this->dockedClosing = false;
    this->syncingUi = true;
    if (this->btnPin) {
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(this->btnPin), dock);
        gtk_widget_set_tooltip_text(this->btnPin, dock ? "取消停靠，恢复浮动卡片" : "停靠右侧宽幅伴读栏");
        gtk_widget_queue_draw(this->btnPin);
    }
    this->syncingUi = false;

    if (dock) {
        stopCardRevealAnim();
        this->cardRevealProgress = 1.0;
        this->cardRevealOpacity = 1.0;
        gtk_widget_set_opacity(this->card, 1.0);
        prepareDockedStyleBeforeOpen();
        gtk_widget_show(this->card);
        this->mainWindow->setRightAiDrawerVisible(true, this->card);
        gtk_widget_queue_draw(this->card);
    } else {
        // Detach card back to floating overlay FIRST so MainWindow collapses the now-empty drawer synchronously
        detachDockedCardToOverlay();
        this->mainWindow->setRightAiDrawerVisible(false, nullptr);
        if (reopenFloating && this->visible) {
            stopCardRevealAnim();
            this->cardRevealProgress = 1.0;
            this->cardRevealOpacity = 1.0;
            gtk_widget_set_opacity(this->card, 1.0);
            applyPanelModeUi(false);
            gtk_widget_show(this->card);
            updateOverlayPlacement();
        }
    }
    this->mainWindow->refreshAiHeaderActiveState();
}

void AcademicTranslatePopover::ensureScrollListeners() {
    if (this->hAdjWatched || this->vAdjWatched || !this->mainWindow) return;
    XournalView* xoj = this->mainWindow->getXournal();
    if (!xoj || !xoj->getWidget()) return;
    GtkWidget* sw = gtk_widget_get_ancestor(xoj->getWidget(), GTK_TYPE_SCROLLED_WINDOW);
    if (!sw) return;
    if (GtkAdjustment* hadj = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(sw))) {
        this->hAdjWatched = static_cast<GtkAdjustment*>(g_object_ref(hadj));
        this->hAdjHandlerId = g_signal_connect(hadj, "value-changed", G_CALLBACK(onScrollAdjChanged), this);
    }
    if (GtkAdjustment* vadj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(sw))) {
        this->vAdjWatched = static_cast<GtkAdjustment*>(g_object_ref(vadj));
        this->vAdjHandlerId = g_signal_connect(vadj, "value-changed", G_CALLBACK(onScrollAdjChanged), this);
    }
}

void AcademicTranslatePopover::disconnectScrollListeners() {
    if (this->hAdjWatched) {
        if (this->hAdjHandlerId != 0 && g_signal_handler_is_connected(this->hAdjWatched, this->hAdjHandlerId)) {
            g_signal_handler_disconnect(this->hAdjWatched, this->hAdjHandlerId);
        }
        g_object_unref(this->hAdjWatched);
        this->hAdjWatched = nullptr;
        this->hAdjHandlerId = 0;
    }
    if (this->vAdjWatched) {
        if (this->vAdjHandlerId != 0 && g_signal_handler_is_connected(this->vAdjWatched, this->vAdjHandlerId)) {
            g_signal_handler_disconnect(this->vAdjWatched, this->vAdjHandlerId);
        }
        g_object_unref(this->vAdjWatched);
        this->vAdjWatched = nullptr;
        this->vAdjHandlerId = 0;
    }
    auto disconnectTranscriptAdj = [this](GtkWidget* scroll) {
        if (scroll && GTK_IS_SCROLLED_WINDOW(scroll)) {
            if (GtkWidget* vsb = gtk_scrolled_window_get_vscrollbar(GTK_SCROLLED_WINDOW(scroll));
                vsb && GTK_IS_RANGE(vsb)) {
                if (GtkAdjustment* vadj = gtk_range_get_adjustment(GTK_RANGE(vsb))) {
                    g_signal_handlers_disconnect_by_data(vadj, this);
                }
            }
        }
    };
    disconnectTranscriptAdj(this->aiTranscriptScroll);
    disconnectTranscriptAdj(this->dockedAiScroll);
}

void AcademicTranslatePopover::onScrollAdjChanged(GtkAdjustment*, gpointer userData) {
    auto* self = static_cast<AcademicTranslatePopover*>(userData);
    if (!self || !self->visible || self->pinnedRight || self->hasManualPos || self->lastWasLookupOnly) {
        return;
    }
    if (!self->aiStreaming && self->hasOpenScrollBaseline && self->mainWindow && self->mainWindow->getXournal()) {
        if (ScrollHandling* sh = self->mainWindow->getXournal()->getScrollHandling()) {
            const auto pos = sh->getPosition();
            const double dy = std::abs(pos.y - self->openScrollY);
            const double dx = std::abs(pos.x - self->openScrollX);
            GtkWidget* wref = self->mainWindow->getWindow();
            const double dismissThresh = StudioDpi::dp(64.0, wref);
            if (dy > dismissThresh || dx > dismissThresh * 1.4) {
                self->hideIfUnpinned();
                return;
            }
        }
    }
    self->updateOverlayPlacement();
}

gboolean AcademicTranslatePopover::onDragPress(GtkWidget*, GdkEventButton* ev, gpointer userData) {
    auto* self = static_cast<AcademicTranslatePopover*>(userData);
    if (!ev || ev->button != 1) return FALSE;
    GtkAllocation alloc{};
    gtk_widget_get_allocation(self->card, &alloc);
    self->dragging = true;
    self->dragStartRootX = ev->x_root;
    self->dragStartRootY = ev->y_root;
    self->dragStartCardX = alloc.x;
    self->dragStartCardY = alloc.y;
    return TRUE;
}

gboolean AcademicTranslatePopover::onDragMotion(GtkWidget*, GdkEventMotion* ev, gpointer userData) {
    auto* self = static_cast<AcademicTranslatePopover*>(userData);
    if (!self->dragging || !ev) return FALSE;
    self->hasManualPos = true;
    self->manualX = self->dragStartCardX + static_cast<int>(std::lround(ev->x_root - self->dragStartRootX));
    self->manualY = self->dragStartCardY + static_cast<int>(std::lround(ev->y_root - self->dragStartRootY));
    self->updateOverlayPlacement();
    return TRUE;
}

gboolean AcademicTranslatePopover::onDragRelease(GtkWidget*, GdkEventButton* ev, gpointer userData) {
    auto* self = static_cast<AcademicTranslatePopover*>(userData);
    if (ev && ev->button == 1 && self->dragging) {
        self->dragging = false;
        return TRUE;
    }
    return FALSE;
}

bool AcademicTranslatePopover::computeSelectionOverlayGeometry(GdkRectangle& outSelRect,
                                                               GdkRectangle& outVpRect) const {
    const int ow = this->overlay ? gtk_widget_get_allocated_width(GTK_WIDGET(this->overlay)) : 0;
    const int oh = this->overlay ? gtk_widget_get_allocated_height(GTK_WIDGET(this->overlay)) : 0;
    outVpRect = {0, 48, std::max(240, ow), std::max(180, oh - 48)};
    outSelRect = {this->anchorWidgetX, this->anchorWidgetY, 12, 18};

    if (!this->mainWindow || !this->overlay) return false;
    XournalView* xoj = this->mainWindow->getXournal();
    if (!xoj || !xoj->getWidget()) return false;
    GtkWidget* sw = gtk_widget_get_ancestor(xoj->getWidget(), GTK_TYPE_SCROLLED_WINDOW);
    if (!sw) return false;

    int vpX = 0, vpY = 0;
    if (gtk_widget_translate_coordinates(sw, GTK_WIDGET(this->overlay), 0, 0, &vpX, &vpY)) {
        const int vpW = gtk_widget_get_allocated_width(sw);
        const int vpH = gtk_widget_get_allocated_height(sw);
        if (vpW > 80 && vpH > 80) {
            outVpRect = {vpX, vpY, vpW, vpH};
        }
    }
    if (this->lastWasLookupOnly) return false;

    XojPageView* pv = xoj->getViewFor(this->currentPageIdx);
    ScrollHandling* sh = xoj->getScrollHandling();
    if (!pv || !sh) return false;

    const double zoom = xoj->getZoom();
    const auto scroll = sh->getPosition();
    const auto pagePix = pv->getPixelPosition();
    const double rx1 = std::min(this->currentAnchorRect.x1, this->currentAnchorRect.x2) * zoom;
    const double ry1 = std::min(this->currentAnchorRect.y1, this->currentAnchorRect.y2) * zoom;
    const double rx2 = std::max(this->currentAnchorRect.x1, this->currentAnchorRect.x2) * zoom;
    const double ry2 = std::max(this->currentAnchorRect.y1, this->currentAnchorRect.y2) * zoom;

    const int sx = pagePix.x - static_cast<int>(std::lround(scroll.x)) + static_cast<int>(std::lround(rx1));
    const int sy = pagePix.y - static_cast<int>(std::lround(scroll.y)) + static_cast<int>(std::lround(ry1));
    const int selW = std::max(12, static_cast<int>(std::lround(rx2 - rx1)));
    const int selH = std::max(16, static_cast<int>(std::lround(ry2 - ry1)));

    int ox = sx, oy = sy;
    if (gtk_widget_translate_coordinates(sw, GTK_WIDGET(this->overlay), sx, sy, &ox, &oy)) {
        outSelRect = {ox, oy, selW, selH};
        return true;
    }
    return false;
}

gboolean AcademicTranslatePopover::onOverlayPosition(GtkOverlay*, GtkWidget* widget, GdkRectangle* alloc,
                                                     gpointer userData) {
    auto* self = static_cast<AcademicTranslatePopover*>(userData);
    if (widget != self->card || !self->visible || self->pinnedRight) return FALSE;

    GtkWidget* wref = self->mainWindow ? self->mainWindow->getWindow() : nullptr;
    GdkRectangle sel{}, vp{};
    const bool hasSelRect = self->computeSelectionOverlayGeometry(sel, vp);

    const bool isAi = (self->panelMode == PanelMode::AiAssistant);
    const bool isWord = !isAi && (self->currentGranularity == AcademicTranslate::SelectionGranularity::WordOrTerm) &&
                        !self->lastWasLookupOnly;
    const int pad = StudioDpi::dp(12.0, wref);
    const int gap = StudioDpi::dp(12.0, wref);

    if (isAi && self->aiTranscriptScroll && gtk_widget_get_visible(self->aiTranscriptScroll)) {
        const int minAiH = std::min(StudioDpi::dp(210.0, wref),
                                    std::max(StudioDpi::dp(140.0, wref), vp.height / 3));
        const int maxAiH = std::clamp(vp.height - StudioDpi::dp(185.0, wref),
                                      StudioDpi::dp(220.0, wref), StudioDpi::dp(460.0, wref));
        gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(self->aiTranscriptScroll), minAiH);
        gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(self->aiTranscriptScroll), maxAiH);
    } else if (!isAi && self->resultScroll) {
        const int dynMaxScrollH = std::clamp(vp.height - StudioDpi::dp(148.0, wref),
                                             StudioDpi::dp(84.0, wref), StudioDpi::dp(260.0, wref));
        gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(self->resultScroll), dynMaxScrollH);
    }

    GtkRequisition minReq{}, nat{};
    gtk_widget_get_preferred_size(widget, &minReq, &nat);

    const int baseTargetW = StudioDpi::dp(isAi ? 416.0 : (isWord ? 348.0 : 392.0), wref);
    const int targetW = std::max(baseTargetW, minReq.width);
    const int minAllowedW = std::min(StudioDpi::dp(260.0, wref), std::max(200, vp.width - 2 * pad));
    const int maxAllowedW = std::max(minAllowedW, vp.width - 2 * pad);
    const int w = std::clamp(targetW, minAllowedW, maxAllowedW);
    const int h = std::min(nat.height, std::max(StudioDpi::dp(240.0, wref), vp.height - pad * 2));

    const int minX = vp.x + pad;
    const int maxX = std::max(minX, vp.x + vp.width - w - pad);
    int topClear = 0;
    if (self->mainWindow && self->mainWindow->isTopPillVisible()) {
        topClear = self->mainWindow->getTopPillClearance() + StudioDpi::dp(8.0, wref);
    }
    const int minY = vp.y + std::max(pad, topClear);
    const int maxY = std::max(minY, vp.y + vp.height - h - pad);

    alloc->width = w;
    alloc->height = h;

    if (self->pinnedRight || self->lastWasLookupOnly) {
        alloc->x = std::max(minX, vp.x + vp.width - w - StudioDpi::dp(14.0, wref));
        alloc->y = minY;
        return TRUE;
    }
    if (self->hasManualPos) {
        alloc->x = std::clamp(self->manualX, minX, maxX);
        alloc->y = std::clamp(self->manualY, minY, maxY);
        return TRUE;
    }
    if (hasSelRect) {
        GdkRectangle tbRect{};
        const bool hasTb = self->mainWindow && self->mainWindow->getPdfToolbox() &&
                           self->mainWindow->getPdfToolbox()->getOverlayAllocation(tbRect);
        auto overlapsRect = [](int x, int y, int rw, int rh, const GdkRectangle& o) {
            return x < o.x + o.width && x + rw > o.x && y < o.y + o.height && y + rh > o.y;
        };
        const int spaceBelow = (vp.y + vp.height - pad) - (sel.y + sel.height + gap);
        const int spaceAbove = (sel.y - gap) - (vp.y + pad);
        // Lock vertical side during scroll, BUT dynamically flip UP if card grows taller than spaceBelow!
        if (self->lockedPlacementSide == 0) {
            if (spaceBelow >= h) {
                self->lockedPlacementSide = 1;
            } else if (spaceAbove >= h) {
                self->lockedPlacementSide = -1;
            } else {
                self->lockedPlacementSide = (spaceBelow >= spaceAbove) ? 1 : -1;
            }
        } else if (self->lockedPlacementSide == 1 && spaceBelow < h && spaceAbove > spaceBelow &&
                   !(isAi && self->inkPromptPad && self->inkPromptPad->isVisible())) {
            self->lockedPlacementSide = -1;
        }
        // Compute side & horizontal collision avoidance from the FINAL settled rect so bounce never flips X
        const int baseY = (self->lockedPlacementSide >= 0) ? (sel.y + sel.height + gap) : (sel.y - gap - h);
        const int settledY = std::clamp(baseY, minY, maxY);
        alloc->x = std::clamp(sel.x, minX, maxX);
        if (hasTb && overlapsRect(alloc->x, settledY, w, h, tbRect)) {
            const int altX = std::clamp(sel.x + sel.width + gap, minX, maxX);
            if (!overlapsRect(altX, settledY, w, h, sel)) {
                alloc->x = altX;
            }
        }
        const int dir = (self->lockedPlacementSide >= 0) ? -1 : 1;
        const int slideOff = dir * static_cast<int>(
                                           std::lround((1.0 - self->cardRevealProgress) * StudioDpi::dp(7.5, wref)));
        self->cardLastOffsetPx = slideOff;
        alloc->y = std::clamp(settledY + slideOff, 2, std::max(2, vp.y + vp.height - h - 2));
        return TRUE;
    }
    alloc->x = std::clamp(self->anchorWidgetX + gap, minX, maxX);
    alloc->y = std::clamp(self->anchorWidgetY + gap, minY, maxY);
    return TRUE;
}

void AcademicTranslatePopover::refreshDpiMetrics() {
    updateOverlayPlacement();
}

void AcademicTranslatePopover::updateOverlayPlacement() {
    if (this->overlay && this->visible) {
        gtk_widget_queue_allocate(GTK_WIDGET(this->overlay));
    }
}

void AcademicTranslatePopover::syncModeAndTogglesFromSettings() {
    if (!this->control || !this->control->getSettings()) return;
    const auto& cfg = this->control->getSettings()->getTranslateConfig();
    const bool isOffline = (cfg.provider == "offline_local");

    this->syncingUi = true;
    if (this->btnModeChip) {
        gtk_button_set_label(GTK_BUTTON(this->btnModeChip), isOffline ? "仅本地" : "允许联网");
        GtkStyleContext* sc = gtk_widget_get_style_context(this->btnModeChip);
        if (isOffline) gtk_style_context_add_class(sc, "local-offline");
        else gtk_style_context_remove_class(sc, "local-offline");
    }
    if (this->btnPin) {
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(this->btnPin), this->pinnedRight);
        gtk_widget_queue_draw(this->btnPin);
    }
    syncDockedPanelContent();
    if (this->selHlDot) gtk_widget_queue_draw(this->selHlDot);
    if (this->chkAutoTranslate) {
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(this->chkAutoTranslate), cfg.autoTranslateOnSelect);
    }
    this->syncingUi = false;
}

void AcademicTranslatePopover::setSourceMeta(const std::string& text) {
    if (!this->sourceMetaLabel) return;
    if (text.empty()) {
        gtk_widget_hide(this->sourceMetaLabel);
    } else {
        gtk_label_set_text(GTK_LABEL(this->sourceMetaLabel), text.c_str());
        gtk_widget_show(this->sourceMetaLabel);
    }
    if (this->dockedSourceMeta) {
        gtk_label_set_text(GTK_LABEL(this->dockedSourceMeta), text.c_str());
    }
}

void AcademicTranslatePopover::schedulePostLayoutRelocate() {
    struct RelocCtx {
        AcademicTranslatePopover* self;
        std::weak_ptr<bool> weakAlive;
    };
    auto* ctx = new RelocCtx{this, this->aliveToken};
    g_idle_add_full(
            G_PRIORITY_DEFAULT_IDLE,
            +[](gpointer ptr) -> gboolean {
                auto* c = static_cast<RelocCtx*>(ptr);
                auto alive = c->weakAlive.lock();
                if (alive && *alive && c->self->visible) {
                    c->self->updateOverlayPlacement();
                }
                return G_SOURCE_REMOVE;
            },
            ctx, [](gpointer ptr) { delete static_cast<RelocCtx*>(ptr); });
}

void AcademicTranslatePopover::setHeaderBadge(const std::string& text, bool isError, bool isOk) {
    if (!this->headerTitleLabel) return;
    gtk_label_set_text(GTK_LABEL(this->headerTitleLabel), text.c_str());
    GtkStyleContext* sc = gtk_widget_get_style_context(this->headerTitleLabel);
    gtk_style_context_remove_class(sc, "status-err");
    gtk_style_context_remove_class(sc, "status-ok");
    if (isError) gtk_style_context_add_class(sc, "status-err");
    else if (isOk) gtk_style_context_add_class(sc, "status-ok");
    gtk_widget_set_visible(this->headerTitleLabel, this->panelMode == PanelMode::Translate && !text.empty());
}

void AcademicTranslatePopover::setResultText(const std::string& text) {
    this->currentResultText = text;
    gtk_text_buffer_set_text(this->resultBuffer, text.c_str(), static_cast<gint>(text.size()));
    if (this->dockedResultBuffer) {
        gtk_text_buffer_set_text(this->dockedResultBuffer, text.c_str(), static_cast<gint>(text.size()));
    }
}

void AcademicTranslatePopover::appendResultDelta(const std::string& delta) {
    this->currentResultText.append(delta);
    GtkTextIter endIter;
    gtk_text_buffer_get_end_iter(this->resultBuffer, &endIter);
    gtk_text_buffer_insert(this->resultBuffer, &endIter, delta.c_str(), static_cast<gint>(delta.size()));
    if (this->dockedResultBuffer) {
        GtkTextIter dEnd;
        gtk_text_buffer_get_end_iter(this->dockedResultBuffer, &dEnd);
        gtk_text_buffer_insert(this->dockedResultBuffer, &dEnd, delta.c_str(), static_cast<gint>(delta.size()));
    }
}

void AcademicTranslatePopover::executeCurrentTranslation(bool bypassCache, bool fetchOnlineDictExtra) {
    if (!this->control || !this->control->getSettings()) return;
    auto cfg = this->control->getSettings()->getTranslateConfig();
    if (cfg.provider.empty() || cfg.provider == "smart_free" || cfg.provider == "edge_free") {
        cfg.provider = "ai_assistant";
    }
    if (cfg.domainGlossary.empty()) cfg.domainGlossary = "all_science";
    const auto& aiPreset = AcademicTranslate::findAiProviderPreset(cfg.aiProvider);
    const bool isOffline = (cfg.provider == "offline_local");

    AcademicTranslate::TranslationRequest req;
    req.config = cfg;
    req.text = this->currentCleanedText;
    req.rawText = this->currentRawText;
    req.granularity = this->currentGranularity;
    req.bypassCache = bypassCache;
    req.fetchOnlineDictExtra = fetchOnlineDictExtra;
    if (!this->lastWasLookupOnly && this->control && this->control->getDocument()) {
        req.context = AcademicTranslate::DocumentContextExtractor::instance().buildSnapshot(
                this->control->getDocument(), this->currentPdfPageNr, this->currentCleanedText);
    }

    const bool isWordTerm = (this->currentGranularity == AcademicTranslate::SelectionGranularity::WordOrTerm &&
                             !this->currentCleanedText.empty());
    bool hasAsciiLetter = false;
    for (unsigned char ch: this->currentCleanedText) {
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z')) {
            hasAsciiLetter = true;
            break;
        }
    }
    gtk_widget_show(this->resultScroll);
    gtk_widget_show(this->footerBox);
    setResultText("");
    setHeaderBadge(isWordTerm ? this->currentCleanedText : (isOffline ? "离线词块释义" : ""));
    setSourceMeta(isOffline ? "来源：离线词块释义"
                            : ("正在由 " + std::string(aiPreset.shortLabel) + " 语境精翻…"));
    gtk_widget_set_visible(this->btnPinTerm, isWordTerm && hasAsciiLetter);
    gtk_widget_set_visible(this->btnCopy, true);
    gtk_widget_set_visible(this->btnAskAiFromTranslate, true);
    gtk_widget_set_visible(this->btnSaveNote, !this->lastWasLookupOnly);
    if (this->btnMoreOnlineDict) gtk_widget_hide(this->btnMoreOnlineDict);
    updateOverlayPlacement();

    auto sourceTagHolder = std::make_shared<std::string>("");
    std::weak_ptr<bool> weakAlive = this->aliveToken;
    AcademicTranslate::TranslationCallbackBundle cbs;
    cbs.onSourceInfo = [this, weakAlive, sourceTagHolder](const std::string& badge) {
        if (badge.empty()) return;
        *sourceTagHolder = badge;
        auto alive = weakAlive.lock();
        if (!alive || !*alive) return;
        setSourceMeta("来源：" + badge);
    };
    cbs.onDelta = [this, weakAlive](const std::string& delta) {
        auto alive = weakAlive.lock();
        if (!alive || !*alive) return;
        appendResultDelta(delta);
    };
    cbs.onDone = [this, weakAlive, sourceTagHolder, isWordTerm, isOffline, aiLabel = std::string(aiPreset.shortLabel)](
                         const std::string& full, bool) {
        auto alive = weakAlive.lock();
        if (!alive || !*alive) return;
        if (this->currentResultText != full) setResultText(full);
        const std::string srcLabel =
                sourceTagHolder->empty() ? (isOffline ? "离线词块释义" : ("AI · " + aiLabel)) : *sourceTagHolder;
        setHeaderBadge(isWordTerm ? this->currentCleanedText : (isOffline ? "离线词块释义" : ""), false, false);
        setSourceMeta("来源：" + srcLabel);
        if (this->btnMoreOnlineDict) {
            gtk_widget_set_visible(this->btnMoreOnlineDict, !isOffline && !this->currentCleanedText.empty());
        }
        updateOverlayPlacement();
        schedulePostLayoutRelocate();
    };
    cbs.onError = [this, weakAlive, isOffline](const std::string& err, bool needsCfg) {
        auto alive = weakAlive.lock();
        if (!alive || !*alive) return;
        if (needsCfg) {
            updateAiProviderChip();
        }
        setHeaderBadge("未能完成翻译", true, false);
        setSourceMeta("来源：请求未完成");
        setResultText(err);
        if (this->btnMoreOnlineDict) {
            gtk_widget_set_visible(this->btnMoreOnlineDict, !isOffline && !this->currentCleanedText.empty());
        }
        updateOverlayPlacement();
        schedulePostLayoutRelocate();
    };
    this->engine.start(std::move(req), std::move(cbs));
}

void AcademicTranslatePopover::showForSelection(size_t pageIdx, size_t pdfPageNr, const std::string& rawText,
                                                const XojPdfRectangle& anchorRect, int widgetX, int widgetY) {
    ensureDocumentSessionSynced();
    ensureScrollListeners();
    this->panelMode = PanelMode::Translate;
    this->lastWasLookupOnly = false;
    this->hasManualPos = false;
    this->lockedPlacementSide = 0;
    this->hasOpenScrollBaseline = false;
    if (this->mainWindow && this->mainWindow->getXournal()) {
        if (ScrollHandling* sh = this->mainWindow->getXournal()->getScrollHandling()) {
            const auto pos = sh->getPosition();
            this->openScrollX = pos.x;
            this->openScrollY = pos.y;
            this->hasOpenScrollBaseline = true;
        }
    }
    this->currentPageIdx = pageIdx;
    this->currentPdfPageNr = pdfPageNr;
    this->currentAnchorRect = anchorRect;
    this->currentRawText = rawText;
    this->anchorWidgetX = widgetX;
    this->anchorWidgetY = widgetY;

    std::vector<XojPdfPage::GlyphLayoutItem> layout;
    if (this->control && this->control->getDocument() && pdfPageNr != npos) {
        Document* doc = this->control->getDocument();
        doc->lock_shared();
        if (auto pg = doc->getPdfPage(pdfPageNr)) {
            layout = pg->getTextLayout();
        }
        doc->unlock_shared();
    }
    auto cleaned = AcademicTranslate::cleanAcademicText(rawText, layout, &anchorRect);
    this->currentCleanedText = cleaned.cleanedText;
    this->currentGranularity = cleaned.granularity;

    gtk_widget_hide(this->lookupBox);
    gtk_widget_show(this->resultScroll);
    const bool hasSel = this->mainWindow && this->mainWindow->getPdfToolbox() &&
                        this->mainWindow->getPdfToolbox()->hasSelection();
    if (this->selectionActionBox) {
        gtk_widget_set_visible(this->selectionActionBox, hasSel);
    }
    syncModeAndTogglesFromSettings();
    const bool wasAlreadyOpen = this->visible && !this->dockedClosing;
    this->visible = true;
    this->dockedClosing = false;
    if (this->card) gtk_widget_set_sensitive(this->card, TRUE);
    if (this->pinnedRight) {
        prepareDockedStyleBeforeOpen();
        applyPanelModeUi(wasAlreadyOpen);
        setDockedMode(true, false);
    } else {
        applyPanelModeUi(wasAlreadyOpen);
        if (this->card) {
            animateFloatingCardShow();
        }
    }
    if (this->mainWindow) this->mainWindow->refreshAiHeaderActiveState();
    executeCurrentTranslation();
}

void AcademicTranslatePopover::showSettingsOnly() {
    ensureScrollListeners();
    if (this->lookupDebounceId != 0) {
        g_source_remove(this->lookupDebounceId);
        this->lookupDebounceId = 0;
    }
    this->panelMode = PanelMode::Translate;
    this->lastWasLookupOnly = true;
    this->hasManualPos = false;
    this->currentCleanedText.clear();
    this->currentResultText.clear();
    syncModeAndTogglesFromSettings();
    this->syncingUi = true;
    gtk_entry_set_text(GTK_ENTRY(this->lookupEntry), "");
    this->syncingUi = false;
    setHeaderBadge("", false, false);
    setSourceMeta("");
    setResultText("");
    if (this->selectionActionBox) gtk_widget_hide(this->selectionActionBox);
    gtk_widget_show(this->lookupBox);
    gtk_widget_hide(this->resultScroll);
    gtk_widget_hide(this->footerBox);
    gtk_widget_hide(this->btnPinTerm);
    gtk_widget_hide(this->btnMoreOnlineDict);
    gtk_widget_hide(this->btnSaveNote);
    const bool wasAlreadyOpen = this->visible && !this->dockedClosing;
    this->visible = true;
    this->dockedClosing = false;
    if (this->card) gtk_widget_set_sensitive(this->card, TRUE);
    if (this->pinnedRight) {
        prepareDockedStyleBeforeOpen();
        applyPanelModeUi(wasAlreadyOpen);
        setDockedMode(true, false);
    } else {
        applyPanelModeUi(wasAlreadyOpen);
        if (this->card) {
            animateFloatingCardShow();
        }
    }
    if (this->mainWindow) this->mainWindow->refreshAiHeaderActiveState();
    gtk_widget_grab_focus(this->lookupEntry);
}

void AcademicTranslatePopover::hide() {
    if (this->lookupDebounceId != 0) {
        g_source_remove(this->lookupDebounceId);
        this->lookupDebounceId = 0;
    }
    this->aiStreaming = false;
    this->engine.cancel();
    if (this->pinnedRight) {
        this->visible = false;
        this->dockedClosing = true;
        stopCardRevealAnim();
        // Keep card mounted, opaque, and styled until the drawer slide-out animation completes
        if (this->card) {
            gtk_widget_set_sensitive(this->card, FALSE);
        }
        if (this->mainWindow) {
            this->mainWindow->setRightAiDrawerVisible(false, nullptr);
        } else {
            onDockedCloseAnimationFinished();
        }
    } else {
        this->visible = false;
        animateFloatingCardHide();
    }
    if (this->mainWindow) {
        this->mainWindow->refreshAiHeaderActiveState();
    }
}

void AcademicTranslatePopover::hideIfUnpinned() {
    if (this->visible && !this->pinnedRight) {
        hide();
    }
}

bool AcademicTranslatePopover::isVisible() const { return this->visible; }

void AcademicTranslatePopover::syncInkPadEraserMode(bool isEraser) {
    if (this->inkPromptPad) {
        this->inkPromptPad->setEraserMode(isEraser);
    }
}

bool AcademicTranslatePopover::isInkPadVisible() const {
    return this->inkPromptPad && this->inkPromptPad->isVisible();
}

std::string AcademicTranslatePopover::getAiPromptText() const {
    if (!this->aiPromptBuffer) {
        return {};
    }
    GtkTextIter start, end;
    gtk_text_buffer_get_start_iter(this->aiPromptBuffer, &start);
    gtk_text_buffer_get_end_iter(this->aiPromptBuffer, &end);
    gchar* txt = gtk_text_buffer_get_text(this->aiPromptBuffer, &start, &end, FALSE);
    std::string out = txt ? txt : "";
    g_free(txt);
    return out;
}

void AcademicTranslatePopover::clearAiPromptText() {
    if (this->aiPromptBuffer) {
        gtk_text_buffer_set_text(this->aiPromptBuffer, "", 0);
    }
    this->aiPromptImePreeditActive = false;
    updateAiPromptPlaceholderVisibility();
    updateAiPromptHeight();
}

void AcademicTranslatePopover::focusAiPromptInput() {
    if (this->aiPromptView && GTK_IS_WIDGET(this->aiPromptView)) {
        gtk_widget_grab_focus(this->aiPromptView);
    }
}

void AcademicTranslatePopover::setAiPromptPlaceholder(const char* text) {
    if (this->aiPromptPlaceholderLbl && text) {
        gtk_label_set_text(GTK_LABEL(this->aiPromptPlaceholderLbl), text);
    }
}

void AcademicTranslatePopover::updateAiPromptPlaceholderVisibility() {
    if (!this->aiPromptPlaceholderLbl || !this->aiPromptBuffer) {
        return;
    }
    const bool hasChars = gtk_text_buffer_get_char_count(this->aiPromptBuffer) > 0;
    gtk_widget_set_visible(this->aiPromptPlaceholderLbl, !hasChars && !this->aiPromptImePreeditActive);
}

void AcademicTranslatePopover::updateAiPromptHeight() {
    if (this->updatingAiPromptHeight || !this->aiPromptScroll || !this->aiPromptView || !this->aiPromptBuffer) {
        return;
    }
    this->updatingAiPromptHeight = true;
    GtkWidget* refWin = this->mainWindow ? this->mainWindow->getWindow() : nullptr;
    const int topPad = gtk_text_view_get_top_margin(GTK_TEXT_VIEW(this->aiPromptView));
    const int botPad = gtk_text_view_get_bottom_margin(GTK_TEXT_VIEW(this->aiPromptView));
    const int fallbackMinH = StudioDpi::dp(36, refWin);

    GtkTextIter startIter, endIter;
    gtk_text_buffer_get_start_iter(this->aiPromptBuffer, &startIter);
    gtk_text_buffer_get_end_iter(this->aiPromptBuffer, &endIter);
    GdkRectangle rStart{}, rEnd{};
    gtk_text_view_get_iter_location(GTK_TEXT_VIEW(this->aiPromptView), &startIter, &rStart);
    gtk_text_view_get_iter_location(GTK_TEXT_VIEW(this->aiPromptView), &endIter, &rEnd);

    const int lineH = std::max(StudioDpi::dp(15, refWin), rStart.height);
    const int minH = std::max(fallbackMinH, lineH + topPad + botPad);
    // Strict 4-line cap derived from actual measured Pango line height (not a hardcoded pixel guess).
    const int maxH = lineH * 4 + topPad + botPad;

    const bool empty = (gtk_text_buffer_get_char_count(this->aiPromptBuffer) == 0) && !this->aiPromptImePreeditActive;
    int targetH = minH;
    GtkPolicyType vPolicy = GTK_POLICY_EXTERNAL;

    if (!empty) {
        const int allocW = gtk_widget_get_allocated_width(this->aiPromptView);
        if (allocW > 24) {
            const int contentH = std::max(lineH, (rEnd.y + rEnd.height) - rStart.y);
            const int totalH = contentH + topPad + botPad;
            if (totalH > maxH + 1) {
                targetH = maxH;
                vPolicy = GTK_POLICY_AUTOMATIC;
            } else {
                targetH = std::clamp(totalH, minH, maxH);
                vPolicy = GTK_POLICY_EXTERNAL;
            }
        }
    }

    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(this->aiPromptScroll), GTK_POLICY_EXTERNAL, vPolicy);
    if (std::abs(targetH - this->lastAiPromptReqH) >= 2) {
        this->lastAiPromptReqH = targetH;
        gtk_widget_set_size_request(this->aiPromptScroll, -1, targetH);
    }
    this->updatingAiPromptHeight = false;
}

std::string AcademicTranslatePopover::computeActiveDocDisplayName() const {
    if (!this->control || !this->control->getDocument()) {
        return "未命名笔记";
    }
    Document* doc = this->control->getDocument();
    doc->lock_shared();
    const fs::path p = !doc->getFilepath().empty() ? doc->getFilepath() : doc->getPdfFilepath();
    doc->unlock_shared();
    if (p.empty()) {
        return "未命名笔记";
    }
    const auto u8 = p.filename().u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

std::string AcademicTranslatePopover::deriveActiveThreadTitle() const {
    for (const auto& t: this->aiHistory) {
        if (t.role == "user") {
            std::string src = !t.displayText.empty() ? t.displayText : t.text;
            size_t nl = src.find('\n');
            if (nl != std::string::npos) src = src.substr(0, nl);
            src = trimAsciiWs(src);
            if (!src.empty()) {
                return utf8SafeTruncatePrefix(src, 54);
            }
        }
    }
    for (const auto& t: this->aiHistory) {
        if (t.role == "assistant") {
            std::string src = t.text;
            size_t nl = src.find('\n');
            if (nl != std::string::npos) src = src.substr(0, nl);
            src = trimAsciiWs(src);
            if (!src.empty()) {
                return utf8SafeTruncatePrefix(src, 54);
            }
        }
    }
    return "AI 解答";
}

void AcademicTranslatePopover::stagePendingArchiveRetry(uint64_t clientKey, int64_t existingId,
                                                        const std::string& docKey, const std::string& docName,
                                                        int pageNum1Based, const std::string& title,
                                                        const std::string& providerBadge,
                                                        const std::vector<AcademicTranslate::AiChatTurn>& turns) {
    // Strip raw base64 payloads before staging in memory so retries never bloat RAM.
    std::vector<AcademicTranslate::AiChatTurn> slim;
    slim.reserve(turns.size());
    for (const auto& t: turns) {
        AcademicTranslate::AiChatTurn c;
        c.role = t.role;
        c.text = t.text;
        c.displayText = t.displayText;
        c.hadImageAttachment = !t.imagePngBase64.empty() || t.hadImageAttachment;
        slim.push_back(std::move(c));
    }
    // Deduplicate strictly by unique clientKey (or matching persisted existingId) so two distinct
    // unsaved sessions that happen to share the same docKey and first-line title never overwrite each other.
    for (auto& p: this->pendingArchiveRetries) {
        if ((clientKey != 0 && p.clientKey == clientKey) || (existingId > 0 && p.existingId == existingId)) {
            if (existingId > 0) p.existingId = existingId;
            p.docKey = docKey;
            p.docName = docName;
            p.pageNum1Based = pageNum1Based;
            p.title = title;
            p.providerBadge = providerBadge;
            p.turns = std::move(slim);
            return;
        }
    }
    if (this->pendingArchiveRetries.size() >= 32) {
        this->pendingArchiveRetries.erase(this->pendingArchiveRetries.begin());
    }
    this->pendingArchiveRetries.push_back(PendingArchiveRetry{clientKey, existingId, docKey, docName, pageNum1Based,
                                                              title, providerBadge, std::move(slim)});
}

void AcademicTranslatePopover::flushPendingArchiveRetries() {
    if (this->pendingArchiveRetries.empty()) {
        return;
    }
    std::vector<PendingArchiveRetry> stillPending;
    for (auto& p: this->pendingArchiveRetries) {
        const int64_t savedId = AcademicTranslate::LocalAcademicStore::instance().upsertAiThread(
                p.existingId, p.docKey, p.docName, p.pageNum1Based, p.title, p.providerBadge, p.turns);
        if (savedId > 0) {
            // R3-01: sync newly assigned DB id back to the live session so subsequent turns UPDATE in place.
            if (p.clientKey != 0 && p.clientKey == this->activeAiThreadClientKey) {
                this->activeAiThreadId = savedId;
            }
        } else {
            stillPending.push_back(std::move(p));
        }
    }
    this->pendingArchiveRetries = std::move(stillPending);
}

bool AcademicTranslatePopover::archiveOrSyncCurrentAiThread() {
    // First refresh or flush pending retries, ensuring the live session's latest snapshot is never inserted twice.
    bool activeHasPending = false;
    for (const auto& p: this->pendingArchiveRetries) {
        if (p.clientKey != 0 && p.clientKey == this->activeAiThreadClientKey) {
            activeHasPending = true;
            break;
        }
    }
    if (!this->aiHistoryDirtyForArchive || this->aiHistory.empty()) {
        flushPendingArchiveRetries();
        return true;
    }
    bool hasAssistant = false;
    for (const auto& t: this->aiHistory) {
        if (t.role == "assistant" && !trimAsciiWs(t.text).empty()) {
            hasAssistant = true;
            break;
        }
    }
    if (!hasAssistant) {
        flushPendingArchiveRetries();
        return true;
    }
    const std::string docKey =
            this->activeDocSessionKey.empty() ? computeActiveDocSessionKey() : this->activeDocSessionKey;
    const std::string docName =
            !this->activeDocDisplayName.empty() ? this->activeDocDisplayName : computeActiveDocDisplayName();
    const int pageNum1 = static_cast<int>(this->currentPageIdx + 1);
    const std::string title = deriveActiveThreadTitle();

    if (activeHasPending) {
        // Update the staged snapshot for this clientKey, then flush once so it cannot insert a duplicate row.
        stagePendingArchiveRetry(this->activeAiThreadClientKey, this->activeAiThreadId, docKey, docName, pageNum1,
                                 title, this->aiSourceBadge, this->aiHistory);
        flushPendingArchiveRetries();
        for (const auto& p: this->pendingArchiveRetries) {
            if (p.clientKey == this->activeAiThreadClientKey) {
                if (this->mainWindow) {
                    this->mainWindow->showQuickToolToast("历史记录暂未写入磁盘，已保留在内存待自动重试",
                                                         Color{0xFFF59E0BU}, false);
                }
                return false;
            }
        }
        this->aiHistoryDirtyForArchive = false;
        return true;
    }

    flushPendingArchiveRetries();
    const int64_t savedId = AcademicTranslate::LocalAcademicStore::instance().upsertAiThread(
            this->activeAiThreadId, docKey, docName, pageNum1, title, this->aiSourceBadge, this->aiHistory);
    if (savedId > 0) {
        this->activeAiThreadId = savedId;
        this->aiHistoryDirtyForArchive = false;
        return true;
    }
    // Preserve dirty flag AND stage a unique clientKey copy so switching/clearing never loses unsaved replies.
    stagePendingArchiveRetry(this->activeAiThreadClientKey, this->activeAiThreadId, docKey, docName, pageNum1, title,
                             this->aiSourceBadge, this->aiHistory);
    if (this->mainWindow) {
        this->mainWindow->showQuickToolToast("历史记录暂未写入磁盘，已保留在内存待自动重试", Color{0xFFF59E0BU}, false);
    }
    return false;
}

void AcademicTranslatePopover::buildAiHistoryPage(GtkWidget* refWin) {
    this->aiHistoryBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(8, refWin));
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiHistoryBox), "ai-history-box");

    // Top control bar: Back | [本卷 | 全部] | Clear
    GtkWidget* topBar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(6, refWin));

    GtkWidget* backBtn = gtk_button_new_with_label("← 返回对话");
    gtk_button_set_relief(GTK_BUTTON(backBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(backBtn, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(backBtn), "ai-chip-btn");
    g_signal_connect(backBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         static_cast<AcademicTranslatePopover*>(sp)->openAiHistoryView(false);
                     }),
                     this);

    GtkWidget* scopeSeg = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(scopeSeg), "ai-history-scope-seg");

    this->aiHistoryScopeDocBtn = gtk_toggle_button_new_with_label("本卷");
    gtk_button_set_relief(GTK_BUTTON(this->aiHistoryScopeDocBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->aiHistoryScopeDocBtn, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiHistoryScopeDocBtn), "ai-history-scope-btn");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(this->aiHistoryScopeDocBtn), TRUE);

    this->aiHistoryScopeAllBtn = gtk_toggle_button_new_with_label("全部");
    gtk_button_set_relief(GTK_BUTTON(this->aiHistoryScopeAllBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->aiHistoryScopeAllBtn, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiHistoryScopeAllBtn), "ai-history-scope-btn");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(this->aiHistoryScopeAllBtn), FALSE);

    g_signal_connect(this->aiHistoryScopeDocBtn, "toggled",
                     G_CALLBACK(+[](GtkToggleButton* tb, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         if (self->syncingUi) return;
                         if (gtk_toggle_button_get_active(tb)) {
                             self->aiHistoryAllDocs = false;
                             self->syncingUi = true;
                             gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(self->aiHistoryScopeAllBtn), FALSE);
                             self->syncingUi = false;
                             self->refreshAiHistoryList();
                         } else if (!self->aiHistoryAllDocs) {
                             self->syncingUi = true;
                             gtk_toggle_button_set_active(tb, TRUE);
                             self->syncingUi = false;
                         }
                     }),
                     this);
    g_signal_connect(this->aiHistoryScopeAllBtn, "toggled",
                     G_CALLBACK(+[](GtkToggleButton* tb, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         if (self->syncingUi) return;
                         if (gtk_toggle_button_get_active(tb)) {
                             self->aiHistoryAllDocs = true;
                             self->syncingUi = true;
                             gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(self->aiHistoryScopeDocBtn), FALSE);
                             self->syncingUi = false;
                             self->refreshAiHistoryList();
                         } else if (self->aiHistoryAllDocs) {
                             self->syncingUi = true;
                             gtk_toggle_button_set_active(tb, TRUE);
                             self->syncingUi = false;
                         }
                     }),
                     this);

    gtk_box_pack_start(GTK_BOX(scopeSeg), this->aiHistoryScopeDocBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(scopeSeg), this->aiHistoryScopeAllBtn, FALSE, FALSE, 0);

    this->aiHistoryClearBtn = gtk_button_new_with_label("清空");
    gtk_button_set_relief(GTK_BUTTON(this->aiHistoryClearBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->aiHistoryClearBtn, FALSE);
    gtk_widget_set_tooltip_text(this->aiHistoryClearBtn, "清空当前筛选范围的历史记录");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiHistoryClearBtn), "translate-footer-btn");
    g_signal_connect(this->aiHistoryClearBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         const std::string filter = self->aiHistoryAllDocs ? "" : self->activeDocSessionKey;
                         AcademicTranslate::LocalAcademicStore::instance().clearAiThreads(filter);
                         // R3-02: purge matching pending retries so cleared entries are never re-written later.
                         if (filter.empty()) {
                             self->pendingArchiveRetries.clear();
                             self->activeAiThreadId = 0;
                             self->aiHistoryDirtyForArchive = false;
                         } else {
                             self->pendingArchiveRetries.erase(
                                     std::remove_if(self->pendingArchiveRetries.begin(),
                                                    self->pendingArchiveRetries.end(),
                                                    [&](const PendingArchiveRetry& p) { return p.docKey == filter; }),
                                     self->pendingArchiveRetries.end());
                             if (self->activeDocSessionKey == filter) {
                                 self->activeAiThreadId = 0;
                                 self->aiHistoryDirtyForArchive = false;
                             }
                         }
                         self->refreshAiHistoryList();
                     }),
                     this);

    GtkWidget* spc = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_box_pack_start(GTK_BOX(topBar), backBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(topBar), spc, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(topBar), scopeSeg, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(topBar), this->aiHistoryClearBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->aiHistoryBox), topBar, FALSE, FALSE, 0);

    // Scrollable card list
    this->aiHistoryScroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(this->aiHistoryScroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(this->aiHistoryScroll), GTK_SHADOW_NONE);
    gtk_widget_set_vexpand(this->aiHistoryScroll, TRUE);
    gtk_widget_set_size_request(this->aiHistoryScroll, -1, StudioDpi::dp(240, refWin));

    this->aiHistoryListBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(6, refWin));
    gtk_container_add(GTK_CONTAINER(this->aiHistoryScroll), this->aiHistoryListBox);
    gtk_box_pack_start(GTK_BOX(this->aiHistoryBox), this->aiHistoryScroll, TRUE, TRUE, 0);

    this->aiHistoryEmptyLabel = gtk_label_new("暂无历史解答记录\n每次框选提问、本页精讲或全文导读完成后都会自动保存在这里");
    gtk_label_set_justify(GTK_LABEL(this->aiHistoryEmptyLabel), GTK_JUSTIFY_CENTER);
    gtk_label_set_line_wrap(GTK_LABEL(this->aiHistoryEmptyLabel), TRUE);
    gtk_widget_set_vexpand(this->aiHistoryEmptyLabel, TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiHistoryEmptyLabel), "ai-history-empty");
    gtk_box_pack_start(GTK_BOX(this->aiHistoryBox), this->aiHistoryEmptyLabel, TRUE, TRUE, 0);

    gtk_widget_show_all(this->aiHistoryBox);
    gtk_widget_set_no_show_all(this->aiHistoryEmptyLabel, TRUE);
    gtk_widget_set_no_show_all(this->aiHistoryScroll, TRUE);
    gtk_stack_add_named(GTK_STACK(this->aiSubViewStack), this->aiHistoryBox, "history");
}

void AcademicTranslatePopover::refreshAiHistoryList() {
    if (!this->aiHistoryListBox) {
        return;
    }
    flushPendingArchiveRetries();
    clearContainerChildren(this->aiHistoryListBox);
    GtkWidget* refWin = this->mainWindow ? this->mainWindow->getWindow() : nullptr;
    const std::string filter = this->aiHistoryAllDocs ? "" : this->activeDocSessionKey;
    const auto items = AcademicTranslate::LocalAcademicStore::instance().listAiThreads(filter, 80);

    if (this->aiHistoryClearBtn) {
        gtk_widget_set_sensitive(this->aiHistoryClearBtn, !items.empty());
    }
    if (this->aiHistoryEmptyLabel) {
        gtk_widget_set_visible(this->aiHistoryEmptyLabel, items.empty());
    }
    if (this->aiHistoryScroll) {
        gtk_widget_set_visible(this->aiHistoryScroll, !items.empty());
    }
    if (items.empty()) {
        return;
    }

    const std::time_t nowSec = std::time(nullptr);
    std::tm nowTm{};
#ifdef _WIN32
    localtime_s(&nowTm, &nowSec);
#else
    localtime_r(&nowSec, &nowTm);
#endif

    for (const auto& item: items) {
        GtkWidget* cardRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(2, refWin));
        gtk_style_context_add_class(gtk_widget_get_style_context(cardRow), "ai-history-card");

        GtkWidget* openBtn = gtk_button_new();
        gtk_button_set_relief(GTK_BUTTON(openBtn), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(openBtn, FALSE);
        gtk_widget_set_hexpand(openBtn, TRUE);
        gtk_style_context_add_class(gtk_widget_get_style_context(openBtn), "ai-history-open-btn");

        GtkWidget* inner = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(3, refWin));
        GtkWidget* topLine = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(6, refWin));

        GtkWidget* titleLbl = gtk_label_new(item.title.c_str());
        gtk_label_set_xalign(GTK_LABEL(titleLbl), 0.0f);
        gtk_label_set_ellipsize(GTK_LABEL(titleLbl), PANGO_ELLIPSIZE_END);
        gtk_widget_set_hexpand(titleLbl, TRUE);
        gtk_style_context_add_class(gtk_widget_get_style_context(titleLbl), "ai-history-title");

        std::string timeStr;
        const std::time_t ts = static_cast<std::time_t>(item.updatedAtEpochSec);
        std::tm itemTm{};
#ifdef _WIN32
        localtime_s(&itemTm, &ts);
#else
        localtime_r(&ts, &itemTm);
#endif
        char tbuf[32]{};
        if (itemTm.tm_year == nowTm.tm_year && itemTm.tm_yday == nowTm.tm_yday) {
            std::strftime(tbuf, sizeof(tbuf), "%H:%M", &itemTm);
        } else {
            std::strftime(tbuf, sizeof(tbuf), "%m-%d %H:%M", &itemTm);
        }
        timeStr = tbuf;

        std::string meta = timeStr;
        if (item.pageNum1Based > 0) {
            meta = "P." + std::to_string(item.pageNum1Based) + " · " + meta;
        }
        if (this->aiHistoryAllDocs && !item.docName.empty() && item.docKey != this->activeDocSessionKey) {
            meta += " · " + utf8SafeTruncatePrefix(item.docName, 20);
        } else if (!item.providerBadge.empty()) {
            meta += " · " + utf8SafeTruncatePrefix(item.providerBadge, 18);
        }
        GtkWidget* metaLbl = gtk_label_new(meta.c_str());
        gtk_label_set_xalign(GTK_LABEL(metaLbl), 1.0f);
        gtk_label_set_ellipsize(GTK_LABEL(metaLbl), PANGO_ELLIPSIZE_END);
        gtk_style_context_add_class(gtk_widget_get_style_context(metaLbl), "ai-history-meta");

        gtk_box_pack_start(GTK_BOX(topLine), titleLbl, TRUE, TRUE, 0);
        gtk_box_pack_end(GTK_BOX(topLine), metaLbl, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(inner), topLine, FALSE, FALSE, 0);

        if (!item.previewSnippet.empty()) {
            GtkWidget* prevLbl = gtk_label_new(item.previewSnippet.c_str());
            gtk_label_set_xalign(GTK_LABEL(prevLbl), 0.0f);
            gtk_label_set_line_wrap(GTK_LABEL(prevLbl), TRUE);
            gtk_label_set_lines(GTK_LABEL(prevLbl), 2);
            gtk_label_set_ellipsize(GTK_LABEL(prevLbl), PANGO_ELLIPSIZE_END);
            gtk_style_context_add_class(gtk_widget_get_style_context(prevLbl), "ai-history-preview");
            gtk_box_pack_start(GTK_BOX(inner), prevLbl, FALSE, FALSE, 0);
        }
        gtk_container_add(GTK_CONTAINER(openBtn), inner);

        struct OpenCtx {
            AcademicTranslatePopover* self;
            int64_t threadId;
        };
        auto* octx = new OpenCtx{this, item.id};
        g_signal_connect_data(
                openBtn, "clicked",
                G_CALLBACK(+[](GtkButton*, gpointer ptr) {
                    auto* c = static_cast<OpenCtx*>(ptr);
                    if (c->self && c->self->aliveToken && *c->self->aliveToken) {
                        c->self->openSavedAiThread(c->threadId);
                    }
                }),
                octx, +[](gpointer ptr, GClosure*) { delete static_cast<OpenCtx*>(ptr); }, G_CONNECT_AFTER);

        GtkWidget* delBtn = gtk_button_new_with_label("×");
        gtk_button_set_relief(GTK_BUTTON(delBtn), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(delBtn, FALSE);
        gtk_widget_set_valign(delBtn, GTK_ALIGN_START);
        gtk_widget_set_tooltip_text(delBtn, "删除这条历史记录");
        gtk_style_context_add_class(gtk_widget_get_style_context(delBtn), "ai-history-del-btn");
        auto* dctx = new OpenCtx{this, item.id};
        g_signal_connect_data(
                delBtn, "clicked",
                G_CALLBACK(+[](GtkButton*, gpointer ptr) {
                    auto* c = static_cast<OpenCtx*>(ptr);
                    if (!c->self || !c->self->aliveToken || !*c->self->aliveToken) return;
                    const bool deleted =
                            AcademicTranslate::LocalAcademicStore::instance().deleteAiThread(c->threadId);
                    if (deleted) {
                        c->self->pendingArchiveRetries.erase(
                                std::remove_if(c->self->pendingArchiveRetries.begin(),
                                               c->self->pendingArchiveRetries.end(),
                                               [&](const PendingArchiveRetry& p) { return p.existingId == c->threadId; }),
                                c->self->pendingArchiveRetries.end());
                        if (c->self->activeAiThreadId == c->threadId) {
                            c->self->activeAiThreadId = 0;
                            c->self->aiHistoryDirtyForArchive = false;
                        }
                    }
                    c->self->refreshAiHistoryList();
                }),
                dctx, +[](gpointer ptr, GClosure*) { delete static_cast<OpenCtx*>(ptr); }, G_CONNECT_AFTER);

        gtk_box_pack_start(GTK_BOX(cardRow), openBtn, TRUE, TRUE, 0);
        gtk_box_pack_end(GTK_BOX(cardRow), delBtn, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(this->aiHistoryListBox), cardRow, FALSE, FALSE, 0);
    }
    gtk_widget_show_all(this->aiHistoryListBox);
}

void AcademicTranslatePopover::openAiHistoryView(bool show) {
    ensureDocumentSessionSynced();
    this->aiHistoryOpen = show;
    if (show) {
        this->aiConfigOpen = false;
        archiveOrSyncCurrentAiThread();
        refreshAiHistoryList();
    }
    applyPanelModeUi(true);
}

void AcademicTranslatePopover::openSavedAiThread(int64_t threadId) {
    auto rec = AcademicTranslate::LocalAcademicStore::instance().loadAiThread(threadId);
    if (!rec) {
        refreshAiHistoryList();
        return;
    }
    if (this->aiStreaming) {
        this->engine.cancel();
        cancelAiStreamFormatTimer();
        this->aiStreaming = false;
        this->aiStreamingDraft.clear();
        this->aiStreamingReasoning.clear();
    }
    archiveOrSyncCurrentAiThread();
    // Invalidate only AI session async callbacks; keep docSwitchEpoch intact so independent OCR finishes cleanly.
    ++this->aiSessionEpoch;
    this->activeAiThreadClientKey = ++this->nextAiThreadClientKey;

    // Only reuse thread id when resuming a thread that belongs to the currently open document.
    // Viewing another document's thread under "全部" never overwrites that document's record.
    const bool sameDoc = (rec->meta.docKey == this->activeDocSessionKey);
    this->activeAiThreadId = sameDoc ? rec->meta.id : 0;
    this->aiHistoryDirtyForArchive = false;
    this->aiHistory = std::move(rec->turns);
    this->aiSourceBadge = rec->meta.providerBadge;
    this->aiStatusText = this->aiSourceBadge.empty() ? "已恢复历史对话" : ("历史 · " + this->aiSourceBadge);
    this->aiLastResponseText.clear();
    for (auto it = this->aiHistory.rbegin(); it != this->aiHistory.rend(); ++it) {
        if (it->role == "assistant" && !trimAsciiWs(it->text).empty()) {
            this->aiLastResponseText = it->text;
            break;
        }
    }
    if (sameDoc && rec->meta.pageNum1Based >= 1) {
        const size_t nPages = getCurrentDocPageCount();
        if (nPages == 0 || static_cast<size_t>(rec->meta.pageNum1Based) <= nPages) {
            this->currentPageIdx = static_cast<size_t>(rec->meta.pageNum1Based - 1);
        }
    }
    this->aiPendingImageB64.clear();
    updateAiThumbPixbuf("");
    this->aiHistoryOpen = false;
    this->aiConfigOpen = false;
    this->aiAutoScrollPinned = false;
    refreshAiPageJumpChips(this->aiLastResponseText);
    refreshAiStreamingControls();
    applyPanelModeUi(true);
    if (this->aiTranscriptScroll) {
        if (GtkAdjustment* vadj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(this->aiTranscriptScroll))) {
            gtk_adjustment_set_value(vadj, 0.0);
        }
    }
}
