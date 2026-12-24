#include "InplacePdfPersistence.h"

#include <algorithm>
#include <ctime>
#include <fstream>
#include <iterator>
#include <sstream>
#include <vector>

#include <cairo-pdf.h>

#include "config-features.h"
#include "config.h"

#ifdef ENABLE_QPDF
#include <qpdf/Buffer.hh>
#include <qpdf/QPDF.hh>
#include <qpdf/QPDFObjectHandle.hh>
#include <qpdf/QPDFPageDocumentHelper.hh>
#include <qpdf/QPDFPageObjectHelper.hh>
#include <qpdf/QPDFWriter.hh>
#endif

#include "control/Control.h"
#include "control/xojfile/LoadHandler.h"
#include "control/xojfile/SaveHandler.h"
#include "model/Document.h"
#include "model/PageRef.h"
#include "model/XojPage.h"
#include "pdf/base/XojCairoPdfExport.h"
#include "util/OutputStream.h"
#include "util/StringUtils.h"
#include "util/Util.h"
#include "util/i18n.h"
#include "util/serdesstream.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#ifdef DELETE
#undef DELETE
#endif
#endif

namespace {

constexpr auto KEY_PROJECT_STREAM = "/XournalppProjectStream";
constexpr auto KEY_OVERLAY_TAG = "/XournalppOverlay";
constexpr auto KEY_INSERTED_PAGE_TAG = "/XournalppInsertedPage";

class MemoryOutputStream: public OutputStream {
public:
    explicit MemoryOutputStream(std::string& target): out(target) {}
    void write(const char* data, size_t len) override { out.append(data, len); }
    void close() override {}

private:
    std::string& out;
};

#ifdef ENABLE_QPDF
std::string createPdfModDateNow() {
    std::time_t now = std::time(nullptr);
    auto* tm = std::gmtime(&now);
    std::string buf(30, 0);
    if (tm && std::strftime(buf.data(), buf.size(), "D:%Y%m%d%H%M%SZ", tm)) {
        buf.resize(std::strlen(buf.c_str()));
        return buf;
    }
    return {};
}

std::string writeQpdfToMemory(QPDF& pdf) {
    QPDFWriter writer(pdf);
    writer.setOutputMemory();
    writer.write();
    std::shared_ptr<Buffer> buf = writer.getBufferSharedPointer();
    if (!buf || buf->getSize() == 0) {
        return {};
    }
    return std::string(reinterpret_cast<const char*>(buf->getBuffer()), buf->getSize());
}

bool hasOverlayTag(QPDFObjectHandle obj) {
    if (!obj.isStream()) {
        return false;
    }
    QPDFObjectHandle dict = obj.getDict();
    return dict.hasKey(KEY_OVERLAY_TAG) && dict.getKey(KEY_OVERLAY_TAG).isBool() &&
           dict.getKey(KEY_OVERLAY_TAG).getBoolValue();
}

void stripXournalppArtifacts(QPDF& qpdf, bool& outHasRemainingPages) {
    if (qpdf.getRoot().hasKey(KEY_PROJECT_STREAM)) {
        qpdf.getRoot().removeKey(KEY_PROJECT_STREAM);
    }

    QPDFPageDocumentHelper pageHelper(qpdf);
    auto allPages = pageHelper.getAllPages();
    for (auto& page: allPages) {
        QPDFObjectHandle dict = page.getObjectHandle();
        if (dict.hasKey(KEY_INSERTED_PAGE_TAG) && dict.getKey(KEY_INSERTED_PAGE_TAG).isBool() &&
            dict.getKey(KEY_INSERTED_PAGE_TAG).getBoolValue()) {
            pageHelper.removePage(page);
            continue;
        }

        // Remove tagged overlay content streams from original PDF pages
        if (dict.hasKey("/Contents")) {
            QPDFObjectHandle contents = dict.getKey("/Contents");
            if (contents.isArray()) {
                std::vector<QPDFObjectHandle> kept;
                const int n = contents.getArrayNItems();
                for (int i = 0; i < n; i++) {
                    QPDFObjectHandle item = contents.getArrayItem(i);
                    if (!hasOverlayTag(item)) {
                        kept.push_back(item);
                    }
                }
                if (kept.size() != static_cast<size_t>(n)) {
                    dict.replaceKey("/Contents", QPDFObjectHandle::newArray(kept));
                }
            } else if (hasOverlayTag(contents)) {
                dict.removeKey("/Contents");
            }
        }

        // Clean /XoppFx* form XObjects added by previous saves
        QPDFObjectHandle resources = page.getAttribute("/Resources", false);
        if (resources.isDictionary() && resources.hasKey("/XObject")) {
            QPDFObjectHandle xobjs = resources.getKey("/XObject");
            if (xobjs.isDictionary()) {
                std::vector<std::string> toRemove;
                for (const auto& key: xobjs.getKeys()) {
                    if (key.rfind("/XoppFx", 0) == 0) {
                        toRemove.push_back(key);
                    }
                }
                for (const auto& key: toRemove) {
                    xobjs.removeKey(key);
                }
            }
        }
    }

    outHasRemainingPages = !pageHelper.getAllPages().empty();
}

struct PageRenderEntry {
    bool hasOverlay = false;
    size_t pdfBgPageNr = npos;
};

static cairo_status_t writeToStringStream(void* closure, const unsigned char* data, unsigned int length) {
    auto* ss = static_cast<std::stringstream*>(closure);
    ss->write(reinterpret_cast<const char*>(data), length);
    return CAIRO_STATUS_SUCCESS;
}

class MemoryCairoPdfExport: public XojCairoPdfExport {
public:
    MemoryCairoPdfExport(const Document* doc, ProgressListener* progressListener):
            XojCairoPdfExport(doc, progressListener) {}

    bool renderOverlayStream(std::stringstream& outStream, std::vector<PageRenderEntry>& outEntries) {
        this->surface = cairo_pdf_surface_create_for_stream(writeToStringStream, &outStream, 0, 0);
        this->cr = cairo_create(this->surface);
        configureCairoFontOptions();
        if (cairo_surface_status(this->surface) != CAIRO_STATUS_SUCCESS) {
            this->lastError = _("Failed to initialize Cairo PDF overlay surface");
            return false;
        }

        const size_t pageCount = doc->getPageCount();
        outEntries.clear();
        outEntries.reserve(pageCount);
        bool renderedAny = false;

        for (size_t i = 0; i < pageCount; i++) {
            PageRef p = doc->getPage(i);
            const size_t bgNo = p->getPdfPageNr();
            if (p->isAnnotated() || bgNo == npos) {
                exportPage(i, false /* omit PDF background so original vector page stays crisp */);
                outEntries.push_back({true, bgNo});
                renderedAny = true;
            } else {
                outEntries.push_back({false, bgNo});
            }
        }

        if (!endPdf()) {
            return false;
        }
        if (!renderedAny) {
            outStream.str({});
            outStream.clear();
        }
        return true;
    }
};

void reorderOrBuildBackgroundPages(QPDF& background, const std::vector<PageRenderEntry>& entries) {
    QPDFPageDocumentHelper pageHelper(background);
    auto origPages = pageHelper.getAllPages();
    const size_t bgCount = origPages.size();

    // Count how many times each source PDF page appears
    std::vector<size_t> remaining(bgCount, 0);
    for (const auto& e: entries) {
        if (e.pdfBgPageNr != npos && e.pdfBgPageNr < bgCount) {
            remaining[e.pdfBgPageNr]++;
        }
    }

    // Reorder background pages in place so inherited /Pages attributes stay intact
    size_t nbValidPages = 0;
    for (const auto& e: entries) {
        const size_t n = e.pdfBgPageNr;
        if (n == npos || n >= bgCount) {
            continue;
        }
        if (const auto& ps = background.getAllPages(); !ps[nbValidPages].isSameObjectAs(origPages[n].getObjectHandle())) {
            if (nbValidPages > 0) {
                auto prevPage = ps[nbValidPages - 1];
                pageHelper.removePage(origPages[n]);
                pageHelper.addPageAt(origPages[n], false, prevPage);
            } else {
                pageHelper.removePage(origPages[n]);
                pageHelper.addPage(origPages[n], true);
            }
        }
        if (remaining[n] >= 2) {
            origPages[n].getObjectHandle().makeResourcesIndirect(background);
            origPages[n] = origPages[n].shallowCopyPage();
            pageHelper.addPage(origPages[n], false);
        }
        nbValidPages++;
        remaining[n]--;
    }

    auto pages = pageHelper.getAllPages();
    for (auto it = std::next(pages.begin(), static_cast<std::ptrdiff_t>(nbValidPages)); it != pages.end(); ++it) {
        pageHelper.removePage(*it);
    }
}
#endif

}  // namespace

namespace InplacePdfPersistence {

bool readFileBytes(const fs::path& path, std::string& outBytes, std::string& outError) {
    try {
        std::ifstream ifs(path, std::ios::binary | std::ios::ate);
        if (!ifs.is_open()) {
            outError = std::string("Cannot open PDF file for reading: ") + char_cast(path.u8string().c_str());
            return false;
        }
        const std::streamsize size = ifs.tellg();
        if (size < 0) {
            outError = std::string("Failed to query PDF file size: ") + char_cast(path.u8string().c_str());
            return false;
        }
        outBytes.resize(static_cast<size_t>(size));
        ifs.seekg(0, std::ios::beg);
        if (size > 0 && !ifs.read(outBytes.data(), size)) {
            outError = std::string("Failed to read PDF file contents: ") + char_cast(path.u8string().c_str());
            return false;
        }
        return true;
    } catch (const std::exception& e) {
        outError = e.what();
        return false;
    }
}

bool atomicWriteFileBytes(const fs::path& targetPath, const char* data, size_t size, std::string& outError) {
    fs::path tmpPath = targetPath;
    tmpPath += ".xopptmp";
    try {
        std::ofstream ofs(tmpPath, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            outError = std::string("Cannot open temporary file for writing: ") + char_cast(tmpPath.u8string().c_str());
            return false;
        }
        if (size > 0) {
            ofs.write(data, static_cast<std::streamsize>(size));
        }
        ofs.flush();
        if (!ofs.good()) {
            ofs.close();
            std::error_code ec;
            fs::remove(tmpPath, ec);
            outError = "Failed while flushing temporary PDF file to disk.";
            return false;
        }
        ofs.close();

#ifdef _WIN32
        if (!MoveFileExW(tmpPath.wstring().c_str(), targetPath.wstring().c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            const DWORD errCode = GetLastError();
            std::error_code ec;
            fs::remove(tmpPath, ec);
            outError = "Failed to replace target PDF (Win32 error " + std::to_string(errCode) +
                       "). Close any external PDF viewer holding the file and retry.";
            return false;
        }
#else
        fs::rename(tmpPath, targetPath);
#endif
        return true;
    } catch (const std::exception& e) {
        std::error_code ec;
        fs::remove(tmpPath, ec);
        outError = e.what();
        return false;
    }
}

bool openEditablePdf(Control* control, const fs::path& pdfPath, std::unique_ptr<Document>& outDoc,
                     std::string& outError) {
    std::string rawBytes;
    if (!readFileBytes(pdfPath, rawBytes, outError)) {
        return false;
    }

#ifdef ENABLE_QPDF
    try {
        QPDF qpdf;
        qpdf.processMemoryFile("input-pdf", rawBytes.data(), rawBytes.size());

        if (qpdf.getRoot().hasKey(KEY_PROJECT_STREAM)) {
            QPDFObjectHandle projObj = qpdf.getRoot().getKey(KEY_PROJECT_STREAM);
            if (projObj.isStream()) {
                std::shared_ptr<Buffer> xmlBuf = projObj.getStreamData(qpdf_dl_generalized);
                if (xmlBuf && xmlBuf->getSize() > 0) {
                    std::string xmlStr(reinterpret_cast<const char*>(xmlBuf->getBuffer()), xmlBuf->getSize());

                    bool hasCleanPages = false;
                    stripXournalppArtifacts(qpdf, hasCleanPages);

                    std::string cleanBytes;
                    if (hasCleanPages) {
                        cleanBytes = writeQpdfToMemory(qpdf);
                    }

                    LoadHandler loader;
                    outDoc = loader.loadDocumentFromXmlBuffer(
                            std::move(xmlStr), pdfPath,
                            cleanBytes.empty() ? nullptr : std::make_unique<std::string>(cleanBytes));
                    outDoc->setCleanBasePdfData(std::move(cleanBytes));
                    outDoc->setFilepath(pdfPath);
                    outDoc->setCreateBackupOnSave(false);
                    return true;
                }
            }
        }
    } catch (const std::exception& e) {
        g_warning("InplacePdfPersistence: Failed inspecting embedded project stream (%s), opening as plain PDF.",
                  e.what());
    }
#endif

    // Standard external PDF: load completely into memory so the disk file stays unlocked
    auto doc = std::make_unique<Document>(control);
    if (!doc->readPdf(pdfPath, /*initPages=*/true, /*attachToDocument=*/false,
                      std::make_unique<std::string>(rawBytes))) {
        outError = doc->getLastErrorMsg();
        return false;
    }
    doc->setCleanBasePdfData(std::move(rawBytes));
    doc->setFilepath(pdfPath);
    doc->setCreateBackupOnSave(false);
    outDoc = std::move(doc);
    return true;
}

bool saveEditablePdf(Control* control, const fs::path& targetPdfPath, std::string& outError) {
#ifndef ENABLE_QPDF
    (void)control;
    (void)targetPdfPath;
    outError = "QPDF support is required for in-place editable PDF saving.";
    return false;
#else
    Document* doc = control->getDocument();

    try {
        // Step 1: Collect base PDF bytes and render overlay pages + serialize XML under shared lock
        std::string baseBytes;
        std::string xmlStr;
        std::stringstream overlayStream;
        std::vector<PageRenderEntry> entries;
        bool hasAnyPdfBgPage = false;
        bool pagesReorderedOrFiltered = false;

        doc->lock_shared();
        const size_t pageCount = doc->getPageCount();
        for (size_t i = 0; i < pageCount; i++) {
            const size_t bgNo = doc->getPage(i)->getPdfPageNr();
            if (bgNo != npos) {
                hasAnyPdfBgPage = true;
            }
        }

        if (hasAnyPdfBgPage) {
            baseBytes = doc->getCleanBasePdfData();
            if (baseBytes.empty()) {
                fs::path srcPdf = doc->getPdfFilepath();
                if (!srcPdf.empty() && fs::exists(srcPdf)) {
                    readFileBytes(srcPdf, baseBytes, outError);
                }
            }
        }

        // Check whether PDF background pages are still contiguous 0..K-1
        if (hasAnyPdfBgPage && !baseBytes.empty()) {
            size_t expected = 0;
            for (size_t i = 0; i < pageCount; i++) {
                const size_t bgNo = doc->getPage(i)->getPdfPageNr();
                if (bgNo != npos) {
                    if (bgNo != expected) {
                        pagesReorderedOrFiltered = true;
                        break;
                    }
                    expected++;
                }
            }
            if (!pagesReorderedOrFiltered && expected != doc->getPdfPageCount()) {
                pagesReorderedOrFiltered = true;
            }
        }

        // Render overlays / note-only pages to memory stream
        MemoryCairoPdfExport exporter(doc, control->getProgressListener());
        if (!exporter.renderOverlayStream(overlayStream, entries)) {
            outError = exporter.getLastError();
            doc->unlock_shared();
            return false;
        }
        doc->unlock_shared();

        // Step 2: Build clean aligned base QPDF in memory
        QPDF background;
        std::string updatedCleanBaseBytes;
        if (hasAnyPdfBgPage && !baseBytes.empty()) {
            background.processMemoryFile("base-pdf", baseBytes.data(), baseBytes.size());
            if (pagesReorderedOrFiltered) {
                reorderOrBuildBackgroundPages(background, entries);
                updatedCleanBaseBytes = writeQpdfToMemory(background);

                // Remap doc's PDF page indices to match the newly compacted clean base PDF
                doc->lock();
                size_t newIdx = 0;
                for (size_t i = 0; i < doc->getPageCount(); i++) {
                    PageRef p = doc->getPage(i);
                    if (p->getPdfPageNr() != npos) {
                        p->setBackgroundPdfPageNr(newIdx);
                        entries[i].pdfBgPageNr = newIdx;
                        newIdx++;
                    }
                }
                doc->readPdf(targetPdfPath, false, false, std::make_unique<std::string>(updatedCleanBaseBytes));
                doc->setCleanBasePdfData(updatedCleanBaseBytes);
                doc->unlock();
            }
        } else {
            background.emptyPDF();
        }

        // Serialize XML project state AFTER any page index normalization above
        doc->lock_shared();
        SaveHandler saver;
        saver.prepareSave(doc, targetPdfPath);
        MemoryOutputStream memOut(xmlStr);
        saver.saveTo(&memOut, targetPdfPath, nullptr);
        doc->unlock_shared();

        if (!saver.getErrorMessage().empty()) {
            outError = saver.getErrorMessage();
            return false;
        }

        // Step 3: Merge tagged overlays & inserted pages into background QPDF.
        // Keep `overlay` alive until after writeQpdfToMemory(background), and enable immediate stream copy.
        const std::string overlayData = overlayStream.str();
        QPDF overlay;
        if (!overlayData.empty()) {
            overlay.processMemoryFile("overlay-pdf", overlayData.data(), overlayData.size());
            overlay.setImmediateCopyFrom(true);

            auto overlayPages = QPDFPageDocumentHelper(overlay).getAllPages();
            std::vector<QPDFObjectHandle> overlayXObjects;
            overlayXObjects.reserve(overlayPages.size());
            for (auto& p: overlayPages) {
                auto xobj = p.getFormXObjectForPage();
                QPDFObjectHandle xobjDict = xobj.getDict();
                if (xobjDict.hasKey("/Group") && xobjDict.getKey("/Group").isDictionary()) {
                    xobjDict.getKey("/Group").removeKey("/I");
                }
                overlayXObjects.push_back(xobj);
            }

            size_t overlayIdx = 0;
            QPDFPageDocumentHelper bgHelper(background);
            for (size_t n = 0; n < entries.size(); n++) {
                const auto& entry = entries[n];
                if (!entry.hasOverlay) {
                    continue;
                }
                if (entry.pdfBgPageNr != npos) {
                    auto allPages = background.getAllPages();
                    QPDFPageObjectHelper page(allPages[n]);

                    QPDFObjectHandle resources = page.getAttribute("/Resources", true);
                    int minSuffix = 1;
                    std::string xobjName = resources.getUniqueResourceName("/XoppFx", minSuffix);
                    auto localXObj = background.copyForeignObject(overlayXObjects[overlayIdx]);

                    QPDFMatrix m;
                    std::string content =
                            page.placeFormXObject(localXObj, xobjName, page.getCropBox().getArrayAsRectangle(), m);
                    if (!content.empty()) {
                        resources.mergeResources("<< /XObject << >> >>"_qpdf);
                        resources.getKey("/XObject").replaceKey(xobjName, localXObj);

                        QPDFObjectHandle preStream = background.newStream("q\n");
                        preStream.getDict().replaceKey(KEY_OVERLAY_TAG, QPDFObjectHandle::newBool(true));
                        QPDFObjectHandle postStream = background.newStream("\nQ\n" + content);
                        postStream.getDict().replaceKey(KEY_OVERLAY_TAG, QPDFObjectHandle::newBool(true));

                        page.addPageContents(preStream, true);
                        page.addPageContents(postStream, false);
                    }
                } else {
                    QPDFPageObjectHelper inserted = overlayPages[overlayIdx];
                    inserted.getObjectHandle().replaceKey(KEY_INSERTED_PAGE_TAG, QPDFObjectHandle::newBool(true));
                    if (n == 0) {
                        bgHelper.addPage(inserted, true);
                    } else {
                        bgHelper.addPageAt(inserted, false, background.getAllPages()[n - 1]);
                    }
                }
                overlayIdx++;
            }
        }

        // Step 4: Embed XML project stream inside PDF Catalog for lossless re-editing
        QPDFObjectHandle projStream = background.newStream(xmlStr);
        projStream.getDict().replaceKey("/Type", QPDFObjectHandle::newName("/XournalppProject"));
        background.getRoot().replaceKey(KEY_PROJECT_STREAM, projStream);

        // Update PDF metadata
        QPDFObjectHandle trailer = background.getTrailer();
        QPDFObjectHandle info;
        if (trailer.hasKey("/Info")) {
            info = trailer.getKey("/Info");
        } else {
            info = background.makeIndirectObject(QPDFObjectHandle::newDictionary());
            trailer.replaceKey("/Info", info);
        }
        auto setInfo = [&](const char* key, const std::string& val) {
            if (!val.empty()) {
                QPDFObjectHandle s = info.newString(val);
                s.makeDirect();
                info.replaceKey(key, s);
            }
        };
        setInfo("/Producer", std::string(PROJECT_STRING) + " + QPDF " + QPDF_VERSION);
        setInfo("/ModDate", createPdfModDateNow());

        // Step 5: Write to memory buffer and atomically replace target PDF on disk
        const std::string outputBytes = writeQpdfToMemory(background);
        if (outputBytes.empty()) {
            outError = "Failed to serialize final editable PDF in memory.";
            return false;
        }
        if (!atomicWriteFileBytes(targetPdfPath, outputBytes.data(), outputBytes.size(), outError)) {
            return false;
        }

        doc->lock();
        saver.updateDocumentInfo(doc);
        doc->setFilepath(targetPdfPath);
        doc->setCreateBackupOnSave(false);
        doc->unlock();
        return true;
    } catch (const std::exception& e) {
        outError = std::string(_("Error saving editable PDF:\n")) + e.what();
        return false;
    }
#endif
}

}  // namespace InplacePdfPersistence
