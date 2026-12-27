#include "LayerPropertyUndoAction.h"

#include <algorithm>
#include <mutex>

#include "control/Control.h"
#include "control/layer/LayerController.h"
#include "control/tools/EditSelection.h"
#include "gui/MainWindow.h"
#include "gui/XournalView.h"
#include "model/Document.h"
#include "model/Image.h"
#include "model/Layer.h"
#include "model/XojPage.h"
#include "util/Range.h"
#include "util/i18n.h"

LayerLockedUndoAction::LayerLockedUndoAction(const PageRef& page, Layer* layer, bool oldLocked, bool newLocked):
        UndoAction("LayerLockedUndoAction"), layer(layer), oldLocked(oldLocked), newLocked(newLocked) {
    this->page = page;
}

LayerLockedUndoAction::~LayerLockedUndoAction() { this->page = nullptr; }

bool LayerLockedUndoAction::apply(Control* control, bool locked) {
    if (!control || !this->page || !this->layer) {
        return false;
    }
    Document* doc = control->getDocument();
    if (!doc) {
        return false;
    }
    {
        std::unique_lock lock(*doc);
        this->layer->setLocked(locked);
    }
    if (LayerController* lc = control->getLayerController()) {
        lc->fireRebuildLayerMenu();
    }
    return true;
}

bool LayerLockedUndoAction::undo(Control* control) {
    this->undone = true;
    return apply(control, this->oldLocked);
}

bool LayerLockedUndoAction::redo(Control* control) {
    this->undone = false;
    return apply(control, this->newLocked);
}

std::string LayerLockedUndoAction::getText() { return this->newLocked ? _("Lock layer") : _("Unlock layer"); }

LayerOpacityUndoAction::LayerOpacityUndoAction(const PageRef& page, Layer* layer, double oldOpacity,
                                               double newOpacity):
        UndoAction("LayerOpacityUndoAction"), layer(layer), oldOpacity(oldOpacity), newOpacity(newOpacity) {
    this->page = page;
}

LayerOpacityUndoAction::~LayerOpacityUndoAction() {
    if (this->onDestroy) {
        auto cb = std::move(this->onDestroy);
        cb();
    }
    this->page = nullptr;
}

void LayerOpacityUndoAction::updateNewOpacity(double opacity) {
    this->newOpacity = std::clamp(opacity, 0.05, 1.0);
}

void LayerOpacityUndoAction::setOnDestroyCallback(std::function<void()> cb) {
    this->onDestroy = std::move(cb);
}

bool LayerOpacityUndoAction::apply(Control* control, double opacity) {
    if (!control || !this->page || !this->layer) {
        return false;
    }
    Document* doc = control->getDocument();
    if (!doc) {
        return false;
    }
    {
        std::unique_lock lock(*doc);
        this->layer->setOpacity(opacity);
    }
    this->page->firePageChanged();
    if (LayerController* lc = control->getLayerController()) {
        lc->fireRebuildLayerMenu();
    }
    return true;
}

bool LayerOpacityUndoAction::undo(Control* control) {
    if (this->onDestroy) {
        auto cb = std::move(this->onDestroy);
        cb();
    }
    this->undone = true;
    return apply(control, this->oldOpacity);
}

bool LayerOpacityUndoAction::redo(Control* control) {
    if (this->onDestroy) {
        auto cb = std::move(this->onDestroy);
        cb();
    }
    this->undone = false;
    return apply(control, this->newOpacity);
}

std::string LayerOpacityUndoAction::getText() { return _("Change layer opacity"); }

ImageOpacityUndoAction::ImageOpacityUndoAction(const PageRef& page,
                                               std::vector<std::pair<Image*, double>> oldOpacities, double newOpacity):
        UndoAction("ImageOpacityUndoAction"),
        oldOpacities(std::move(oldOpacities)),
        newOpacity(std::clamp(newOpacity, 0.05, 1.0)) {
    this->page = page;
}

ImageOpacityUndoAction::~ImageOpacityUndoAction() {
    if (this->onDestroy) {
        auto cb = std::move(this->onDestroy);
        cb();
    }
    this->page = nullptr;
}

void ImageOpacityUndoAction::updateNewOpacity(double opacity) {
    this->newOpacity = std::clamp(opacity, 0.05, 1.0);
}

void ImageOpacityUndoAction::setOnDestroyCallback(std::function<void()> cb) {
    this->onDestroy = std::move(cb);
}

bool ImageOpacityUndoAction::apply(Control* control, bool useOld) {
    if (!control || !this->page || this->oldOpacities.empty()) {
        return false;
    }
    Document* doc = control->getDocument();
    if (!doc) {
        return false;
    }
    Range dirtyRange;
    {
        std::unique_lock lock(*doc);
        for (const auto& [img, oldOp]: this->oldOpacities) {
            if (!img) {
                continue;
            }
            img->setOpacity(useOld ? oldOp : this->newOpacity);
            dirtyRange = dirtyRange.unite(Range(img->getBoundingBox()));
        }
    }
    if (!dirtyRange.empty()) {
        this->page->fireRangeChanged(dirtyRange);
    }
    if (MainWindow* win = control->getWindow()) {
        if (XournalView* xv = win->getXournal()) {
            if (EditSelection* sel = xv->getSelection()) {
                sel->repaintAfterOpacityChange();
            }
        }
    }
    return true;
}

bool ImageOpacityUndoAction::undo(Control* control) {
    if (this->onDestroy) {
        auto cb = std::move(this->onDestroy);
        cb();
    }
    this->undone = true;
    return apply(control, true);
}

bool ImageOpacityUndoAction::redo(Control* control) {
    if (this->onDestroy) {
        auto cb = std::move(this->onDestroy);
        cb();
    }
    this->undone = false;
    return apply(control, false);
}

std::string ImageOpacityUndoAction::getText() { return _("Change image opacity"); }

LayerBlendModeUndoAction::LayerBlendModeUndoAction(const PageRef& page, Layer* layer, Layer::BlendMode oldMode,
                                                   Layer::BlendMode newMode):
        UndoAction("LayerBlendModeUndoAction"), layer(layer), oldMode(oldMode), newMode(newMode) {
    this->page = page;
}

LayerBlendModeUndoAction::~LayerBlendModeUndoAction() { this->page = nullptr; }

bool LayerBlendModeUndoAction::apply(Control* control, Layer::BlendMode mode) {
    if (!control || !this->page || !this->layer) {
        return false;
    }
    Document* doc = control->getDocument();
    if (!doc) {
        return false;
    }
    {
        std::unique_lock lock(*doc);
        this->layer->setBlendMode(mode);
    }
    this->page->firePageChanged();
    if (LayerController* lc = control->getLayerController()) {
        lc->fireRebuildLayerMenu();
    }
    return true;
}

bool LayerBlendModeUndoAction::undo(Control* control) {
    this->undone = true;
    return apply(control, this->oldMode);
}

bool LayerBlendModeUndoAction::redo(Control* control) {
    this->undone = false;
    return apply(control, this->newMode);
}

std::string LayerBlendModeUndoAction::getText() { return _("Change layer blend mode"); }
