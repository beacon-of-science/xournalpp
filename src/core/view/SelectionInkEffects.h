/*
 * Xournal++
 *
 * Three-layer ink halo, high-contrast rim, and screen-downward micro-elevation shadow
 * for active canvas selections.
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <cstdint>
#include <memory>

#include <cairo.h>
#include <gdk/gdk.h>

#include "util/Color.h"

namespace xoj::view {

enum class SelectionBackdrop : uint8_t {
    Light = 0,
    Warm = 1,
    Dark = 2,
};

struct SelectionEffectInput {
    int contentWidthPx = 0;
    int contentHeightPx = 0;
    bool flipX = false;
    bool flipY = false;
    bool singleOpaqueImage = false;
    SelectionBackdrop backdrop = SelectionBackdrop::Light;
    GdkRGBA selectionColor{0.16, 0.37, 0.81, 1.0};
    uint64_t contentRevision = 0;
};

class SelectionInkEffects {
public:
    SelectionInkEffects();
    ~SelectionInkEffects();

    SelectionInkEffects(const SelectionInkEffects&) = delete;
    SelectionInkEffects& operator=(const SelectionInkEffects&) = delete;

    void clear() noexcept;
    bool isValid() const noexcept;

    bool ensureBuilt(cairo_surface_t* cleanContentArgb32, const SelectionEffectInput& input);

    void paintUnderlay(cairo_t* cr,
                       double contentOriginX,
                       double contentOriginY,
                       double scaleX,
                       double scaleY,
                       double rotationRad,
                       const SelectionEffectInput& input) const;

    int getGuardBandPx() const noexcept;
    uint64_t getBuildCount() const noexcept;
    double getLastBuildDurationUs() const noexcept;

    static SelectionBackdrop classifyBackdrop(Color effectiveBgColor, bool darkUiActive) noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

}  // namespace xoj::view
