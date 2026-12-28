#include "CrashHandler.h"

#include <atomic>
#include <chrono>
#include <csignal>
#include <iostream>
#include <string>
#include <thread>

#include "control/xojfile/SaveHandler.h"  // for SaveHandler
#include "model/Document.h"               // for Document
#include "util/PathUtil.h"
#include "util/Stacktrace.h"
#include "util/VersionInfo.h"

#include "filesystem.h"  // for path

static std::atomic<Document*> document = nullptr;
static std::atomic<bool> emergencySaveAllowed = false;
static std::atomic<int> activeEmergencySaves = 0;
static std::atomic<int> alreadyCrashed = 0;

extern "C" void forceClose(int sig) {
    g_warning("Force close requested with signal %i", sig);
    emergencySave();
    exit(1);
}

void setEmergencyDocument(Document* doc) {
    document.store(doc, std::memory_order_seq_cst);
    if (doc == nullptr) {
        // Fence against any in-flight emergencySave() reading the document before clearDocument()/delete.
        while (activeEmergencySaves.load(std::memory_order_acquire) > 0) {
            std::this_thread::yield();
        }
    }
}

void setEmergencySaveAllowed(bool allowed) { emergencySaveAllowed.store(allowed, std::memory_order_release); }

void emergencySave() {
    struct ActiveGuard {
        ActiveGuard() { activeEmergencySaves.fetch_add(1, std::memory_order_seq_cst); }
        ~ActiveGuard() { activeEmergencySaves.fetch_sub(1, std::memory_order_release); }
    } activeGuard;

    Document* doc = document.load(std::memory_order_seq_cst);
    if (!doc || !emergencySaveAllowed.load(std::memory_order_acquire)) {
        return;
    }
    // Non-blocking shared lock prevents deadlocking when faulting under an exclusive write lock
    // and guarantees a consistent page list while serializing.
    if (!doc->try_lock_shared()) {
        return;
    }
    struct UnlockSharedGuard {
        Document* d;
        ~UnlockSharedGuard() { d->unlock_shared(); }
    } unlockGuard{doc};

    const size_t pageCount = doc->getPageCount();
    if (pageCount == 0) {
        return;
    }

    std::cerr << "Trying to emergency save the current open document..." << std::endl;

    auto const& filepath = Util::getConfigFile("emergencysave.xopp");

    const fs::path srcPath = doc->getFilepath();
    int64_t srcMtimeSec = 0;
    if (!srcPath.empty()) {
        std::error_code mtimeErr;
        const auto wt = fs::last_write_time(srcPath, mtimeErr);
        if (!mtimeErr) {
            // Convert file_clock to Unix epoch seconds (MinGW libstdc++ file_clock epoch is year 2174, yielding negative values).
            const auto sysTime = std::chrono::time_point_cast<std::chrono::seconds>(
                    wt - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
            srcMtimeSec = static_cast<int64_t>(sysTime.time_since_epoch().count());
        }
    }

    SaveHandler handler;
    handler.setDeferAttachments(true);
    handler.setCallerHoldsDocReadLock(true);
    handler.setAutosaveMetadata(srcPath, pageCount, srcMtimeSec);
    handler.prepareSave(doc, filepath);
    if (handler.getVisitedPageCount() == 0 || !handler.getErrorMessage().empty()) {
        std::cerr << "Error: " << (handler.getErrorMessage().empty() ? "No pages serialized" : handler.getErrorMessage())
                  << std::endl;
        return;
    }

    std::string txErr;
    if (!handler.commitAtomicSaveTransaction(doc, filepath, nullptr, txErr)) {
        std::cerr << "Error: " << txErr << std::endl;
    } else {
        std::cerr << "Successfully saved document to \"" << char_cast(filepath.u8string()) << "\"" << std::endl;
    }
}


/// Print a backtrace and try to make an emergency save
extern "C" void crashHandler(int sig) {
    int crash = ++alreadyCrashed;

    std::cerr << "\n\n\n*************************************************************************\n\n";
    std::cerr << "[Crash Handler] Crashed " << crash << " time(s) with signal " << sig << std::endl;
    if (crash == 1) {  // Avoid a loop in case we crash again on emergencySave()
        std::cerr << xoj::util::getVersionInfo() << std::endl;

        std::cerr << "\nTry to get a stacktrace...\n";

        Stacktrace::printStacktrace(std::cerr);
        std::cerr << std::endl;

        emergencySave();
    }

#ifdef __unix__
    // Forward the signal for the system's default handling - we may get a coredump
    std::signal(sig, SIG_DFL);
    kill(getpid(), sig);
#endif

    exit(crash);
}

void installCrashHandlers() {
    std::signal(SIGTERM, forceClose);
    std::signal(SIGINT, forceClose);
    std::signal(SIGSEGV, crashHandler);
    std::signal(SIGFPE, crashHandler);
    std::signal(SIGILL, crashHandler);
    std::signal(SIGABRT, crashHandler);
#ifdef SIGTRAP
    std::signal(SIGTRAP, crashHandler);
#endif
}
