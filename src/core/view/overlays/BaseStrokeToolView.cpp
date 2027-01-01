#include "BaseStrokeToolView.h"

#include <cmath>

#include <cairo.h>

#include "model/Stroke.h"
#include "util/Range.h"
#include "view/Mask.h"
#include "view/Repaintable.h"
#include "view/StrokeView.h"
#include "view/overlays/OverlayView.h"

using namespace xoj::view;

BaseStrokeToolView::BaseStrokeToolView(Repaintable* parent, const Stroke& stroke):
        ToolView(parent),
        isHighlighter(stroke.getToolType() == StrokeTool::HIGHLIGHTER),
        cairoOp(stroke.getToolType() == StrokeTool::HIGHLIGHTER ? parent->getHighlighterOperator() :
                                                                  CAIRO_OPERATOR_OVER),
        strokeColor(strokeColorWithAlpha(stroke)),
        lineStyle(stroke.getLineStyle()),
        capStyle(stroke.getStrokeCapStyle()),
        isFlatNib(stroke.isFlatHighlighterNib()),
        isFlatHighlighter(stroke.isFlatHighlighterNib() && stroke.getFill() == -1),
        strokeWidth(stroke.getWidth()) {}

BaseStrokeToolView::~BaseStrokeToolView() noexcept = default;

void BaseStrokeToolView::applyScreenRecolor(const Recolor& recolor) {
    this->screenRecolor = recolor;
    const uint8_t origAlpha = this->strokeColor.alpha;
    this->strokeColor = recolor.convertColor(this->strokeColor);
    this->strokeColor.alpha = origAlpha;
    if (this->isHighlighter && !recolor.convertColor(Colors::white).isLight()) {
        this->cairoOp = CAIRO_OPERATOR_OVER;
    }
}

Color BaseStrokeToolView::strokeColorWithAlpha(const Stroke& s, const std::optional<Recolor>& recolor) {
    Color c = s.getColor();
    if (s.getToolType() == StrokeTool::HIGHLIGHTER) {
        if (s.getFill() != -1) {
            c.alpha = static_cast<uint8_t>(s.getFill());
        } else if (c.alpha == 0 || c.alpha == 255) {
            c.alpha = 102U;  // Default 40% highlighter opacity
        }
    } else {
        c.alpha = 255U;
    }
    if (recolor.has_value()) {
        const uint8_t origAlpha = c.alpha;
        c = recolor->convertColor(c);
        c.alpha = origAlpha;
    }
    return c;
}

auto BaseStrokeToolView::createMask(cairo_t* tgtcr) const -> Mask {
    const double zoom = this->parent->getZoom();
    Range visibleRange = this->parent->getVisiblePart();

    if (!visibleRange.isValid()) {
        /*
         * The user might be drawing on a page that is not visible at all:
         * e.g. https://github.com/xournalpp/xournalpp/pull/4158#issuecomment-1385954494
         */
        return Mask();
    }

    // Add a small padding, to avoid visual artefacts if scrolling right after finishing a stroke touching the visible
    // area's border
    visibleRange.addPadding(0.5 * this->strokeWidth);

    Mask mask(cairo_get_target(tgtcr), visibleRange, zoom);
    cairo_t* cr = mask.get();

    cairo_set_source_rgba(cr, 1, 1, 1, 1);
    // Match static StrokeView alpha mask operator so segment joins never double-darken into "bamboo nodes"
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_line_cap(cr, StrokeView::CAIRO_LINE_CAP[this->capStyle]);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    return mask;
}
