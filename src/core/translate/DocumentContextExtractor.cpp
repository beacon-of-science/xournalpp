#include "DocumentContextExtractor.h"

#include <algorithm>
#include <cctype>

#include "AcademicTextCleaner.h"
#include "model/Document.h"
#include "pdf/base/XojPdfDocument.h"
#include "pdf/base/XojPdfPage.h"
#include "util/Util.h"

namespace AcademicTranslate {

namespace {
constexpr size_t kMaxOverviewBytes = 1600;
constexpr size_t kMaxContextWindow = 280;
constexpr size_t kMaxGlossaryEntries = 24;

std::string utf8Truncate(const std::string& s, size_t maxBytes) {
    if (s.size() <= maxBytes) {
        return s;
    }
    size_t pos = maxBytes;
    // Back up to UTF-8 lead byte boundary
    while (pos > 0 && (static_cast<unsigned char>(s[pos]) & 0xC0U) == 0x80U) {
        --pos;
    }
    return s.substr(0, pos);
}

std::string utf8AdvanceBoundary(const std::string& s, size_t pos) {
    if (pos >= s.size()) {
        return s;
    }
    while (pos < s.size() && (static_cast<unsigned char>(s[pos]) & 0xC0U) == 0x80U) {
        ++pos;
    }
    return s.substr(pos);
}

std::string compactKey(const std::string& s) {
    std::string out;
    out.reserve(std::min<size_t>(s.size(), 96));
    bool prevSpace = false;
    for (char ch: s) {
        if (std::isspace(static_cast<unsigned char>(ch))) {
            if (!prevSpace && !out.empty()) {
                out.push_back(' ');
                prevSpace = true;
            }
        } else {
            out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
            prevSpace = false;
        }
        if (out.size() >= 96) {
            break;
        }
    }
    return out;
}
}  // namespace

DocumentContextExtractor& DocumentContextExtractor::instance() {
    static DocumentContextExtractor inst;
    return inst;
}

std::string DocumentContextExtractor::computeDocKey(Document* doc) {
    if (!doc) {
        return {};
    }
    doc->lock_shared();
    const fs::path p = doc->getPdfFilepath().empty() ? doc->getFilepath() : doc->getPdfFilepath();
    doc->unlock_shared();
    auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

std::string DocumentContextExtractor::getOrExtractOverview(Document* doc) {
    if (!doc) {
        return {};
    }
    const std::string key = computeDocKey(doc);
    if (!key.empty()) {
        std::lock_guard<std::mutex> lk(this->mu);
        if (auto it = this->overviewCache.find(key); it != this->overviewCache.end()) {
            return it->second;
        }
    }

    std::string combined;
    doc->lock_shared();
    const XojPdfDocument& pdf = doc->getPdfDocument();
    if (pdf.isLoaded()) {
        const size_t nPages = std::min<size_t>(pdf.getPageCount(), 2);
        for (size_t i = 0; i < nPages; ++i) {
            if (auto pg = pdf.getPage(i)) {
                auto cleaned = cleanAcademicText(pg->getFullPageText());
                if (!cleaned.cleanedText.empty()) {
                    if (!combined.empty()) {
                        combined += "\n";
                    }
                    combined += cleaned.cleanedText;
                }
            }
            if (combined.size() >= kMaxOverviewBytes) {
                break;
            }
        }
    }
    doc->unlock_shared();

    combined = utf8Truncate(combined, kMaxOverviewBytes);
    if (!key.empty() && !combined.empty()) {
        std::lock_guard<std::mutex> lk(this->mu);
        this->overviewCache[key] = combined;
    }
    return combined;
}

std::string DocumentContextExtractor::extractSurroundingParagraph(Document* doc, size_t pageNr,
                                                                const std::string& selectedText) {
    if (!doc || pageNr == npos || selectedText.empty()) {
        return {};
    }

    std::string pageText;
    std::string prevTail;
    std::string nextHead;
    doc->lock_shared();
    const XojPdfDocument& pdf = doc->getPdfDocument();
    if (pdf.isLoaded() && pageNr < pdf.getPageCount()) {
        if (auto pg = pdf.getPage(pageNr)) {
            pageText = cleanAcademicText(pg->getFullPageText()).cleanedText;
        }
        if (pageNr > 0) {
            if (auto prevPg = pdf.getPage(pageNr - 1)) {
                std::string pt = cleanAcademicText(prevPg->getFullPageText()).cleanedText;
                if (pt.size() > 180) {
                    prevTail = utf8AdvanceBoundary(pt, pt.size() - 180);
                } else {
                    prevTail = std::move(pt);
                }
            }
        }
        if (pageNr + 1 < pdf.getPageCount()) {
            if (auto nextPg = pdf.getPage(pageNr + 1)) {
                std::string nt = cleanAcademicText(nextPg->getFullPageText()).cleanedText;
                nextHead = utf8Truncate(nt, 180);
            }
        }
    }
    doc->unlock_shared();

    if (pageText.empty()) {
        return {};
    }

    std::string needle = selectedText.size() > 48 ? utf8Truncate(selectedText, 48) : selectedText;
    size_t pos = pageText.find(needle);
    if (pos == std::string::npos) {
        const std::string lowPage = compactKey(pageText);
        // fallback: return snippet anchored near start if exact match failed
        (void)lowPage;
        return utf8Truncate(pageText, kMaxContextWindow * 2);
    }

    const size_t startRaw = pos > kMaxContextWindow ? pos - kMaxContextWindow : 0;
    const size_t endRaw = std::min(pageText.size(), pos + selectedText.size() + kMaxContextWindow);
    std::string ctx;
    if (startRaw == 0 && !prevTail.empty()) {
        ctx += prevTail + " ... ";
    }
    std::string mid = startRaw > 0 ? utf8AdvanceBoundary(pageText.substr(0, endRaw), startRaw)
                                   : pageText.substr(0, endRaw);
    ctx += mid;
    if (endRaw >= pageText.size() && !nextHead.empty()) {
        ctx += " ... " + nextHead;
    }
    return ctx;
}

DocumentContextSnapshot DocumentContextExtractor::buildSnapshot(Document* doc, size_t pageNr,
                                                                const std::string& selectedText) {
    DocumentContextSnapshot snap;
    if (!doc) {
        return snap;
    }
    const std::string key = computeDocKey(doc);
    snap.paperOverview = getOrExtractOverview(doc);
    snap.surroundingParagraph = extractSurroundingParagraph(doc, pageNr, selectedText);
    snap.glossary = getGlossary(key);
    return snap;
}

void DocumentContextExtractor::pinTerm(const std::string& docKey, const std::string& term,
                                       const std::string& translation) {
    if (docKey.empty() || term.empty() || translation.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lk(this->mu);
    auto& list = this->glossaryCache[docKey];
    for (auto& kv: list) {
        if (kv.first == term) {
            kv.second = translation;
            return;
        }
    }
    if (list.size() >= kMaxGlossaryEntries) {
        list.erase(list.begin());
    }
    list.emplace_back(term, translation);
}

std::vector<std::pair<std::string, std::string>> DocumentContextExtractor::getGlossary(const std::string& docKey) {
    if (docKey.empty()) {
        return {};
    }
    std::lock_guard<std::mutex> lk(this->mu);
    if (auto it = this->glossaryCache.find(docKey); it != this->glossaryCache.end()) {
        return it->second;
    }
    return {};
}

void DocumentContextExtractor::invalidateDocument(const std::string& docKey) {
    if (docKey.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lk(this->mu);
    this->overviewCache.erase(docKey);
}

}  // namespace AcademicTranslate
