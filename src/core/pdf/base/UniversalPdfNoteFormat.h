/*
 * Xournal++ Studio
 *
 * Universal cross-viewer plain-text formatter for PDF /Subtype /Text sticky notes.
 * Converts AI Markdown / LaTeX / tables / emojis into crisp, readable BMP plain text
 * suitable for Edge, Adobe Acrobat, WPS, Foxit, SumatraPDF, and macOS Preview popups,
 * while preserving lossless round-trip editing via Xournal++ private PDF keys.
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <string>

namespace UniversalPdfNoteFormat {

/// Convert Markdown / LaTeX / tables / emojis into clean, readable plain text (LF line endings)
/// for external PDF viewer sticky-note popups.
std::string formatUniversalPdfStickyNote(const std::string& rawNoteText, const std::string& quoteText, bool isAiNote);

/// Convert LF/CR/CRLF line endings to PDF-standard CRLF (\r\n) for widest viewer compatibility.
std::string toPdfCrLf(const std::string& text);

/// Normalize CRLF/CR line endings to LF (\n) for stable comparison and internal storage.
std::string normalizePdfLf(const std::string& rawPdfText);

/// Build the compact auto-prepended `原文：「...」\n────────────\n` quote header (empty if quoteText is blank).
std::string buildCompactQuoteHeader(const std::string& quoteText);

/// Strip the auto-prepended quote header when an external PDF viewer edits a sticky note's /Contents,
/// so edited body text flows cleanly back into PdfStickyNote::noteText.
/// Prefers exportedHeaderSnap when recorded, falling back to recomputing from quoteText.
std::string stripAutoQuoteHeaderIfPresent(const std::string& editedPlainLf, const std::string& quoteText,
                                          const std::string& exportedHeaderSnap = {});

}  // namespace UniversalPdfNoteFormat
