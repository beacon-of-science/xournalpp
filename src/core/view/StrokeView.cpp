#include "StrokeView.h"

#include <algorithm>  // for max
#include <cmath>      // for ceil

#include <glib.h>  // for g_warning

#include "model/Stroke.h"    // for Stroke, StrokeTool::HIGHLIGHTER
#include "util/Assert.h"     // for xoj_assert
#include "util/Color.h"      // for cairo_set_source_rgbi
#include "util/Rectangle.h"  // for Rectangle
#include "view/Mask.h"       // for Mask
#include "view/View.h"       // for Context, OPACITY_NO_AUDIO, view

#include "ErasableStrokeView.h"  // for ErasableStrokeView
#include "StrokeViewHelper.h"
#include "filesystem.h"  // for path

class ErasableStroke;

using xoj::util::Rectangle;
using namespace xoj::view;

StrokeView::StrokeView(const Stroke* s): s(s) {}

double StrokeView::getEffectiveHighlighterAlpha(const Stroke* s) {
    if (!s) {
        return OPACITY_HIGHLIGHTER;
    }
    if (s->getFill() != -1) {
        return static_cast<double>(s->getFill()) / 255.0;
    }
    const uint8_t ca = s->getColor().alpha;
    if (ca > 0 && ca < 255) {
        return static_cast<double>(ca) / 255.0;
    }
    return OPACITY_HIGHLIGHTER;
}

void StrokeView::draw(const Context& ctx) const {

    if (s->getPointCount() < 2) {
        // Should not happen
        g_warning("View::StrokeView::draw empty stroke...");
        return;
    }

    const bool highlighter = s->getToolType() == StrokeTool::HIGHLIGHTER;
    const bool filledHighlighter = highlighter && s->getFill() != -1;
    const bool drawTranslucent = ctx.fadeOutNonAudio && s->getAudioFilename().empty();
    const bool isSvgTarget = (cairo_surface_get_type(cairo_get_target(ctx.cr)) == CAIRO_SURFACE_TYPE_SVG);
    cairo_matrix_t curMat;
    cairo_get_matrix(ctx.cr, &curMat);
    const bool positiveUniformAxisAligned =
            (std::abs(curMat.xy) < 1e-6 && std::abs(curMat.yx) < 1e-6 && curMat.xx > 1e-6 && curMat.yy > 1e-6 &&
             std::abs(curMat.xx - curMat.yy) <= 1e-4 * std::max(curMat.xx, curMat.yy));
    const bool needAlphaGroup =
            !ctx.noColor && (((highlighter && s->getErasable() == nullptr) || filledHighlighter) || drawTranslucent);
    const bool useMask = needAlphaGroup && !isSvgTarget && positiveUniformAxisAligned;
    const bool useCairoGroup = needAlphaGroup && !useMask && !isSvgTarget;
    const bool useSvgVectorGroup = needAlphaGroup && isSvgTarget;

    if (ctx.showCurrentEdition && filledHighlighter && s->getErasable() != nullptr) {
        // Currently being erased filled highlighter strokes need a special treatment
        ErasableStrokeView erasableStrokeView(*s->getErasable());
        erasableStrokeView.paintFilledHighlighter(ctx.cr, ctx.highlighterOperator);
        return;
    }

    // The mask/group will be colorblind
    const bool noColor = ctx.noColor || useMask || useCairoGroup || useSvgVectorGroup;

    xoj::util::CairoSaveGuard saveGuard(ctx.cr);

    Mask mask;
    bool pushedCairoGroup = false;
    bool pushedSvgGroup = false;

    // If not using a mask, draw directly onto the given cairo context
    cairo_t* cr = ctx.cr;

    if (useMask) {
        /**
         * To avoid visual glitches when different translucent cairo_stroke are painted,
         * they are painted without colors to a mask which will in turn be blitted (see below)
         */
        const double zoom = curMat.xx;
        xoj_assert(zoom > 0.0);

        /**
         * Create a mask tailored to the stroke's bounding box
         */
        mask = Mask(cairo_get_target(ctx.cr), Range(s->getBoundingBox()), zoom);
        cr = mask.get();
    } else if (useCairoGroup) {
        // Selection flips/non-uniform scales/rotations cannot use positive isotropic Mask.
        // Push an alpha group clipped to the stroke bbox so CTM is preserved with zero self-overlap darkening.
        cairo_save(ctx.cr);
        const auto bb = s->getBoundingBox();
        const double pad = std::max(2.0, 0.5 * s->getWidth() + 2.0);
        cairo_rectangle(ctx.cr, bb.x - pad, bb.y - pad, bb.width + 2.0 * pad, bb.height + 2.0 * pad);
        cairo_clip(ctx.cr);
        cairo_push_group_with_content(ctx.cr, CAIRO_CONTENT_ALPHA);
        pushedCairoGroup = true;
        cr = ctx.cr;
    } else if (useSvgVectorGroup) {
        // Keep SVG exports 100% vector: avoid alpha Mask rasterization and MULTIPLY fallback.
        cairo_push_group(ctx.cr);
        pushedSvgGroup = true;
        cr = ctx.cr;
    }

    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP[s->getStrokeCapStyle()]);

    if (auto fill = s->getFill(); fill != -1) {
        /**
         * Paint the filling
         */
        if (noColor) {
            if (useSvgVectorGroup) {
                if (filledHighlighter) {
                    Util::cairo_set_source_rgbi(cr, s->getColor(), 1.0);
                } else {
                    Util::cairo_set_source_rgbi(cr, s->getColor(), static_cast<double>(fill) / 255.0);
                }
            } else {
                // Painting on an Alpha-only mask. No need for colors.
                if (filledHighlighter) {
                    cairo_set_source_rgba(cr, 1, 1, 1, 1);
                } else {
                    cairo_set_source_rgba(cr, 1, 1, 1, static_cast<double>(fill) / 255.0);
                }
            }
        } else {
            Util::cairo_set_source_rgbi(cr, s->getColor(), static_cast<double>(fill) / 255.0);
        }
        cairo_set_operator(cr, (useMask || useCairoGroup) ? CAIRO_OPERATOR_SOURCE : CAIRO_OPERATOR_OVER);

        if (ErasableStroke* erasable = s->getErasable(); erasable != nullptr && ctx.showCurrentEdition) {
            // don't render erasable for previews
            ErasableStrokeView erasableStrokeView(*erasable);
            erasableStrokeView.drawFilling(cr);
        } else {
            StrokeViewHelper::pathToCairo(cr, s->getPointVector());
            cairo_fill(cr);
        }
    }

    /**
     * Picking the colors and alpha values, and the operator
     */
    if (noColor) {
        if (useSvgVectorGroup) {
            Util::cairo_set_source_rgbi(cr, s->getColor(), 1.0);
            cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
        } else {
            /**
             * No color: painting onto an alpha mask. Colors will be applied upon blitting.
             */
            cairo_set_source_rgba(cr, 1, 1, 1, 1);
            cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
        }
    } else if (highlighter) {
        /**
         * Highlighter without filling.
         */
        Util::cairo_set_source_rgbi(cr, s->getColor(), getEffectiveHighlighterAlpha(s));
        cairo_set_operator(cr, ctx.highlighterOperator);
    } else {
        /**
         * Normal pen
         */
        Util::cairo_set_source_rgbi(cr, s->getColor());
        cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    }

    if (ErasableStroke* erasable = s->getErasable(); erasable != nullptr && ctx.showCurrentEdition) {
        // don't render erasable for previews
        ErasableStrokeView erasableStrokeView(*erasable);
        erasableStrokeView.draw(cr);
    } else if (highlighter && s->getStrokeCapStyle() == StrokeCapStyle::BUTT && !s->getLineStyle().hasDashes()) {
        // True fixed upright chisel-nib Minkowski ribbon sweep (wide horizontal, narrow vertical)
        StrokeViewHelper::addFlatNibRibbonToCairo(cr, s->getPointVector(), s->getWidth());
        cairo_fill(cr);
    } else if (s->hasPressure() && !highlighter) {
        StrokeViewHelper::drawWithPressure(cr, s->getPointVector(), s->getLineStyle());
    } else {
        StrokeViewHelper::drawNoPressure(cr, s->getPointVector(), s->getWidth(), s->getLineStyle());
    }

    if (useMask || pushedCairoGroup || pushedSvgGroup) {
        /**
         * Opacity for the mask/group's content: the base value depends on the tool:
         * Pen                     : 1
         * Highlighter (no filling): OPACITY_HIGHLIGHTER
         * Highlighter (filled)    : s->getFill() / 255
         */
        double groupAlpha = highlighter ? getEffectiveHighlighterAlpha(s) : 1.0;

        // If the stroke has no audio attached, we draw it (even more) translucent
        if (drawTranslucent) {
            groupAlpha *= OPACITY_NO_AUDIO;
            groupAlpha = std::max(MINIMAL_ALPHA, groupAlpha);
        }

        if (useMask) {
            cairo_set_operator(ctx.cr, highlighter ? ctx.highlighterOperator : CAIRO_OPERATOR_OVER);
            Util::cairo_set_source_rgbi(ctx.cr, s->getColor(), groupAlpha);
            mask.blitTo(ctx.cr);
        } else if (pushedCairoGroup) {
            cairo_pattern_t* pat = cairo_pop_group(ctx.cr);
            cairo_restore(ctx.cr);
            cairo_set_operator(ctx.cr, highlighter ? ctx.highlighterOperator : CAIRO_OPERATOR_OVER);
            Util::cairo_set_source_rgbi(ctx.cr, s->getColor(), groupAlpha);
            cairo_mask(ctx.cr, pat);
            cairo_pattern_destroy(pat);
        } else if (pushedSvgGroup) {
            cairo_pop_group_to_source(ctx.cr);
            cairo_set_operator(ctx.cr, CAIRO_OPERATOR_OVER);
            cairo_paint_with_alpha(ctx.cr, groupAlpha);
        }
    }
}
