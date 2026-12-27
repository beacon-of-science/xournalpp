/*
 * Xournal++
 *
 * Undo actions for Layer locked/opacity and Image opacity properties.
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "model/Layer.h"
#include "model/PageRef.h"
#include "undo/UndoAction.h"

class Control;
class Image;

class LayerLockedUndoAction: public UndoAction {
public:
    LayerLockedUndoAction(const PageRef& page, Layer* layer, bool oldLocked, bool newLocked);
    ~LayerLockedUndoAction() override;

    bool undo(Control* control) override;
    bool redo(Control* control) override;
    std::string getText() override;

private:
    bool apply(Control* control, bool locked);

    Layer* layer = nullptr;
    bool oldLocked = false;
    bool newLocked = false;
};

class LayerOpacityUndoAction: public UndoAction {
public:
    LayerOpacityUndoAction(const PageRef& page, Layer* layer, double oldOpacity, double newOpacity);
    ~LayerOpacityUndoAction() override;

    bool undo(Control* control) override;
    bool redo(Control* control) override;
    std::string getText() override;

    void updateNewOpacity(double opacity);
    void setOnDestroyCallback(std::function<void()> cb);

private:
    bool apply(Control* control, double opacity);

    Layer* layer = nullptr;
    double oldOpacity = 1.0;
    double newOpacity = 1.0;
    std::function<void()> onDestroy;
};

class ImageOpacityUndoAction: public UndoAction {
public:
    ImageOpacityUndoAction(const PageRef& page, std::vector<std::pair<Image*, double>> oldOpacities, double newOpacity);
    ~ImageOpacityUndoAction() override;

    bool undo(Control* control) override;
    bool redo(Control* control) override;
    std::string getText() override;

    void updateNewOpacity(double opacity);
    void setOnDestroyCallback(std::function<void()> cb);

private:
    bool apply(Control* control, bool useOld);

    std::vector<std::pair<Image*, double>> oldOpacities;
    double newOpacity = 1.0;
    std::function<void()> onDestroy;
};

class LayerBlendModeUndoAction: public UndoAction {
public:
    LayerBlendModeUndoAction(const PageRef& page, Layer* layer, Layer::BlendMode oldMode, Layer::BlendMode newMode);
    ~LayerBlendModeUndoAction() override;

    bool undo(Control* control) override;
    bool redo(Control* control) override;
    std::string getText() override;

private:
    bool apply(Control* control, Layer::BlendMode mode);

    Layer* layer = nullptr;
    Layer::BlendMode oldMode = Layer::BlendMode::Normal;
    Layer::BlendMode newMode = Layer::BlendMode::Normal;
};
