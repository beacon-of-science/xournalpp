#include "StrokeToolView.h"

#include <functional>
#include <memory>
#include <numeric>

#include "control/tools/StrokeHandler.h"
#include "model/LineStyle.h"
#include "model/Stroke.h"
#include "util/Assert.h"
#include "util/Color.h"
#include "util/PairView.h"
#include "util/Range.h"
#include "util/raii/CairoWrappers.h"  // for CairoSaveGuard
#include "view/Repaintable.h"
#include "view/StrokeViewHelper.h"

using namespace xoj::view;

StrokeToolView::StrokeToolView(const StrokeHandler* strokeHandler, const Stroke& stroke, Repaintable* parent):
        BaseStrokeToolView(parent, stroke),
        strokeHandler(strokeHandler),
        pointBuffer(stroke.getPointVector()),
        rawAllPoints(stroke.getPointVector()) {
    this->paintedExtent = Range(stroke.getBoundingBox());
    this->paintedExtent.addPadding(0.5 * this->strokeWidth + 3.0);
    this->registerToPool(strokeHandler->getViewPool());
    parent->flagDirtyRegion(this->paintedExtent);
}

StrokeToolView::~StrokeToolView() noexcept { this->unregisterFromPool(); }

bool StrokeToolView::isViewOf(const OverlayBase* overlay) const { return overlay == this->strokeHandler; }

void StrokeToolView::draw(cairo_t* cr) const {

    std::vector<Point> pts = this->flushBuffer();
    if (pts.empty()) {
        // The input sequence has probably been cancelled. This view should soon be deleted
        return;
    }
    // pts.front() is the last point we painted on the mask during the last iteration (see flushBuffer())

    if (!mask.isInitialized()) {
        // Initialize the mask on first call
        mask = createMask(cr);
        if (!mask.isInitialized()) {
            /*
             * The user might be drawing on a page that is not visible at all:
             * e.g. https://github.com/xournalpp/xournalpp/pull/4158#issuecomment-1385954494
             */
            return;
        }
    }

    xoj::util::CairoSaveGuard saveGuard(cr);
    cairo_set_operator(cr, this->cairoOp);

    this->drawFilling(cr, pts);  // Noop in the base class.

    if (this->isFlatHighlighter && !this->replacedByShape) {
        // Live true chisel-nib Minkowski ribbon (never collapses into 2-point straight lines mid-stroke)
        Util::cairo_set_source_argb(cr, strokeColor);
        this->mask.wipe();
        if (!this->rawAllPoints.empty()) {
            StrokeViewHelper::addFlatNibRibbonToCairo(this->mask.get(), this->rawAllPoints, this->strokeWidth);
            cairo_fill(this->mask.get());
        }
        this->mask.blitTo(cr);
        return;
    }

    Util::cairo_set_source_argb(cr, strokeColor);

    if (pts.size() > 1) {
        // Draw the new segments on the mask
        if (pts.front().z == Point::NO_PRESSURE) {
            StrokeViewHelper::drawNoPressure(this->mask.get(), pts, this->strokeWidth, this->lineStyle,
                                             this->dashOffset);
            if (this->lineStyle.hasDashes()) {
                // Keep the offset up to date, so we do not have to redraw the entire stroke every time.
                PairView segments(pts);
                this->dashOffset =
                        std::transform_reduce(segments.begin(), segments.end(), this->dashOffset, std::plus<>(),
                                              [](auto& seg) { return seg.front().lineLengthTo(seg.back()); });
            }
        } else {
            this->dashOffset =
                    StrokeViewHelper::drawWithPressure(this->mask.get(), pts, this->lineStyle, this->dashOffset);
        }
    } else if (this->singleDot) {
        this->drawDot(this->mask.get(), pts.back());
    }

    this->mask.blitTo(cr);
}

void StrokeToolView::on(StrokeToolView::AddPointRequest, const Point& p) {
    this->singleDot = false;
    xoj_assert(!this->pointBuffer.empty());  // front() is the last point we painted on the mask (see flushBuffer())
    Point lastPoint = this->pointBuffer.back();
    this->pointBuffer.emplace_back(p);
    this->rawAllPoints.emplace_back(p);
    Range rg = this->getRepaintRange(lastPoint, p);
    if (this->isFlatHighlighter && !this->replacedByShape) {
        Range dirty = this->paintedExtent.unite(rg);
        dirty.addPadding(4.0);
        this->paintedExtent = dirty;
        this->parent->flagDirtyRegion(dirty);
    } else {
        this->paintedExtent = this->paintedExtent.unite(rg);
        this->parent->flagDirtyRegion(rg);
    }
}

void StrokeToolView::on(StrokeToolView::ThickenFirstPointRequest, double newWidth) {
    xoj_assert(newWidth > 0.0);
    xoj_assert(this->pointBuffer.size() == 1);
    Point& p = this->pointBuffer.back();
    xoj_assert(p.z <= newWidth);  // Thicken means thicken
    p.z = newWidth;
    Range rg = Range(p.x, p.y);
    rg.addPadding(0.5 * newWidth);
    this->paintedExtent = this->paintedExtent.unite(rg);
    this->parent->flagDirtyRegion(rg);
}

void StrokeToolView::deleteOn(StrokeToolView::CancellationRequest, const Range& rg) {
    this->pointBuffer.clear();
    this->parent->drawAndDeleteToolView(this, rg);
}

void StrokeToolView::on(StrokeToolView::StrokeReplacementRequest, const Stroke& newStroke) {
    if (this->mask.isInitialized()) {
        // only wipe mask if it actually exists (the view has already been drawn at least once)
        this->mask.wipe();
    }
    this->pointBuffer = newStroke.getPointVector();
    this->rawAllPoints = this->pointBuffer;
    this->replacedByShape = true;
    this->singleDot = (this->pointBuffer.size() <= 1);
    this->dashOffset = 0;
    const double oldW = this->strokeWidth;
    this->strokeWidth = newStroke.getWidth();
    xoj_assert(this->strokeColor == strokeColorWithAlpha(newStroke, this->screenRecolor));
    xoj_assert(this->lineStyle == newStroke.getLineStyle());

    Range newRg(newStroke.getBoundingBox());
    newRg.addPadding(0.5 * std::max(oldW, this->strokeWidth) + 4.0);
    Range dirty = this->paintedExtent.unite(newRg);
    this->paintedExtent = newRg;
    if (!dirty.empty() && dirty.isValid()) {
        this->parent->flagDirtyRegion(dirty);
    }
}

void StrokeToolView::deleteOn(StrokeToolView::FinalizationRequest, const Range& rg) {
    this->parent->drawAndDeleteToolView(this, rg);
}

auto StrokeToolView::getRepaintRange(const Point& lastPoint, const Point& addedPoint) const -> Range {
    const double width = lastPoint.z == Point::NO_PRESSURE ? this->strokeWidth : lastPoint.z;
    Range rg(lastPoint.x, lastPoint.y);
    rg.addPoint(addedPoint.x, addedPoint.y);
    rg.addPadding(0.5 * width);
    return rg;
}

void StrokeToolView::drawDot(cairo_t* cr, const Point& p) const {
    const double w = p.z == Point::NO_PRESSURE ? this->strokeWidth : p.z;
    if (this->isFlatNib) {
        cairo_set_fill_rule(cr, CAIRO_FILL_RULE_WINDING);
        StrokeViewHelper::addFlatNibRibbonToCairo(cr, {p}, w);
        cairo_fill(cr);
        return;
    }
    cairo_set_line_width(cr, w);
    if (this->capStyle == StrokeCapStyle::BUTT) {
        const double halfTap = std::max(1.5, w * 0.35);
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT);
        cairo_move_to(cr, p.x - halfTap, p.y);
        cairo_line_to(cr, p.x + halfTap, p.y);
        cairo_stroke(cr);
        return;
    }
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_move_to(cr, p.x, p.y);
    cairo_line_to(cr, p.x, p.y);
    cairo_stroke(cr);
}

std::vector<Point> StrokeToolView::flushBuffer() const {
    std::vector<Point> pts;
    std::swap(this->pointBuffer, pts);
    if (!pts.empty()) {
        // Keep the last point in the buffer - to be used in the next iteration
        this->pointBuffer.emplace_back(pts.back());
    }
    return pts;
}
