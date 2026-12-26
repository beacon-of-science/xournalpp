#include "GeometryToolController.h"

#include <memory>

#include "control/Control.h"
#include "control/layer/LayerController.h"
#include "gui/MainWindow.h"
#include "gui/XournalView.h"
#include "gui/XournalppCursor.h"
#include "model/Document.h"
#include "model/GeometryTool.h"
#include "model/Layer.h"
#include "model/Stroke.h"
#include "model/XojPage.h"
#include "undo/InsertUndoAction.h"
#include "util/Color.h"

using xoj::util::Rectangle;

constexpr double MARK_SIZE = 2.;

GeometryToolController::GeometryToolController(XojPageView* view, GeometryTool* geometryTool):
        view(view), geometryTool(geometryTool) {}

GeometryToolController::~GeometryToolController() = default;

void GeometryToolController::translate(const xoj::util::Point<double>& offset) {
    geometryTool->setOrigin(geometryTool->getOrigin() + offset);
    geometryTool->notify();
}

void GeometryToolController::rotate(double da, const xoj::util::Point<double>& center) {
    const auto offset = geometryTool->getOrigin() - center;
    geometryTool->setOrigin(center + xoj::util::Point<double>(offset.x * std::cos(da) - offset.y * std::sin(da),
                                                              offset.x * std::sin(da) + offset.y * std::cos(da)));
    this->rotate(da);
}
void GeometryToolController::rotate(double da) {
    geometryTool->setRotation(geometryTool->getRotation() + da);
    geometryTool->notify();
}


void GeometryToolController::scale(double f, const xoj::util::Point<double>& center) {
    geometryTool->setOrigin(center + (geometryTool->getOrigin() - center) * f);
    this->scale(f);
}
void GeometryToolController::scale(double f) {
    geometryTool->setHeight(geometryTool->getHeight() * f);
    geometryTool->notify(true);
}


void GeometryToolController::markOrigin() {
    const auto control = view->getXournal()->getControl();
    const auto h = control->getToolHandler();
    const auto doc = control->getDocument();
    const auto page = view->getPage();
    bool blocked = false;
    bool isLock = false;
    {
        doc->lock_shared();
        const auto layer = page->getSelectedLayer();
        const auto layerId = page->getSelectedLayerId();
        isLock = layer && layer->isLocked() && page->isLayerVisible(layerId);
        blocked = !page->isLayerVisible(layerId) || (layer && layer->isLocked());
        doc->unlock_shared();
    }
    if (blocked) {
        if (auto* win = control->getWindow()) {
            win->showQuickToolToast(isLock ? "当前图层已锁定，请先解锁或切换图层" : "当前图层已隐藏，请先显示或切换图层",
                                    Color(0xFFF59E0BU), false);
        }
        return;
    }

    auto cross = std::make_unique<Stroke>();
    cross->setWidth(h->getToolThickness(TOOL_PEN)[TOOL_SIZE_FINE]);
    cross->setColor(h->getTool(TOOL_PEN).getColor());
    const double x = geometryTool->getOrigin().x;
    const double y = geometryTool->getOrigin().y;
    cross->addPoint(Point(x + MARK_SIZE, y + MARK_SIZE));
    cross->addPoint(Point(x - MARK_SIZE, y - MARK_SIZE));
    cross->addPoint(Point(x, y));
    cross->addPoint(Point(x + MARK_SIZE, y - MARK_SIZE));
    cross->addPoint(Point(x - MARK_SIZE, y + MARK_SIZE));

    auto* ptr = cross.get();
    doc->lock();
    const auto layer = page->getSelectedLayer();
    layer->addElement(std::move(cross));
    doc->unlock();

    const auto undo = control->getUndoRedoHandler();
    undo->addUndoAction(std::make_unique<InsertUndoAction>(page, layer, ptr));

    const Rectangle<double>& rect = ptr->getBoundingBox();
    view->rerenderRect(rect.x, rect.y, rect.width, rect.height);
}

void GeometryToolController::addStrokeToLayer() {
    const auto xournal = view->getXournal();
    const auto control = xournal->getControl();
    const auto doc = control->getDocument();
    const auto page = view->getPage();

    if (!this->stroke) {
        geometryTool->setStroke(nullptr);
        xournal->getCursor()->updateCursor();
        return;
    }

    bool blocked = false;
    bool isLock = false;
    Layer* layer = nullptr;
    auto ptr = stroke.get();
    doc->lock();
    layer = page->getSelectedLayer();
    const auto layerId = page->getSelectedLayerId();
    isLock = layer && layer->isLocked() && page->isLayerVisible(layerId);
    blocked = !page->isLayerVisible(layerId) || (layer && layer->isLocked());
    if (!blocked) {
        layer->addElement(std::move(this->stroke));
    } else {
        this->stroke.reset();
    }
    doc->unlock();

    if (blocked) {
        geometryTool->setStroke(nullptr);
        xournal->getCursor()->updateCursor();
        if (auto* win = control->getWindow()) {
            win->showQuickToolToast(isLock ? "当前图层已锁定，请先解锁或切换图层" : "当前图层已隐藏，请先显示或切换图层",
                                    Color(0xFFF59E0BU), false);
        }
        return;
    }

    const auto undo = control->getUndoRedoHandler();
    undo->addUndoAction(std::make_unique<InsertUndoAction>(page, layer, ptr));
    const Rectangle<double>& rect = ptr->getBoundingBox();
    view->rerenderRect(rect.x, rect.y, rect.width, rect.height);
    geometryTool->setStroke(nullptr);
    xournal->getCursor()->updateCursor();
}

void GeometryToolController::initializeStroke() {
    const auto h = view->getXournal()->getControl()->getToolHandler();
    stroke = std::make_unique<Stroke>();
    geometryTool->setStroke(stroke.get());
    stroke->setWidth(h->getThickness());
    stroke->setColor(h->getColor());
    stroke->setFill(h->getFill());
    stroke->setLineStyle(h->getLineStyle());
    switch (h->getToolType()) {
        case TOOL_PEN:
            stroke->setToolType(StrokeTool::PEN);
            break;
        case TOOL_HIGHLIGHTER:
            stroke->setToolType(StrokeTool::HIGHLIGHTER);
            break;
        case TOOL_ERASER:
            stroke->setToolType(StrokeTool::ERASER);
            break;
        default:
            g_warning("Unhandled tool when initializing stroke in geometry tool controller");
            break;
    }
}

auto GeometryToolController::getPage() const -> const PageRef { return view->getPage(); }

auto GeometryToolController::getView() const -> XojPageView* { return view; }
