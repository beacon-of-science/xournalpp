#include "DocumentView.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>  // for __shared_ptr_access, uni...
#include <vector>  // for vector

#include <glib.h>  // for g_message

#include "model/Layer.h"                     // for Layer
#include "model/PageType.h"                  // for PageTypeFormat
#include "model/XojPage.h"                   // for XojPage
#include "view/DebugShowRepaintBounds.h"     // for IF_DEBUG_REPAINT
#include "view/View.h"                       // for EditionTreatment, NORMAL...
#include "view/background/BackgroundView.h"  // for BackgroundFlags, Backgro...

#include "LayerView.h"  // for LayerView

namespace {
void drawRoundedMarkupRect(cairo_t* cr, double x, double y, double w, double h, double r) {
    if (w <= 0.0 || h <= 0.0) {
        return;
    }
    r = std::min({r, w * 0.5, h * 0.5});
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI * 0.5, 0.0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0.0, M_PI * 0.5);
    cairo_arc(cr, x + r, y + h - r, r, M_PI * 0.5, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, M_PI * 1.5);
    cairo_close_path(cr);
}

void drawTextMarkups(ConstPageRef page, cairo_t* cr, const std::optional<Recolor>& screenRecolor) {
    const auto& markups = page->getTextMarkups();
    if (markups.empty()) {
        return;
    }
    for (const auto& m: markups) {
        Color col = m.color;
        if (screenRecolor.has_value()) {
            col = screenRecolor->convertColor(col);
        }
        const double r = col.red / 255.0;
        const double g = col.green / 255.0;
        const double b = col.blue / 255.0;
        cairo_save(cr);
        if (m.kind == PdfMarkupKind::Highlight) {
            const bool isSvgTarget = cairo_surface_get_type(cairo_get_target(cr)) == CAIRO_SURFACE_TYPE_SVG;
            cairo_set_operator(cr, (isSvgTarget || screenRecolor.has_value()) ? CAIRO_OPERATOR_OVER :
                                                                                page->getHighlighterOperator());
            cairo_set_source_rgba(cr, r, g, b, std::clamp(m.opacity, 0.15, 0.85));
            for (const auto& q: m.quads) {
                const double x = std::min(q.x1, q.x2);
                const double y = std::min(q.y1, q.y2);
                const double w = std::abs(q.x2 - q.x1);
                const double h = std::abs(q.y2 - q.y1);
                drawRoundedMarkupRect(cr, x, y, w, h, 1.6);
                cairo_fill(cr);
            }
        } else {
            cairo_set_source_rgba(cr, r, g, b, std::clamp(m.opacity, 0.35, 1.0));
            cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
            for (const auto& q: m.quads) {
                const double x1 = std::min(q.x1, q.x2);
                const double x2 = std::max(q.x1, q.x2);
                const double y1 = std::min(q.y1, q.y2);
                const double y2 = std::max(q.y1, q.y2);
                const double lw = std::clamp((y2 - y1) * 0.085, 1.1, 2.2);
                const double y = (m.kind == PdfMarkupKind::Underline) ? (y2 - 0.8) : ((y1 + y2) * 0.5);
                cairo_set_line_width(cr, lw);
                cairo_move_to(cr, x1, y);
                cairo_line_to(cr, x2, y);
                cairo_stroke(cr);
            }
        }
        cairo_restore(cr);
    }
}
}  // namespace

/**
 * Mark stroke with Audio
 */
void DocumentView::setMarkAudioStroke(bool markAudioStroke) { this->markAudioStroke = markAudioStroke; }

void DocumentView::setScreenRecolor(std::optional<Recolor> recolor) { this->screenRecolor = std::move(recolor); }

void DocumentView::setPdfCache(PdfCache* cache) { pdfCache = cache; }

/**
 * Drawing first step
 * @param page The page to draw
 * @param cr Draw to this context
 * @param dontRenderEditingStroke false to draw currently drawing stroke
 */
void DocumentView::initDrawing(ConstPageRef page, cairo_t* cr, bool dontRenderEditingStroke) {
    this->cr = cr;
    this->page = page;
    this->dontRenderEditingStroke = dontRenderEditingStroke;
}

/**
 * Last step in drawing
 */
void DocumentView::finializeDrawing() {
    IF_DEBUG_REPAINT({
        double minX;
        double maxX;
        double minY;
        double maxY;
        cairo_clip_extents(cr, &minX, &minY, &maxX, &maxY);
        if (minX > 1 || minY > 1 || maxX < page->getWidth() - 1 || maxY < page->getHeight() - 1) {
            g_message("DBG:rerender area: %6.2f < x < %6.2f ; %6.2f < y < %6.2f", minX, maxX, minY, maxY);
            cairo_set_source_rgb(cr, 1, 0, 0);
            cairo_set_line_width(cr, 1);
            cairo_rectangle(cr, minX + 3, minY + 3, maxX - minX - 6, maxY - minY - 6);
            cairo_stroke(cr);
        } else {
            g_message("DBG:rerender complete");
        }
    });

    this->page = nullptr;
    this->cr = nullptr;
}

/**
 * Draw the background
 */
void DocumentView::drawBackground(xoj::view::BackgroundFlags bgFlags) const {
    auto bgView = xoj::view::BackgroundView::createForPage(page, bgFlags, pdfCache);
    bgView->draw(cr);
    // Recolor non-Image paper backgrounds in place before painting layer elements so
    // inserted images (including transparent PNGs and rotated photos) stay 100% original.
    if (this->screenRecolor.has_value() && page->getBackgroundType().format != PageTypeFormat::Image) {
        cairo_save(cr);
        this->screenRecolor->recolorCurrentCairoRegion(cr);
        cairo_restore(cr);
    }
}

void DocumentView::drawPage(ConstPageRef page, cairo_t* cr, bool dontRenderEditingStroke,
                            xoj::view::BackgroundFlags flags) {
    initDrawing(page, cr, dontRenderEditingStroke);

    drawBackground(flags);
    drawTextMarkups(page, cr, this->screenRecolor);

    xoj::view::Context context{cr, (xoj::view::NonAudioTreatment)this->markAudioStroke,
                               (xoj::view::EditionTreatment) !this->dontRenderEditingStroke, xoj::view::NORMAL_COLOR,
                               page->getHighlighterOperator(), this->screenRecolor};
    for (const Layer* layer: page->getLayersView()) {
        if (layer->isVisible()) {
            xoj::view::LayerView layerView(layer);
            layerView.draw(context);
        }
    }

    finializeDrawing();
}


void DocumentView::drawLayersOfPage(const LayerRangeVector& layerRange, ConstPageRef page, cairo_t* cr,
                                    bool dontRenderEditingStroke, xoj::view::BackgroundFlags flags) {
    initDrawing(page, cr, dontRenderEditingStroke);

    drawBackground(flags);
    drawTextMarkups(page, cr, this->screenRecolor);

    size_t layerCount = page->getLayerCount();
    std::map<size_t, const Layer*> visibleLayers;

    for (LayerRangeEntry e: layerRange) {
        auto last = e.last;
        if (last >= layerCount) {
            last = layerCount - 1;
        }
        for (size_t x = e.first; x <= last; x++) {
            visibleLayers[x] = page->getLayersView()[x];
        }
    }

    xoj::view::Context context{cr, (xoj::view::NonAudioTreatment)this->markAudioStroke,
                               (xoj::view::EditionTreatment) !this->dontRenderEditingStroke, xoj::view::NORMAL_COLOR,
                               page->getHighlighterOperator(), this->screenRecolor};
    for (auto&& [_, l]: visibleLayers) {
        xoj::view::LayerView layerView(l);
        layerView.draw(context);
    }

    finializeDrawing();
}
