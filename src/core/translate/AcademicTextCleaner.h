#pragma once

#include <string>
#include <vector>

#include "pdf/base/XojPdfPage.h"

namespace AcademicTranslate {

enum class SelectionGranularity {
    WordOrTerm,
    SentenceOrParagraph,
    VisionFormula,
};

struct CleanedSelection {
    std::string rawText;
    std::string cleanedText;
    SelectionGranularity granularity = SelectionGranularity::SentenceOrParagraph;
    bool strippedHyphens = false;
    bool expandedLigatures = false;
};

/// Cleans academic PDF text extracted from Poppler WITHOUT destructive global NFKC.
/// - Expands only presentation ligatures U+FB00..U+FB06 (preserves math symbols ℝ, 𝔼, x², xᵢ).
/// - Merges line-end hyphenations ("trans-\nformer") unless protected compound prefix/digits/operators.
/// - Joins visual soft line breaks inside paragraphs while preserving blank-line paragraph breaks.
/// - Optionally normalizes trailing superscript citation digits using glyph height & baseline offsets.
CleanedSelection cleanAcademicText(const std::string& rawText,
                                   const std::vector<XojPdfPage::GlyphLayoutItem>& pageLayout = {},
                                   const XojPdfRectangle* selectionBounds = nullptr);

/// Determines whether a cleaned text snippet should use dictionary mode or sentence/paragraph mode.
SelectionGranularity detectGranularity(const std::string& cleanedText);

}  // namespace AcademicTranslate
