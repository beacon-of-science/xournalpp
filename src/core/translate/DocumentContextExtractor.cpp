#include "DocumentContextExtractor.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <memory>
#include <set>
#include <sstream>

#include <cairo.h>
#include <gdk/gdk.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <pango/pangocairo.h>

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
constexpr size_t kMaxFastDocDigestBytes = 14000;
constexpr size_t kMaxDeepChunkBytes = 16000;
constexpr size_t kMaxOutlineItems = 60;

struct OutlineEntry {
    std::string title;
    size_t pageIdx = npos;
    int depth = 0;
};

void collectOutlineEntries(XojPdfBookmarkIterator* iter, int depth, std::vector<OutlineEntry>& out,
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
                out.push_back(OutlineEntry{title, (pIdx != npos && pIdx < pdf.getPageCount()) ? pIdx : npos, depth});
            }
        }
        std::unique_ptr<XojPdfBookmarkIterator> child(iter->getChildIter());
        if (child) {
            collectOutlineEntries(child.get(), depth + 1, out, pdf);
        }
    } while (iter->next());
}

std::vector<std::string> formatOutlineLines(const std::vector<OutlineEntry>& entries) {
    std::vector<std::string> out;
    out.reserve(entries.size());
    for (const auto& e: entries) {
        std::string indent(static_cast<size_t>(e.depth * 2), ' ');
        if (e.pageIdx != npos) {
            out.push_back(indent + "- " + e.title + " [P." + std::to_string(e.pageIdx + 1) + "]");
        } else {
            out.push_back(indent + "- " + e.title);
        }
    }
    return out;
}

std::string extractPageTextOrNotes(Document* doc, const XojPdfDocument& pdf, size_t idx) {
    std::string txt;
    auto page = doc->getPage(idx);
    if (pdf.isLoaded() && page && page->getPdfPageNr() != npos) {
        if (auto pg = pdf.getPage(page->getPdfPageNr())) {
            txt = cleanAcademicText(pg->getFullPageText()).cleanedText;
        }
    }
    if (txt.empty() && page) {
        std::string notes;
        for (const auto& sn: page->getStickyNotes()) {
            if (!sn.noteText.empty()) {
                notes += "[便签] " + sn.noteText + "\n";
            }
        }
        txt = std::move(notes);
    }
    return txt;
}
}  // namespace

DocSummaryDigest DocumentContextExtractor::buildFastSummaryDigest(Document* doc) {
    DocSummaryDigest res;
    if (!doc) {
        return res;
    }

    std::vector<OutlineEntry> outlineEntries;
    std::vector<std::pair<size_t, std::string>> snippets;

    doc->lock_shared();
    const XojPdfDocument& pdf = doc->getPdfDocument();
    const size_t docPages = doc->getPageCount();
    res.totalPages = pdf.isLoaded() ? pdf.getPageCount() : docPages;

    if (pdf.isLoaded()) {
        std::unique_ptr<XojPdfBookmarkIterator> rootIter(pdf.getContentsIter());
        if (rootIter) {
            collectOutlineEntries(rootIter.get(), 0, outlineEntries, pdf);
        }
    }
    res.hasOutline = !outlineEntries.empty();

    std::vector<size_t> chosen;
    auto addUnique = [&](size_t idx) {
        if (idx < docPages && std::find(chosen.begin(), chosen.end(), idx) == chosen.end()) {
            chosen.push_back(idx);
        }
    };

    if (docPages <= 16) {
        for (size_t i = 0; i < docPages; ++i) {
            addUnique(i);
        }
    } else {
        // Long document fast mode: first 3 pages + top-level outline starts + last 2 pages + evenly spaced middle
        for (size_t i = 0; i < std::min<size_t>(3, docPages); ++i) addUnique(i);
        if (docPages >= 2) addUnique(docPages - 2);
        if (docPages >= 1) addUnique(docPages - 1);
        for (const auto& e: outlineEntries) {
            if (chosen.size() >= 18) break;
            if (e.depth == 0 && e.pageIdx != npos && e.pageIdx < docPages) {
                addUnique(e.pageIdx);
            }
        }
        if (chosen.size() < 18 && docPages > 5) {
            const size_t need = 18 - chosen.size();
            const size_t start = 3;
            const size_t end = docPages - 3;
            for (size_t i = 0; i < need && start <= end; ++i) {
                const size_t idx = (need == 1) ? (start + end) / 2
                                               : start + (i * (end - start)) / (need - 1);
                addUnique(idx);
            }
        }
    }
    std::sort(chosen.begin(), chosen.end());

    const size_t perPageBudget =
            chosen.empty() ? 1000 : std::clamp<size_t>(12000 / chosen.size(), 550, 1800);
    for (size_t idx: chosen) {
        std::string txt = extractPageTextOrNotes(doc, pdf, idx);
        if (!txt.empty()) {
            const size_t budget = (idx <= 1) ? std::max<size_t>(perPageBudget, 1500) : perPageBudget;
            snippets.emplace_back(idx + 1, utf8Truncate(txt, budget));
        }
    }
    doc->unlock_shared();

    res.analyzedPages = snippets.size();
    res.analyzedPages1Based.clear();
    res.analyzedPages1Based.reserve(snippets.size());
    const auto outlineLines = formatOutlineLines(outlineEntries);
    std::ostringstream oss;
    oss << "文档总页数：" << res.totalPages << "\n";
    oss << "本次实际分析页数：" << res.analyzedPages << " / " << res.totalPages << "\n";
    if (!outlineLines.empty()) {
        oss << "=== 目录结构 ===\n";
        for (const auto& ln: outlineLines) {
            oss << ln << "\n";
        }
        oss << "\n";
    }
    std::string digest = utf8Truncate(oss.str(), 2600);
    for (const auto& [p1, text]: snippets) {
        const std::string entry = "=== [P." + std::to_string(p1) + "] ===\n" + text + "\n\n";
        if (digest.size() + entry.size() > kMaxFastDocDigestBytes) {
            break;
        }
        digest += entry;
        res.analyzedPages1Based.push_back(p1);
    }
    res.analyzedPages = res.analyzedPages1Based.size();
    res.digestText = std::move(digest);
    return res;
}

std::string DocumentContextExtractor::buildDocumentSummaryDigest(Document* doc, size_t* outTotalPages) {
    auto d = buildFastSummaryDigest(doc);
    if (outTotalPages) {
        *outTotalPages = d.totalPages;
    }
    return d.digestText;
}

std::vector<DocSectionChunk> DocumentContextExtractor::buildDeepSummaryChunks(Document* doc, size_t* outTotalPages,
                                                                              size_t* outAnalyzedPages,
                                                                              std::string* outOutlineText,
                                                                              std::vector<size_t>* outAnalyzedPageList) {
    if (outTotalPages) *outTotalPages = 0;
    if (outAnalyzedPages) *outAnalyzedPages = 0;
    if (outOutlineText) outOutlineText->clear();
    if (outAnalyzedPageList) outAnalyzedPageList->clear();
    std::vector<DocSectionChunk> chunks;
    if (!doc) {
        return chunks;
    }

    doc->lock_shared();
    const XojPdfDocument& pdf = doc->getPdfDocument();
    const size_t docPages = doc->getPageCount();
    const size_t totalPages = pdf.isLoaded() ? pdf.getPageCount() : docPages;
    if (outTotalPages) *outTotalPages = totalPages;

    std::vector<OutlineEntry> outlineEntries;
    if (pdf.isLoaded()) {
        std::unique_ptr<XojPdfBookmarkIterator> rootIter(pdf.getContentsIter());
        if (rootIter) {
            collectOutlineEntries(rootIter.get(), 0, outlineEntries, pdf);
        }
    }
    if (outOutlineText && !outlineEntries.empty()) {
        std::ostringstream o;
        for (const auto& ln: formatOutlineLines(outlineEntries)) {
            o << ln << "\n";
        }
        *outOutlineText = utf8Truncate(o.str(), 3200);
    }

    struct RawRange {
        std::string title;
        size_t startIdx = 0;
        size_t endIdx = 0;
    };
    std::vector<RawRange> ranges;
    std::vector<OutlineEntry> topBookmarks;
    for (const auto& e: outlineEntries) {
        if (e.depth == 0 && e.pageIdx != npos && e.pageIdx < docPages) {
            if (topBookmarks.empty() || topBookmarks.back().pageIdx < e.pageIdx) {
                topBookmarks.push_back(e);
            }
        }
    }

    if (docPages > 0) {
        if (topBookmarks.size() >= 2) {
            if (topBookmarks.front().pageIdx > 0) {
                ranges.push_back({"封面与前置内容", 0, topBookmarks.front().pageIdx - 1});
            }
            for (size_t i = 0; i < topBookmarks.size(); ++i) {
                const size_t s = topBookmarks[i].pageIdx;
                const size_t e = (i + 1 < topBookmarks.size()) ? (topBookmarks[i + 1].pageIdx - 1) : (docPages - 1);
                if (s <= e) {
                    ranges.push_back({topBookmarks[i].title, s, e});
                }
            }
        } else {
            const size_t numChunks = (docPages <= 1) ? 1 : std::clamp<size_t>((docPages + 11) / 12, 2, 6);
            for (size_t c = 0; c < numChunks; ++c) {
                const size_t s = (c * docPages) / numChunks;
                const size_t nextS = ((c + 1) * docPages) / numChunks;
                const size_t e = (nextS > s) ? (nextS - 1) : s;
                ranges.push_back({"第 " + std::to_string(c + 1) + " 部分", s, e});
            }
        }
    }

    // First refine oversized bookmark spans (>16 pages) using depth==1 bookmarks if present
    std::vector<RawRange> refined;
    for (const auto& r: ranges) {
        const size_t span = r.endIdx - r.startIdx + 1;
        if (span <= 16) {
            refined.push_back(r);
            continue;
        }
        std::vector<OutlineEntry> subBms;
        for (const auto& e: outlineEntries) {
            if (e.depth == 1 && e.pageIdx != npos && e.pageIdx > r.startIdx && e.pageIdx <= r.endIdx) {
                if (subBms.empty() || subBms.back().pageIdx < e.pageIdx) {
                    subBms.push_back(e);
                }
            }
        }
        if (subBms.empty()) {
            refined.push_back(r);
            continue;
        }
        if (subBms.front().pageIdx > r.startIdx) {
            refined.push_back({r.title, r.startIdx, subBms.front().pageIdx - 1});
        }
        for (size_t i = 0; i < subBms.size(); ++i) {
            const size_t s = subBms[i].pageIdx;
            const size_t e = (i + 1 < subBms.size()) ? (subBms[i + 1].pageIdx - 1) : r.endIdx;
            if (s <= e) {
                refined.push_back({r.title + " · " + subBms[i].title, s, e});
            }
        }
    }

    // Split any still-oversized range (>18 pages) into even sub-ranges of ~14 pages
    ranges.clear();
    for (const auto& r: refined) {
        const size_t span = r.endIdx - r.startIdx + 1;
        if (span <= 18) {
            ranges.push_back(r);
            continue;
        }
        const size_t parts = (span + 13) / 14;
        for (size_t k = 0; k < parts; ++k) {
            const size_t s = r.startIdx + (k * span) / parts;
            const size_t nextS = r.startIdx + ((k + 1) * span) / parts;
            const size_t e = (nextS > s) ? (nextS - 1) : s;
            const std::string subTitle = r.title + "（续 " + std::to_string(k + 1) + "/" + std::to_string(parts) + "）";
            ranges.push_back({subTitle, s, e});
        }
    }

    // Merge tiny adjacent ranges while keeping each chunk <= 22 pages (allow up to 8 chunks when needed)
    while (ranges.size() > 6) {
        size_t bestMerge = npos;
        size_t bestSpan = std::numeric_limits<size_t>::max();
        for (size_t i = 0; i + 1 < ranges.size(); ++i) {
            const size_t span = ranges[i + 1].endIdx - ranges[i].startIdx + 1;
            if (span <= 22 && span < bestSpan) {
                bestSpan = span;
                bestMerge = i;
            }
        }
        if (bestMerge == npos) {
            if (ranges.size() <= 8) {
                break;
            }
            bestMerge = 0;
            bestSpan = std::numeric_limits<size_t>::max();
            for (size_t i = 0; i + 1 < ranges.size(); ++i) {
                const size_t span = ranges[i + 1].endIdx - ranges[i].startIdx + 1;
                if (span < bestSpan) {
                    bestSpan = span;
                    bestMerge = i;
                }
            }
        }
        ranges[bestMerge].title += " / " + ranges[bestMerge + 1].title;
        ranges[bestMerge].endIdx = ranges[bestMerge + 1].endIdx;
        ranges.erase(ranges.begin() + static_cast<ptrdiff_t>(bestMerge + 1));
    }

    const bool fullCoverage = (docPages <= 80);
    const size_t maxPagesPerChunk = fullCoverage ? 80 : std::max<size_t>(4, 72 / std::max<size_t>(1, ranges.size()));
    std::set<size_t> allAnalyzedSet;

    for (const auto& r: ranges) {
        const size_t spanCount = (r.endIdx >= r.startIdx) ? (r.endIdx - r.startIdx + 1) : 0;
        std::vector<size_t> idxs;
        if (fullCoverage || spanCount <= maxPagesPerChunk) {
            for (size_t p = r.startIdx; p <= r.endIdx; ++p) idxs.push_back(p);
        } else {
            for (size_t i = 0; i < maxPagesPerChunk; ++i) {
                const size_t p = (maxPagesPerChunk == 1)
                                         ? r.startIdx
                                         : r.startIdx + (i * (r.endIdx - r.startIdx)) / (maxPagesPerChunk - 1);
                if (idxs.empty() || idxs.back() != p) idxs.push_back(p);
            }
        }

        // Strict a-priori byte budget so every included page stays intact without silent tail truncation
        std::string header = "章节：" + r.title + "（P." + std::to_string(r.startIdx + 1) + "–" +
                             std::to_string(r.endIdx + 1) + "）\n";
        header = utf8Truncate(header, 320);
        const size_t availBytes = (kMaxDeepChunkBytes > header.size() + 64) ? (kMaxDeepChunkBytes - header.size() - 64) : 1024;
        const size_t perPageBudget =
                idxs.empty() ? 1000 : std::clamp<size_t>(availBytes / std::max<size_t>(1, idxs.size()), 220, 2400);

        std::string body = header;
        std::vector<size_t> chunkPages1;
        for (size_t idx: idxs) {
            std::string txt = extractPageTextOrNotes(doc, pdf, idx);
            if (txt.empty()) {
                continue;
            }
            const size_t p1 = idx + 1;
            const std::string tag = "=== [P." + std::to_string(p1) + "] ===\n";
            const size_t remain = (kMaxDeepChunkBytes > body.size() + tag.size() + 4)
                                          ? (kMaxDeepChunkBytes - body.size() - tag.size() - 4)
                                          : 0;
            if (remain < 24) {
                break;
            }
            const size_t pageMax = std::min(perPageBudget, remain);
            const std::string snippet = utf8Truncate(txt, pageMax);
            if (snippet.empty()) {
                continue;
            }
            body += tag + snippet + "\n\n";
            chunkPages1.push_back(p1);
            allAnalyzedSet.insert(p1);
        }
        if (!chunkPages1.empty()) {
            DocSectionChunk ch;
            ch.title = r.title;
            ch.startPage1 = r.startIdx + 1;
            ch.endPage1 = r.endIdx + 1;
            ch.analyzedPages = chunkPages1.size();
            ch.analyzedPages1Based = std::move(chunkPages1);
            ch.text = std::move(body);
            chunks.push_back(std::move(ch));
        }
    }
    doc->unlock_shared();

    if (outAnalyzedPages) *outAnalyzedPages = allAnalyzedSet.size();
    if (outAnalyzedPageList) {
        outAnalyzedPageList->assign(allAnalyzedSet.begin(), allAnalyzedSet.end());
    }
    return chunks;
}

namespace {

cairo_surface_t* renderScannedDocVisionGridSurface(Document* doc, size_t maxPages,
                                                   std::vector<size_t>& outSampledPages1Based) {
    outSampledPages1Based.clear();
    if (!doc || maxPages == 0) {
        return nullptr;
    }

    std::vector<size_t> chosen;
    doc->lock_shared();
    const size_t docPages = doc->getPageCount();
    if (docPages == 0) {
        doc->unlock_shared();
        return nullptr;
    }
    const size_t cap = std::min<size_t>(std::max<size_t>(maxPages, 1), 4);
    if (docPages <= cap) {
        for (size_t i = 0; i < docPages; ++i) chosen.push_back(i);
    } else {
        auto addU = [&](size_t idx) {
            if (idx < docPages && std::find(chosen.begin(), chosen.end(), idx) == chosen.end()) {
                chosen.push_back(idx);
            }
        };
        addU(0);
        if (cap >= 4 && docPages > 2) addU(1);
        if (cap >= 3 && docPages > 3) addU(docPages / 2);
        addU(docPages - 1);
        std::sort(chosen.begin(), chosen.end());
    }

    const size_t n = chosen.size();
    const int cols = (n <= 1) ? 1 : 2;
    const int rows = (n <= 2) ? 1 : 2;
    const int totalW = (n <= 1) ? 920 : 1240;
    const int gap = 16;
    const int cellW = (totalW - gap * (cols + 1)) / cols;
    const int cellH = static_cast<int>(std::lround(cellW * 1.32));
    const int totalH = rows * cellH + gap * (rows + 1);

    cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_RGB24, totalW, totalH);
    cairo_t* cr = cairo_create(surf);
    cairo_set_source_rgb(cr, 0.945, 0.957, 0.976);
    cairo_paint(cr);

    for (size_t i = 0; i < n; ++i) {
        const size_t pageIdx = chosen[i];
        PageRef page = doc->getPage(pageIdx);
        if (!page) continue;
        const int col = static_cast<int>(i % static_cast<size_t>(cols));
        const int row = static_cast<int>(i / static_cast<size_t>(cols));
        const double ox = gap + col * (cellW + gap);
        const double oy = gap + row * (cellH + gap);

        cairo_save(cr);
        cairo_rectangle(cr, ox, oy, cellW, cellH);
        cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
        cairo_fill_preserve(cr);
        cairo_set_source_rgb(cr, 0.80, 0.84, 0.90);
        cairo_set_line_width(cr, 1.2);
        cairo_stroke(cr);

        const double pw = std::max(10.0, page->getWidth());
        const double ph = std::max(10.0, page->getHeight());
        const double sc = std::min((cellW - 8.0) / pw, (cellH - 8.0) / ph);
        const double dx = ox + (cellW - pw * sc) * 0.5;
        const double dy = oy + (cellH - ph * sc) * 0.5;
        cairo_rectangle(cr, ox + 1.0, oy + 1.0, cellW - 2.0, cellH - 2.0);
        cairo_clip(cr);
        cairo_save(cr);
        cairo_translate(cr, dx, dy);
        cairo_scale(cr, sc, sc);
        const size_t pdfPageNr = page->getPdfPageNr();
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
        cairo_restore(cr);

        // Draw crisp [P.x] pill badge at top-left of each tile
        const std::string lbl = "[P." + std::to_string(pageIdx + 1) + "]";
        const double bw = 58.0 + (pageIdx + 1 >= 100 ? 12.0 : 0.0);
        const double bh = 24.0;
        const double bx = ox + 8.0;
        const double by = oy + 8.0;
        cairo_new_sub_path(cr);
        cairo_arc(cr, bx + bw - 6.0, by + 6.0, 6.0, -M_PI * 0.5, 0.0);
        cairo_arc(cr, bx + bw - 6.0, by + bh - 6.0, 6.0, 0.0, M_PI * 0.5);
        cairo_arc(cr, bx + 6.0, by + bh - 6.0, 6.0, M_PI * 0.5, M_PI);
        cairo_arc(cr, bx + 6.0, by + 6.0, 6.0, M_PI, M_PI * 1.5);
        cairo_close_path(cr);
        cairo_set_source_rgba(cr, 0.161, 0.373, 0.812, 0.94);
        cairo_fill(cr);

        // Use thread-safe Cairo toy font for pure ASCII "[P.x]" badges so rasterization can run off the UI thread.
        cairo_select_font_face(cr, "sans-serif", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
        cairo_set_font_size(cr, 13.0);
        cairo_text_extents_t ext{};
        cairo_text_extents(cr, lbl.c_str(), &ext);
        cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
        cairo_move_to(cr, bx + (bw - ext.width) * 0.5 - ext.x_bearing,
                      by + (bh - ext.height) * 0.5 - ext.y_bearing);
        cairo_show_text(cr, lbl.c_str());
        cairo_restore(cr);

        outSampledPages1Based.push_back(pageIdx + 1);
    }
    doc->unlock_shared();
    cairo_destroy(cr);
    return surf;
}

cairo_surface_t* renderPageFallbackSurface(Document* doc, size_t pageIdx) {
    if (!doc) {
        return nullptr;
    }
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
    }
    doc->unlock_shared();
    if (!page || pageW <= 10.0 || pageH <= 10.0) {
        return nullptr;
    }
    const double maxEdge = std::max(pageW, pageH);
    const double scale = std::clamp(1024.0 / maxEdge, 0.5, 2.2);
    const int imgW = std::clamp(static_cast<int>(std::ceil(pageW * scale)), 64, 1280);
    const int imgH = std::clamp(static_cast<int>(std::ceil(pageH * scale)), 64, 1280);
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
    return surf;
}

std::string encodeSurfaceToFastImageBase64AndDestroyImpl(cairo_surface_t* surf, int jpegQuality) {
    if (!surf) {
        return {};
    }
    if (cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surf);
        return {};
    }
    const cairo_surface_type_t surfType = cairo_surface_get_type(surf);
    const int w = (surfType == CAIRO_SURFACE_TYPE_IMAGE) ? cairo_image_surface_get_width(surf) : 0;
    const int h = (surfType == CAIRO_SURFACE_TYPE_IMAGE) ? cairo_image_surface_get_height(surf) : 0;
    std::string imgBytes;
    if (w > 0 && h > 0) {
        // Flush BEFORE reading pixel buffer, and use pure-memory GdkPixbuf RGB copy so off-thread encoding is safe.
        cairo_surface_flush(surf);
        const cairo_format_t fmt = cairo_image_surface_get_format(surf);
        const int stride = cairo_image_surface_get_stride(surf);
        const unsigned char* src = cairo_image_surface_get_data(surf);
        if (src && stride > 0 && (fmt == CAIRO_FORMAT_RGB24 || fmt == CAIRO_FORMAT_ARGB32)) {
            GdkPixbuf* pb = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, w, h);
            if (pb) {
                guchar* dst = gdk_pixbuf_get_pixels(pb);
                const int dstStride = gdk_pixbuf_get_rowstride(pb);
                for (int y = 0; y < h; ++y) {
                    const uint32_t* sRow = reinterpret_cast<const uint32_t*>(src + static_cast<size_t>(y) * static_cast<size_t>(stride));
                    guchar* dRow = dst + static_cast<size_t>(y) * static_cast<size_t>(dstStride);
                    for (int x = 0; x < w; ++x) {
                        const uint32_t px = sRow[x];
                        // Cairo RGB24/ARGB32 on little-endian is 0xAARRGGBB -> R=(px>>16), G=(px>>8), B=px
                        dRow[x * 3 + 0] = static_cast<guchar>((px >> 16) & 0xFFU);
                        dRow[x * 3 + 1] = static_cast<guchar>((px >> 8) & 0xFFU);
                        dRow[x * 3 + 2] = static_cast<guchar>(px & 0xFFU);
                    }
                }
                gchar* jpegBuf = nullptr;
                gsize jpegLen = 0;
                const std::string qStr = std::to_string(std::clamp(jpegQuality, 60, 96));
                if (gdk_pixbuf_save_to_buffer(pb, &jpegBuf, &jpegLen, "jpeg", nullptr, "quality", qStr.c_str(),
                                              nullptr) &&
                    jpegBuf && jpegLen > 0) {
                    imgBytes.assign(jpegBuf, jpegLen);
                }
                g_free(jpegBuf);
                g_object_unref(pb);
            }
        }
    }
    if (imgBytes.empty()) {
        cairo_surface_write_to_png_stream(
                surf,
                +[](void* closure, const unsigned char* data, unsigned int length) -> cairo_status_t {
                    static_cast<std::string*>(closure)->append(reinterpret_cast<const char*>(data), length);
                    return CAIRO_STATUS_SUCCESS;
                },
                &imgBytes);
    }
    cairo_surface_destroy(surf);
    return imgBytes.empty() ? std::string{} : TranslateCrypto::base64Encode(imgBytes);
}

}  // namespace

std::string DocumentContextExtractor::encodeSurfaceToFastImageBase64AndDestroy(cairo_surface_t* surf,
                                                                               int jpegQuality) {
    return encodeSurfaceToFastImageBase64AndDestroyImpl(surf, jpegQuality);
}

DocumentContextExtractor::~DocumentContextExtractor() { waitForPendingTasks(); }

void DocumentContextExtractor::reapFinishedWorkers() {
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

void DocumentContextExtractor::spawnWorker(std::function<void()> fn) {
    reapFinishedWorkers();
    auto finished = std::make_shared<std::atomic<bool>>(false);
    std::lock_guard<std::mutex> lk(this->workersMu);
    std::thread t([fn = std::move(fn), finished]() mutable {
        struct DoneGuard {
            std::shared_ptr<std::atomic<bool>> flag;
            ~DoneGuard() { flag->store(true); }
        } guard{finished};
        fn();
    });
    this->workers.push_back(WorkerSlot{std::move(t), std::move(finished)});
}

void DocumentContextExtractor::waitForPendingTasks() {
    while (true) {
        std::vector<WorkerSlot> pending;
        {
            std::lock_guard<std::mutex> lk(this->workersMu);
            if (this->workers.empty()) {
                break;
            }
            pending.swap(this->workers);
        }
        for (auto& slot: pending) {
            if (slot.thread.joinable()) {
                slot.thread.join();
            }
        }
    }
}

std::string DocumentContextExtractor::buildScannedDocVisionGridPng(Document* doc, size_t maxPages,
                                                                   std::vector<size_t>& outSampledPages1Based) {
    cairo_surface_t* surf = renderScannedDocVisionGridSurface(doc, maxPages, outSampledPages1Based);
    return encodeSurfaceToFastImageBase64AndDestroyImpl(surf, 85);
}

void DocumentContextExtractor::buildFastSummaryDigestAsync(Document* doc,
                                                           std::function<void(DocSummaryDigest)> onDone) {
    spawnWorker([this, doc, onDone = std::move(onDone)]() mutable {
        DocSummaryDigest result = buildFastSummaryDigest(doc);
        if (onDone) {
            onDone(std::move(result));
        }
    });
}

void DocumentContextExtractor::buildDeepSummaryChunksAsync(Document* doc,
                                                           std::function<void(DeepSummaryChunksResult)> onDone) {
    spawnWorker([this, doc, onDone = std::move(onDone)]() mutable {
        DeepSummaryChunksResult res;
        res.chunks = buildDeepSummaryChunks(doc, &res.totalPages, &res.analyzedPages, &res.outlineText,
                                            &res.analyzedPageList);
        if (onDone) {
            onDone(std::move(res));
        }
    });
}

void DocumentContextExtractor::extractPageTextAsync(Document* doc, size_t pageIdx,
                                                    std::function<void(std::string pageText)> onDone) {
    spawnWorker([this, doc, pageIdx, onDone = std::move(onDone)]() mutable {
        std::string txt = extractPageDigest(doc, pageIdx, nullptr);
        if (onDone) {
            onDone(std::move(txt));
        }
    });
}

void DocumentContextExtractor::traceSymbolGenealogyAsync(
        Document* doc, const std::string& rawSelection, size_t currentPageIdx,
        std::function<void(SymbolGenealogyBundle)> onDone) {
    spawnWorker([this, doc, rawSelection, currentPageIdx, onDone = std::move(onDone)]() mutable {
        SymbolGenealogyBundle bundle = traceSymbolGenealogy(doc, rawSelection, currentPageIdx);
        if (onDone) {
            onDone(std::move(bundle));
        }
    });
}

void DocumentContextExtractor::encodeVisionGridPngAsync(
        Document* doc, size_t maxPages,
        std::function<void(std::string pngB64, std::vector<size_t> sampledPages1Based)> onDone) {
    spawnWorker([doc, maxPages, onDone = std::move(onDone)]() mutable {
        std::vector<size_t> sampled;
        cairo_surface_t* surf = renderScannedDocVisionGridSurface(doc, maxPages, sampled);
        std::string b64 = encodeSurfaceToFastImageBase64AndDestroyImpl(surf, 85);
        if (onDone) {
            onDone(std::move(b64), std::move(sampled));
        }
    });
}

void DocumentContextExtractor::encodePageFallbackPngAsync(Document* doc, size_t pageIdx,
                                                          std::function<void(std::string pngB64)> onDone) {
    cairo_surface_t* surf = renderPageFallbackSurface(doc, pageIdx);
    if (!surf) {
        if (onDone) {
            onDone({});
        }
        return;
    }
    spawnWorker([surf, onDone = std::move(onDone)]() mutable {
        std::string b64 = encodeSurfaceToFastImageBase64AndDestroyImpl(surf, 85);
        if (onDone) {
            onDone(std::move(b64));
        }
    });
}

namespace {
std::string toLowerAscii(const std::string& s) {
    std::string out = s;
    for (char& ch: out) {
        if (static_cast<unsigned char>(ch) < 128) {
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
    }
    return out;
}

std::string trimOuterSymbolNoise(const std::string& raw) {
    size_t a = 0;
    size_t b = raw.size();
    auto isEdge = [](unsigned char c) {
        return std::isspace(c) || c == ',' || c == ';' || c == ':' || c == '.' || c == '"' || c == '\'' ||
               c == '$' || c == '(' || c == ')' || c == '[' || c == ']' || c == '`' || c == '?' || c == '!';
    };
    while (a < b && isEdge(static_cast<unsigned char>(raw[a]))) ++a;
    while (b > a && isEdge(static_cast<unsigned char>(raw[b - 1]))) --b;
    std::string trimmed = raw.substr(a, b - a);
    if (trimmed.size() > 48) {
        trimmed = utf8Truncate(trimmed, 48);
    }
    return trimmed;
}

int scoreDefinitionSnippet(const std::string& lowerSnip, const std::string& lowerSym, bool isFirstPage) {
    int score = isFirstPage ? 4 : 0;
    static const char* kDefKeywords[] = {
            "denote", "denoted", "define", "defined", "definition", "where ", "let ", "represent", "represents",
            "is the ", "are the ", "given by", "stands for", "refers to", "introduce", "记为", "定义为", "表示",
            "其中", "设 ", "称为", "即 ", "代表", ":= ", " = ",
    };
    for (const char* kw: kDefKeywords) {
        if (lowerSnip.find(kw) != std::string::npos) {
            score += 6;
        }
    }
    if (lowerSnip.find(lowerSym + " =") != std::string::npos || lowerSnip.find(lowerSym + "=") != std::string::npos ||
        lowerSnip.find(lowerSym + " :=") != std::string::npos || lowerSnip.find("let " + lowerSym) != std::string::npos ||
        lowerSnip.find("where " + lowerSym) != std::string::npos ||
        lowerSnip.find("设 " + lowerSym) != std::string::npos) {
        score += 12;
    }
    return score;
}
}  // namespace

SymbolGenealogyBundle DocumentContextExtractor::traceSymbolGenealogy(Document* doc, const std::string& rawSelection,
                                                                     size_t currentPageIdx) {
    SymbolGenealogyBundle bundle;
    bundle.cleanSymbol = trimOuterSymbolNoise(rawSelection);
    if (!doc || bundle.cleanSymbol.empty()) {
        return bundle;
    }

    const std::string lowerSym = toLowerAscii(bundle.cleanSymbol);
    const bool shortAscii = (lowerSym.size() <= 3) &&
                            std::all_of(lowerSym.begin(), lowerSym.end(), [](unsigned char c) { return c < 128; });

    auto findHitPos = [&](const std::string& pageText) -> size_t {
        const std::string lowPage = toLowerAscii(pageText);
        size_t pos = 0;
        while ((pos = lowPage.find(lowerSym, pos)) != std::string::npos) {
            if (!shortAscii) {
                return pos;
            }
            const bool leftOk = (pos == 0) || !std::isalnum(static_cast<unsigned char>(lowPage[pos - 1]));
            const size_t endPos = pos + lowerSym.size();
            const bool rightOk = (endPos >= lowPage.size()) || !std::isalnum(static_cast<unsigned char>(lowPage[endPos]));
            if (leftOk && rightOk) {
                return pos;
            }
            pos += 1;
        }
        return std::string::npos;
    };

    std::vector<SymbolOccurrence> allHits;
    doc->lock_shared();
    const XojPdfDocument& pdf = doc->getPdfDocument();
    const size_t docPages = doc->getPageCount();
    if (pdf.isLoaded()) {
        for (size_t idx = 0; idx < docPages; ++idx) {
            auto page = doc->getPage(idx);
            if (!page || page->getPdfPageNr() == npos) continue;
            auto pg = pdf.getPage(page->getPdfPageNr());
            if (!pg) continue;
            const std::string rawPgTxt = pg->getFullPageText();
            const std::string txt = cleanAcademicText(rawPgTxt).cleanedText;
            if (txt.empty()) continue;

            const size_t pos = findHitPos(txt);
            if (pos == std::string::npos) continue;

            const size_t sRaw = (pos > 160) ? (pos - 160) : 0;
            const size_t eRaw = std::min(txt.size(), pos + bundle.cleanSymbol.size() + 220);
            std::string snip = (sRaw > 0) ? utf8AdvanceBoundary(txt.substr(0, eRaw), sRaw) : txt.substr(0, eRaw);
            const std::string lowSnip = toLowerAscii(snip);
            const int sc = scoreDefinitionSnippet(lowSnip, lowerSym, allHits.empty());

            SymbolOccurrence occ;
            occ.page1Based = idx + 1;
            occ.score = sc;
            occ.isLikelyDefinition = (sc >= 10);
            occ.snippet = std::move(snip);

            // Try locating approximate bounding box on this page for visual pulse highlight
            auto matches = pg->findTextCase(bundle.cleanSymbol, false);
            if (!matches.empty()) {
                occ.matchRect = matches.front();
                occ.hasRect = true;
            }
            allHits.push_back(std::move(occ));
            bundle.allPages1Based.push_back(idx + 1);
        }
    }
    doc->unlock_shared();

    bundle.totalMatchedPages = bundle.allPages1Based.size();
    if (allHits.empty()) {
        return bundle;
    }

    // Always include first appearance, top 3 highest-scoring definition hits, and current page if matched
    std::vector<SymbolOccurrence> picked;
    std::set<size_t> pickedPages;
    auto pushUnique = [&](const SymbolOccurrence& o) {
        if (picked.size() < 5 && pickedPages.insert(o.page1Based).second) {
            picked.push_back(o);
        }
    };
    pushUnique(allHits.front());

    std::vector<size_t> order(allHits.size());
    for (size_t i = 0; i < allHits.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(),
                     [&](size_t a, size_t b) { return allHits[a].score > allHits[b].score; });
    for (size_t i: order) {
        if (picked.size() >= 4) break;
        if (allHits[i].score >= 6) {
            pushUnique(allHits[i]);
        }
    }
    for (const auto& h: allHits) {
        if (h.page1Based == currentPageIdx + 1) {
            pushUnique(h);
            break;
        }
    }
    for (const auto& h: allHits) {
        if (picked.size() >= 5) break;
        pushUnique(h);
    }

    std::sort(picked.begin(), picked.end(),
              [](const SymbolOccurrence& a, const SymbolOccurrence& b) { return a.page1Based < b.page1Based; });
    bundle.keyOccurrences = std::move(picked);

    std::ostringstream oss;
    oss << "检索符号/术语：" << bundle.cleanSymbol << "\n";
    oss << "全篇命中页数：" << bundle.totalMatchedPages << " 页（";
    for (size_t i = 0; i < std::min<size_t>(bundle.allPages1Based.size(), 12); ++i) {
        if (i > 0) oss << ", ";
        oss << "P." << bundle.allPages1Based[i];
    }
    if (bundle.allPages1Based.size() > 12) oss << " …";
    oss << "）\n\n";
    for (const auto& occ: bundle.keyOccurrences) {
        oss << "=== [P." << occ.page1Based << "]";
        if (occ.isLikelyDefinition) oss << "（疑似定义处）";
        oss << " ===\n" << occ.snippet << "\n\n";
    }
    bundle.formattedEvidence = utf8Truncate(oss.str(), 6800);
    return bundle;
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
        *outRenderedPngBase64 = encodeSurfaceToFastImageBase64AndDestroyImpl(renderPageFallbackSurface(doc, pageIdx), 85);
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
