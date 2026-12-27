#include "UndoRedoHandler.h"

#include <algorithm>  // for find_if
#include <cinttypes>  // for PRIu64
#include <cstdint>    // for uint64_t
#include <iterator>   // for end, begin
#include <memory>     // for unique_ptr, allocator_traits<>::value_type
#include <utility>    // for move

#include <glib.h>  // for g_message

#include "control/Control.h"  // for Control
#include "model/Document.h"   // for Document
#include "undo/UndoAction.h"  // for UndoActionPtr, UndoAction
#include "util/Assert.h"      // for xoj_assert
#include "util/XojMsgBox.h"   // for XojMsgBox
#include "util/i18n.h"        // for _, FS, _F

#include "config-debug.h"  // for DEBUG_UNDO_TRACE

static constexpr size_t UNDO_STACK_MAX_SIZE = 128;

template <typename PtrType>
inline void printAction(PtrType& action, size_t n = 666) {
    if (action) {
        g_message("%3zu -- %p / %s", n, std::to_address(action), action->getClassName().c_str());
    } else {
        g_message("%3zu -- (null)", n);
    }
}

auto UndoRedoHandler::UndoStack::next(iterator it) -> iterator {
    ++it;
    if (it == operations.end()) {
        it = operations.begin();
    }
    return it;
}

auto UndoRedoHandler::UndoStack::prev(iterator it) -> iterator {
    if (it == operations.begin()) {
        it = operations.end();
    }
    return std::prev(it);
}

UndoRedoHandler::UndoStack::UndoStack():
        operations(std::vector<UndoActionPtr>(UNDO_STACK_MAX_SIZE)),
        start(operations.begin()),
        head(operations.begin()),
        end(operations.begin()) {}


void UndoRedoHandler::printContents() {
#ifdef DEBUG_UNDO_TRACE
    size_t n = 0;
    g_message("undoList");
    for (auto it = stack.start; it != stack.head; it = stack.next(it)) {
        printAction(*it, ++n);
    }
    n = 0;
    g_message("redoList");
    for (auto it = stack.head; it != stack.end; it = stack.next(it)) {
        printAction(*it, ++n);
    }
    g_message("savedUndo");
    if (this->savedUndo) {
        printAction(this->savedUndo);
    }
#endif
}

UndoRedoHandler::UndoRedoHandler(Control* control): control(control) {}

UndoRedoHandler::~UndoRedoHandler() { clearContents(); }

void UndoRedoHandler::clearContents() {
    std::vector<UndoActionPtr> retired;
    {
        std::lock_guard<std::mutex> lk(this->undoMutex);
        for (auto it = stack.start; it != stack.end; it = stack.next(it)) {
            if (*it) {
                retired.push_back(std::move(*it));
            }
        }
        stack.head = stack.start;
        stack.end = stack.start;
        ++this->clearGeneration;
        this->editRevision = 0;
        this->savedRevision = 0;
        this->autosavedRevision = 0;
        this->mutationInFlight = 0;
        this->savedUndo = nullptr;
        this->autosavedUndo = nullptr;
        this->capturedAutosaveUndo = nullptr;
    }
#ifdef DEBUG_UNDO_TRACE
    for (const auto& act: retired) {
        g_message("clearContents()::Delete UndoAction: %p / %s", act.get(), act->getClassName().c_str());
    }
#endif  // DEBUG_UNDO_TRACE
    retired.clear();
    printContents();
}

void UndoRedoHandler::clearRedo() {
    for (auto it = stack.head; it != stack.end; it = stack.next(it)) {
#ifdef DEBUG_UNDO_TRACE
        g_message("clearRedo()::Delete UndoAction: %p / %s", it->get(), (*it)->getClassName().c_str());
#endif
        it->reset();
    }
    stack.end = stack.head;

    printContents();
}

auto UndoRedoHandler::canUndoLocked() const -> bool { return stack.head != stack.start; }

auto UndoRedoHandler::canRedoLocked() const -> bool { return stack.head != stack.end; }

void UndoRedoHandler::undo() {
    UndoAction* actionPtr = nullptr;
    {
        std::lock_guard<std::mutex> lk(this->undoMutex);
        if (!canUndoLocked()) {
            g_warning("UndoRedoHandler::undo() but nothing to undo");
            return;
        }
        stack.head = stack.prev(stack.head);
        xoj_assert(*stack.head);
        actionPtr = stack.head->get();
        ++this->mutationInFlight;
        ++this->editRevision;
    }

    bool undoResult = actionPtr->undo(this->control);
    {
        std::lock_guard<std::mutex> lk(this->undoMutex);
        if (this->mutationInFlight > 0) {
            --this->mutationInFlight;
        }
        ++this->editRevision;
    }

    if (!undoResult) {
        std::string msg = FS(_F("Could not undo \"{1}\"\n"
                                "Something went wrong… Please write a bug report…") %
                             actionPtr->getText());
        XojMsgBox::showErrorToUser(control->getGtkWindow(), msg);
    }

    fireUpdateUndoRedoButtons(actionPtr->getPages());

    printContents();
}

void UndoRedoHandler::redo() {
    UndoAction* actionPtr = nullptr;
    {
        std::lock_guard<std::mutex> lk(this->undoMutex);
        if (!canRedoLocked()) {
            g_warning("UndoRedoHandler::redo() but nothing to redo");
            return;
        }
        xoj_assert(*stack.head);
        actionPtr = stack.head->get();
        stack.head = stack.next(stack.head);
        ++this->mutationInFlight;
        ++this->editRevision;
    }

    bool redoResult = actionPtr->redo(this->control);
    {
        std::lock_guard<std::mutex> lk(this->undoMutex);
        if (this->mutationInFlight > 0) {
            --this->mutationInFlight;
        }
        ++this->editRevision;
    }

    if (!redoResult) {
        std::string msg = FS(_F("Could not redo \"{1}\"\n"
                                "Something went wrong… Please write a bug report…") %
                             actionPtr->getText());
        XojMsgBox::showErrorToUser(control->getGtkWindow(), msg);
    }

    fireUpdateUndoRedoButtons(actionPtr->getPages());

    printContents();
}

auto UndoRedoHandler::canUndo() -> bool {
    std::lock_guard<std::mutex> lk(this->undoMutex);
    return canUndoLocked();
}

auto UndoRedoHandler::canRedo() -> bool {
    std::lock_guard<std::mutex> lk(this->undoMutex);
    return canRedoLocked();
}

/**
 * Adds an undo Action to the list, or if nullptr does nothing
 */
void UndoRedoHandler::addUndoAction(UndoActionPtr action) {
    if (!action) {
        return;
    }

    auto pages = action->getPages();
    std::vector<UndoActionPtr> retired;
    {
        std::lock_guard<std::mutex> lk(this->undoMutex);
        for (auto it = stack.head; it != stack.end; it = stack.next(it)) {
            if (*it) {
                retired.push_back(std::move(*it));
            }
        }
        stack.end = stack.head;

        *stack.head = std::move(action);
        stack.head = stack.next(stack.head);
        stack.end = stack.head;

        if (stack.head == stack.start) {
            // The stack is full, retire the oldest entry outside the lock.
            stack.start = stack.next(stack.start);
            if (*stack.head) {
                retired.push_back(std::move(*stack.head));
            }
        }
        ++this->editRevision;
    }

#ifdef DEBUG_UNDO_TRACE
    for (const auto& act: retired) {
        g_message("addUndoAction()::Delete UndoAction: %p / %s", act.get(), act->getClassName().c_str());
    }
#endif  // DEBUG_UNDO_TRACE
    retired.clear();

    fireUpdateUndoRedoButtons(pages);

    printContents();
}

auto UndoRedoHandler::undoDescription() -> std::string {
    UndoAction* actionPtr = nullptr;
    {
        std::lock_guard<std::mutex> lk(this->undoMutex);
        if (canUndoLocked()) {
            actionPtr = stack.prev(stack.head)->get();
        }
    }
    if (actionPtr) {
        const std::string actionText = actionPtr->getText();
        if (!actionText.empty()) {
            std::string txt = _("Undo: ");
            txt += actionText;
            return txt;
        }
    }
    return _("Undo");
}

auto UndoRedoHandler::redoDescription() -> std::string {
    UndoAction* actionPtr = nullptr;
    {
        std::lock_guard<std::mutex> lk(this->undoMutex);
        if (canRedoLocked()) {
            actionPtr = stack.head->get();
        }
    }
    if (actionPtr) {
        const std::string actionText = actionPtr->getText();
        if (!actionText.empty()) {
            std::string txt = _("Redo: ");
            txt += actionText;
            return txt;
        }
    }
    return _("Redo");
}

void UndoRedoHandler::fireUpdateUndoRedoButtons(const std::vector<PageRef>& pages) {
    for (auto&& undoRedoListener: this->listener) { undoRedoListener->undoRedoChanged(); }

    for (PageRef page: pages) {
        if (!page) {
            continue;
        }

        for (auto&& undoRedoListener: this->listener) { undoRedoListener->undoRedoPageChanged(page); }
    }
}

void UndoRedoHandler::addUndoRedoListener(UndoRedoListener* listener) { this->listener.emplace_back(listener); }

auto UndoRedoHandler::isChanged() -> bool {
    std::lock_guard<std::mutex> lk(this->undoMutex);
    const UndoAction* top = canUndoLocked() ? stack.prev(stack.head)->get() : nullptr;
    return this->savedUndo != top || this->savedRevision != this->editRevision;
}

auto UndoRedoHandler::isChangedAutosave() -> bool {
    std::lock_guard<std::mutex> lk(this->undoMutex);
    if (this->mutationInFlight > 0) {
        return true;
    }
    const UndoAction* top = canUndoLocked() ? stack.prev(stack.head)->get() : nullptr;
    return this->autosavedUndo != top || this->autosavedRevision != this->editRevision;
}

void UndoRedoHandler::documentAutosaved() {
    std::lock_guard<std::mutex> lk(this->undoMutex);
    this->autosavedUndo = canUndoLocked() ? stack.prev(stack.head)->get() : nullptr;
    this->autosavedRevision = this->editRevision;
    this->capturedAutosaveUndo = nullptr;
}

auto UndoRedoHandler::captureAutosaveSnapshot() -> AutosaveSnapshotToken {
    std::lock_guard<std::mutex> lk(this->undoMutex);
    if (this->mutationInFlight > 0) {
        // An undo/redo mutation is actively modifying the Document outside undoMutex;
        // return an invalid token so this snapshot can never falsely mark the post-mutation state as autosaved.
        return AutosaveSnapshotToken{nullptr, this->clearGeneration, 0, false};
    }
    UndoAction* top = canUndoLocked() ? stack.prev(stack.head)->get() : nullptr;
    this->capturedAutosaveUndo = top;
    return AutosaveSnapshotToken{top, this->clearGeneration, this->editRevision, true};
}

void UndoRedoHandler::confirmAutosaveSnapshot(const AutosaveSnapshotToken& token) {
    std::lock_guard<std::mutex> lk(this->undoMutex);
    if (!token.valid || token.generation != this->clearGeneration) {
        return;
    }
    if (this->capturedAutosaveUndo == token.topAction) {
        this->capturedAutosaveUndo = nullptr;
    }
    if (token.topAction == nullptr) {
        this->autosavedUndo = nullptr;
        this->autosavedRevision = token.editRevision;
        return;
    }
    for (auto it = stack.start; it != stack.end; it = stack.next(it)) {
        if (it->get() == token.topAction) {
            this->autosavedUndo = token.topAction;
            this->autosavedRevision = token.editRevision;
            return;
        }
    }
}

void UndoRedoHandler::abandonAutosaveSnapshot(const AutosaveSnapshotToken& token) {
    std::lock_guard<std::mutex> lk(this->undoMutex);
    if (token.valid && token.generation == this->clearGeneration && this->capturedAutosaveUndo == token.topAction) {
        this->capturedAutosaveUndo = nullptr;
    }
}

void UndoRedoHandler::notifyTopActionMerged(const UndoAction* action) {
    std::lock_guard<std::mutex> lk(this->undoMutex);
    if (action && canUndoLocked() && stack.prev(stack.head)->get() == action) {
        ++this->editRevision;
    }
}

void UndoRedoHandler::documentSaved() {
    std::lock_guard<std::mutex> lk(this->undoMutex);
    this->savedUndo = canUndoLocked() ? stack.prev(stack.head)->get() : nullptr;
    this->savedRevision = this->editRevision;
}

auto UndoRedoHandler::canMergeTopAction(const UndoAction* action) -> bool {
    std::lock_guard<std::mutex> lk(this->undoMutex);
    if (!action || this->mutationInFlight > 0 || !canUndoLocked()) {
        return false;
    }
    const UndoAction* top = stack.prev(stack.head)->get();
    return top == action && top != this->savedUndo && top != this->autosavedUndo &&
           top != this->capturedAutosaveUndo;
}

auto UndoRedoHandler::tryMergeTopAction(const UndoAction* action, const std::function<void()>& leafMutate) -> bool {
    std::lock_guard<std::mutex> lk(this->undoMutex);
    if (!action || this->mutationInFlight > 0 || !canUndoLocked()) {
        return false;
    }
    const UndoAction* top = stack.prev(stack.head)->get();
    if (top != action || top == this->savedUndo || top == this->autosavedUndo ||
        top == this->capturedAutosaveUndo) {
        return false;
    }
    if (leafMutate) {
        leafMutate();
    }
    ++this->editRevision;
    return true;
}
