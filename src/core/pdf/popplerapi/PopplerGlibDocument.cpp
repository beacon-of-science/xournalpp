#include "PopplerGlibDocument.h"

#include <fstream>   // for ifstream
#include <memory>    // for make_shared, unique_ptr
#include <optional>  // for optional

#include <poppler-document.h>  // for poppler_document_get_n_...

#include "util/PathUtil.h"  // for toUri

#include "PopplerGlibPage.h"                  // for PopplerGlibPage
#include "PopplerGlibPageBookmarkIterator.h"  // for PopplerGlibPageBookmark...
#include "filesystem.h"                       // for path

#ifdef _WIN32
#include <algorithm>
#include <cctype>
#include <mutex>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef PSAPI_VERSION
#define PSAPI_VERSION 2
#endif
#include <windows.h>
#include <psapi.h>
#ifdef DELETE
#undef DELETE
#endif
#ifdef ERROR
#undef ERROR
#endif
#endif

class XojPdfBookmarkIterator;

using std::string;

namespace {
#ifdef _WIN32
void ensureWin32PopplerBaseFontsInitialized() {
    static std::once_flag onceFlag;
    std::call_once(onceFlag, []() {
        // Resolve gsfonts directory containing StandardSymbolsPS.otf for Poppler Base-14 Symbol/ZapfDingbats.
        std::vector<wchar_t> exePathBuf(32768, L'\0');
        DWORD pathLen = GetModuleFileNameW(nullptr, exePathBuf.data(), static_cast<DWORD>(exePathBuf.size()));
        std::vector<fs::path> candidates;
        if (pathLen > 0 && pathLen < exePathBuf.size()) {
            fs::path exeDir = fs::path(std::wstring(exePathBuf.data(), pathLen)).parent_path();
            candidates.push_back(exeDir.parent_path() / "share" / "fonts" / "gsfonts");
            candidates.push_back(exeDir / "share" / "fonts" / "gsfonts");
        }
        candidates.emplace_back("D:/msys64/ucrt64/share/fonts/gsfonts");

        fs::path gsfontsDir;
        for (const auto& cand: candidates) {
            std::error_code ec;
            if (fs::exists(cand / "StandardSymbolsPS.otf", ec)) {
                gsfontsDir = cand;
                break;
            }
        }
        if (gsfontsDir.empty()) {
            g_warning("Poppler base14 gsfonts directory not found; unembedded Symbol glyphs may be missing.");
            return;
        }

        // Convert to UTF-8 (Poppler on Windows expects UTF-8 in all const char* file APIs).
        const auto u8Dir = gsfontsDir.u8string();
        std::string dirStr(reinterpret_cast<const char*>(u8Dir.data()), u8Dir.size());

        // Find the loaded core libpoppler-*.dll (excluding glib/cpp/qt wrappers).
        HANDLE proc = GetCurrentProcess();
        std::vector<HMODULE> mods(512);
        DWORD needed = 0;
        if (!EnumProcessModules(proc, mods.data(), static_cast<DWORD>(mods.size() * sizeof(HMODULE)), &needed)) {
            return;
        }
        const size_t count = std::min<size_t>(mods.size(), needed / sizeof(HMODULE));
        HMODULE popplerMod = nullptr;
        for (size_t i = 0; i < count; ++i) {
            wchar_t nameBuf[MAX_PATH] = {};
            if (GetModuleBaseNameW(proc, mods[i], nameBuf, MAX_PATH) == 0) {
                continue;
            }
            std::string lower;
            for (wchar_t* p = nameBuf; *p != L'\0'; ++p) {
                lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(*p))));
            }
            if (lower.rfind("libpoppler-", 0) == 0 && lower.find("glib") == std::string::npos &&
                lower.find("cpp") == std::string::npos && lower.find("qt") == std::string::npos) {
                popplerMod = mods[i];
                break;
            }
        }
        if (!popplerMod) {
            return;
        }

        auto* gpUniquePtr = reinterpret_cast<void**>(GetProcAddress(popplerMod, "globalParams"));
        using SetupBaseFontsFn = void (*)(void*, const char*);
        auto setupBaseFonts =
                reinterpret_cast<SetupBaseFontsFn>(GetProcAddress(popplerMod, "_ZN12GlobalParams14setupBaseFontsEPKc"));
        if (!gpUniquePtr || !*gpUniquePtr || !setupBaseFonts) {
            return;
        }

        // Must run right after GlobalParamsIniter constructs globalParams and before first poppler_page_render.
        setupBaseFonts(*gpUniquePtr, dirStr.c_str());
    });
}
#else
inline void ensureWin32PopplerBaseFontsInitialized() {}
#endif
}  // namespace

PopplerGlibDocument::PopplerGlibDocument(): mutex(std::make_shared<std::recursive_mutex>()) {}

PopplerGlibDocument::PopplerGlibDocument(const PopplerGlibDocument& doc): document(doc.document), mutex(doc.mutex) {
    if (mutex) {
        std::lock_guard<std::recursive_mutex> guard(*mutex);
        if (document) {
            g_object_ref(document);
        }
    } else if (document) {
        g_object_ref(document);
    }
}

PopplerGlibDocument::~PopplerGlibDocument() {
    if (mutex) {
        std::lock_guard<std::recursive_mutex> guard(*mutex);
        if (document) {
            g_object_unref(document);
            document = nullptr;
        }
    } else if (document) {
        g_object_unref(document);
        document = nullptr;
    }
}

void PopplerGlibDocument::assign(XojPdfDocumentInterface* doc) {
    auto* popplerdoc = dynamic_cast<PopplerGlibDocument*>(doc);
    if (!popplerdoc) {
        return;
    }
    auto newMutex = popplerdoc->mutex ? popplerdoc->mutex : std::make_shared<std::recursive_mutex>();
    if (mutex) {
        std::lock_guard<std::recursive_mutex> guard(*mutex);
        if (document) {
            g_object_unref(document);
            document = nullptr;
        }
    } else if (document) {
        g_object_unref(document);
        document = nullptr;
    }

    {
        std::lock_guard<std::recursive_mutex> guard(*newMutex);
        document = popplerdoc->document;
        if (document) {
            g_object_ref(document);
        }
    }

    mutex = newMutex;
}

auto PopplerGlibDocument::equals(XojPdfDocumentInterface* doc) const -> bool {
    return document == (dynamic_cast<PopplerGlibDocument*>(doc))->document;
}

auto PopplerGlibDocument::save(fs::path const& file, GError** error) const -> bool {
    if (!mutex) {
        return false;
    }
    std::lock_guard<std::recursive_mutex> guard(*mutex);
    if (document == nullptr) {
        return false;
    }

    auto uri = Util::toUri(file);
    if (!uri) {
        return false;
    }
    return poppler_document_save(document, uri->c_str(), error);
}

auto PopplerGlibDocument::load(fs::path const& file, string password, GError** error) -> bool {
    // Load small/normal PDFs (<= 256 MiB) into memory first so Windows does not hold an open file lock
    // that conflicts with in-place atomic PDF saving.
    std::error_code ec;
    const auto fsize = fs::file_size(file, ec);
    constexpr std::uintmax_t kMaxInMemPdfBytes = 256ULL * 1024ULL * 1024ULL;
    if (!ec && fsize > 0 && fsize <= kMaxInMemPdfBytes) {
        std::ifstream ifs(file, std::ios::binary);
        if (ifs) {
            auto buf = std::make_unique<std::string>(static_cast<size_t>(fsize), '\0');
            if (ifs.read(buf->data(), static_cast<std::streamsize>(fsize))) {
                GError* memErr = nullptr;
                if (this->load(std::move(buf), password, &memErr)) {
                    return true;
                }
                if (memErr) {
                    g_error_free(memErr);
                }
            }
        }
    }

    auto uri = Util::toUri(file);
    if (!uri) {
        return false;
    }

    if (!mutex) {
        mutex = std::make_shared<std::recursive_mutex>();
    }
    std::lock_guard<std::recursive_mutex> guard(*mutex);

    if (document) {
        g_object_unref(document);
        document = nullptr;
    }

    this->document = poppler_document_new_from_file(uri->c_str(), password.c_str(), error);
    if (this->document != nullptr) {
        ensureWin32PopplerBaseFontsInitialized();
    }

    return this->document != nullptr;
}

auto PopplerGlibDocument::load(std::unique_ptr<std::string> data, string password, GError** error) -> bool {
    if (!mutex) {
        mutex = std::make_shared<std::recursive_mutex>();
    }
    std::lock_guard<std::recursive_mutex> guard(*mutex);

    if (document) {
        g_object_unref(document);
        document = nullptr;
    }

    GBytes* bytes = g_bytes_new_with_free_func(
            data->data(), data->size(), [](gpointer d) { delete reinterpret_cast<std::string*>(d); }, data.get());
    data.release();  // the string will be deleted with the bytes object
    this->document = poppler_document_new_from_bytes(bytes, password.c_str(), error);
    g_bytes_unref(bytes);  // a reference is now held by the document
    if (this->document != nullptr) {
        ensureWin32PopplerBaseFontsInitialized();
    }

    return this->document != nullptr;
}

auto PopplerGlibDocument::isLoaded() const -> bool {
    if (!mutex) {
        return false;
    }
    std::lock_guard<std::recursive_mutex> guard(*mutex);
    return this->document != nullptr;
}

void PopplerGlibDocument::reset() {
    if (!mutex) {
        return;
    }
    std::lock_guard<std::recursive_mutex> guard(*mutex);
    if (document) {
        g_object_unref(document);
        document = nullptr;
    }
}

auto PopplerGlibDocument::getPage(size_t page) const -> XojPdfPageSPtr {
    if (!mutex) {
        return nullptr;
    }
    std::lock_guard<std::recursive_mutex> guard(*mutex);
    if (document == nullptr) {
        return nullptr;
    }

    PopplerPage* pg = poppler_document_get_page(document, int(page));
    if (pg == nullptr) {
        return nullptr;
    }
    XojPdfPageSPtr pageptr = std::make_shared<PopplerGlibPage>(pg, document, mutex);
    g_object_unref(pg);

    return pageptr;
}

auto PopplerGlibDocument::getPageCount() const -> size_t {
    if (!mutex) {
        return 0;
    }
    std::lock_guard<std::recursive_mutex> guard(*mutex);
    if (document == nullptr) {
        return 0;
    }

    return size_t(poppler_document_get_n_pages(document));
}

auto PopplerGlibDocument::getContentsIter() const -> XojPdfBookmarkIterator* {
    if (!mutex) {
        return nullptr;
    }
    std::lock_guard<std::recursive_mutex> guard(*mutex);
    if (document == nullptr) {
        return nullptr;
    }

    PopplerIndexIter* iter = poppler_index_iter_new(document);

    if (iter == nullptr) {
        return nullptr;
    }

    return new PopplerGlibPageBookmarkIterator(iter, document, mutex);
}
