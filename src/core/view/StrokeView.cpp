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
    Color displayColor = s->getColor();
    if (ctx.screenRecolor.has_value()) {
        const uint8_t origAlpha = displayColor.alpha;
        displayColor = ctx.screenRecolor->convertColor(displayColor);
        displayColor.alpha = origAlpha;
    }
    const bool useOverForRecolor =
            ctx.screenRecolor.has_value() && !ctx.screenRecolor->convertColor(Colors::white).isLight();
    const cairo_operator_t effectiveHighlighterOp =
            useOverForRecolor ? CAIRO_OPERATOR_OVER : ctx.highlighterOperator;
    const auto surfaceType = cairo_surface_get_type(cairo_get_target(ctx.cr));
    const bool isSvgTarget = (surfaceType == CAIRO_SURFACE_TYPE_SVG);
    const bool isVectorTarget = (surfaceType == CAIRO_SURFACE_TYPE_SVG || surfaceType == CAIRO_SURFACE_TYPE_PDF);
    cairo_matrix_t curMat;
    cairo_get_matrix(ctx.cr, &curMat);
    const bool positiveUniformAxisAligned =
            (std::abs(curMat.xy) < 1e-6 && std::abs(curMat.yx) < 1e-6 && curMat.xx > 1e-6 && curMat.yy > 1e-6 &&
             std::abs(curMat.xx - curMat.yy) <= 1e-4 * std::max(curMat.xx, curMat.yy));
    const bool needAlphaGroup =
            !ctx.noColor && (((highlighter && s->getErasable() == nullptr) || filledHighlighter) || drawTranslucent);
    const bool useMask = needAlphaGroup && !isVectorTarget && positiveUniformAxisAligned;
    const bool useCairoGroup = needAlphaGroup && !useMask && !isVectorTarget;
    const bool useVectorGroup = needAlphaGroup && isVectorTarget;

    if (ctx.showCurrentEdition && filledHighlighter && s->getErasable() != nullptr) {
        // Currently being erased filled highlighter strokes need a special treatment
        ErasableStrokeView erasableStrokeView(*s->getErasable());
        erasableStrokeView.paintFilledHighlighter(ctx.cr, ctx.highlighterOperator);
        return;
    }

    // The mask/group will be colorblind
    const bool noColor = ctx.noColor || useMask || useCairoGroup || useVectorGroup;

    xoj::util::CairoSaveGuard saveGuard(ctx.cr);

    Mask mask;
    bool pushedCairoGroup = false;
    bool pushedVectorGroup = false;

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
    } else if (useVectorGroup) {
        // Keep PDF and SVG exports 100% vector while clipping the transparency group to the stroke bbox (+2pt AA).
        cairo_save(ctx.cr);
        const auto bb = s->getBoundingBox();
        const double pad = 2.0;
        cairo_rectangle(ctx.cr, bb.x - pad, bb.y - pad, bb.width + 2.0 * pad, bb.height + 2.0 * pad);
        cairo_clip(ctx.cr);
        cairo_push_group(ctx.cr);
        pushedVectorGroup = true;
        cr = ctx.cr;
    }

    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP[s->getStrokeCapStyle()]);

    if (auto fill = s->getFill(); fill != -1) {
        /**
         * Paint the filling
         */
        if (noColor) {
            if (useVectorGroup) {
                if (filledHighlighter) {
                    Util::cairo_set_source_rgbi(cr, displayColor, 1.0);
                } else {
                    Util::cairo_set_source_rgbi(cr, displayColor, static_cast<double>(fill) / 255.0);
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
            Util::cairo_set_source_rgbi(cr, displayColor, static_cast<double>(fill) / 255.0);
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
        if (useVectorGroup) {
            Util::cairo_set_source_rgbi(cr, displayColor, 1.0);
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
        Util::cairo_set_source_rgbi(cr, displayColor, getEffectiveHighlighterAlpha(s));
        cairo_set_operator(cr, effectiveHighlighterOp);
    } else {
        /**
         * Normal pen
         */
        Util::cairo_set_source_rgbi(cr, displayColor);
        cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    }

    if (ErasableStroke* erasable = s->getErasable(); erasable != nullptr && ctx.showCurrentEdition) {
        // don't render erasable for previews
        ErasableStrokeView erasableStrokeView(*erasable);
        erasableStrokeView.draw(cr);
    } else if (s->isFlatHighlighterNib()) {
        // True fixed upright chisel-nib Minkowski ribbon sweep (wide horizontal, narrow vertical)
        cairo_set_fill_rule(cr, CAIRO_FILL_RULE_WINDING);
        StrokeViewHelper::addFlatNibRibbonToCairo(cr, s->getPointVector(), s->getWidth());
        cairo_fill(cr);
    } else if (s->hasPressure() && !highlighter) {
        StrokeViewHelper::drawWithPressure(cr, s->getPointVector(), s->getLineStyle());
    } else {
        StrokeViewHelper::drawNoPressure(cr, s->getPointVector(), s->getWidth(), s->getLineStyle());
    }

    if (useMask || pushedCairoGroup || pushedVectorGroup) {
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
            cairo_set_operator(ctx.cr, highlighter ? effectiveHighlighterOp : CAIRO_OPERATOR_OVER);
            Util::cairo_set_source_rgbi(ctx.cr, displayColor, groupAlpha);
            mask.blitTo(ctx.cr);
        } else if (pushedCairoGroup) {
            cairo_pattern_t* pat = cairo_pop_group(ctx.cr);
            cairo_restore(ctx.cr);
            cairo_set_operator(ctx.cr, highlighter ? effectiveHighlighterOp : CAIRO_OPERATOR_OVER);
            Util::cairo_set_source_rgbi(ctx.cr, displayColor, groupAlpha);
            cairo_mask(ctx.cr, pat);
            cairo_pattern_destroy(pat);
        } else if (pushedVectorGroup) {
            cairo_pattern_t* pat = cairo_pop_group(ctx.cr);
            cairo_restore(ctx.cr);
            cairo_set_source(ctx.cr, pat);
            // Keep SVG on OVER to avoid Cairo SVG MULTIPLY rasterization; PDF supports native vector blend modes.
            cairo_set_operator(ctx.cr, (!isSvgTarget && highlighter) ? effectiveHighlighterOp : CAIRO_OPERATOR_OVER);
            cairo_paint_with_alpha(ctx.cr, groupAlpha);
            cairo_pattern_destroy(pat);
        }
    }
}
