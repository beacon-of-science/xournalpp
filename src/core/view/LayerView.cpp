#include "LayerView.h"

#include <algorithm>  // for max, min
#include <cmath>      // for abs
#include <memory>     // for unique_ptr
#include <vector>     // for vector

#include <cairo.h>  // for cairo_clip_extents, cairo_rectangle
#include <glib.h>   // for g_message

#include "model/Element.h"  // for Element
#include "model/Layer.h"    // for Layer
#include "model/Stroke.h"   // for Stroke
#include "util/Color.h"     // for cairo_set_source_rgbi
#include "util/Range.h"     // for Range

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

template <typename ElemContainer>
Range computeClippedUnionRange(const ElemContainer& elements, double minX, double minY, double maxX, double maxY) {
    Range rg;
    for (const auto* el: elements) {
        const auto bb = el->getBoundingBox();
        if (bb.width >= 0.0 && bb.height >= 0.0) {
            rg = rg.unite(Range(bb));
        }
    }
    if (!rg.isValid() || rg.empty()) {
        return rg;
    }
    constexpr double AA_PAD = 2.0;
    rg.addPadding(AA_PAD);
    if (maxX > minX && maxY > minY) {
        rg.minX = std::max(rg.minX, minX - AA_PAD);
        rg.minY = std::max(rg.minY, minY - AA_PAD);
        rg.maxX = std::min(rg.maxX, maxX + AA_PAD);
        rg.maxY = std::min(rg.maxY, maxY + AA_PAD);
    }
    return rg;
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

    std::vector<const Element*> elems;
    for (auto const& e: layer->getElementsView()) {
        elems.push_back(e);
    }

    const double layerOpacity = layer->getOpacity();
    const Layer::BlendMode blendMode = layer->getBlendMode();
    const bool useLayerGroup = (layerOpacity < 0.999) || (blendMode != Layer::BlendMode::Normal);
    if (useLayerGroup) {
        // Clip the offscreen transparency group to the union bbox of visible elements (+2pt AA margin)
        // so 400%+HiDPI never allocates 128MB~513MB empty full-page buffers.
        std::vector<const Element*> visibleElems;
        visibleElems.reserve(elems.size());
        for (const Element* e: elems) {
            if (e->intersectsArea(minX, minY, maxX - minX, maxY - minY)) {
                visibleElems.push_back(e);
            }
        }
        const Range layerRg = computeClippedUnionRange(visibleElems, minX, minY, maxX, maxY);
        if (!layerRg.isValid() || layerRg.empty()) {
            IF_DEBUG_REPAINT(g_message("DBG:LayerView::draw: draw 0 / not draw %zu", elems.size()););
            return;
        }
        cairo_save(ctx.cr);
        cairo_rectangle(ctx.cr, layerRg.minX, layerRg.minY, layerRg.getWidth(), layerRg.getHeight());
        cairo_clip(ctx.cr);
        cairo_push_group(ctx.cr);
    }

    const auto surfaceType = cairo_surface_get_type(cairo_get_target(ctx.cr));
    const bool isVectorTarget = (surfaceType == CAIRO_SURFACE_TYPE_SVG || surfaceType == CAIRO_SURFACE_TYPE_PDF);
    const bool canBatchHighlighters = !isVectorTarget && !ctx.noColor && !ctx.fadeOutNonAudio;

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
                const Range runRg = computeClippedUnionRange(visibleRun, minX, minY, maxX, maxY);
                if (runRg.isValid() && !runRg.empty()) {
                    cairo_save(ctx.cr);
                    cairo_rectangle(ctx.cr, runRg.minX, runRg.minY, runRg.getWidth(), runRg.getHeight());
                    cairo_clip(ctx.cr);
                    cairo_push_group_with_content(ctx.cr, CAIRO_CONTENT_ALPHA);
                    Context blindCtx = ctx;
                    blindCtx.noColor = COLORBLIND;
                    for (const Stroke* s: visibleRun) {
                        StrokeView(s).draw(blindCtx);
                    }
                    cairo_pattern_t* grp = cairo_pop_group(ctx.cr);
                    const bool useOverForRecolor =
                            ctx.screenRecolor.has_value() && !ctx.screenRecolor->convertColor(Colors::white).isLight();
                    const cairo_operator_t hlOp = useOverForRecolor ? CAIRO_OPERATOR_OVER : ctx.highlighterOperator;
                    Color hlCol = first->getColor();
                    if (ctx.screenRecolor.has_value()) {
                        hlCol = ctx.screenRecolor->convertColor(hlCol);
                    }
                    cairo_set_operator(ctx.cr, hlOp);
                    Util::cairo_set_source_rgbi(ctx.cr, hlCol, StrokeView::getEffectiveHighlighterAlpha(first));
                    cairo_mask(ctx.cr, grp);
                    cairo_pattern_destroy(grp);
                    cairo_restore(ctx.cr);
                }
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
        cairo_operator_t layerOp = CAIRO_OPERATOR_OVER;
        if (surfaceType != CAIRO_SURFACE_TYPE_SVG) {
            if (blendMode == Layer::BlendMode::Multiply) {
                layerOp = CAIRO_OPERATOR_MULTIPLY;
            } else if (blendMode == Layer::BlendMode::Screen) {
                layerOp = CAIRO_OPERATOR_SCREEN;
            }
        }
        cairo_pop_group_to_source(ctx.cr);
        cairo_set_operator(ctx.cr, layerOp);
        cairo_paint_with_alpha(ctx.cr, layerOpacity);
        cairo_restore(ctx.cr);
    }
    IF_DEBUG_REPAINT(g_message("DBG:LayerView::draw: draw %i / not draw %i", drawn, notDrawn););
}
