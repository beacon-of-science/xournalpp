#include "SaveJob.h"

#include <atomic>
#include <memory>        // for __shared_ptr_access
#include <mutex>         // for unique_lock
#include <shared_mutex>  // for shared_lock

#include <cairo.h>  // for cairo_create, cairo_destroy
#include <glib.h>   // for g_warning, g_error

#include "control/Control.h"              // for Control
#include "control/jobs/BlockingJob.h"     // for BlockingJob
#include "control/xojfile/LoadHandler.h"  // for LoadHandler
#include "control/xojfile/SaveHandler.h"  // for SaveHandler
#include "model/Document.h"                   // for Document
#include "model/PageRef.h"                    // for PageRef
#include "model/PageType.h"                   // for PageType
#include "model/XojPage.h"                    // for XojPage
#include "pdf/base/InplacePdfPersistence.h"   // for InplacePdfPersistence
#include "pdf/base/XojPdfPage.h"          // for XojPdfPageSPtr, XojPdfPage
#include "util/OutputStream.h"            // for GzOutputStream
#include "util/PathUtil.h"                // for clearExtensions, safeRename...
#include "util/XojMsgBox.h"               // for XojMsgBox
#include "util/i18n.h"                    // for FS, _, _F
#include "view/DocumentView.h"            // for DocumentView

#include "filesystem.h"  // for path, filesystem_error, remove

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace {
void removeMatchingAutosave(const fs::path& savedPath) {
    if (savedPath.empty()) {
        return;
    }
    fs::path autosavePath = savedPath;
    autosavePath.replace_filename(fs::path(".") += autosavePath.filename());
    Util::clearExtensions(autosavePath);
    autosavePath += ".autosave.xopp";

    if (!SaveHandler::recoverPendingTransaction(autosavePath, nullptr)) {
        return;
    }

    std::error_code ec;
    if (!fs::exists(autosavePath, ec) || ec) {
        return;
    }
    const auto meta = LoadHandler::readAutosaveMetadata(autosavePath);
    // Require positive ownership proof so legacy metadata-less backups (e.g. .A.pdf.autosave.xopp) are never deleted.
    if (!meta.present || meta.sourcePath.empty()) {
        return;
    }
    std::error_code eqErr;
    const bool sameSource =
            (fs::exists(meta.sourcePath, eqErr) && !eqErr && fs::exists(savedPath, eqErr) && !eqErr &&
             fs::equivalent(meta.sourcePath, savedPath, eqErr) && !eqErr) ||
            meta.sourcePath.lexically_normal() == savedPath.lexically_normal();
    if (!sameSource) {
        return;
    }

    if (!SaveHandler::removeArchiveWithCompanions(autosavePath, &ec)) {
        g_warning("Could not remove autosave file \"%s\": %s", char_cast(autosavePath.u8string().c_str()),
                  ec.message().c_str());
    }
}
}  // namespace


SaveJob::SaveJob(Control* control, std::function<void(bool)> callback, fs::path targetOverride):
        BlockingJob(control, _("Save")), callback(std::move(callback)), targetOverride(std::move(targetOverride)) {}

SaveJob::~SaveJob() = default;

void SaveJob::run() {
    save();

    if (this->control->getWindow()) {
        callAfterRun();
    }
}

void SaveJob::afterRun() {
    if (!this->lastError.empty()) {
        XojMsgBox::showErrorToUser(control->getGtkWindow(), this->lastError);
        callback(false);
    } else {
        this->control->resetSavedStatus();
        callback(true);
    }
}

void SaveJob::updatePreview(Control* control) {
    const int previewSize = 128;

    Document* doc = control->getDocument();
    xoj::util::CairoSurfaceSPtr crBuffer;

    {
        std::shared_lock<Document> lock(*doc);
        if (doc->getPageCount() > 0) {
            PageRef page = doc->getPage(0);

            double width = page->getWidth();
            double height = page->getHeight();

            double zoom = 1;

            if (width < height) {
                zoom = previewSize / height;
            } else {
                zoom = previewSize / width;
            }
            width *= zoom;
            height *= zoom;

            crBuffer.reset(
                    cairo_image_surface_create(CAIRO_FORMAT_ARGB32, ceil_cast<int>(width), ceil_cast<int>(height)),
                    xoj::util::adopt);

            cairo_t* cr = cairo_create(crBuffer.get());
            cairo_scale(cr, zoom, zoom);

            xoj::view::BackgroundFlags flags = xoj::view::BACKGROUND_SHOW_ALL;

            // We don't have access to a PdfCache on which DocumentView relies for PDF backgrounds.
            // We thus print the PDF background by hand.
            if (page->getBackgroundType().isPdfPage()) {
                auto pgNo = page->getPdfPageNr();
                XojPdfPageSPtr popplerPage = doc->getPdfPage(pgNo);
                if (popplerPage) {
                    popplerPage->render(cr);
                }
                flags.showPDF = xoj::view::HIDE_PDF_BACKGROUND;  // Already printed (if any)
            } else {
                flags.forceBackgroundColor = xoj::view::FORCE_AT_LEAST_BACKGROUND_COLOR;
            }

            DocumentView view;
            view.drawPage(page, cr, true /* don't render erasable */, flags);
            cairo_destroy(cr);
        }
    }

    {
        std::unique_lock<Document> lock(*doc);
        doc->setPreview(std::move(crBuffer));
    }
}

auto SaveJob::save() -> bool {
    updatePreview(control);
    Document* doc = this->control->getDocument();

    fs::path oldFilepath;
    bool docIsAttachPdf = false;
    {
        std::shared_lock<Document> lock(*doc);
        oldFilepath = doc->getFilepath();
        docIsAttachPdf = doc->isAttachPdf();
    }

    fs::path target = !this->targetOverride.empty() ? this->targetOverride : oldFilepath;

    // Default extensionless save targets to editable PDF unless user explicitly chose .xopp/.xoj
    if (!target.empty() && !Util::hasPdfFileExt(target) && !Util::hasXournalFileExt(target)) {
        target += ".pdf";
    }

    // Direct in-place lossless editable PDF save when target is a .pdf file
    if (Util::hasPdfFileExt(target)) {
        std::string err;
        if (!InplacePdfPersistence::saveEditablePdf(this->control, target, err)) {
            this->lastError = FS(_F("Save file error: {1}") % err);
            if (!control->getWindow()) {
                g_error("%s", this->lastError.c_str());
            }
            return false;
        }
        removeMatchingAutosave(target);
        return true;
    }

    const bool isSameTarget = (!oldFilepath.empty() && target == oldFilepath);
    SaveHandler h;
    h.setDeferAttachments(true);
    h.setAllowSkipExistingAttachedPdf(isSameTarget && docIsAttachPdf);
    {
        std::shared_lock<Document> lock(*doc);
        h.prepareSave(doc, target);
    }

    std::string txErr;
    if (!h.commitAtomicSaveTransaction(doc, target, this->control->getProgressListener(), txErr)) {
        this->lastError = FS(_F("Save file error: {1}") % txErr);
        if (!control->getWindow()) {
            g_error("%s", this->lastError.c_str());
        }
        return false;
    }

    {
        std::unique_lock<Document> lock(*doc);
        h.updateDocumentInfo(doc);
        doc->setFilepath(target);
        doc->setCreateBackupOnSave(true);
    }

    removeMatchingAutosave(target);
    return true;
}
