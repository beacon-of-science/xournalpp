#include "LayerView.h"

#include <cmath>   // for abs
#include <memory>  // for unique_ptr
#include <vector>  // for vector

#include <cairo.h>  // for cairo_clip_extents, cairo_rectangle
#include <glib.h>   // for g_message

#include "model/Element.h"  // for Element
#include "model/Layer.h"    // for Layer
#include "model/Stroke.h"   // for Stroke
#include "util/Color.h"     // for cairo_set_source_rgbi

#include "DebugShowRepaintBounds.h"  // for IF_DEBUG_REPAINT
#include "StrokeView.h"              // for StrokeView
#include "View.h"                    // for Context, ElementView

using namespace xoj::view;

namespace {
bool isBatchableHighlighter(const Element* e) {
    if (!e || e->getType() != ELEMENT_STROKE) {
        return false;
    }
    const auto* s = static_cast<const Stroke*>(e);
    return s->getToolType() == StrokeTool::HIGHLIGHTER && s->getErasable() == nullptr && s->getFill() == -1 &&
           s->getPointCount() >= 2;
}

bool sameHighlighterStyle(const Stroke* a, const Stroke* b) {
    const Color ca = a->getColor();
    const Color cb = b->getColor();
    return ca.red == cb.red && ca.green == cb.green && ca.blue == cb.blue &&
           std::abs(StrokeView::getEffectiveHighlighterAlpha(a) - StrokeView::getEffectiveHighlighterAlpha(b)) < 0.005;
}
}  // namespace

LayerView::LayerView(const Layer* layer): layer(layer) {}

const Layer* LayerView::getLayer() const { return layer; }

void LayerView::draw(const Context& ctx) const {
    IF_DEBUG_REPAINT(int drawn = 0; int notDrawn = 0;);

    // Get the bounds of the mask, in page coordinates
    double minX;
    double maxX;
    double minY;
    double maxY;
    cairo_clip_extents(ctx.cr, &minX, &minY, &maxX, &maxY);

    const double layerOpacity = layer->getOpacity();
    const bool useLayerGroup = (layerOpacity < 0.999);
    if (useLayerGroup) {
        cairo_save(ctx.cr);
        cairo_push_group(ctx.cr);
    }

    const bool isSvgTarget = (cairo_surface_get_type(cairo_get_target(ctx.cr)) == CAIRO_SURFACE_TYPE_SVG);
    const bool canBatchHighlighters = !isSvgTarget && !ctx.noColor && !ctx.fadeOutNonAudio;

    std::vector<const Element*> elems;
    for (auto const& e: layer->getElementsView()) {
        elems.push_back(e);
    }

    for (size_t i = 0; i < elems.size(); ++i) {
        const Element* e = elems[i];

        IF_DEBUG_REPAINT({
            auto cr = ctx.cr;
            cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
            cairo_set_source_rgb(cr, 0, 1, 0);
            cairo_set_line_width(cr, 1);
            cairo_rectangle(cr, e->getX(), e->getY(), e->getElementWidth(), e->getElementHeight());
            cairo_stroke(cr);
        });

        if (canBatchHighlighters && isBatchableHighlighter(e)) {
            const auto* first = static_cast<const Stroke*>(e);
            size_t runEnd = i + 1;
            std::vector<const Stroke*> visibleRun;
            if (e->intersectsArea(minX, minY, maxX - minX, maxY - minY)) {
                visibleRun.push_back(first);
            }
            while (runEnd < elems.size() && isBatchableHighlighter(elems[runEnd]) &&
                   sameHighlighterStyle(first, static_cast<const Stroke*>(elems[runEnd]))) {
                const Element* re = elems[runEnd];
                if (re->intersectsArea(minX, minY, maxX - minX, maxY - minY)) {
                    visibleRun.push_back(static_cast<const Stroke*>(re));
                }
                ++runEnd;
            }
            if (visibleRun.size() >= 2) {
                cairo_save(ctx.cr);
                cairo_push_group_with_content(ctx.cr, CAIRO_CONTENT_ALPHA);
                Context blindCtx = ctx;
                blindCtx.noColor = COLORBLIND;
                for (const Stroke* s: visibleRun) {
                    StrokeView(s).draw(blindCtx);
                }
                cairo_pattern_t* grp = cairo_pop_group(ctx.cr);
                cairo_set_operator(ctx.cr, ctx.highlighterOperator);
                Util::cairo_set_source_rgbi(ctx.cr, first->getColor(), StrokeView::getEffectiveHighlighterAlpha(first));
                cairo_mask(ctx.cr, grp);
                cairo_pattern_destroy(grp);
                cairo_restore(ctx.cr);
                IF_DEBUG_REPAINT(drawn += static_cast<int>(visibleRun.size()););
                i = runEnd - 1;
                continue;
            }
            if (visibleRun.size() == 1) {
                StrokeView(visibleRun.front()).draw(ctx);
                IF_DEBUG_REPAINT(drawn++;);
                i = runEnd - 1;
                continue;
            }
            IF_DEBUG_REPAINT(notDrawn += static_cast<int>(runEnd - i););
            i = runEnd - 1;
            continue;
        }

        if (e->intersectsArea(minX, minY, maxX - minX, maxY - minY)) {
            ElementView::createFromElement(e)->draw(ctx);
            IF_DEBUG_REPAINT(drawn++;);
        }
        IF_DEBUG_REPAINT(else { notDrawn++; });
    }

    if (useLayerGroup) {
        cairo_pop_group_to_source(ctx.cr);
        cairo_set_operator(ctx.cr, CAIRO_OPERATOR_OVER);
        cairo_paint_with_alpha(ctx.cr, layerOpacity);
        cairo_restore(ctx.cr);
    }
    IF_DEBUG_REPAINT(g_message("DBG:LayerView::draw: draw %i / not draw %i", drawn, notDrawn););
}
