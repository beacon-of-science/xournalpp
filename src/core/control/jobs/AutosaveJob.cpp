#include "AutosaveJob.h"

#include <chrono>   // for duration_cast, seconds
#include <cstdint>  // for int64_t

#include <glib.h>  // for g_message, g_warning

#include "control/Control.h"              // for Control
#include "control/jobs/Job.h"             // for JOB_TYPE_AUTOSAVE, JobType
#include "control/xojfile/SaveHandler.h"  // for SaveHandler
#include "model/Document.h"               // for Document
#include "undo/UndoRedoHandler.h"         // for UndoRedoHandler
#include "util/OutputStream.h"            // for GzOutputStream
#include "util/PathUtil.h"                // for clearExtensions, getAutosav...
#include "util/XojMsgBox.h"               // for XojMsgBox
#include "util/i18n.h"                    // for FS, _F

#include "filesystem.h"  // for path

AutosaveJob::AutosaveJob(Control* control): control(control) {}

AutosaveJob::~AutosaveJob() = default;

void AutosaveJob::afterRun() {
    std::string msg = FS(_F("Error while autosaving: {1}") % this->error);
    XojMsgBox::showErrorToUser(control->getGtkWindow(), msg);
}

void AutosaveJob::run() {
    SaveHandler handler;
    handler.setDeferAttachments(true);

    Document* doc = control->getDocument();

    // Capture autosave snapshot token BEFORE acquiring documentLock (keeps UndoRedoHandler::undoMutex a pure leaf lock).
    const auto autosaveSnap = control->getUndoRedoHandler()->captureAutosaveSnapshot();

    doc->lock_shared();
    const auto sourcePath = doc->getFilepath();
    const size_t sourcePages = doc->getPageCount();
    int64_t sourceMtimeSec = 0;
    if (!sourcePath.empty()) {
        std::error_code mtimeErr;
        const auto wt = fs::last_write_time(sourcePath, mtimeErr);
        if (!mtimeErr) {
            // Convert file_clock to Unix epoch seconds (MinGW libstdc++ file_clock epoch is year 2174, yielding negative values).
            const auto sysTime = std::chrono::time_point_cast<std::chrono::seconds>(
                    wt - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
            sourceMtimeSec = static_cast<int64_t>(sysTime.time_since_epoch().count());
        }
    }
    auto filepath = sourcePath;

    if (filepath.empty()) {
        filepath = Util::getAutosaveFilepath();
    } else {
        filepath.replace_filename(fs::path(".") += filepath.filename());
    }
    Util::clearExtensions(filepath);
    filepath += ".autosave.xopp";

    handler.setAutosaveMetadata(sourcePath, sourcePages, sourceMtimeSec);
    handler.prepareSave(doc, filepath);
    doc->unlock_shared();

    g_message("%s", FS(_F("Autosaving to {1}") % filepath.string()).c_str());

    std::string txErr;
    if (!handler.commitAtomicSaveTransaction(doc, filepath, nullptr, txErr)) {
        control->getUndoRedoHandler()->abandonAutosaveSnapshot(autosaveSnap);
        this->error = txErr;
        callAfterRun();
        return;
    }

    doc->lock();
    handler.updateDocumentInfo(doc);
    doc->unlock();

    control->getUndoRedoHandler()->confirmAutosaveSnapshot(autosaveSnap);
    control->setLastAutosaveFile(filepath);
}

auto AutosaveJob::getType() -> JobType { return JOB_TYPE_AUTOSAVE; }
