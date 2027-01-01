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

bool hasCjkLegacyBloatedHeight(const PdfTextMarkup& m, double w, double h, double& outEffH) {
    if (m.quads.size() != 1 || m.quoteText.empty() || w <= 2.0 || h <= 2.0) {
        return false;
    }
    size_t cjkCount = 0;
    size_t visCount = 0;
    const char* p = m.quoteText.c_str();
    while (*p != '\0') {
        const gunichar uc = g_utf8_get_char(p);
        if (uc != ' ' && uc != '\t' && uc != '\n' && uc != '\r') {
            ++visCount;
            if ((uc >= 0x3400 && uc <= 0x9FFF) || (uc >= 0xF900 && uc <= 0xFAFF) ||
                (uc >= 0x20000 && uc <= 0x2FA1F)) {
                ++cjkCount;
            }
        }
        p = g_utf8_next_char(p);
    }
    if (cjkCount == 0 || visCount < 2) {
        return false;
    }
    const double estEm = w / static_cast<double>(visCount);
    if (estEm > 3.0 && h > estEm * 1.24) {
        outEffH = estEm * 1.10;
        return true;
    }
    return false;
}

void drawTextMarkups(ConstPageRef page, cairo_t* cr, const std::optional<Recolor>& screenRecolor) {
    const auto& markups = page->getTextMarkups();
    if (markups.empty()) {
        return;
    }

    const bool isSvgTarget = cairo_surface_get_type(cairo_get_target(cr)) == CAIRO_SURFACE_TYPE_SVG;
    const bool useOverForRecolor = screenRecolor.has_value() && !screenRecolor->convertColor(Colors::white).isLight();
    const cairo_operator_t hlOp =
            (isSvgTarget || useOverForRecolor) ? CAIRO_OPERATOR_OVER : page->getHighlighterOperator();

    double clipX1 = 0.0, clipY1 = 0.0, clipX2 = 0.0, clipY2 = 0.0;
    cairo_clip_extents(cr, &clipX1, &clipY1, &clipX2, &clipY2);
    const bool hasClip = (clipX2 > clipX1 && clipY2 > clipY1);

    // 1. Batch PDF text highlights per color/alpha into an offscreen alpha mask so adjacent rows and
    //    overlapping highlights never double-darken into muddy bands.
    if (isSvgTarget) {
        for (const auto& m: markups) {
            if (m.kind != PdfMarkupKind::Highlight) {
                continue;
            }
            Color col = screenRecolor.has_value() ? screenRecolor->convertColor(m.color) : m.color;
            cairo_save(cr);
            cairo_set_operator(cr, hlOp);
            cairo_set_source_rgba(cr, col.red / 255.0, col.green / 255.0, col.blue / 255.0,
                                  std::clamp(m.opacity, 0.15, 0.85));
            for (const auto& q: m.quads) {
                const double x = std::min(q.x1, q.x2);
                const double y = std::min(q.y1, q.y2);
                const double w = std::abs(q.x2 - q.x1);
                const double h = std::abs(q.y2 - q.y1);
                drawRoundedMarkupRect(cr, x, y, w, h, 1.6);
                cairo_fill(cr);
            }
            cairo_restore(cr);
        }
    } else {
        struct HlGroup {
            uint32_t key = 0;
            Color col{0};
            double alpha = 0.4;
            double minX = 1e30, minY = 1e30, maxX = -1e30, maxY = -1e30;
            std::vector<const PdfMarkupQuad*> quads;
        };
        std::vector<HlGroup> groups;
        for (const auto& m: markups) {
            if (m.kind != PdfMarkupKind::Highlight || m.quads.empty()) {
                continue;
            }
            Color col = screenRecolor.has_value() ? screenRecolor->convertColor(m.color) : m.color;
            const double alpha = std::clamp(m.opacity, 0.15, 0.85);
            const uint32_t alphaBucket = static_cast<uint32_t>(std::lround(alpha * 200.0)) & 0xFFU;
            const uint32_t key = (static_cast<uint32_t>(col.red) << 24) | (static_cast<uint32_t>(col.green) << 16) |
                                 (static_cast<uint32_t>(col.blue) << 8) | alphaBucket;

            HlGroup* target = nullptr;
            for (auto& g: groups) {
                if (g.key == key) {
                    target = &g;
                    break;
                }
            }
            for (const auto& q: m.quads) {
                const double x1 = std::min(q.x1, q.x2);
                const double y1 = std::min(q.y1, q.y2);
                const double x2 = std::max(q.x1, q.x2);
                const double y2 = std::max(q.y1, q.y2);
                if (x2 <= x1 || y2 <= y1) {
                    continue;
                }
                if (hasClip && (x2 < clipX1 - 2.0 || x1 > clipX2 + 2.0 || y2 < clipY1 - 2.0 || y1 > clipY2 + 2.0)) {
                    continue;
                }
                if (!target) {
                    groups.push_back(HlGroup{key, col, alpha});
                    target = &groups.back();
                }
                target->minX = std::min(target->minX, x1);
                target->minY = std::min(target->minY, y1);
                target->maxX = std::max(target->maxX, x2);
                target->maxY = std::max(target->maxY, y2);
                target->quads.push_back(&q);
            }
        }

        for (const auto& g: groups) {
            if (g.quads.empty() || g.maxX <= g.minX || g.maxY <= g.minY) {
                continue;
            }
            double gx1 = g.minX - 2.0;
            double gy1 = g.minY - 2.0;
            double gx2 = g.maxX + 2.0;
            double gy2 = g.maxY + 2.0;
            if (hasClip) {
                gx1 = std::max(gx1, clipX1 - 2.0);
                gy1 = std::max(gy1, clipY1 - 2.0);
                gx2 = std::min(gx2, clipX2 + 2.0);
                gy2 = std::min(gy2, clipY2 + 2.0);
            }
            if (gx2 <= gx1 || gy2 <= gy1) {
                continue;
            }

            cairo_save(cr);
            cairo_rectangle(cr, gx1, gy1, gx2 - gx1, gy2 - gy1);
            cairo_clip(cr);
            cairo_push_group_with_content(cr, CAIRO_CONTENT_ALPHA);
            cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 1.0);
            for (const auto* q: g.quads) {
                const double x = std::min(q->x1, q->x2);
                const double y = std::min(q->y1, q->y2);
                const double w = std::abs(q->x2 - q->x1);
                const double h = std::abs(q->y2 - q->y1);
                drawRoundedMarkupRect(cr, x, y, w, h, 1.6);
                cairo_fill(cr);
            }
            cairo_pattern_t* grp = cairo_pop_group(cr);
            cairo_set_operator(cr, hlOp);
            cairo_set_source_rgba(cr, g.col.red / 255.0, g.col.green / 255.0, g.col.blue / 255.0, g.alpha);
            cairo_mask(cr, grp);
            cairo_pattern_destroy(grp);
            cairo_restore(cr);
        }
    }

    // 2. Draw underlines and strikeouts above highlights with calibrated midline and refined stroke weight.
    for (const auto& m: markups) {
        if (m.kind == PdfMarkupKind::Highlight) {
            continue;
        }
        Color col = screenRecolor.has_value() ? screenRecolor->convertColor(m.color) : m.color;
        cairo_save(cr);
        cairo_set_source_rgba(cr, col.red / 255.0, col.green / 255.0, col.blue / 255.0,
                              std::clamp(m.opacity, 0.35, 1.0));
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
        for (const auto& q: m.quads) {
            const double x1 = std::min(q.x1, q.x2);
            const double x2 = std::max(q.x1, q.x2);
            const double y1 = std::min(q.y1, q.y2);
            const double y2 = std::max(q.y1, q.y2);
            const double w = x2 - x1;
            const double h = y2 - y1;
            double effH = h;
            double effY1 = y1;
            double effY2 = y2;
            if (hasCjkLegacyBloatedHeight(m, w, h, effH)) {
                const double excess = h - effH;
                effY1 = y1 + excess * 0.645;
                effY2 = y2 - excess * 0.355;
            }
            const bool isUl = (m.kind == PdfMarkupKind::Underline);
            const double lw = isUl ? std::clamp(effH * 0.072, 1.0, 1.70) : std::clamp(effH * 0.068, 0.95, 1.55);
            const double y = isUl ? (effY2 - std::max(0.45, lw * 0.35)) : (effY1 + effH * 0.51);
            cairo_set_line_width(cr, lw);
            cairo_move_to(cr, x1, y);
            cairo_line_to(cr, x2, y);
            cairo_stroke(cr);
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
