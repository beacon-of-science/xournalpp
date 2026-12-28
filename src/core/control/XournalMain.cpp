#include "XournalMain.h"

#include <algorithm>  // for copy, sort, max
#include <array>      // for array
#include <chrono>     // for time_point, duration, hours...
#include <clocale>    // for setlocale, LC_NUMERIC
#include <cstdio>     // for printf
#include <cstdlib>    // for exit, size_t
#include <exception>  // for exception
#include <iostream>   // for operator<<, endl, basic_...
#include <locale>     // for locale
#include <memory>     // for unique_ptr, allocator
#include <optional>   // for optional, nullopt
#include <sstream>    // for stringstream
#include <stdexcept>  // for runtime_error
#include <string>     // for string, basic_string
#include <vector>     // for vector

#include <gio/gio.h>      // for GApplication, G_APPLICATION
#include <glib-object.h>  // for G_CALLBACK, g_signal_con...
#include <glib.h>         // for GOptionEntry, gchar, G_O...
#include <libintl.h>      // for bindtextdomain, textdomain

#include "control/RecentManager.h"           // for RecentManager
#include "control/jobs/ExportParameters.h"   // for ExportBackgroundType
#include "control/jobs/XournalScheduler.h"   // for XournalScheduler
#include "control/settings/LatexSettings.h"  // for LatexSettings
#include "control/settings/Settings.h"       // for Settings
#include "control/settings/SettingsEnums.h"  // for ICON_THEME_COLOR, ICON_T...
#include "control/xojfile/LoadHandler.h"     // for LoadHandler
#include "control/xojfile/SaveHandler.h"     // for SaveHandler
#include "translate/AcpCliClient.h"          // for AcpCliClient
#include "translate/LocalAcademicStore.h"    // for LocalAcademicStore
#include "gui/GladeSearchpath.h"             // for GladeSearchpath
#include "gui/MainWindow.h"                  // for MainWindow
#include "gui/XournalView.h"                 // for XournalView
#include "model/Document.h"                  // for Document
#include "undo/EmergencySaveRestore.h"       // for EmergencySaveRestore
#include "undo/UndoRedoHandler.h"            // for UndoRedoHandler
#include "util/PathUtil.h"                   // for getConfigFolder, openFil...
#include "util/PlaceholderString.h"          // for PlaceholderString
#include "util/Util.h"                       // for execInUiThread
#include "util/VersionInfo.h"                // for getVersionInfo
#include "util/XojMsgBox.h"                  // for XojMsgBox
#include "util/i18n.h"                       // for _, FS, _F

#include "Control.h"       // for Control
#include "CrashHandler.h"  // for setEmergencyDocument, setEmergencySaveAllowed
#include "ExportHelper.h"  // for exportImg, exportPdf
#include "config-dev.h"    // for ERRORLOG_DIR
#include "config-git.h"    // for GIT_BRANCH, GIT_ORIGIN_O...
#include "config.h"        // for GETTEXT_PACKAGE, ENABLE_NLS
#include "filesystem.h"    // for path, operator/, exists

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#ifdef DELETE
#undef DELETE
#endif
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace {

/// Cross-process exclusive lock guarding `emergencysave.xopp` so a newly launched
/// instance never steals or deletes a backup belonging to another running instance.
class EmergencySaveLock {
public:
    EmergencySaveLock() = default;
    ~EmergencySaveLock() { release(); }
    EmergencySaveLock(const EmergencySaveLock&) = delete;
    EmergencySaveLock& operator=(const EmergencySaveLock&) = delete;

    bool tryAcquire(const fs::path& lockPath) {
        if (acquired) {
            return true;
        }
        if (lockPath.has_parent_path()) {
            Util::ensureFolderExists(lockPath.parent_path());
        }
#ifdef _WIN32
        HANDLE h = CreateFileW(lockPath.c_str(), GENERIC_READ | GENERIC_WRITE, 0 /* exclusive */, nullptr, OPEN_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            return false;
        }
        handle = h;
        acquired = true;
        return true;
#else
        int fd = ::open(lockPath.c_str(), O_CREAT | O_RDWR, 0600);
        if (fd < 0) {
            return false;
        }
        if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
            ::close(fd);
            return false;
        }
        this->fd = fd;
        acquired = true;
        return true;
#endif
    }

    bool isHeld() const { return acquired; }

    void release() noexcept {
        if (!acquired) {
            return;
        }
#ifdef _WIN32
        if (handle != nullptr) {
            CloseHandle(static_cast<HANDLE>(handle));
            handle = nullptr;
        }
#else
        if (fd >= 0) {
            ::flock(fd, LOCK_UN);
            ::close(fd);
            fd = -1;
        }
#endif
        acquired = false;
    }

private:
#ifdef _WIN32
    void* handle = nullptr;
#else
    int fd = -1;
#endif
    bool acquired = false;
};

constexpr auto APP_FLAGS =
        GApplicationFlags(G_APPLICATION_SEND_ENVIRONMENT | G_APPLICATION_NON_UNIQUE | G_APPLICATION_HANDLES_OPEN);

/// Configuration migration status.
enum class MigrateStatus {
    NotNeeded,  ///< No migration was needed.
    Success,    ///< Migration was carried out successfully.
    Failure,    ///< Migration failed. */
};

struct MigrateResult {
    MigrateStatus status{};
    std::string message;  ///< Any additional information about the migration status.
};

auto migrateSettings() -> MigrateResult;

void initResourcePath(GladeSearchpath* gladePath, const gchar* relativePathAndFile, bool failIfNotFound = true);

auto migrateSettings() -> MigrateResult {
    const fs::path newConfigPath = Util::getConfigFolder();

    if (!fs::exists(newConfigPath)) {
        const std::array oldPaths = {
                Util::getConfigFolder().parent_path() / "com.github.xournalpp.xournalpp",
                Util::getConfigFolder().parent_path() / "com.github.xournalpp.xournalpp.exe",
                Util::GFilename(g_get_home_dir()).toPath().value_or(fs::path()) / ".xournalpp",
        };
        for (auto const& oldPath: oldPaths) {
            if (!fs::is_directory(oldPath)) {
                continue;
            }
            g_message("Migrating configuration from %s to %s", oldPath.string().c_str(),
                      newConfigPath.string().c_str());
            Util::ensureFolderExists(newConfigPath.parent_path());
            try {
                fs::copy(oldPath, newConfigPath, fs::copy_options::recursive);
                constexpr auto msg = "Due to a recent update, Xournal++ has changed where its configuration files are "
                                     "stored.\nThey have been automatically copied from\n\t{1}\nto\n\t{2}";
                return {MigrateStatus::Success, FS(_F(msg) % oldPath.u8string() % newConfigPath.u8string())};
            } catch (const fs::filesystem_error& e) {
                constexpr auto msg =
                        "Due to a recent update, Xournal++ has changed where its configuration files are "
                        "stored.\nHowever, when attempting to copy\n\t{1}\nto\n\t{2}\nmigration failed:\n{3}";
                g_message("Migration failed: %s", e.what());
                return {MigrateStatus::Failure, FS(_F(msg) % oldPath.u8string() % newConfigPath.u8string() % e.what())};
            }
        }
    }
    return {MigrateStatus::NotNeeded, ""};
}

void deleteFile(const fs::path& file, GtkWindow* win) {
    std::error_code error;
    if (!SaveHandler::removeArchiveWithCompanions(file, &error)) {
        std::stringstream msg;
        msg << FS(_F("Failed to delete file: {1}") % file.u8string()) << std::endl;
        msg << error << std::endl << error.message() << std::endl;
        msg << FS(_F("Please delete the file manually"));
        XojMsgBox::showErrorToUser(win, msg.str());
    }
}

void removeEmergencyFilesSilently(const fs::path& file) {
    (void)SaveHandler::removeArchiveWithCompanions(file);
}

void cleanupOrphanEmergencyTempFiles(const fs::path& emergFile) {
    const fs::path journalPath = fs::path{emergFile} += ".xopptx";
    std::error_code jEc;
    const fs::file_status jSt = fs::symlink_status(journalPath, jEc);
    // Only clean orphan temp files when journal is strictly confirmed absent (no replay pending or probe error).
    if (jSt.type() != fs::file_type::not_found) {
        return;
    }
    const fs::path rawParent = emergFile.parent_path();
    const fs::path scanDir = rawParent.empty() ? fs::path(".") : rawParent;
    const std::string baseFn(char_cast(emergFile.filename().u8string()));
    if (baseFn.empty()) {
        return;
    }
    std::error_code dirEc;
    for (const auto& entry: fs::directory_iterator(scanDir, dirEc)) {
        if (dirEc) {
            break;
        }
        const std::string fn(char_cast(entry.path().filename().u8string()));
        if (!SaveHandler::isOwnedTempFilename(fn, baseFn)) {
            continue;
        }
        std::error_code stEc;
        const fs::file_status st = entry.symlink_status(stEc);
        if (stEc || !fs::is_regular_file(st)) {
            continue;
        }
        std::error_code rmEc;
        fs::remove(entry.path(), rmEc);
    }
}

void quarantineCorruptEmergencyFile(const fs::path& file) {
    // Never separate or quarantine an archive whose save transaction journal is pending replay.
    if (!SaveHandler::recoverPendingTransaction(file, nullptr)) {
        g_warning("Skipping quarantine for \"%s\" because save transaction replay is pending/failed.",
                  char_cast(file.u8string().c_str()));
        return;
    }

    const fs::path companionBgPdf = fs::path{file} += ".bg.pdf";
    const std::string baseFn(char_cast(file.filename().u8string()));
    const fs::path rawParentDir = file.parent_path();
    const fs::path parentDir = rawParentDir.empty() ? fs::path(".") : rawParentDir;

    std::vector<fs::path> companionPngs;
    {
        std::error_code dirErr;
        for (const auto& entry: fs::directory_iterator(parentDir, dirErr)) {
            if (dirErr) {
                g_warning("Failed to scan directory while quarantining \"%s\": %s",
                          char_cast(file.u8string().c_str()), dirErr.message().c_str());
                return;
            }
            const std::string fn(char_cast(entry.path().filename().u8string()));
            if (SaveHandler::isAttachedBgPngFilename(fn, baseFn)) {
                companionPngs.push_back(entry.path());
            }
        }
        if (dirErr) {
            g_warning("Directory iteration failed while quarantining \"%s\": %s",
                      char_cast(file.u8string().c_str()), dirErr.message().c_str());
            return;
        }
    }

    enum class ProbeOutcome { Free, Collision, Error };
    auto probeCandidate = [&](const fs::path& cand) -> ProbeOutcome {
        std::error_code ec;
        const fs::file_status st = fs::symlink_status(cand, ec);
        if (st.type() == fs::file_type::not_found) {
            return ProbeOutcome::Free;
        }
        if (ec) {
            g_warning("Failed to probe quarantine path \"%s\": %s", char_cast(cand.u8string().c_str()),
                      ec.message().c_str());
            return ProbeOutcome::Error;
        }
        return ProbeOutcome::Collision;
    };

    auto checkSuffix = [&](const std::string& suf) -> ProbeOutcome {
        const ProbeOutcome mainOut = probeCandidate(fs::path{file} += suf);
        if (mainOut != ProbeOutcome::Free) {
            return mainOut;
        }
        const ProbeOutcome bgOut = probeCandidate(fs::path{companionBgPdf} += suf);
        if (bgOut != ProbeOutcome::Free) {
            return bgOut;
        }
        for (const auto& png: companionPngs) {
            const ProbeOutcome pngOut = probeCandidate(fs::path{png} += suf);
            if (pngOut != ProbeOutcome::Free) {
                return pngOut;
            }
        }
        return ProbeOutcome::Free;
    };

    std::string suffix = ".corrupt";
    ProbeOutcome out = checkSuffix(suffix);
    if (out == ProbeOutcome::Error) {
        return;
    }
    if (out == ProbeOutcome::Collision) {
        const auto nowSec = std::chrono::duration_cast<std::chrono::seconds>(
                                    std::chrono::system_clock::now().time_since_epoch())
                                    .count();
        suffix = ".corrupt." + std::to_string(nowSec);
        out = checkSuffix(suffix);
        int seq = 1;
        constexpr int MAX_QUARANTINE_SEQ = 1024;
        while (out == ProbeOutcome::Collision && seq <= MAX_QUARANTINE_SEQ) {
            suffix = ".corrupt." + std::to_string(nowSec) + "." + std::to_string(seq++);
            out = checkSuffix(suffix);
        }
        if (out != ProbeOutcome::Free) {
            g_warning("Aborting quarantine for \"%s\": could not pick unique suffix safely.",
                      char_cast(file.u8string().c_str()));
            return;
        }
    }

    const fs::path corruptPath = fs::path{file} += suffix;
    std::error_code mvErr;
    fs::rename(file, corruptPath, mvErr);
    if (mvErr) {
        g_warning("Failed to quarantine corrupt emergency save \"%s\" to \"%s\": %s",
                  char_cast(file.u8string().c_str()), char_cast(corruptPath.u8string().c_str()),
                  mvErr.message().c_str());
        return;
    }
    g_warning("Quarantined corrupt emergency save \"%s\" to \"%s\"", char_cast(file.u8string().c_str()),
              char_cast(corruptPath.u8string().c_str()));

    std::error_code bgExistsErr;
    if (fs::exists(companionBgPdf, bgExistsErr) && !bgExistsErr) {
        const fs::path corruptBg = fs::path{companionBgPdf} += suffix;
        std::error_code bgMvErr;
        fs::rename(companionBgPdf, corruptBg, bgMvErr);
        if (bgMvErr) {
            g_warning("Failed to quarantine emergency companion PDF \"%s\" to \"%s\": %s",
                      char_cast(companionBgPdf.u8string().c_str()), char_cast(corruptBg.u8string().c_str()),
                      bgMvErr.message().c_str());
        }
    }
    for (const auto& png: companionPngs) {
        const fs::path corruptPng = fs::path{png} += suffix;
        std::error_code pngMvErr;
        fs::rename(png, corruptPng, pngMvErr);
        if (pngMvErr) {
            g_warning("Failed to quarantine emergency companion image \"%s\" to \"%s\": %s",
                      char_cast(png.u8string().c_str()), char_cast(corruptPng.u8string().c_str()),
                      pngMvErr.message().c_str());
        }
    }
}

enum class EmergencyProbeResult { Valid, EmptyOrZeroPage, Corrupt, Unreadable };

EmergencyProbeResult inspectEmergencySaveFile(const fs::path& file) {
    if (!SaveHandler::recoverPendingTransaction(file, nullptr)) {
        return EmergencyProbeResult::Unreadable;
    }
    std::error_code stErr;
    if (!fs::exists(file, stErr) || stErr) {
        return EmergencyProbeResult::Unreadable;
    }
    std::error_code szErr;
    const auto sz = fs::file_size(file, szErr);
    if (szErr) {
        return EmergencyProbeResult::Unreadable;
    }
    if (sz == 0) {
        return EmergencyProbeResult::EmptyOrZeroPage;
    }

    std::vector<std::string> probeErrors;
    LoadHandler probeLoader(&probeErrors);
    try {
        auto probedDoc = probeLoader.loadDocument(file);
        if (!probedDoc || probedDoc->getPageCount() == 0) {
            return EmergencyProbeResult::EmptyOrZeroPage;
        }
        return EmergencyProbeResult::Valid;
    } catch (const std::exception&) {
        if (probeLoader.isZeroPagesCleanStub()) {
            return EmergencyProbeResult::EmptyOrZeroPage;
        }
        // Distinguish permission/sharing errors from corrupt payloads so transient locks never destroy recovery files.
        FILE* fp =
#ifdef _WIN32
                _wfopen(file.c_str(), L"rb");
#else
                std::fopen(file.c_str(), "rb");
#endif
        if (!fp) {
            return EmergencyProbeResult::Unreadable;
        }
        std::fclose(fp);
        return EmergencyProbeResult::Corrupt;
    }
}

void checkForEmergencySave(Control* control, EmergencySaveLock& emergencyLock, std::weak_ptr<bool> aliveToken) {
    if (!emergencyLock.isHeld()) {
        // Another live Xournal++ instance owns the emergency save slot; never steal or delete its backup.
        return;
    }

    auto file = Util::getConfigFile("emergencysave.xopp");
    cleanupOrphanEmergencyTempFiles(file);

    if (!fs::exists(file)) {
        return;
    }

    const EmergencyProbeResult probe = inspectEmergencySaveFile(file);
    if (probe == EmergencyProbeResult::EmptyOrZeroPage) {
        g_message("Removing empty or zero-page emergency save \"%s\" silently.", char_cast(file.u8string().c_str()));
        removeEmergencyFilesSilently(file);
        return;
    }
    if (probe == EmergencyProbeResult::Corrupt) {
        quarantineCorruptEmergencyFile(file);
        return;
    }
    if (probe == EmergencyProbeResult::Unreadable) {
        return;
    }

    const std::string msg = _("Xournal++ crashed last time. Would you like to restore the last edited file?");
    enum { DELETE_FILE = 1, RESTORE_FILE };
    XojMsgBox::askQuestion(
            control->getGtkWindow(), _("Recovery file detected"), msg,
            {{_("Delete file"), DELETE_FILE}, {_("Restore file"), RESTORE_FILE}},
            [file = std::move(file), ctrl = control, aliveToken = std::move(aliveToken)](int response) mutable {
                auto alive = aliveToken.lock();
                if (!alive || !*alive) {
                    return;
                }
                if (response == DELETE_FILE) {
                    deleteFile(file, ctrl->getGtkWindow());
                } else if (response == RESTORE_FILE) {
                    bool keepRecoveryFile = false;
                    const bool ok = ctrl->restoreEmergencyDocument(file, &keepRecoveryFile);
                    if (ok) {
                        if (!keepRecoveryFile) {
                            removeEmergencyFilesSilently(file);
                        }
                    } else if (inspectEmergencySaveFile(file) == EmergencyProbeResult::Corrupt) {
                        // Never touch the currently open document on failed restore; quarantine broken file to stop loops.
                        quarantineCorruptEmergencyFile(file);
                    }
                }
            });
}

void throwIfMissingPdfFileName(const LoadHandler& loader) {
    if (!loader.getMissingPdfFilename().empty()) {
        throw std::runtime_error{
                FS(_F("The background file \"{1}\" could not be found. It might have been moved, renamed or deleted.") %
                   loader.getMissingPdfFilename().u8string())};
    }
}

auto loadDocumentOrExit(const fs::path& filename, ExportBackgroundType exportBackground) -> std::unique_ptr<Document> {
    try {
        LoadHandler loader;
        auto doc = loader.loadDocument(filename);

        if (exportBackground != EXPORT_BACKGROUND_NONE) {
            throwIfMissingPdfFileName(loader);
        }
        return doc;
    } catch (const std::exception& e) {
        std::cerr << FS(_F("Error loading document: {1}") % e.what()) << std::endl;
        std::exit(-2);  // Return error code for loading failure
    }
}

/**
 * @brief Export the input file as a bunch of image files (one per page)
 * @param infile Path to the input file
 * @param outfile Path to the output file(s)
 * @param range Page range to be parsed. If range=nullptr, exports the whole file
 * @param layerRange Layer range to be parsed. Will only export those layers, for every exported page.
 *                  If a number is too high for the number of layers on a given page, it is just ignored.
 *                  If range=nullptr, exports all layers.
 * @param pngDpi Set dpi for Png files. Non positive values are ignored
 * @param pngWidth Set the width for Png files. Non positive values are ignored
 * @param pngHeight Set the height for Png files. Non positive values are ignored
 * @param exportBackground If EXPORT_BACKGROUND_NONE, the exported image file has transparent background
 *
 *  The priority is: pngDpi overwrites pngWidth overwrites pngHeight
 *
 * @return 0 on success
 *
 * Calls std::exit(-2) on failure opening the input file and std::exit(-3) on export failure
 */
auto exportImg(fs::path infile, fs::path outfile, const char* range, const char* layerRange, int pngDpi, int pngWidth,
               int pngHeight, ExportBackgroundType exportBackground) -> int {
    auto doc = loadDocumentOrExit(infile, exportBackground);

    try {
        ExportHelper::exportImg(doc.get(), outfile, range, layerRange, pngDpi, pngWidth, pngHeight, exportBackground);
    } catch (const std::exception& e) {
        std::cerr << FS(_F("Error exporting image: {1}") % e.what()) << std::endl;
        std::exit(-3);  // Return error code for export failure
    }
    return 0;
}

/**
 * @brief Save a xopp-file with given pdf-background
 *
 * @param infile Path to the input .pdf file
 * @param outfile Path to the output .xopp file
 * @return int 0 on success
 *
 * Calls std::exit(-2) on failure reading the input file and std::exit(-3) on save failure
 */
auto saveDoc(fs::path infile, fs::path outfile) -> int {
    SaveHandler saver;
    auto handler = std::make_unique<DocumentHandler>();
    auto newDoc = std::make_unique<Document>(handler.get());
    const bool res = newDoc->readPdf(infile, /*initPages=*/true, false);
    if (!res) {
        std::cerr << FS(_F("Error reading PDF: {1}") % newDoc->getLastErrorMsg()) << std::endl;
        std::exit(-2);
    }
    const fs::path out = fs::absolute(outfile);
    saver.prepareSave(newDoc.get(), out);
    saver.saveTo(out);

    if (!saver.getErrorMessage().empty()) {
        std::cerr << FS(_F("Error saving document: {1}") % saver.getErrorMessage()) << std::endl;
        std::exit(-3);
    }
    return 0;
}

/**
 * @brief Export the input file as pdf
 * @param infile Path to the input file
 * @param outfile Path to the output file
 * @param layerRange Layer range to be parsed. Will only export those layers, for every exported page.
 *                  If a number is too high for the number of layers on a given page, it is just ignored.
 *                  If range=nullptr, exports all layers.
 * @param range Page range to be parsed. If range=nullptr, exports the whole file
 * @param exportBackground If EXPORT_BACKGROUND_NONE, the exported pdf file has white background
 * @param progressiveMode If true, then for each xournalpp page, instead of rendering one PDF page, the page layers are
 * rendered one by one to produce as many pages as there are layers.
 * @param backend The requested backend
 *
 * @return 0 on success
 *
 * Calls std::exit(-2) on failure opening the input file and std::exit(-3) on export failure
 */
auto exportPdf(fs::path infile, fs::path outfile, const char* range, const char* layerRange,
               ExportBackgroundType exportBackground, bool progressiveMode, PdfExportBackend backend) -> int {
    auto doc = loadDocumentOrExit(infile, exportBackground);

    try {
        ExportHelper::exportPdf(doc.get(), outfile, range, layerRange, exportBackground, progressiveMode, backend);
    } catch (const std::exception& e) {
        std::cerr << FS(_F("Error exporting PDF: {1}") % e.what()) << std::endl;
        std::exit(-3);  // Return error code for export failure
    }
    return 0;
}

struct XournalMainPrivate {
    XournalMainPrivate() = default;
    XournalMainPrivate(XournalMainPrivate&&) = delete;
    XournalMainPrivate(XournalMainPrivate const&) = delete;
    auto operator=(XournalMainPrivate&&) -> XournalMainPrivate = delete;
    auto operator=(XournalMainPrivate const&) -> XournalMainPrivate = delete;

    ~XournalMainPrivate() {
        if (alive) {
            *alive = false;
        }
        g_strfreev(optFilename);
        g_free(pdfFilename);
        g_free(imgFilename);
        g_free(docFilename);
    }

    gchar** optFilename{};  ///< Array of paths, in GFilename encoding
    gchar* pdfFilename{};   ///< Single path, in GFilename encoding
    gchar* imgFilename{};   ///< Single path, in GFilename encoding
    gchar* docFilename{};   ///< Single path, in GFilename encoding
    gboolean showVersion = false;
    int openAtPageNumber = 0;  // when no --page is used, the document opens at the page specified in the metadata file
    gchar* exportRange{};
    gchar* exportLayerRange{};
    int exportPngDpi = -1;
    int exportPngWidth = -1;
    int exportPngHeight = -1;
    gboolean exportNoBackground = false;
    gboolean exportNoRuling = false;
    gboolean progressiveMode = false;
    gboolean disableAudio = false;
    gboolean attachMode = false;
    gchar* exportPdfBackend{};
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);
    EmergencySaveLock emergencySaveLock;
    std::unique_ptr<GladeSearchpath> gladePath;
    std::unique_ptr<Control> control;
    std::unique_ptr<MainWindow> win;
};
using XMPtr = XournalMainPrivate*;

/// Checks for input method compatibility and ensures it
void ensure_input_model_compatibility() {
    const char* imModule = g_getenv("GTK_IM_MODULE");
    if (imModule != nullptr) {
        const std::string imModuleString{imModule};
        if (imModuleString == "xim") {
            g_warning("Unsupported input method: %s", imModule);
        }
    }
}

/**
 * Find a file in a resource folder, and return the resource folder path
 * Return an empty string, if the folder was not found
 */
auto findResourcePath(const fs::path& searchFile) -> fs::path {
    auto search_for = [&searchFile](fs::path start) -> std::optional<fs::path> {
        constexpr auto* postfix = "share/xournalpp";
        /// 1. relative install
        /// 2. windows install
        /// 3. build dir
        for (int i = 0; i < 3; ++i, start = start.parent_path()) {
            if (auto target = start / searchFile; fs::exists(target)) {
                return target.parent_path();
            }

            if (auto folder = start / postfix / searchFile; fs::exists(folder)) {
                return folder.parent_path();
            }
        }
        return std::nullopt;
    };
    /*    /// relative execution path
        if (auto path = search_for(fs::path{}); path) {
            return *path;
        }*/
    /// real execution path
    if (auto path = search_for(Util::getExePath().parent_path()); path) {
        return *path;
    }
    // Not found
    return {};
}

void initResourcePath(GladeSearchpath* gladePath, const gchar* relativePathAndFile, bool failIfNotFound) {
    auto uiPath = findResourcePath(relativePathAndFile);  // i.e.  relativePathAndFile = "ui/about.glade"

    if (!uiPath.empty()) {
        gladePath->addSearchDirectory(uiPath);
        return;
    }

    // -----------------------------------------------------------------------

    fs::path p = Util::getDataPath();
    p /= relativePathAndFile;

    if (fs::exists(p)) {
        gladePath->addSearchDirectory(p.parent_path());
        return;
    }

    std::string msg =
            FS(_F("<span foreground='red' size='x-large'>Missing the needed UI file:\n<b>{1}</b></span>\nCould "
                  "not find them at any location.\n  Not relative\n  Not in the Working Path\n  Not in {2}") %
               relativePathAndFile % Util::getDataPath().u8string());

    if (!failIfNotFound) {
        msg += _("\n\nWill now attempt to run without this file.");
        XojMsgBox::showErrorToUser(nullptr, msg);
    } else {
        XojMsgBox::showErrorAndQuit(msg, 12);
    }
}

/// Returns true if there was no window (and thus a window was just created)
bool ensureWindow(GApplication* application, XMPtr app_data) {
    if (!app_data->win) {
        ensure_input_model_compatibility();
        const MigrateResult migrateResult = migrateSettings();

        app_data->gladePath = std::make_unique<GladeSearchpath>();
        initResourcePath(app_data->gladePath.get(), "ui/about.glade");
        initResourcePath(app_data->gladePath.get(), "ui/xournalpp.css", false);
        initResourcePath(app_data->gladePath.get(), "ui/toolbar.ini", false);

        app_data->control = std::make_unique<Control>(application, app_data->gladePath.get());

        auto& globalLatexTemplatePath = app_data->control->getSettings()->latexSettings.globalTemplatePath;
        if (globalLatexTemplatePath.empty()) {
            globalLatexTemplatePath = findResourcePath("resources/") / "default_template.tex";
            g_message("Using default latex template in %s", globalLatexTemplatePath.string().c_str());
            app_data->control->getSettings()->save();
        }

        app_data->win = std::make_unique<MainWindow>(app_data->gladePath.get(), app_data->control.get(),
                                                     GTK_APPLICATION(application));
        app_data->control->initWindow(app_data->win.get(), app_data->disableAudio);
        app_data->win->populate(app_data->gladePath.get());

        gtk_application_set_menubar(GTK_APPLICATION(application), app_data->win->getMenuModel());
        // Do we want stuff in gtk_application_set_app_menu?

        gtk_application_add_window(GTK_APPLICATION(application), GTK_WINDOW(app_data->win->getWindow()));

        app_data->win->show(nullptr);

        const bool lockHeld = app_data->emergencySaveLock.tryAcquire(Util::getConfigFile("emergencysave.lock"));
        setEmergencySaveAllowed(lockHeld);

        if (migrateResult.status != MigrateStatus::NotNeeded) {
            XojMsgBox::showErrorToUser(app_data->control->getGtkWindow(), migrateResult.message);
        }

        app_data->control->getScheduler()->start();

        return true;
    } else {
        app_data->win->show(nullptr);  // Bring the window forward
        return false;
    }
}

///  Tries to open a file, asking to save any pre-existing opened file first
void tryOpeningFile(XMPtr app_data, fs::path p) {
    try {
        if (fs::exists(p)) {
            app_data->control->openFile(p);
        } else {
            const std::string msg = FS(_F("File {1} does not exist.") % p.u8string());
            XojMsgBox::showErrorToUser(GTK_WINDOW(app_data->win->getWindow()), msg);
        }
    } catch (const fs::filesystem_error& e) {
        const std::string msg = FS(_F("Filesystem error: {1}\n"
                                      "Sorry, Xournal++ cannot open the file: {2}\n"
                                      "Consider copying the file to a local directory.") %
                                   e.what() % p.u8string());
        XojMsgBox::showErrorToUser(GTK_WINDOW(app_data->win->getWindow()), msg);
    }
}

/// The first time we open a file
void openFirstFile(XMPtr app_data, fs::path p) {
    std::weak_ptr<bool> aliveToken = app_data->alive;
    app_data->control->openFileWithoutSavingTheCurrentDocument(
            std::move(p), app_data->attachMode, app_data->openAtPageNumber - 1,
            [app_data, aliveToken = std::move(aliveToken)](bool) {
                auto alive = aliveToken.lock();
                if (!alive || !*alive || !app_data->control) {
                    return;
                }
                checkForEmergencySave(app_data->control.get(), app_data->emergencySaveLock, aliveToken);
            });
}

void on_activate(GApplication* application, XMPtr app_data) {
    g_debug("XournalMain::on_activate");
    if (ensureWindow(application, app_data)) {
        // The app was just opened: open the most recent file or an empty file
        fs::path p;
        if (app_data->control->getSettings()->isAutoloadMostRecent()) {
            if (auto most_recent = RecentManager::getMostRecent(); most_recent) {
                if (auto opt = Util::fromUri(gtk_recent_info_get_uri(most_recent.get()))) {
                    if (std::error_code err; fs::exists(opt.value(), err)) {
                        p = std::move(opt.value());
                    } else {
                        if (err) {
                            g_warning("Failed to determine if recent path exists \"%s\": %s",
                                      char_cast(opt->u8string().c_str()), err.message().c_str());
                        } else {
                            g_warning("Tried to open the most recent file but it no longer exists:\n\"%s\"",
                                      char_cast(opt->u8string().c_str()));
                        }
                    }
                }
            }
        }
        openFirstFile(app_data, std::move(p));
    }
}

gint on_command_line(GApplication*, GApplicationCommandLine*, XMPtr) {
    g_message("XournalMain::on_command_line: This should never happen, please file a bugreport with a detailed "
              "description how to reproduce this message");
    // Todo: implement this, if someone files the bug report
    return 0;
}

void on_open_files(GApplication* application, gpointer f, gint numFiles, gchar* hint, XMPtr app_data) {
    g_debug("XournalMain::on_open_files");
    fs::path p;
    if (numFiles <= 0 || f == nullptr) {
        g_warning("XournalMain::on_open_files called without files...");
    } else {
        p = Util::fromGFile(static_cast<GFile**>(f)[0]);
        try {
            p = fs::absolute(p);
        } catch (const fs::filesystem_error& e) {
            g_warning("Unable to convert path %s to absolute path: %s", char_cast(p.u8string().c_str()), e.what());
        }
    }

    if (ensureWindow(application, app_data)) {
        // The app was just opened
        openFirstFile(app_data, std::move(p));
    } else {
        tryOpeningFile(app_data, std::move(p));
    }

    // Warn the user of ignored files... After the call to ensureWindow()
    if (numFiles != 1) {
        const std::string msg = _("Sorry, Xournal++ can only open one file at once.\nOthers are ignored.");
        XojMsgBox::showErrorToUser(GTK_WINDOW(app_data->win->getWindow()), msg);
    }
}

void on_startup(GApplication*, XMPtr) { g_debug("XournalMain::on_startup"); }

auto on_handle_local_options(GApplication* app, GVariantDict*, XMPtr app_data) -> gint {
    g_debug("XournalMain::on_handle_local_options");
    XournalMain::initLocalisation();

    auto print_version = [&] { std::cout << xoj::util::getVersionInfo() << std::endl; };

    auto exec_guarded = [&](auto&& fun, auto&& s) {
        try {
            return fun();
        } catch (const std::exception& e) {
            std::cerr << "Error: " << e.what() << std::endl;
            std::cerr << "In: " << s << std::endl;
            print_version();
            return (1);
        } catch (...) {
            std::cerr << "Error: Unknown exception" << std::endl;
            std::cerr << "In: " << s << std::endl;
            print_version();
            return (1);
        }
    };

    if (app_data->showVersion) {
        print_version();
        return (0);
    }

    if (app_data->pdfFilename && app_data->optFilename && *app_data->optFilename) {
        return exec_guarded(
                [&] {
                    return exportPdf(
                            Util::fromGFilename(*app_data->optFilename), Util::fromGFilename(app_data->pdfFilename),
                            app_data->exportRange, app_data->exportLayerRange,
                            app_data->exportNoBackground ? EXPORT_BACKGROUND_NONE :
                            app_data->exportNoRuling     ? EXPORT_BACKGROUND_UNRULED :
                                                           EXPORT_BACKGROUND_ALL,
                            app_data->progressiveMode, PdfExportBackend::fromString(app_data->exportPdfBackend));
                },
                "exportPdf");
    }
    if (app_data->imgFilename && app_data->optFilename && *app_data->optFilename) {
        return exec_guarded(
                [&] {
                    return exportImg(Util::fromGFilename(*app_data->optFilename),
                                     Util::fromGFilename(app_data->imgFilename), app_data->exportRange,
                                     app_data->exportLayerRange, app_data->exportPngDpi, app_data->exportPngWidth,
                                     app_data->exportPngHeight,
                                     app_data->exportNoBackground ? EXPORT_BACKGROUND_NONE :
                                     app_data->exportNoRuling     ? EXPORT_BACKGROUND_UNRULED :
                                                                    EXPORT_BACKGROUND_ALL);
                },
                "exportImg");
    }
    if (app_data->docFilename && app_data->optFilename && *app_data->optFilename) {
        return exec_guarded(
                [&] {
                    return saveDoc(Util::fromGFilename(*app_data->optFilename),
                                   Util::fromGFilename(app_data->docFilename));
                },
                "saveDocument");
    }

    /*
     * See https://docs.gtk.org/gio/method.Application.add_main_option_entries.html
     *
     * Quote: If GApplication::handle-local-options needs to see the list of filenames, then the use of
     * G_OPTION_REMAINING is recommended. If arg_data is NULL then G_OPTION_REMAINING can be used as a key into the
     * options dictionary. If you do use G_OPTION_REMAINING then you need to handle these arguments for yourself because
     * once they are consumed, they will no longer be visible to the default handling (which treats them as filenames to
     * be opened).
     */
    if (app_data->optFilename && *app_data->optFilename) {
        // We need to register the app for g_application_open() to work
        if (GError* err = nullptr; !g_application_register(app, nullptr, &err)) {
            g_warning("Failed to register app: %s", err->message);
            g_error_free(err);
            return -1;  // Let's see what the default handler manages to do...
        }
        unsigned int n = g_strv_length(app_data->optFilename);
        GFile** files = g_new(GFile*, n);

        for (unsigned int i = 0; i < n; i++) {
            files[i] = g_file_new_for_path(app_data->optFilename[i]);
        }

        g_application_open(app, files, as_signed(n), "");

        for (unsigned int i = 0; i < n; i++) {
            g_object_unref(files[i]);
        }
        g_free(files);
        return 0;
    }

    return -1;
}

void on_shutdown(GApplication*, XMPtr app_data) {
    if (app_data->alive) {
        *app_data->alive = false;
    }
    if (app_data->win) {
        xoj_assert(app_data->control);
        app_data->control->saveSettings();
        app_data->win->getXournal()->clearSelection();
        app_data->control->getScheduler()->stop();
    }
}

void initInternationalization() {
#ifdef ENABLE_NLS
    fs::path localeDir = Util::getGettextFilepath(Util::getLocalePath());

#ifdef _WIN32
    wbindtextdomain(GETTEXT_PACKAGE, localeDir.wstring().c_str());
#else
    bindtextdomain(GETTEXT_PACKAGE, char_cast(localeDir.u8string().c_str()));
#endif

    textdomain(GETTEXT_PACKAGE);
    bind_textdomain_codeset(GETTEXT_PACKAGE, "UTF-8");
#endif  // ENABLE_NLS
}

}  // namespace


void XournalMain::initLocalisation() {
    // Not working on GNU g++(ucrt64) for Windows! Only working on Linux/macOS and with msvc
    try {
        std::locale::global(std::locale(""));  // "" - system default locale
    } catch (const std::runtime_error& e) {
        g_warning("XournalMain: System default locale could not be set.\n - Caused by: %s\n - Note that it is not "
                  "supported to set the locale using mingw-w64-ucrt on windows.\n - This could be solved by compiling "
                  "xournalpp with msvc",
                  e.what());
    }

    /**
     * Force numbers to be printed out and parsed by C libraries (cairo) in the "classic" locale.
     * This avoids issue with tags when exporting to PDF, see #3551
     * Must be kept after the call to std::locale::global() so it is not overridden.
     */
    setlocale(LC_NUMERIC, "C");

    try {
        std::cout.imbue(std::locale());
    } catch (const std::runtime_error& e) {
        g_warning("Failed to imbue cout with locale: %s", e.what());
    }
}

auto XournalMain::run(int argc, char** argv) -> int {
    initInternationalization();

    XournalMainPrivate app_data;
    GtkApplication* app = gtk_application_new("com.github.xournalpp.xournalpp", APP_FLAGS);
    g_object_set(G_OBJECT(app), "register-session", true, nullptr);  // Needed for opening files on MacOS from Finder
    g_set_prgname("com.github.xournalpp.xournalpp");
    g_signal_connect(app, "activate", G_CALLBACK(&on_activate), &app_data);
    g_signal_connect(app, "command-line", G_CALLBACK(&on_command_line), &app_data);
    g_signal_connect(app, "open", G_CALLBACK(&on_open_files), &app_data);
    g_signal_connect(app, "startup", G_CALLBACK(&on_startup), &app_data);
    g_signal_connect(app, "shutdown", G_CALLBACK(&on_shutdown), &app_data);
    g_signal_connect(app, "handle-local-options", G_CALLBACK(&on_handle_local_options), &app_data);

    std::array options = {GOptionEntry{"page", 'n', 0, G_OPTION_ARG_INT, &app_data.openAtPageNumber,
                                       _("Jump to Page (first Page: 1)"), "N"},
                          GOptionEntry{G_OPTION_REMAINING, 0, 0, G_OPTION_ARG_FILENAME_ARRAY, &app_data.optFilename,
                                       "<input>", nullptr},
                          GOptionEntry{"version", 0, 0, G_OPTION_ARG_NONE, &app_data.showVersion,
                                       _("Get version of xournalpp"), nullptr},
                          GOptionEntry{"disable-audio", 0, 0, G_OPTION_ARG_NONE, &app_data.disableAudio,
                                       _("Disable audio for this session"), nullptr},
                          GOptionEntry{"attach-mode", 0, 0, G_OPTION_ARG_NONE, &app_data.attachMode,
                                       _("Open PDF in attach mode\n"
                                         "                                       Ignored if no PDF file is specified."),
                                       nullptr},
                          GOptionEntry{"save", 's', 0, G_OPTION_ARG_FILENAME, &app_data.docFilename,
                                       _("Save xopp-file with the background PDF specified as FILE"), "XOPPFILE"},
                          GOptionEntry{nullptr}};  // Must be terminated by a nullptr. See gtk doc
    g_application_add_main_option_entries(G_APPLICATION(app), options.data());

    std::string pdfbackendMessage =
            FS(_F("Use the provided backend for PDF exports.\n"
                  "                                       Available backends: {1}\n"
                  "                                       No effect without -p/--create-pdf=foo.pdf") %
               PdfExportBackend::listAvailableBackends());
    /**
     * Export related options
     */
    std::array exportOptions = {
            GOptionEntry{"create-pdf", 'p', G_OPTION_FLAG_IN_MAIN, G_OPTION_ARG_FILENAME, &app_data.pdfFilename,
                         _("Export FILE as PDF"), "PDFFILE"},
            GOptionEntry{
                    "create-img", 'i', G_OPTION_FLAG_IN_MAIN, G_OPTION_ARG_FILENAME, &app_data.imgFilename,
                    _("Export FILE as image files (one per page)\n"
                      "                                       Guess the output format from the extension of IMGFILE\n"
                      "                                       Supported formats: .png, .svg"),
                    "IMGFILE"},
            GOptionEntry{
                    "export-no-background", 0, 0, G_OPTION_ARG_NONE, &app_data.exportNoBackground,
                    _("Export without background\n"
                      "                                       The exported file has transparent or white background,\n"
                      "                                       depending on what its format supports\n"),
                    0},
            GOptionEntry{"export-no-ruling", 0, 0, G_OPTION_ARG_NONE, &app_data.exportNoRuling,
                         _("Export without ruling\n"
                           "                                       The exported file has no paper ruling\n"),
                         0},
            GOptionEntry{
                    "export-layers-progressively", 0, 0, G_OPTION_ARG_NONE, &app_data.progressiveMode,
                    _("Export layers progressively\n"
                      "                                       In PDF export, Render layers progressively one by one.\n"
                      "                                       This results in N export pages per page with N layers,\n"
                      "                                       building up the layer stack progressively.\n"
                      "                                       The resulting PDF file can be used for a "
                      "presentation.\n"),
                    0},
            GOptionEntry{
                    "export-range", 0, 0, G_OPTION_ARG_STRING, &app_data.exportRange,
                    _("Only export the pages specified by RANGE (e.g. \"2-3,5,7-\")\n"
                      "                                       No effect without -p/--create-pdf or -i/--create-img"),
                    "RANGE"},
            GOptionEntry{
                    "export-layer-range", 0, 0, G_OPTION_ARG_STRING, &app_data.exportLayerRange,
                    _("Only export the layers specified by RANGE (e.g. \"2-3,5,7-\")\n"
                      "                                       No effect without -p/--create-pdf or -i/--create-img"),
                    "RANGE"},
            GOptionEntry{"export-png-dpi", 0, 0, G_OPTION_ARG_INT, &app_data.exportPngDpi,
                         _("Set DPI for PNG exports. Default is 300\n"
                           "                                       No effect without -i/--create-img=foo.png"),
                         "N"},
            GOptionEntry{"export-png-width", 0, 0, G_OPTION_ARG_INT, &app_data.exportPngWidth,
                         _("Set page width for PNG exports\n"
                           "                                       No effect without -i/--create-img=foo.png\n"
                           "                                       Ignored if --export-png-dpi is used"),
                         "N"},
            GOptionEntry{"export-png-height", 0, 0, G_OPTION_ARG_INT, &app_data.exportPngHeight,
                         _("Set page height for PNG exports\n"
                           "                                       No effect without -i/--create-img=foo.png\n"
                           "                                       Ignored if --export-png-dpi or --export-png-width "
                           "is used"),
                         "N"},
            GOptionEntry{"export-pdf-backend", 0, 0, G_OPTION_ARG_STRING, &app_data.exportPdfBackend,
                         pdfbackendMessage.c_str(), "BACKEND"},
            GOptionEntry{nullptr}};  // Must be terminated by a nullptr. See gtk doc
    GOptionGroup* exportGroup = g_option_group_new("export", _("Advanced export options"),
                                                   _("Display advanced export options"), nullptr, nullptr);
    g_option_group_add_entries(exportGroup, exportOptions.data());
    g_application_add_option_group(G_APPLICATION(app), exportGroup);

    auto rv = g_application_run(G_APPLICATION(app), argc, argv);
    setEmergencySaveAllowed(false);
    setEmergencyDocument(nullptr);
    if (app_data.alive) {
        *app_data.alive = false;
    }
    app_data.win.reset();
    if (app_data.control) {
        app_data.control->clearWindowPtr();
    }
    app_data.control.reset();
    app_data.emergencySaveLock.release();
    AcademicTranslate::AcpCliClient::instance().shutdown();
    AcademicTranslate::LocalAcademicStore::instance().shutdownForExit();
    g_object_unref(app);
    return rv;
}
