#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "pdf/base/XojPdfPage.h"

class Document;

namespace AcademicTranslate {

struct DocumentContextSnapshot {
    std::string paperOverview;         // Cached Title + Abstract excerpt (Page 1-2)
    std::string surroundingParagraph;  // Local paragraph around selection
    std::vector<std::pair<std::string, std::string>> glossary;
};

struct DocSummaryDigest {
    std::string digestText;
    size_t totalPages = 0;
    size_t analyzedPages = 0;
    std::vector<size_t> analyzedPages1Based;
    bool hasOutline = false;
};

struct DocSectionChunk {
    std::string title;
    size_t startPage1 = 1;
    size_t endPage1 = 1;
    size_t analyzedPages = 0;
    std::vector<size_t> analyzedPages1Based;
    std::string text;
};

struct DeepSummaryChunksResult {
    std::vector<DocSectionChunk> chunks;
    size_t totalPages = 0;
    size_t analyzedPages = 0;
    std::string outlineText;
    std::vector<size_t> analyzedPageList;
};

struct SymbolOccurrence {
    size_t page1Based = 1;
    bool isLikelyDefinition = false;
    int score = 0;
    std::string snippet;
    XojPdfRectangle matchRect{0, 0, 0, 0};
    bool hasRect = false;
};

struct SymbolGenealogyBundle {
    std::string cleanSymbol;
    size_t totalMatchedPages = 0;
    std::vector<size_t> allPages1Based;
    std::vector<SymbolOccurrence> keyOccurrences;  // First occurrence + top definition hits (up to 5)
    std::string formattedEvidence;
};

/// Thread-safe, per-document context cache & session terminology glossary.
/// Always uses Document's own XojPdfDocument (which now holds a document-wide recursive_mutex).
class DocumentContextExtractor {
public:
    static DocumentContextExtractor& instance();

    /// Returns cached Title/Abstract excerpt (lazily extracting on demand if not yet cached).
    std::string getOrExtractOverview(Document* doc);

    /// Extracts local surrounding paragraph around `selectedText` on `pageNr` (and adjacent page boundary if needed).
    std::string extractSurroundingParagraph(Document* doc, size_t pageNr, const std::string& selectedText);

    /// Builds a complete context bundle for the given document, page and selection.
    DocumentContextSnapshot buildSnapshot(Document* doc, size_t pageNr, const std::string& selectedText);

    /// Builds a fast summary digest (full coverage <=16 pages, outline-aware up to 18 pages for longer docs).
    DocSummaryDigest buildFastSummaryDigest(Document* doc);

    /// Legacy wrapper around buildFastSummaryDigest().
    std::string buildDocumentSummaryDigest(Document* doc, size_t* outTotalPages = nullptr);

    /// Splits a document into balanced outline/range section chunks for deep Map-Reduce summarization.
    std::vector<DocSectionChunk> buildDeepSummaryChunks(Document* doc, size_t* outTotalPages = nullptr,
                                                        size_t* outAnalyzedPages = nullptr,
                                                        std::string* outOutlineText = nullptr,
                                                        std::vector<size_t>* outAnalyzedPageList = nullptr);

    /// Renders up to `maxPages` representative pages (PDF + annotations) into a labeled PNG collage (base64)
    /// for image-only / scanned PDF summarization fallback.
    std::string buildScannedDocVisionGridPng(Document* doc, size_t maxPages,
                                             std::vector<size_t>& outSampledPages1Based);

    /// Scans the full document for the earliest appearance and likely definition of a symbol/term.
    SymbolGenealogyBundle traceSymbolGenealogy(Document* doc, const std::string& rawSelection,
                                               size_t currentPageIdx);

    /// Extracts text for a single page (0-based pageIdx); renders PNG base64 fallback for scanned/handwritten pages.
    std::string extractPageDigest(Document* doc, size_t pageIdx, std::string* outRenderedPngBase64 = nullptr);

    /// Async helpers: multi-page PDF text extraction and large-surface PNG/Base64 encoding run on managed worker threads.
    /// Callbacks run on the worker thread; callers updating GTK widgets must marshal via g_idle_add + weak alive guard.
    void buildFastSummaryDigestAsync(Document* doc, std::function<void(DocSummaryDigest)> onDone);
    void buildDeepSummaryChunksAsync(Document* doc, std::function<void(DeepSummaryChunksResult)> onDone);
    void extractPageTextAsync(Document* doc, size_t pageIdx, std::function<void(std::string pageText)> onDone);
    void traceSymbolGenealogyAsync(Document* doc, const std::string& rawSelection, size_t currentPageIdx,
                                   std::function<void(SymbolGenealogyBundle)> onDone);

    /// Runs Poppler rasterization + PNG/Base64 encoding fully on a managed worker thread (holding doc shared_lock).
    void encodeVisionGridPngAsync(Document* doc, size_t maxPages,
                                  std::function<void(std::string pngB64, std::vector<size_t> sampledPages1Based)> onDone);
    /// Renders Cairo surface on the calling thread, then encodes PNG+Base64 on a worker thread.
    void encodePageFallbackPngAsync(Document* doc, size_t pageIdx, std::function<void(std::string pngB64)> onDone);

    /// Waits for all in-flight extraction/encoding tasks to finish (called before document teardown/shutdown).
    void waitForPendingTasks();

    /// Records a user-pinned terminology translation for the current document session (max 24 entries).
    void pinTerm(const std::string& docKey, const std::string& term, const std::string& translation);

    /// Returns pinned terms for the current document session.
    std::vector<std::pair<std::string, std::string>> getGlossary(const std::string& docKey);

    /// Clears cached overview when a document is closed or replaced.
    void invalidateDocument(const std::string& docKey);

    static std::string computeDocKey(Document* doc);

    /// Encodes a Cairo RGB24/ARGB32 surface as high-quality JPEG base64 (~10x smaller than PNG)
    /// and falls back seamlessly to PNG if the platform JPEG pixbuf saver is unavailable. Always destroys `surf`.
    static std::string encodeSurfaceToFastImageBase64AndDestroy(cairo_surface_t* surf, int jpegQuality = 86);

private:
    DocumentContextExtractor() = default;
    ~DocumentContextExtractor();

    void reapFinishedWorkers();
    void spawnWorker(std::function<void()> fn);

    std::mutex mu;
    std::unordered_map<std::string, std::string> overviewCache;
    std::unordered_map<std::string, std::vector<std::pair<std::string, std::string>>> glossaryCache;

    struct WorkerSlot {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> finished;
    };
    std::mutex workersMu;
    std::vector<WorkerSlot> workers;
};

}  // namespace AcademicTranslate
