#include "PopplerGlibPageBookmarkIterator.h"

#include <poppler-action.h>    // for poppler_action_free
#include <poppler-document.h>  // for poppler_index_iter_free

#include "pdf/popplerapi/PopplerGlibAction.h"  // for PopplerGlibAction

class XojPdfAction;

PopplerGlibPageBookmarkIterator::PopplerGlibPageBookmarkIterator(PopplerIndexIter* iter, PopplerDocument* document,
                                                                 std::shared_ptr<std::recursive_mutex> mutex):
        iter(iter), document(document), mutex(std::move(mutex)) {
    if (this->mutex) {
        std::lock_guard<std::recursive_mutex> guard(*this->mutex);
        if (this->document) {
            g_object_ref(this->document);
        }
    } else if (this->document) {
        g_object_ref(this->document);
    }
}

PopplerGlibPageBookmarkIterator::~PopplerGlibPageBookmarkIterator() {
    auto cleanup = [&]() {
        if (iter) {
            poppler_index_iter_free(iter);
            iter = nullptr;
        }
        if (document) {
            g_object_unref(document);
            document = nullptr;
        }
    };
    if (mutex) {
        std::lock_guard<std::recursive_mutex> guard(*mutex);
        cleanup();
    } else {
        cleanup();
    }
}

auto PopplerGlibPageBookmarkIterator::next() -> bool {
    if (mutex) {
        std::lock_guard<std::recursive_mutex> guard(*mutex);
        return poppler_index_iter_next(iter);
    }
    return poppler_index_iter_next(iter);
}

auto PopplerGlibPageBookmarkIterator::isOpen() -> bool {
    if (mutex) {
        std::lock_guard<std::recursive_mutex> guard(*mutex);
        return poppler_index_iter_is_open(iter);
    }
    return poppler_index_iter_is_open(iter);
}

auto PopplerGlibPageBookmarkIterator::getChildIter() -> XojPdfBookmarkIterator* {
    std::unique_lock<std::recursive_mutex> lock;
    if (mutex) {
        lock = std::unique_lock<std::recursive_mutex>(*mutex);
    }
    PopplerIndexIter* child = poppler_index_iter_get_child(iter);
    if (child == nullptr) {
        return nullptr;
    }

    return new PopplerGlibPageBookmarkIterator(child, document, mutex);
}

auto PopplerGlibPageBookmarkIterator::getAction() -> XojPdfAction* {
    std::unique_lock<std::recursive_mutex> lock;
    if (mutex) {
        lock = std::unique_lock<std::recursive_mutex>(*mutex);
    }
    PopplerAction* action = poppler_index_iter_get_action(iter);

    if (action == nullptr) {
        return nullptr;
    }

    XojPdfAction* result = new PopplerGlibAction(action, document, mutex);
    poppler_action_free(action);  // XojPdfAction does not own action.

    return result;
}
