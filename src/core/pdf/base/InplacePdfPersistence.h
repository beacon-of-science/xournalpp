/*
 * Xournal++
 *
 * Single-file in-place editable Hybrid PDF persistence (no sidecar .xopp required).
 * Embeds Xournal++ XML project data inside the PDF Catalog (/XournalppProjectStream)
 * and tags overlay streams (/XournalppOverlay) & inserted note pages (/XournalppInsertedPage)
 * so repeated saves never double-darken annotations and external viewers see normal PDF pages.
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <memory>
#include <string>
#include <vector>

#include "filesystem.h"

class Control;
class Document;

namespace InplacePdfPersistence {

/// Read entire binary file safely using wide/native path (full Unicode support on Windows).
bool readFileBytes(const fs::path& path, std::string& outBytes, std::string& outError);

/// Atomically write binary bytes to target path via temporary sibling file.
bool atomicWriteFileBytes(const fs::path& targetPath, const char* data, size_t size, std::string& outError);

/// Open a PDF (normal or previously saved editable Hybrid PDF) completely via memory buffer (zero file lock).
bool openEditablePdf(Control* control, const fs::path& pdfPath, std::unique_ptr<Document>& outDoc,
                     std::string& outError);

/// Restore an editable PDF from an autosave .xopp file by stripping old baked overlays/inserted pages from
/// the on-disk PDF baseline so page indices stay aligned and subsequent saves never double-darken.
/// If non-fatal load warnings, legacy fileversion=1, or missing/failed PDF background references occurred,
/// outProtectedLoad is set true (and outLoadWarnings populated when non-empty) and the returned document
/// filepath is left empty to force Save As instead of overwriting the intact PDF.
bool restoreEditablePdfFromAutosave(Control* control, const fs::path& pdfPath, const fs::path& autosaveXoppPath,
                                    std::unique_ptr<Document>& outDoc, std::string& outError,
                                    std::vector<std::string>* outLoadWarnings = nullptr,
                                    bool* outProtectedLoad = nullptr);

/// Save the active Document in-place over targetPdfPath as a single editable Hybrid PDF.
bool saveEditablePdf(Control* control, const fs::path& targetPdfPath, std::string& outError);

}  // namespace InplacePdfPersistence
