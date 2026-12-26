#include "DocumentContextExtractor.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <memory>
#include <sstream>

#include <cairo.h>

#include "AcademicTextCleaner.h"
#include "Win32DpapiSecret.h"
#include "model/Document.h"
#include "model/XojPage.h"
#include "pdf/base/XojPdfBookmarkIterator.h"
#include "pdf/base/XojPdfDocument.h"
#include "pdf/base/XojPdfPage.h"
#include "util/Util.h"
#include "view/DocumentView.h"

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

namespace {
constexpr size_t kMaxDocDigestBytes = 14000;
constexpr size_t kMaxOutlineItems = 40;

void collectOutlineEntries(XojPdfBookmarkIterator* iter, int depth, std::vector<std::string>& out,
                           const XojPdfDocument& pdf) {
    if (!iter || depth > 4 || out.size() >= kMaxOutlineItems) {
        return;
    }
    do {
        if (out.size() >= kMaxOutlineItems) {
            break;
        }
        std::unique_ptr<XojPdfAction> action(iter->getAction());
        if (action) {
            const std::string title = action->getTitle();
            const auto dest = action->getDestination();
            const size_t pIdx = (dest && dest->getPdfPage() != npos) ? dest->getPdfPage() : npos;
            if (!title.empty()) {
                std::string indent(static_cast<size_t>(depth * 2), ' ');
                if (pIdx != npos && pIdx < pdf.getPageCount()) {
                    out.push_back(indent + "- " + title + " [P." + std::to_string(pIdx + 1) + "]");
                } else {
                    out.push_back(indent + "- " + title);
                }
            }
        }
        if (iter->isOpen()) {
            std::unique_ptr<XojPdfBookmarkIterator> child(iter->getChildIter());
            if (child) {
                collectOutlineEntries(child.get(), depth + 1, out, pdf);
            }
        } else {
            std::unique_ptr<XojPdfBookmarkIterator> child(iter->getChildIter());
            if (child) {
                collectOutlineEntries(child.get(), depth + 1, out, pdf);
            }
        }
    } while (iter->next());
}
}  // namespace

std::string DocumentContextExtractor::buildDocumentSummaryDigest(Document* doc, size_t* outTotalPages) {
    if (outTotalPages) *outTotalPages = 0;
    if (!doc) {
        return {};
    }

    std::vector<std::string> outline;
    std::vector<std::pair<size_t, std::string>> snippets;
    size_t totalPages = 0;

    doc->lock_shared();
    const XojPdfDocument& pdf = doc->getPdfDocument();
    const size_t docPages = doc->getPageCount();
    totalPages = pdf.isLoaded() ? pdf.getPageCount() : docPages;
    if (outTotalPages) *outTotalPages = totalPages;

    if (pdf.isLoaded()) {
        std::unique_ptr<XojPdfBookmarkIterator> rootIter(pdf.getContentsIter());
        if (rootIter) {
            collectOutlineEntries(rootIter.get(), 0, outline, pdf);
        }
    }

    // Choose representative pages: first 2, last 1, and up to 10 evenly spaced middle pages
    std::vector<size_t> chosen;
    auto addUnique = [&](size_t idx) {
        if (idx < docPages && std::find(chosen.begin(), chosen.end(), idx) == chosen.end()) {
            chosen.push_back(idx);
        }
    };
    addUnique(0);
    if (docPages > 1) addUnique(1);
    if (docPages > 3) {
        const size_t midCount = std::min<size_t>(10, docPages - 3);
        const size_t start = 2;
        const size_t end = docPages - 2;
        for (size_t i = 0; i < midCount; ++i) {
            const size_t idx = (midCount == 1) ? (start + end) / 2
                                               : start + (i * (end - start)) / (midCount - 1);
            addUnique(idx);
        }
    }
    if (docPages > 2) addUnique(docPages - 1);
    std::sort(chosen.begin(), chosen.end());

    const size_t perPageBudget = chosen.empty() ? 1200 : std::clamp<size_t>(11000 / chosen.size(), 550, 2200);
    for (size_t idx: chosen) {
        std::string txt;
        auto page = doc->getPage(idx);
        if (pdf.isLoaded() && page && page->getPdfPageNr() != npos) {
            if (auto pg = pdf.getPage(page->getPdfPageNr())) {
                txt = cleanAcademicText(pg->getFullPageText()).cleanedText;
            }
        }
        if (txt.empty() && page) {
            // Also include any sticky note / annotation text on this page so summaries capture user notes
            std::string notes;
            for (const auto& sn: page->getStickyNotes()) {
                if (!sn.noteText.empty()) {
                    notes += "[便签] " + sn.noteText + "\n";
                }
            }
            txt = std::move(notes);
        }
        if (!txt.empty()) {
            const size_t budget = (idx <= 1) ? std::max<size_t>(perPageBudget, 1800) : perPageBudget;
            snippets.emplace_back(idx + 1, utf8Truncate(txt, budget));
        }
    }
    doc->unlock_shared();

    std::ostringstream oss;
    oss << "文档总页数：" << totalPages << "\n";
    if (!outline.empty()) {
        oss << "=== 目录结构 ===\n";
        for (const auto& ln: outline) {
            oss << ln << "\n";
        }
        oss << "\n";
    }
    for (const auto& [p1, text]: snippets) {
        oss << "=== [P." << p1 << "] ===\n" << text << "\n\n";
    }
    return utf8Truncate(oss.str(), kMaxDocDigestBytes);
}

std::string DocumentContextExtractor::extractPageDigest(Document* doc, size_t pageIdx,
                                                        std::string* outRenderedPngBase64) {
    if (outRenderedPngBase64) outRenderedPngBase64->clear();
    if (!doc) {
        return {};
    }

    std::string pageText;
    PageRef page;
    double pageW = 0.0;
    double pageH = 0.0;
    size_t pdfPageNr = npos;
    doc->lock_shared();
    if (pageIdx < doc->getPageCount()) {
        page = doc->getPage(pageIdx);
        pageW = page->getWidth();
        pageH = page->getHeight();
        pdfPageNr = page->getPdfPageNr();
        const XojPdfDocument& pdf = doc->getPdfDocument();
        if (pdf.isLoaded() && pdfPageNr != npos) {
            if (auto pg = pdf.getPage(pdfPageNr)) {
                pageText = cleanAcademicText(pg->getFullPageText()).cleanedText;
            }
        }
    }
    doc->unlock_shared();

    // Render full page (PDF + highlights + handwriting layers) for scanned or handwritten pages
    if (outRenderedPngBase64 && page && pageText.size() < 32 && pageW > 10.0 && pageH > 10.0) {
        const double maxEdge = std::max(pageW, pageH);
        const double scale = std::clamp(1120.0 / maxEdge, 0.5, 2.5);
        const int imgW = std::clamp(static_cast<int>(std::ceil(pageW * scale)), 64, 1600);
        const int imgH = std::clamp(static_cast<int>(std::ceil(pageH * scale)), 64, 1600);
        cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_RGB24, imgW, imgH);
        cairo_t* cr = cairo_create(surf);
        cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
        cairo_paint(cr);
        cairo_scale(cr, scale, scale);
        doc->lock_shared();
        if (pdfPageNr != npos) {
            if (auto pdfPg = doc->getPdfPage(pdfPageNr)) {
                pdfPg->render(cr);
            }
        }
        DocumentView localView;
        xoj::view::BackgroundFlags noPdf = {xoj::view::HIDE_PDF_BACKGROUND, xoj::view::SHOW_IMAGE_BACKGROUND,
                                            xoj::view::SHOW_RULING_BACKGROUND, xoj::view::DONT_FORCE_BACKGROUND_COLOR,
                                            xoj::view::USE_DOCUMENT_VISIBILITY};
        localView.drawPage(page, cr, true, noPdf);
        doc->unlock_shared();
        cairo_destroy(cr);

        std::string pngBytes;
        cairo_surface_write_to_png_stream(
                surf,
                +[](void* closure, const unsigned char* data, unsigned int length) -> cairo_status_t {
                    static_cast<std::string*>(closure)->append(reinterpret_cast<const char*>(data), length);
                    return CAIRO_STATUS_SUCCESS;
                },
                &pngBytes);
        cairo_surface_destroy(surf);
        *outRenderedPngBase64 = TranslateCrypto::base64Encode(pngBytes);
    }

    return utf8Truncate(pageText, 6000);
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
