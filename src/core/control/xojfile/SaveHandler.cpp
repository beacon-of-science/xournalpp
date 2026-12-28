#include "SaveHandler.h"

#include <algorithm>     // for sort
#include <atomic>        // for atomic
#include <cinttypes>     // for PRIx32
#include <cstdint>       // for uint32_t
#include <cstdio>        // for sprintf, size_t
#include <fstream>       // for ofstream, ifstream
#include <limits>        // for numeric_limits
#include <set>           // for set
#include <shared_mutex>  // for shared_lock
#include <sstream>       // for stringstream
#include <string_view>   // for string_view

#include <cairo.h>                  // for cairo_surface_t
#include <gdk-pixbuf/gdk-pixbuf.h>  // for gdk_pixbuf_save
#include <glib.h>                   // for g_free, g_strdup_printf

#include "control/pagetype/PageTypeHandler.h"  // for PageTypeHandler
#include "control/xml/XmlImageNode.h"          // for XmlImageNode
#include "control/xml/XmlNode.h"               // for XmlNode
#include "control/xml/XmlPointNode.h"          // for XmlPointNode
#include "control/xml/XmlTexNode.h"            // for XmlTexNode
#include "control/xml/XmlTextNode.h"           // for XmlTextNode
#include "control/xojfile/XmlAttrs.h"          // for xml_attrs
#include "control/xojfile/XmlTags.h"           // for xml_tags
#include "control/xojfile/XmlValues.h"         // for xml_values
#include "model/AudioContent.h"                // for AudioContent
#include "model/BackgroundImage.h"             // for BackgroundImage
#include "model/Document.h"                    // for Document
#include "model/Element.h"                     // for Element, ELEMENT_IMAGE
#include "model/Font.h"                        // for XojFont
#include "model/Image.h"                       // for Image
#include "model/Layer.h"                       // for Layer
#include "model/LineStyle.h"                   // for LineStyle
#include "model/Link.h"                        // for Link
#include "model/PageType.h"                    // for PageType
#include "model/Point.h"                       // for Point
#include "model/Stroke.h"                      // for Stroke, StrokeCapStyle
#include "model/StrokeStyle.h"                 // for StrokeStyle
#include "model/TexImage.h"                    // for TexImage
#include "model/Text.h"                        // for Text
#include "model/XojPage.h"                     // for XojPage
#include "pdf/base/XojPdfDocument.h"           // for XojPdfDocument
#include "util/OutputStream.h"                 // for GzOutputStream, Output...
#include "util/PathUtil.h"                     // for clearExtensions, normalizeAssetPath
#include "util/PlaceholderString.h"            // for PlaceholderString
#include "util/Util.h"                         // for npos
#include "util/i18n.h"                         // for FS, _F

#include "config.h"  // for FILE_FORMAT_VERSION
#include "filesystem.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#ifdef ABSOLUTE
#undef ABSOLUTE
#endif
#else
#include <unistd.h>
#endif

namespace {
std::string toUtf8Str(const fs::path& p) {
    const auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

fs::path pathFromUtf8(const std::string& s) {
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

bool isSafeSingleFilename(const fs::path& fn) {
    return !fn.empty() && !fn.is_absolute() && !fn.has_parent_path() && fn != "." && fn != "..";
}

enum class PathProbe { Exists, NotFound, Error };

PathProbe probePath(const fs::path& p, std::string& outErr) {
    std::error_code ec;
    const fs::file_status st = fs::symlink_status(p, ec);
    if (st.type() == fs::file_type::not_found) {
        return PathProbe::NotFound;
    }
    if (ec) {
        outErr = ec.message();
        return PathProbe::Error;
    }
    if (fs::exists(st)) {
        return PathProbe::Exists;
    }
    outErr = "Unknown file status";
    return PathProbe::Error;
}

bool isAllDigits(std::string_view sv) {
    if (sv.empty()) return false;
    for (char c: sv) {
        if (c < '0' || c > '9') return false;
    }
    return true;
}

bool isPositiveDigits(std::string_view sv) {
    if (sv.empty() || sv[0] < '1' || sv[0] > '9') return false;
    return isAllDigits(sv);
}

bool isValidTmpTag(std::string_view tag) {
    constexpr std::string_view prefix = ".xopptmp.";
    if (!tag.starts_with(prefix)) return false;
    const std::string_view rest = tag.substr(prefix.size());
    const size_t dot = rest.find('.');
    if (dot == std::string_view::npos) return false;
    if (rest.find('.', dot + 1) != std::string_view::npos) return false;
    return isAllDigits(rest.substr(0, dot)) && isAllDigits(rest.substr(dot + 1));
}

int parseAttachedBgPngIndex(std::string_view fn, std::string_view archiveFilename) {
    if (archiveFilename.empty()) {
        return -1;
    }
    const std::string pngPrefix = std::string(archiveFilename) + ".bg_";
    constexpr std::string_view pngSuffix = ".png";
    if (fn.size() <= pngPrefix.size() + pngSuffix.size() || !fn.starts_with(pngPrefix) || !fn.ends_with(pngSuffix)) {
        return -1;
    }
    const std::string_view numPart(fn.data() + pngPrefix.size(), fn.size() - pngPrefix.size() - pngSuffix.size());
    if (!isPositiveDigits(numPart)) {
        return -1;
    }
    int64_t val = 0;
    for (char c: numPart) {
        val = val * 10 + (c - '0');
        if (val > std::numeric_limits<int>::max()) {
            return -1;
        }
    }
    return static_cast<int>(val);
}

bool isAllowedFinalName(const std::string& fn, const std::string& targetName) {
    if (targetName.empty() || !isSafeSingleFilename(pathFromUtf8(fn))) {
        return false;
    }
    if (fn == targetName) {
        return true;
    }
    if (fn == targetName + ".bg.pdf") {
        return true;
    }
    return parseAttachedBgPngIndex(fn, targetName) > 0;
}

bool isAllowedBackupPair(const std::string& finalFn, const std::string& bakFn, const std::string& targetName) {
    if (!isAllowedFinalName(finalFn, targetName) || !isSafeSingleFilename(pathFromUtf8(bakFn))) {
        return false;
    }
    constexpr std::string_view bakSuffix = ".bak";
    if (bakFn.size() <= finalFn.size() + bakSuffix.size() || !bakFn.starts_with(finalFn) ||
        !bakFn.ends_with(bakSuffix)) {
        return false;
    }
    const std::string_view mid(bakFn.data() + finalFn.size(), bakFn.size() - finalFn.size() - bakSuffix.size());
    return isValidTmpTag(mid);
}

bool isAllowedCleanupTempName(const std::string& fn, const std::string& targetName) {
    if (targetName.empty() || !isSafeSingleFilename(pathFromUtf8(fn))) {
        return false;
    }
    constexpr std::string_view restoreSuffix = ".restoretmp";
    std::string_view baseView(fn);
    if (baseView.ends_with(restoreSuffix)) {
        baseView.remove_suffix(restoreSuffix.size());
        const size_t pos = baseView.find(".xopptmp.", targetName.size());
        if (pos == std::string_view::npos) return false;
        const std::string finalPart(baseView.substr(0, pos));
        const std::string bakPart(baseView);
        return isAllowedBackupPair(finalPart, bakPart, targetName);
    }
    const size_t pos = baseView.find(".xopptmp.", targetName.size());
    if (pos == std::string_view::npos) return false;
    const std::string finalPart(baseView.substr(0, pos));
    return isAllowedFinalName(finalPart, targetName) && isValidTmpTag(baseView.substr(pos));
}

bool atomicReplaceFile(const fs::path& src, const fs::path& dst, std::string& outErr) {
#ifdef _WIN32
    if (MoveFileExW(src.wstring().c_str(), dst.wstring().c_str(),
                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        return true;
    }
    outErr = "Win32 MoveFileExW failed with error " + std::to_string(GetLastError());
    return false;
#else
    try {
        if (Util::safeRenameFile(src, dst)) {
            return true;
        }
        outErr = "Failed to replace target file with temporary save file.";
        return false;
    } catch (const fs::filesystem_error& fe) {
        outErr = fe.what();
        return false;
    }
#endif
}

bool createNonDestructiveBackup(const fs::path& src, const fs::path& bak, std::string& outErr) {
    std::error_code rmEc;
    fs::remove(bak, rmEc);
#ifdef _WIN32
    if (CreateHardLinkW(bak.wstring().c_str(), src.wstring().c_str(), nullptr)) {
        return true;
    }
    if (CopyFileW(src.wstring().c_str(), bak.wstring().c_str(), FALSE)) {
        return true;
    }
    outErr = "Failed to create backup copy (Win32 error " + std::to_string(GetLastError()) + ")";
    return false;
#else
    std::error_code linkEc;
    fs::create_hard_link(src, bak, linkEc);
    if (!linkEc) {
        return true;
    }
    std::error_code copyEc;
    fs::copy_file(src, bak, fs::copy_options::overwrite_existing, copyEc);
    if (!copyEc) {
        return true;
    }
    outErr = copyEc.message();
    return false;
#endif
}

bool writeBytesToFileAtomic(const fs::path& targetPath, const std::string& bytes, std::string& outErr) {
    fs::path tmpPath = targetPath;
    tmpPath += "~";
    try {
        std::ofstream ofs(tmpPath, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            outErr = "Failed to open temporary file for writing.";
            return false;
        }
        if (!bytes.empty()) {
            ofs.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        }
        if (ofs.fail()) {
            ofs.close();
            std::error_code ec;
            fs::remove(tmpPath, ec);
            outErr = "Failed while writing temporary file.";
            return false;
        }
        ofs.close();
        if (ofs.fail()) {
            std::error_code ec;
            fs::remove(tmpPath, ec);
            outErr = "Failed while closing temporary file.";
            return false;
        }
#ifdef _WIN32
        if (!MoveFileExW(tmpPath.wstring().c_str(), targetPath.wstring().c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            const DWORD errCode = GetLastError();
            std::error_code ec;
            fs::remove(tmpPath, ec);
            outErr = "MoveFileExW failed with error " + std::to_string(errCode);
            return false;
        }
#else
        if (!Util::safeRenameFile(tmpPath, targetPath)) {
            std::error_code ec;
            fs::remove(tmpPath, ec);
            outErr = "Failed to rename temporary file into place.";
            return false;
        }
#endif
        return true;
    } catch (const std::exception& e) {
        std::error_code ec;
        fs::remove(tmpPath, ec);
        outErr = e.what();
        return false;
    }
}
}  // namespace


static constexpr auto& TAG_NAMES = xoj::xml_tags::NAMES;
using TagType = xoj::xml_tags::Type;

SaveHandler::SaveHandler() {
    this->firstPdfPageVisited = false;
    this->attachBgId = 1;
}

void SaveHandler::prepareSave(const Document* doc, const fs::path& target) {
    if (this->root) {
        // cleanup old data
        backgroundImages.clear();
    }

    this->firstPdfPageVisited = false;
    this->attachBgId = 1;
    this->bgCloneIds.clear();
    this->autoPdfPageNrOverrides.clear();
    this->forceAttachFullBasePdf = false;
    this->usedAttachedPdfInXml = false;
    this->needWriteAttachedPdf = false;
    this->pendingAttachedPdfBytes.clear();

    if (!this->ignoreDocDiskPdfPageMap && this->pdfPageNrOverrides == nullptr && !doc->isAttachPdf()) {
        const auto& diskMap = doc->getOrigToDiskPdfPageMap();
        if (!diskMap.empty()) {
            bool allPresentOnDisk = true;
            std::vector<size_t> mapped(doc->getPageCount(), npos);
            for (size_t i = 0; i < doc->getPageCount(); i++) {
                PageRef p = doc->getPage(i);
                if (p->getBackgroundType().isPdfPage()) {
                    const size_t origNr = p->getPdfPageNr();
                    if (origNr != npos && origNr < diskMap.size() && diskMap[origNr] != npos) {
                        mapped[i] = diskMap[origNr];
                    } else {
                        allPresentOnDisk = false;
                        break;
                    }
                }
            }
            if (allPresentOnDisk) {
                this->autoPdfPageNrOverrides = std::move(mapped);
            } else {
                this->forceAttachFullBasePdf = true;
                this->pendingAttachedPdfBytes = doc->getCleanBasePdfData();
            }
        }
    }

    root.reset(new XmlNode(TAG_NAMES[TagType::XOURNAL]));

    writeHeader();

    auto preview = doc->getPreview();
    if (preview) {
        auto* image = new XmlImageNode(TAG_NAMES[TagType::PREVIEW]);
        image->setImage(preview.get());
        this->root->addChild(image);
    }

    this->visitedPageCount = 0;
    for (size_t i = 0; i < doc->getPageCount(); i++) {
        PageRef p = doc->getPage(i);
        visitPage(root.get(), p, doc, static_cast<int>(i), target);
        ++this->visitedPageCount;
    }
}

void SaveHandler::setAutosaveMetadata(const fs::path& sourcePath, size_t sourcePageCount, int64_t sourceMtimeSec) {
    this->hasAutosaveMeta = true;
    this->autosaveSourcePath = sourcePath;
    this->autosaveSourcePages = sourcePageCount;
    this->autosaveSourceMtime = sourceMtimeSec;
}

void SaveHandler::setPdfPageNrOverrides(const std::vector<size_t>* overrides) {
    this->pdfPageNrOverrides = overrides;
}

void SaveHandler::setDeferAttachments(bool defer) { this->deferAttachments = defer; }

void SaveHandler::setAllowSkipExistingAttachedPdf(bool allowSkip) { this->allowSkipExistingAttachedPdf = allowSkip; }

void SaveHandler::setIgnoreDocDiskPdfPageMap(bool ignore) { this->ignoreDocDiskPdfPageMap = ignore; }

void SaveHandler::setCallerHoldsDocReadLock(bool held) { this->callerHoldsDocReadLock = held; }

size_t SaveHandler::getVisitedPageCount() const { return this->visitedPageCount; }

bool SaveHandler::isUsingAttachedPdf() const { return this->usedAttachedPdfInXml; }

bool SaveHandler::stageAttachments(Document* doc, const fs::path& target, const std::string& tmpSuffix,
                                   std::vector<StagedAttachment>& outStaged) {
    outStaged.clear();

    if (this->needWriteAttachedPdf) {
        const fs::path finalPdf = (fs::path{target} += ".") += "bg.pdf";
        std::error_code exEc;
        const bool skipExisting = this->allowSkipExistingAttachedPdf && fs::exists(finalPdf, exEc) && !exEc;
        if (!skipExisting) {
            const fs::path stagedPdf = fs::path{finalPdf} += tmpSuffix;
            if (!this->pendingAttachedPdfBytes.empty()) {
                try {
                    std::ofstream ofs(stagedPdf, std::ios::binary | std::ios::trunc);
                    if (!ofs.is_open()) {
                        this->errorMessage = FS(_F("Could not write background \"{1}\", {2}") % finalPdf.u8string() %
                                                std::string("failed to open temp file"));
                        return false;
                    }
                    ofs.write(this->pendingAttachedPdfBytes.data(),
                              static_cast<std::streamsize>(this->pendingAttachedPdfBytes.size()));
                    ofs.close();
                    if (ofs.fail()) {
                        std::error_code rmEc;
                        fs::remove(stagedPdf, rmEc);
                        this->errorMessage = FS(_F("Could not write background \"{1}\", {2}") % finalPdf.u8string() %
                                                std::string("write failed"));
                        return false;
                    }
                } catch (const std::exception& e) {
                    std::error_code rmEc;
                    fs::remove(stagedPdf, rmEc);
                    this->errorMessage = FS(_F("Could not write background \"{1}\", {2}") % finalPdf.u8string() %
                                            std::string(e.what()));
                    return false;
                }
            } else {
                GError* error = nullptr;
                if (this->callerHoldsDocReadLock) {
                    doc->getPdfDocument().save(stagedPdf, &error);
                } else {
                    std::shared_lock<Document> docLock(*doc);
                    doc->getPdfDocument().save(stagedPdf, &error);
                }
                if (error) {
                    std::error_code rmEc;
                    fs::remove(stagedPdf, rmEc);
                    if (!this->errorMessage.empty()) {
                        this->errorMessage += "\n";
                    }
                    this->errorMessage +=
                            FS(_F("Could not write background \"{1}\", {2}") % finalPdf.u8string() % error->message);
                    g_error_free(error);
                    return false;
                }
            }
            outStaged.push_back(StagedAttachment{finalPdf, stagedPdf, {}, false, false, false});
        }
    }

    for (const auto& info: this->backgroundImages) {
        if (info.newPath) {
            const fs::path finalImg = (fs::path{target} += ".") += info.newPath.value();
            const fs::path stagedImg = fs::path{finalImg} += tmpSuffix;
            GError* gerr = nullptr;
            if (!gdk_pixbuf_save(const_cast<GdkPixbuf*>(info.image.getPixbuf()), Util::toGFilename(stagedImg).c_str(),
                                 "png", &gerr, nullptr)) {
                std::error_code rmEc;
                fs::remove(stagedImg, rmEc);
                std::string reason = gerr && gerr->message ? gerr->message : "gdk_pixbuf_save failed";
                if (gerr) {
                    g_error_free(gerr);
                }
                if (!this->errorMessage.empty()) {
                    this->errorMessage += "\n";
                }
                this->errorMessage += FS(_F("Could not write background \"{1}\", {2}") % finalImg.u8string() % reason);
                return false;
            }
            outStaged.push_back(StagedAttachment{finalImg, stagedImg, {}, false, false, false});
        }
    }

    return true;
}

bool SaveHandler::recoverPendingTransaction(const fs::path& target, std::string* outError) {
    if (target.empty()) {
        return true;
    }
    const fs::path journalPath = fs::path{target} += ".xopptx";
    std::string jProbeErr;
    const PathProbe jProbe = probePath(journalPath, jProbeErr);
    if (jProbe == PathProbe::NotFound) {
        return true;
    }
    if (jProbe == PathProbe::Error) {
        if (outError) {
            *outError = "Failed to query save transaction journal \"" + journalPath.string() + "\": " + jProbeErr;
        }
        return false;
    }

    std::string content;
    try {
        std::ifstream ifs(journalPath, std::ios::binary);
        if (!ifs.is_open()) {
            if (outError) {
                *outError = "Corrupted or unreadable save transaction journal: " + journalPath.string();
            }
            return false;
        }
        std::ostringstream oss;
        oss << ifs.rdbuf();
        if (ifs.bad()) {
            if (outError) {
                *outError = "Failed while reading save transaction journal: " + journalPath.string();
            }
            return false;
        }
        content = oss.str();
    } catch (const std::exception& e) {
        if (outError) {
            *outError = std::string("Failed to read save transaction journal: ") + e.what();
        }
        return false;
    }

    // Phase A: Parse and strictly validate the ENTIRE journal in memory before performing any filesystem mutation.
    const std::string targetName = toUtf8Str(target.filename());
    std::vector<std::string> cleanupList;
    std::vector<std::string> removeList;
    std::vector<std::pair<std::string, std::string>> restoreList;
    std::set<std::string> seenFinals;

    std::istringstream iss(content);
    std::string header;
    if (!std::getline(iss, header)) {
        if (outError) {
            *outError = "Corrupted or empty save transaction journal: " + journalPath.string();
        }
        return false;
    }
    if (!header.empty() && header.back() == '\r') {
        header.pop_back();
    }
    if (header != "XOPPTX1") {
        if (outError) {
            *outError = "Unrecognized save transaction journal format: " + journalPath.string();
        }
        return false;
    }

    bool sawEndMarker = false;
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty()) {
            continue;
        }
        if (sawEndMarker) {
            if (outError) {
                *outError = "Unexpected trailing data after END_XOPPTX1 in journal: " + journalPath.string();
            }
            return false;
        }
        if (line == "END_XOPPTX1") {
            sawEndMarker = true;
            continue;
        }
        const size_t t1 = line.find('\t');
        if (t1 == std::string::npos) {
            if (outError) {
                *outError = "Malformed journal entry in " + journalPath.string();
            }
            return false;
        }
        const std::string op = line.substr(0, t1);
        if (op == "CLEANUP") {
            const std::string fn = line.substr(t1 + 1);
            if (!isAllowedCleanupTempName(fn, targetName)) {
                if (outError) {
                    *outError = "Rejected out-of-scope CLEANUP entry in journal: " + journalPath.string();
                }
                return false;
            }
            cleanupList.push_back(fn);
        } else if (op == "REMOVE") {
            const std::string fn = line.substr(t1 + 1);
            if (!isAllowedFinalName(fn, targetName) || !seenFinals.insert(fn).second) {
                if (outError) {
                    *outError = "Rejected invalid or duplicate REMOVE entry in journal: " + journalPath.string();
                }
                return false;
            }
            removeList.push_back(fn);
        } else if (op == "RESTORE") {
            const size_t t2 = line.find('\t', t1 + 1);
            if (t2 == std::string::npos) {
                if (outError) {
                    *outError = "Malformed RESTORE entry in journal: " + journalPath.string();
                }
                return false;
            }
            const std::string finalFn = line.substr(t1 + 1, t2 - t1 - 1);
            const std::string bakFn = line.substr(t2 + 1);
            if (!isAllowedBackupPair(finalFn, bakFn, targetName) || !seenFinals.insert(finalFn).second) {
                if (outError) {
                    *outError = "Rejected invalid or conflicting RESTORE entry in journal: " + journalPath.string();
                }
                return false;
            }
            restoreList.emplace_back(finalFn, bakFn);
        } else {
            if (outError) {
                *outError = "Unknown journal op \"" + op + "\" in " + journalPath.string();
            }
            return false;
        }
    }

    if (!sawEndMarker || (removeList.empty() && restoreList.empty())) {
        if (outError) {
            *outError = "Truncated or incomplete save transaction journal: " + journalPath.string();
        }
        return false;
    }

    // Phase B: Pre-verify EVERY backup exists and is accessible before touching any file.
    // Never treat a missing/inaccessible backup as "already restored".
    const fs::path dir = target.parent_path();
    for (const auto& [finalFn, bakFn]: restoreList) {
        (void)finalFn;
        const fs::path bakP = dir / pathFromUtf8(bakFn);
        std::string bErr;
        if (probePath(bakP, bErr) != PathProbe::Exists) {
            if (outError) {
                *outError = "Cannot complete save rollback because backup file is missing or inaccessible: " +
                            bakP.string() + (bErr.empty() ? "" : " (" + bErr + ")");
            }
            return false;
        }
    }

    // Phase C: Non-destructive idempotent replay (keep all .bak files until journal removal is confirmed).
    bool allSucceeded = true;
    std::vector<std::string> preservedBackups;

    for (const auto& fn: cleanupList) {
        const fs::path p = dir / pathFromUtf8(fn);
        std::string pErr;
        const PathProbe pr = probePath(p, pErr);
        if (pr == PathProbe::Error) {
            allSucceeded = false;
            preservedBackups.push_back("query failed for temp " + p.string() + " (" + pErr + ")");
        } else if (pr == PathProbe::Exists) {
            std::error_code rmEc;
            fs::remove(p, rmEc);
            std::string afterErr;
            if (probePath(p, afterErr) != PathProbe::NotFound) {
                allSucceeded = false;
                preservedBackups.push_back("failed to remove temp " + p.string());
            }
        }
    }

    for (const auto& fn: removeList) {
        const fs::path p = dir / pathFromUtf8(fn);
        std::string pErr;
        const PathProbe pr = probePath(p, pErr);
        if (pr == PathProbe::Error) {
            allSucceeded = false;
            preservedBackups.push_back("query failed for partial file " + p.string() + " (" + pErr + ")");
        } else if (pr == PathProbe::Exists) {
            std::error_code rmEc;
            fs::remove(p, rmEc);
            std::string afterErr;
            if (probePath(p, afterErr) != PathProbe::NotFound) {
                allSucceeded = false;
                preservedBackups.push_back("failed to remove partial file " + p.string());
            }
        }
    }

    for (const auto& [finalFn, bakFn]: restoreList) {
        const fs::path finalP = dir / pathFromUtf8(finalFn);
        const fs::path bakP = dir / pathFromUtf8(bakFn);
        const fs::path restoreTmp = fs::path{bakP} += ".restoretmp";
        std::string cpErr;
        if (!createNonDestructiveBackup(bakP, restoreTmp, cpErr)) {
            allSucceeded = false;
            preservedBackups.push_back(bakP.string() + " -> " + finalP.string() + " (stage failed: " + cpErr + ")");
            continue;
        }
        std::string repErr;
        if (!atomicReplaceFile(restoreTmp, finalP, repErr)) {
            std::error_code rmEc;
            fs::remove(restoreTmp, rmEc);
            allSucceeded = false;
            preservedBackups.push_back(bakP.string() + " -> " + finalP.string() + " (" + repErr + ")");
        }
    }

    if (!allSucceeded) {
        if (outError) {
            std::string joined;
            for (size_t i = 0; i < preservedBackups.size(); ++i) {
                if (i > 0) joined += "; ";
                joined += preservedBackups[i];
            }
            *outError = joined;
        }
        return false;
    }

    // Commit point: delete journal and confirm NotFound BEFORE deleting any backup files.
    std::error_code rmJournalEc;
    fs::remove(journalPath, rmJournalEc);
    std::string jAfterErr;
    if (rmJournalEc || probePath(journalPath, jAfterErr) != PathProbe::NotFound) {
        if (outError) {
            *outError = "Failed to remove completed journal \"" + journalPath.string() + "\": " +
                        (rmJournalEc ? rmJournalEc.message() : jAfterErr);
        }
        return false;
    }

    for (const auto& [finalFn, bakFn]: restoreList) {
        (void)finalFn;
        std::error_code rmEc;
        fs::remove(dir / pathFromUtf8(bakFn), rmEc);
    }
    return true;
}

bool SaveHandler::commitAtomicSaveTransaction(Document* doc, const fs::path& target, ProgressListener* listener,
                                              std::string& outError) {
    std::string pendingErr;
    if (!SaveHandler::recoverPendingTransaction(target, &pendingErr)) {
        outError = "Cannot overwrite target while a previous interrupted save backup requires recovery: " + pendingErr;
        return false;
    }

    static std::atomic<uint64_t> tmpSeq{0};
#ifdef _WIN32
    const unsigned long pid = static_cast<unsigned long>(GetCurrentProcessId());
#else
    const unsigned long pid = static_cast<unsigned long>(::getpid());
#endif
    const std::string tmpSuffix =
            ".xopptmp." + std::to_string(pid) + "." + std::to_string(tmpSeq.fetch_add(1, std::memory_order_relaxed));
    const fs::path tmpTarget = fs::path{target} += tmpSuffix;
    const fs::path journalPath = fs::path{target} += ".xopptx";

    std::vector<StagedAttachment> stagedAttachments;
    struct BackupEntry {
        fs::path finalPath;
        fs::path backupPath;
        bool isObsoleteOnly = false;
        bool backupCreated = false;
    };
    std::vector<BackupEntry> obsoleteAttachments;

    auto cleanupStagedFiles = [&]() {
        std::error_code rmEc;
        fs::remove(tmpTarget, rmEc);
        for (const auto& att: stagedAttachments) {
            if (!att.committed) {
                fs::remove(att.stagedTempPath, rmEc);
            }
        }
    };

    // Phase 1: Stage main XML file and all attachments into same-directory temp files.
    // Existing live files remain untouched at their final paths throughout staging.
    std::string writeErr;
    {
        GzOutputStream gzOut(tmpTarget);
        if (!gzOut.getLastError().empty()) {
            writeErr = gzOut.getLastError();
        } else {
            this->saveTo(&gzOut, target, listener);
            gzOut.close();
            if (!gzOut.getLastError().empty()) {
                writeErr = gzOut.getLastError();
            } else if (!this->getErrorMessage().empty()) {
                writeErr = this->getErrorMessage();
            }
        }
    }
    if (writeErr.empty() && !this->stageAttachments(doc, target, tmpSuffix, stagedAttachments)) {
        writeErr = this->getErrorMessage().empty() ? "Failed to stage document background attachments."
                                                   : this->getErrorMessage();
    }
    if (!writeErr.empty()) {
        cleanupStagedFiles();
        outError = writeErr;
        return false;
    }

    // Collect obsolete attachments to delete ONLY after the new snapshot is atomically committed.
    std::string obsProbeErr;
    if (!this->isUsingAttachedPdf()) {
        const fs::path oldBgPdf = (fs::path{target} += ".") += "bg.pdf";
        const PathProbe p = probePath(oldBgPdf, obsProbeErr);
        if (p == PathProbe::Error) {
            cleanupStagedFiles();
            outError = "Failed to query existing attachment \"" + oldBgPdf.string() + "\": " + obsProbeErr;
            return false;
        }
        if (p == PathProbe::Exists) {
            obsoleteAttachments.push_back(BackupEntry{oldBgPdf, fs::path{oldBgPdf} += (tmpSuffix + ".bak"), true, false});
        }
    }
    std::vector<std::pair<int, fs::path>> stalePngs;
    const std::string targetName = toUtf8Str(target.filename());
    const fs::path rawParentDir = target.parent_path();
    const fs::path parentDir = rawParentDir.empty() ? fs::path(".") : rawParentDir;
    {
        std::error_code dirEc;
        for (const auto& entry: fs::directory_iterator(parentDir, dirEc)) {
            if (dirEc) {
                cleanupStagedFiles();
                outError = "Failed to scan directory for obsolete attachments in \"" + parentDir.string() +
                           "\": " + dirEc.message();
                return false;
            }
            const std::string fn = toUtf8Str(entry.path().filename());
            const int bgIdx = parseAttachedBgPngIndex(fn, targetName);
            if (bgIdx >= this->attachBgId) {
                stalePngs.emplace_back(bgIdx, entry.path());
            }
        }
        if (dirEc) {
            cleanupStagedFiles();
            outError = "Failed while iterating directory for obsolete attachments in \"" + parentDir.string() +
                       "\": " + dirEc.message();
            return false;
        }
    }
    std::sort(stalePngs.begin(), stalePngs.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    for (const auto& [bgIdx, oldPng]: stalePngs) {
        (void)bgIdx;
        const PathProbe p = probePath(oldPng, obsProbeErr);
        if (p == PathProbe::Error) {
            cleanupStagedFiles();
            outError = "Failed to query existing attachment \"" + oldPng.string() + "\": " + obsProbeErr;
            return false;
        }
        if (p == PathProbe::Exists) {
            obsoleteAttachments.push_back(BackupEntry{oldPng, fs::path{oldPng} += (tmpSuffix + ".bak"), true, false});
        }
    }

    // Phase 2: Create non-destructive in-place backups (hard link with copy fallback).
    // Use three-state probePath so I/O errors abort BEFORE writing journal (never emit REMOVE on query error).
    std::string mainProbeErr;
    const PathProbe mainProbe = probePath(target, mainProbeErr);
    if (mainProbe == PathProbe::Error) {
        cleanupStagedFiles();
        outError = "Failed to query target file \"" + target.string() + "\": " + mainProbeErr;
        return false;
    }
    const bool mainHadExisting = (mainProbe == PathProbe::Exists);
    const fs::path mainBackupPath = fs::path{target} += (tmpSuffix + ".bak");
    bool mainBackupCreated = false;

    auto removeAllBackups = [&]() {
        std::error_code rmEc;
        for (const auto& att: stagedAttachments) {
            if (att.backupMoved) {
                fs::remove(att.backupPath, rmEc);
            }
        }
        for (const auto& obs: obsoleteAttachments) {
            if (obs.backupCreated) {
                fs::remove(obs.backupPath, rmEc);
            }
        }
        if (mainBackupCreated) {
            fs::remove(mainBackupPath, rmEc);
        }
    };

    std::string backupErr;
    for (auto& att: stagedAttachments) {
        std::string attProbeErr;
        const PathProbe attProbe = probePath(att.finalPath, attProbeErr);
        if (attProbe == PathProbe::Error) {
            backupErr = "failed to query attachment \"" + att.finalPath.string() + "\": " + attProbeErr;
            break;
        }
        if (attProbe == PathProbe::Exists) {
            att.hadExisting = true;
            att.backupPath = fs::path{att.finalPath} += (tmpSuffix + ".bak");
            if (!createNonDestructiveBackup(att.finalPath, att.backupPath, backupErr)) {
                break;
            }
            att.backupMoved = true;
        }
    }
    if (backupErr.empty()) {
        for (auto& obs: obsoleteAttachments) {
            if (!createNonDestructiveBackup(obs.finalPath, obs.backupPath, backupErr)) {
                break;
            }
            obs.backupCreated = true;
        }
    }
    if (backupErr.empty() && mainHadExisting) {
        if (!createNonDestructiveBackup(target, mainBackupPath, backupErr)) {
            backupErr = "failed to backup target: " + backupErr;
        } else {
            mainBackupCreated = true;
        }
    }
    if (!backupErr.empty()) {
        cleanupStagedFiles();
        removeAllBackups();
        outError = backupErr;
        return false;
    }

    // Phase 2.5: Atomically write rollback journal BEFORE modifying any live file.
    std::string journalContent = "XOPPTX1\n";
    journalContent += "CLEANUP\t" + toUtf8Str(tmpTarget.filename()) + "\n";
    for (const auto& att: stagedAttachments) {
        journalContent += "CLEANUP\t" + toUtf8Str(att.stagedTempPath.filename()) + "\n";
    }
    for (const auto& att: stagedAttachments) {
        if (att.hadExisting && att.backupMoved) {
            journalContent += "RESTORE\t" + toUtf8Str(att.finalPath.filename()) + "\t" +
                              toUtf8Str(att.backupPath.filename()) + "\n";
        } else {
            journalContent += "REMOVE\t" + toUtf8Str(att.finalPath.filename()) + "\n";
        }
    }
    for (const auto& obs: obsoleteAttachments) {
        if (obs.backupCreated) {
            journalContent += "RESTORE\t" + toUtf8Str(obs.finalPath.filename()) + "\t" +
                              toUtf8Str(obs.backupPath.filename()) + "\n";
        }
    }
    if (mainHadExisting && mainBackupCreated) {
        journalContent += "RESTORE\t" + toUtf8Str(target.filename()) + "\t" +
                          toUtf8Str(mainBackupPath.filename()) + "\n";
    } else {
        journalContent += "REMOVE\t" + toUtf8Str(target.filename()) + "\n";
    }
    journalContent += "END_XOPPTX1\n";

    std::string journalErr;
    if (!writeBytesToFileAtomic(journalPath, journalContent, journalErr)) {
        cleanupStagedFiles();
        removeAllBackups();
        outError = "Failed to write save transaction journal: " + journalErr;
        return false;
    }

    // Phase 3: Commit replacements atomically in place; on any failure replay the journal without deleting failed backups.
    std::string replaceErr;
    bool replacedOk = true;
    for (auto& att: stagedAttachments) {
        if (!atomicReplaceFile(att.stagedTempPath, att.finalPath, replaceErr)) {
            replacedOk = false;
            break;
        }
        att.committed = true;
    }
    if (replacedOk) {
        replacedOk = atomicReplaceFile(tmpTarget, target, replaceErr);
    }
    if (!replacedOk) {
        std::string rbErr;
        const bool rbOk = SaveHandler::recoverPendingTransaction(target, &rbErr);
        if (!rbOk) {
            outError = replaceErr + " (rollback incomplete; backup preserved: " + rbErr + ")";
        } else {
            outError = replaceErr;
        }
        return false;
    }

    // Phase 4: Single-point commit — journal removal MUST succeed and be verified NotFound before returning true.
    std::error_code rmJournalEc;
    fs::remove(journalPath, rmJournalEc);
    std::string jAfterErr;
    if (rmJournalEc || probePath(journalPath, jAfterErr) != PathProbe::NotFound) {
        outError = "Failed to finalize save commit point (could not remove transaction journal \"" +
                   journalPath.string() + "\"): " + (rmJournalEc ? rmJournalEc.message() : jAfterErr);
        return false;
    }
    for (const auto& obs: obsoleteAttachments) {
        std::error_code rmEc;
        fs::remove(obs.finalPath, rmEc);
    }
    removeAllBackups();
    return true;
}

void SaveHandler::writeHeader() {
    this->root->setAttrib(xoj::xml_attrs::CREATOR_STR, PROJECT_STRING);
    this->root->setAttrib(xoj::xml_attrs::FILEVERSION_STR, FILE_FORMAT_VERSION);
    if (this->hasAutosaveMeta) {
        if (!this->autosaveSourcePath.empty()) {
            this->root->setAttrib(xoj::xml_attrs::AUTOSAVE_SOURCE_STR, this->autosaveSourcePath.generic_u8string());
        }
        this->root->setAttrib(xoj::xml_attrs::AUTOSAVE_PAGES_STR, this->autosaveSourcePages);
        this->root->setAttrib(xoj::xml_attrs::AUTOSAVE_MTIME_STR, std::to_string(this->autosaveSourceMtime));
    }
    this->root->addChild(new XmlTextNode(TAG_NAMES[TagType::TITLE],
                                         std::string{"Xournal++ document - see "} + PROJECT_HOMEPAGE_URL));
}

auto SaveHandler::getColorStr(Color c, unsigned char alpha) -> std::string {
    char str[10];
    sprintf(str, "#%08" PRIx32, uint32_t(c) << 8U | alpha);
    std::string color(str);
    return color;
}

void SaveHandler::writeAudio(XmlNode* node, const AudioContent& audio) {
    if (!audio.getAudioFilename().empty()) {
        /** set stroke timestamp value to the XmlPointNode */
        node->setAttrib(xoj::xml_attrs::TIMESTAMP_STR, audio.getTimestamp());
        auto audioFilename = audio.getAudioFilename().generic_u8string();
        node->setAttrib(xoj::xml_attrs::AUDIO_FILENAME_STR, audioFilename);
    }
}

void SaveHandler::visitStroke(XmlPointNode* stroke, const Stroke* s) {
    StrokeTool t = s->getToolType();

    unsigned char alpha = 0xff;

    if (t >= StrokeTool::NAMES.size()) {
        g_warning("Unknown StrokeTool::Value: %d", static_cast<unsigned int>(t));
        t = StrokeTool::PEN;
    }

    stroke->setAttrib(xoj::xml_attrs::TOOL_STR, StrokeTool::NAMES[t]);

    if (t == StrokeTool::PEN) {
        writeAudio(stroke, *s);
    } else if (t == StrokeTool::HIGHLIGHTER) {
        const uint8_t ca = s->getColor().alpha;
        alpha = (ca > 0 && ca < 0xff) ? ca : 0x66;
    }

    stroke->setAttrib(xoj::xml_attrs::COLOR_STR, getColorStr(s->getColor(), alpha).c_str());

    const auto& pts = s->getPointVector();

    stroke->setPoints(pts);

    if (s->hasPressure()) {
        std::vector<double> values;
        values.reserve(pts.size() + 1);
        values.emplace_back(s->getWidth());
        std::transform(pts.begin(), pts.end() - 1, std::back_inserter(values), [](const Point& p) { return p.z; });
        stroke->setAttrib(xoj::xml_attrs::WIDTH_STR, std::move(values));
    } else {
        stroke->setAttrib(xoj::xml_attrs::WIDTH_STR, s->getWidth());
    }

    visitStrokeExtended(stroke, s);
}

/**
 * Export the fill attributes
 */
void SaveHandler::visitStrokeExtended(XmlPointNode* stroke, const Stroke* s) {
    if (s->getFill() != -1) {
        stroke->setAttrib(xoj::xml_attrs::FILL_STR, s->getFill());
    }

    StrokeCapStyle capStyle = s->getStrokeCapStyle();

    if (capStyle >= StrokeCapStyle::NAMES.size()) {
        g_warning("Unknown stroke cap type: %d", static_cast<int>(capStyle));
        capStyle = StrokeCapStyle::ROUND;
    }

    stroke->setAttrib(xoj::xml_attrs::CAPSTYLE_STR, StrokeCapStyle::NAMES[capStyle]);

    if (s->getLineStyle().hasDashes()) {
        stroke->setAttrib(xoj::xml_attrs::STYLE_STR, StrokeStyle::formatStyle(s->getLineStyle()));
    }
}

static inline std::vector<double> makeMatrixVector(const RectangularElement& e) {
    const auto& m = e.getTransformation();
    return std::vector<double>{m.xx, m.yx, m.xy, m.yy, m.shift.x, m.shift.y};
}

static inline bool nearEnough(double a, double b) { return std::abs(a - b) < 1e-8; };

static inline bool isMatrixHomogeneousScaling(const RectangularElement& e) {
    const auto& m = e.getTransformation();
    return nearEnough(m.yx, 0.) && nearEnough(m.xy, 0.) && nearEnough(m.xx, m.yy) && m.xx > 0.;
}

static inline bool isMatrixPositiveScaling(const RectangularElement& e) {
    const auto& m = e.getTransformation();
    return nearEnough(m.yx, 0.) && nearEnough(m.xy, 0.) && m.xx > 0.;
}

static bool isBmp(const Image& i) {
    const auto* data = i.getRawData();
    return i.getRawDataLength() >= 2 && data[0] == 'B' && data[1] == 'M';
}

void SaveHandler::visitImage(XmlImageNode* image, const Image* i) {
    if (i->hasData() && !isBmp(*i)) {
        image->setImageData(std::string(i->getBinaryData()));
    } else {
        image->setImage(i->getImage());
    }
}

void SaveHandler::visitLayer(XmlNode* page, const Layer* l) {
    auto* layer = new XmlNode(TAG_NAMES[TagType::LAYER]);
    page->addChild(layer);
    if (l->hasName()) {
        layer->setAttrib(xoj::xml_attrs::NAME_STR, l->getName().c_str());
    }
    if (l->getOpacity() < 0.999) {
        layer->setAttrib(xoj::xml_attrs::OPACITY_STR, l->getOpacity());
    }
    if (l->isLocked()) {
        layer->setAttrib(u8"locked", "true");
    }
    if (!l->isVisible()) {
        layer->setAttrib(xoj::xml_attrs::VISIBLE_STR, xoj::xml_values::FALSE_STR);
    }
    if (l->getBlendMode() == Layer::BlendMode::Multiply) {
        layer->setAttrib(xoj::xml_attrs::BLEND_STR, "multiply");
    } else if (l->getBlendMode() == Layer::BlendMode::Screen) {
        layer->setAttrib(xoj::xml_attrs::BLEND_STR, "screen");
    }

    for (const auto& e: l->getElementsView()) {
        if (e->getType() == ELEMENT_STROKE) {
            auto* s = dynamic_cast<const Stroke*>(e);
            auto* stroke = new XmlPointNode(TAG_NAMES[TagType::STROKE]);
            layer->addChild(stroke);
            visitStroke(stroke, s);
        } else if (e->getType() == ELEMENT_TEXT) {
            const Text* t = dynamic_cast<const Text*>(e);
            if (t->getText().empty()) {
                g_warning("Trying to save an empty Text element. Discarding it!");
                continue;
            }
            auto* text = new XmlTextNode(TAG_NAMES[TagType::TEXT], t->getText());
            layer->addChild(text);

            const XojFont& f = t->getFont();

            text->setAttrib(xoj::xml_attrs::FONT_STR, f.getName().c_str());
            double wrapScale = 1.0;
            if (isMatrixHomogeneousScaling(*t)) {
                // Save as file version 4 for backward compatibility
                wrapScale = t->getTransformation().xx;
                text->setAttrib(xoj::xml_attrs::SIZE_STR, wrapScale * f.getSize());
                const auto& origin = t->getTransformation().shift;
                text->setAttrib(xoj::xml_attrs::X_COORD_STR, origin.x);
                text->setAttrib(xoj::xml_attrs::Y_COORD_STR, origin.y);
            } else {
                text->setAttrib(xoj::xml_attrs::SIZE_STR, f.getSize());
                text->setAttrib(xoj::xml_attrs::MATRIX_STR, makeMatrixVector(*t));
            }
            text->setAttrib(xoj::xml_attrs::COLOR_STR, getColorStr(t->getColor()).c_str());
            if (auto w = t->getWrap(); w != Text::NO_WRAP && w > 0.0) {
                // When uniform scale u is baked into font size (no matrix saved), wrap width must scale by u as well.
                text->setAttrib(xoj::xml_attrs::WRAP_STR, w * wrapScale);
            }
            if (auto al = t->getAlign(); al != TextAlignment::LEFT) {
                text->setAttrib(xoj::xml_attrs::ALIGN_STR, TextAlignment::NAMES[al]);
            }
            if (t->getJustify()) {
                text->setAttrib(xoj::xml_attrs::JUSTIFY_STR, xoj::xml_values::TRUE_STR);
            }

            writeAudio(text, *t);
        } else if (e->getType() == ELEMENT_IMAGE) {
            auto* i = dynamic_cast<const Image*>(e);
            auto* image = new XmlImageNode(TAG_NAMES[TagType::IMAGE]);
            layer->addChild(image);

            visitImage(image, i);
            if (isMatrixPositiveScaling(*i)) {
                // Save as file version 4 for backward compatibility
                Range r(i->getBoundingBox());
                image->setAttrib(xoj::xml_attrs::LEFT_POS_STR, r.minX);
                image->setAttrib(xoj::xml_attrs::TOP_POS_STR, r.minY);
                image->setAttrib(xoj::xml_attrs::RIGHT_POS_STR, r.maxX);
                image->setAttrib(xoj::xml_attrs::BOTTOM_POS_STR, r.maxY);
                // Add metadata to allow for lazy loading
                const auto& s = i->getNaturalSize();
                image->setAttrib(xoj::xml_attrs::NATURAL_SIZE_STR, std::vector<double>{s.width, s.height});
            } else {
                image->setAttrib(xoj::xml_attrs::MATRIX_STR, makeMatrixVector(*i));
            }
            if (i->getOpacity() < 0.999) {
                image->setAttrib(u8"opacity", i->getOpacity());
            }
        } else if (e->getType() == ELEMENT_TEXIMAGE) {
            auto* i = dynamic_cast<const TexImage*>(e);
            auto* image = new XmlTexNode(TAG_NAMES[TagType::TEXIMAGE], std::string(i->getBinaryData()));
            layer->addChild(image);

            image->setAttrib(xoj::xml_attrs::TEXT_STR, i->getText().c_str());
            if (isMatrixPositiveScaling(*i)) {
                // Save as file version 4 for backward compatibility
                Range r(i->getBoundingBox());
                image->setAttrib(xoj::xml_attrs::LEFT_POS_STR, r.minX);
                image->setAttrib(xoj::xml_attrs::TOP_POS_STR, r.minY);
                image->setAttrib(xoj::xml_attrs::RIGHT_POS_STR, r.maxX);
                image->setAttrib(xoj::xml_attrs::BOTTOM_POS_STR, r.maxY);
                // Add metadata to allow for lazy loading
                const auto& s = i->getNaturalSize();
                image->setAttrib(xoj::xml_attrs::NATURAL_SIZE_STR, std::vector<double>{s.width, s.height});
            } else {
                image->setAttrib(xoj::xml_attrs::MATRIX_STR, makeMatrixVector(*i));
            }
        } else if (e->getType() == ELEMENT_LINK) {
            auto* l = dynamic_cast<const Link*>(e);
            auto* link = new XmlTextNode(TAG_NAMES[TagType::LINK], l->getText());
            layer->addChild(link);

            const XojFont& f = l->getFont();

            link->setAttrib(xoj::xml_attrs::ALIGN_STR, TextAlignment::NAMES[l->getAlignment()]);
            link->setAttrib(xoj::xml_attrs::FONT_STR, f.getName().c_str());
            link->setAttrib(xoj::xml_attrs::SIZE_STR, f.getSize());
            link->setAttrib(xoj::xml_attrs::MATRIX_STR, makeMatrixVector(*l));
            link->setAttrib(xoj::xml_attrs::COLOR_STR, getColorStr(l->getColor()).c_str());
            link->setAttrib(xoj::xml_attrs::URL_STR, l->getUrl().c_str());
        }
    }
}

void SaveHandler::visitPage(XmlNode* root, ConstPageRef p, const Document* doc, int id, const fs::path& target) {
    auto* page = new XmlNode(TAG_NAMES[TagType::PAGE]);
    root->addChild(page);
    page->setAttrib(xoj::xml_attrs::WIDTH_STR, p->getWidth());
    page->setAttrib(xoj::xml_attrs::HEIGHT_STR, p->getHeight());

    auto* background = new XmlNode(TAG_NAMES[TagType::BACKGROUND]);
    page->addChild(background);

    writeBackgroundName(background, p);

    using xoj::xml_attrs::BackgroundType;
    using xoj::xml_attrs::Domain;

    if (p->getBackgroundType().isPdfPage()) {
        /**
         * ATTENTION! The original xournal can only read the XML if the attributes are in the right order!
         * DO NOT CHANGE THE ORDER OF THE ATTRIBUTES!
         */

        background->setAttrib(xoj::xml_attrs::TYPE_STR, BackgroundType::NAMES[BackgroundType::PDF]);
        if (!firstPdfPageVisited) {
            firstPdfPageVisited = true;

            if (doc->isAttachPdf() || this->forceAttachFullBasePdf) {
                this->usedAttachedPdfInXml = true;
                background->setAttrib(xoj::xml_attrs::DOMAIN_STR, Domain::NAMES[Domain::ATTACH]);
                const fs::path filepath = (fs::path{target} += ".") += "bg.pdf";
                background->setAttrib(xoj::xml_attrs::FILENAME_STR, "bg.pdf");

                if (this->deferAttachments) {
                    this->needWriteAttachedPdf = true;
                } else {
                    std::error_code exEc;
                    const bool skipExisting =
                            this->allowSkipExistingAttachedPdf && fs::exists(filepath, exEc) && !exEc;
                    if (!skipExisting) {
                        if (!this->pendingAttachedPdfBytes.empty()) {
                            std::string writeErr;
                            if (!writeBytesToFileAtomic(filepath, this->pendingAttachedPdfBytes, writeErr)) {
                                if (!this->errorMessage.empty()) {
                                    this->errorMessage += "\n";
                                }
                                this->errorMessage += FS(_F("Could not write background \"{1}\", {2}") %
                                                         filepath.u8string() % writeErr);
                            }
                        } else {
                            const fs::path tmpPdf = fs::path{filepath} += "~";
                            GError* error = nullptr;
                            doc->getPdfDocument().save(tmpPdf, &error);
                            if (error) {
                                std::error_code rmEc;
                                fs::remove(tmpPdf, rmEc);
                                if (!this->errorMessage.empty()) {
                                    this->errorMessage += "\n";
                                }
                                this->errorMessage += FS(_F("Could not write background \"{1}\", {2}") %
                                                         filepath.u8string() % error->message);
                                g_error_free(error);
                            } else {
#ifdef _WIN32
                                if (!MoveFileExW(tmpPdf.wstring().c_str(), filepath.wstring().c_str(),
                                                 MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                                    const DWORD errCode = GetLastError();
                                    std::error_code rmEc;
                                    fs::remove(tmpPdf, rmEc);
                                    if (!this->errorMessage.empty()) {
                                        this->errorMessage += "\n";
                                    }
                                    this->errorMessage +=
                                            FS(_F("Could not write background \"{1}\", {2}") % filepath.u8string() %
                                               (std::string("MoveFileExW error ") + std::to_string(errCode)));
                                }
#else
                                if (!Util::safeRenameFile(tmpPdf, filepath)) {
                                    std::error_code rmEc;
                                    fs::remove(tmpPdf, rmEc);
                                    if (!this->errorMessage.empty()) {
                                        this->errorMessage += "\n";
                                    }
                                    this->errorMessage +=
                                            FS(_F("Could not write background \"{1}\", {2}") % filepath.u8string() %
                                               std::string("rename failed"));
                                }
#endif
                            }
                        }
                    }
                }
            } else {
                // "absolute" just means path. For backward compatibility, it is hard to change the word
                background->setAttrib(xoj::xml_attrs::DOMAIN_STR, Domain::NAMES[Domain::ABSOLUTE]);
                auto normalizedPath = Util::normalizeAssetPath(doc->getPdfFilepath(), target.parent_path(),
                                                               doc->getPathStorageMode());
                background->setAttrib(xoj::xml_attrs::FILENAME_STR, normalizedPath.c_str());
            }
        }
        const std::vector<size_t>* activeOverrides =
                this->pdfPageNrOverrides ? this->pdfPageNrOverrides
                                         : (!this->autoPdfPageNrOverrides.empty() ? &this->autoPdfPageNrOverrides
                                                                                  : nullptr);
        const size_t pdfPageNr =
                (activeOverrides && id >= 0 && static_cast<size_t>(id) < activeOverrides->size() &&
                 (*activeOverrides)[static_cast<size_t>(id)] != npos) ?
                        (*activeOverrides)[static_cast<size_t>(id)] :
                        p->getPdfPageNr();
        background->setAttrib(xoj::xml_attrs::PAGE_NUMBER_STR, pdfPageNr + 1);
    } else if (p->getBackgroundType().isImagePage()) {
        background->setAttrib(xoj::xml_attrs::TYPE_STR, BackgroundType::NAMES[BackgroundType::PIXMAP]);

        const void* bgIdentity = p->getBackgroundImage().getContentIdentity();
        int cloneId = -1;
        if (bgIdentity != nullptr) {
            if (auto it = this->bgCloneIds.find(bgIdentity); it != this->bgCloneIds.end()) {
                cloneId = it->second;
            }
        }
        if (cloneId != -1) {
            background->setAttrib(xoj::xml_attrs::DOMAIN_STR, Domain::NAMES[Domain::CLONE]);
            char* filename = g_strdup_printf("%i", cloneId);
            background->setAttrib(xoj::xml_attrs::FILENAME_STR, filename);
            g_free(filename);
        } else if (p->getBackgroundImage().isAttached() && p->getBackgroundImage().getPixbuf()) {
            if (bgIdentity != nullptr) {
                this->bgCloneIds[bgIdentity] = id;
            }
            char* filename = g_strdup_printf("bg_%d.png", this->attachBgId++);
            background->setAttrib(xoj::xml_attrs::DOMAIN_STR, Domain::NAMES[Domain::ATTACH]);
            background->setAttrib(xoj::xml_attrs::FILENAME_STR, filename);

            // Store the changed info to update the document in updateDocumentInfo()
            backgroundImages.emplace_back(ImageInfo{p->getBackgroundImage(), fs::path(filename), id});
            g_free(filename);
        } else {
            if (bgIdentity != nullptr) {
                this->bgCloneIds[bgIdentity] = id;
            }
            // "absolute" just means path. For backward compatibility, it is hard to change the word
            background->setAttrib(xoj::xml_attrs::DOMAIN_STR, Domain::NAMES[Domain::ABSOLUTE]);
            auto normalizedPath = Util::normalizeAssetPath(p->getBackgroundImage().getFilepath(), target.parent_path(),
                                                           doc->getPathStorageMode());
            background->setAttrib(xoj::xml_attrs::FILENAME_STR, normalizedPath.c_str());

            // Store the changed info to update the document in updateDocumentInfo()
            backgroundImages.emplace_back(ImageInfo{p->getBackgroundImage(), std::nullopt, id});
        }
    } else {
        writeSolidBackground(background, p);
    }

    // no layer, but we need to write one layer, else the old Xournal cannot read the file
    if (p->getLayerCount() == 0) {
        auto* layer = new XmlNode(TAG_NAMES[TagType::LAYER]);
        page->addChild(layer);
    }

    for (const Layer* l: p->getLayersView()) {
        visitLayer(page, l);
    }

    visitPageAnnotations(page, p);
}

void SaveHandler::visitPageAnnotations(XmlNode* page, ConstPageRef p) {
    for (const auto& note: p->getStickyNotes()) {
        auto* n = new XmlNode(TAG_NAMES[TagType::STICKYNOTE]);
        page->addChild(n);
        if (!note.id.empty()) {
            n->setAttrib(xoj::xml_attrs::ID_STR, note.id);
        }
        n->setAttrib(xoj::xml_attrs::X_COORD_STR, note.x);
        n->setAttrib(xoj::xml_attrs::Y_COORD_STR, note.y);
        if (note.anchorX1 != 0.0 || note.anchorY1 != 0.0 || note.anchorX2 != 0.0 || note.anchorY2 != 0.0) {
            n->setAttrib(xoj::xml_attrs::AX1_STR, note.anchorX1);
            n->setAttrib(xoj::xml_attrs::AY1_STR, note.anchorY1);
            n->setAttrib(xoj::xml_attrs::AX2_STR, note.anchorX2);
            n->setAttrib(xoj::xml_attrs::AY2_STR, note.anchorY2);
        }
        n->setAttrib(xoj::xml_attrs::COLOR_STR, getColorStr(note.color, note.color.alpha));
        if (!note.author.empty()) {
            n->setAttrib(xoj::xml_attrs::AUTHOR_STR, note.author);
        }
        if (!note.modDate.empty()) {
            n->setAttrib(xoj::xml_attrs::MOD_STR, note.modDate);
        }
        if (note.fromExternalPdf) {
            n->setAttrib(xoj::xml_attrs::EXT_STR, xoj::xml_values::TRUE_STR);
        }
        if (note.isTranslationNote) {
            n->setAttrib(xoj::xml_attrs::TR_STR, xoj::xml_values::TRUE_STR);
        }
        if (note.dirty) {
            n->setAttrib(xoj::xml_attrs::DIRTY_STR, xoj::xml_values::TRUE_STR);
        }
        if (!note.origPdfKey.empty()) {
            n->setAttrib(xoj::xml_attrs::KEY_STR, note.origPdfKey);
        }
        if (!note.quoteText.empty()) {
            n->addChild(new XmlTextNode(TAG_NAMES[TagType::QUOTE], note.quoteText));
        }
        if (!note.noteText.empty()) {
            n->addChild(new XmlTextNode(TAG_NAMES[TagType::NOTE], note.noteText));
        }
    }

    for (const auto& mk: p->getTextMarkups()) {
        auto* m = new XmlNode(TAG_NAMES[TagType::TEXTMARKUP]);
        page->addChild(m);
        if (!mk.id.empty()) {
            m->setAttrib(xoj::xml_attrs::ID_STR, mk.id);
        }
        const char8_t* kindName = u8"highlight";
        if (mk.kind == PdfMarkupKind::Underline) {
            kindName = u8"underline";
        } else if (mk.kind == PdfMarkupKind::StrikeOut) {
            kindName = u8"strikeout";
        }
        m->setAttrib(xoj::xml_attrs::KIND_STR, kindName);
        m->setAttrib(xoj::xml_attrs::COLOR_STR, getColorStr(mk.color, mk.color.alpha));
        m->setAttrib(xoj::xml_attrs::OPACITY_STR, mk.opacity);
        if (!mk.author.empty()) {
            m->setAttrib(xoj::xml_attrs::AUTHOR_STR, mk.author);
        }
        if (!mk.modDate.empty()) {
            m->setAttrib(xoj::xml_attrs::MOD_STR, mk.modDate);
        }
        if (mk.fromExternalPdf) {
            m->setAttrib(xoj::xml_attrs::EXT_STR, xoj::xml_values::TRUE_STR);
        }
        if (mk.dirty) {
            m->setAttrib(xoj::xml_attrs::DIRTY_STR, xoj::xml_values::TRUE_STR);
        }
        if (!mk.origPdfKey.empty()) {
            m->setAttrib(xoj::xml_attrs::KEY_STR, mk.origPdfKey);
        }
        if (!mk.quads.empty()) {
            std::vector<double> quadCoords;
            quadCoords.reserve(mk.quads.size() * 4);
            for (const auto& q: mk.quads) {
                quadCoords.push_back(q.x1);
                quadCoords.push_back(q.y1);
                quadCoords.push_back(q.x2);
                quadCoords.push_back(q.y2);
            }
            m->setAttrib(xoj::xml_attrs::QUADS_STR, std::move(quadCoords));
        }
        if (!mk.quoteText.empty()) {
            m->addChild(new XmlTextNode(TAG_NAMES[TagType::QUOTE], mk.quoteText));
        }
        if (!mk.noteText.empty()) {
            m->addChild(new XmlTextNode(TAG_NAMES[TagType::NOTE], mk.noteText));
        }
    }
}

void SaveHandler::writeSolidBackground(XmlNode* background, ConstPageRef p) {
    using xoj::xml_attrs::BackgroundType;
    background->setAttrib(xoj::xml_attrs::TYPE_STR, BackgroundType::NAMES[BackgroundType::SOLID]);
    background->setAttrib(xoj::xml_attrs::COLOR_STR, getColorStr(p->getBackgroundColor()));
    background->setAttrib(xoj::xml_attrs::STYLE_STR,
                          PageTypeHandler::getStringForPageTypeFormat(p->getBackgroundType().format));

    // Not compatible with Xournal, so the background needs
    // to be changed to a basic one!
    if (!p->getBackgroundType().config.empty()) {
        background->setAttrib(xoj::xml_attrs::CONFIG_STR, p->getBackgroundType().config);
    }
}

void SaveHandler::writeBackgroundName(XmlNode* background, ConstPageRef p) {
    if (p->backgroundHasName()) {
        background->setAttrib(xoj::xml_attrs::NAME_STR, p->getBackgroundName());
    }
}

void SaveHandler::saveTo(const fs::path& filepath, ProgressListener* listener) {
    GzOutputStream out(filepath);

    if (!out.getLastError().empty()) {
        this->errorMessage = out.getLastError();
        return;
    }

    saveTo(&out, filepath, listener);

    out.close();

    if (this->errorMessage.empty()) {
        this->errorMessage = out.getLastError();
    }
}

void SaveHandler::saveTo(OutputStream* out, const fs::path& filepath, ProgressListener* listener) {
    out->write("<?xml version=\"1.0\" standalone=\"no\"?>\n");
    root->writeOut(out, listener);

    if (this->deferAttachments) {
        return;
    }

    for (const auto& info: backgroundImages) {
        if (info.newPath) {
            auto tmpfn = (fs::path(filepath) += ".") += info.newPath.value();
            // Are we certain that does not modify the GdkPixbuf?
            if (!gdk_pixbuf_save(const_cast<GdkPixbuf*>(info.image.getPixbuf()), Util::toGFilename(tmpfn).c_str(),
                                 "png", nullptr, nullptr)) {
                if (!this->errorMessage.empty()) {
                    this->errorMessage += "\n";
                }

                this->errorMessage +=
                        FS(_F("Could not write background \"{1}\". Continuing anyway.") % tmpfn.u8string());
            }
        }
    }
}

void SaveHandler::updateDocumentInfo(Document* doc) {
    for (auto& info: backgroundImages) {
        if (info.newPath) {
            info.image.setFilepath(std::move(info.newPath.value()));
        }
        info.image.setCloneId(info.newId);
    }
    backgroundImages.clear();
}


auto SaveHandler::getErrorMessage() -> const std::string& { return this->errorMessage; }

bool SaveHandler::isAttachedBgPngFilename(std::string_view candidateFilename, std::string_view archiveFilename) {
    return parseAttachedBgPngIndex(candidateFilename, archiveFilename) > 0;
}

bool SaveHandler::isOwnedTempFilename(std::string_view candidateFilename, std::string_view archiveFilename) {
    if (candidateFilename.empty() || archiveFilename.empty()) {
        return false;
    }
    const std::string fn(candidateFilename);
    const std::string targetName(archiveFilename);
    if (isAllowedCleanupTempName(fn, targetName)) {
        return true;
    }
    constexpr std::string_view bakSuffix = ".bak";
    if (fn.ends_with(bakSuffix)) {
        const size_t pos = fn.find(".xopptmp.", targetName.size());
        if (pos != std::string::npos) {
            return isAllowedBackupPair(fn.substr(0, pos), fn, targetName);
        }
    }
    return false;
}

bool SaveHandler::removeArchiveWithCompanions(const fs::path& archivePath, std::error_code* outMainErr) {
    if (archivePath.empty()) {
        if (outMainErr) {
            *outMainErr = std::make_error_code(std::errc::invalid_argument);
        }
        return false;
    }
    // Never delete an archive while an interrupted save transaction journal is pending replay.
    if (!SaveHandler::recoverPendingTransaction(archivePath, nullptr)) {
        if (outMainErr) {
            *outMainErr = std::make_error_code(std::errc::device_or_resource_busy);
        }
        return false;
    }
    std::error_code mainEc;
    const bool removed = fs::remove(archivePath, mainEc);
    if (mainEc || !removed) {
        if (outMainErr) {
            *outMainErr = mainEc ? mainEc : std::make_error_code(std::errc::no_such_file_or_directory);
        }
        return false;
    }
    if (outMainErr) {
        outMainErr->clear();
    }

    const fs::path companionBgPdf = fs::path{archivePath} += ".bg.pdf";
    std::error_code bgEc;
    if (fs::exists(companionBgPdf, bgEc) && !bgEc) {
        fs::remove(companionBgPdf, bgEc);
        if (bgEc) {
            g_warning("Could not remove companion PDF \"%s\": %s",
                      char_cast(companionBgPdf.u8string().c_str()), bgEc.message().c_str());
        }
    }

    const fs::path rawParentDir = archivePath.parent_path();
    const fs::path parentDir = rawParentDir.empty() ? fs::path(".") : rawParentDir;
    const std::string archiveName = toUtf8Str(archivePath.filename());
    if (!archiveName.empty()) {
        std::error_code dirEc;
        for (const auto& entry: fs::directory_iterator(parentDir, dirEc)) {
            if (dirEc) {
                break;
            }
            const std::string fn = toUtf8Str(entry.path().filename());
            if (SaveHandler::isAttachedBgPngFilename(fn, archiveName)) {
                std::error_code pngEc;
                fs::remove(entry.path(), pngEc);
                if (pngEc) {
                    g_warning("Could not remove companion background PNG \"%s\": %s",
                              char_cast(entry.path().u8string().c_str()), pngEc.message().c_str());
                }
            }
        }
    }
    return true;
}
