#include "SelectorView.h"

#include <vector>

#include "control/tools/Selector.h"
#include "util/Color.h"
#include "util/LoopUtil.h"
#include "util/Range.h"
#include "util/raii/CairoWrappers.h"
#include "view/Repaintable.h"

using namespace xoj::view;

SelectorView::SelectorView(const Selector* selector, Repaintable* parent, Color selectorColor):
        OverlayView(parent), selector(selector), selectorColor(selectorColor) {
    this->registerToPool(selector->getViewPool());
}

SelectorView::~SelectorView() noexcept { this->unregisterFromPool(); }

void SelectorView::draw(cairo_t* cr) const {
    auto pts = this->selector->getBoundary();
    if (pts.size() < 3) {
        // To few points to draw
        return;
    }

    xoj::util::CairoSaveGuard saveGuard(cr);  // cairo_save
    const double z = this->parent->getZoom();
    const double lw = BORDER_WIDTH_IN_PIXELS / z;

    cairo_new_path(cr);
    for (auto& p: pts) {
        cairo_line_to(cr, p.x, p.y);
    }
    cairo_close_path(cr);

    // Subtle translucent interior fill
    Util::cairo_set_source_rgbi(cr, selectorColor, 0.06);
    cairo_fill_preserve(cr);

    // Dual-contrast marching ants dashed border so lasso reads clearly on both light and dark paper
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_set_line_width(cr, lw + 1.0 / z);
    cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.72);
    cairo_stroke_preserve(cr);

    const double dashes[2] = {5.0 / z, 4.0 / z};
    cairo_set_dash(cr, dashes, 2, 0.0);
    cairo_set_line_width(cr, lw);
    Util::cairo_set_source_rgbi(cr, selectorColor);
    cairo_stroke(cr);
}

bool SelectorView::isViewOf(const OverlayBase* overlay) const { return overlay == this->selector; }

void SelectorView::on(SelectorView::FlagDirtyRegionRequest, Range rg) {
    rg.addPadding(BORDER_WIDTH_IN_PIXELS / this->parent->getZoom());
    this->parent->flagDirtyRegion(rg);
}

void xoj::view::SelectorView::deleteOn(xoj::view::SelectorView::DeleteViewsRequest, Range rg) {
    rg.addPadding(BORDER_WIDTH_IN_PIXELS / this->parent->getZoom());
    this->parent->deleteOverlayView(this, rg);
}
