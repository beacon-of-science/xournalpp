#pragma once

#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

class Document;

namespace AcademicTranslate {

struct DocumentContextSnapshot {
    std::string paperOverview;         // Cached Title + Abstract excerpt (Page 1-2)
    std::string surroundingParagraph;  // Local paragraph around selection
    std::vector<std::pair<std::string, std::string>> glossary;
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

    /// Builds a bounded (<=14KB) multi-page digest with outline & [P.x] anchors for full-doc AI summary.
    std::string buildDocumentSummaryDigest(Document* doc, size_t* outTotalPages = nullptr);

    /// Extracts text for a single page (0-based pageIdx); renders PNG base64 fallback for scanned/handwritten pages.
    std::string extractPageDigest(Document* doc, size_t pageIdx, std::string* outRenderedPngBase64 = nullptr);

    /// Records a user-pinned terminology translation for the current document session (max 24 entries).
    void pinTerm(const std::string& docKey, const std::string& term, const std::string& translation);

    /// Returns pinned terms for the current document session.
    std::vector<std::pair<std::string, std::string>> getGlossary(const std::string& docKey);

    /// Clears cached overview when a document is closed or replaced.
    void invalidateDocument(const std::string& docKey);

    static std::string computeDocKey(Document* doc);

private:
    DocumentContextExtractor() = default;

    std::mutex mu;
    std::unordered_map<std::string, std::string> overviewCache;
    std::unordered_map<std::string, std::vector<std::pair<std::string, std::string>>> glossaryCache;
};

}  // namespace AcademicTranslate
