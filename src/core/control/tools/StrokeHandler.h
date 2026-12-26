/*
 * Xournal++
 *
 * Handles input of strokes
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <memory>  // for unique_ptr
#include <vector>  // for vector

#include <gdk/gdk.h>  // for GdkEventKey

#include "control/shaperecognizer/ShapeRecognizer.h"
#include "model/PageRef.h"  // for PageRef
#include "model/Point.h"    // for Point
#include "util/Range.h"

#include "InputHandler.h"            // for InputHandler
#include "SnapToGridInputHandler.h"  // for SnapToGridInputHandler

class Control;
class Layer;
class PositionInputData;
class Stroke;

namespace xoj::util {
template <class T>
class DispatchPool;
};

namespace xoj::view {
class OverlayView;
class Repaintable;
class StrokeToolView;
};  // namespace xoj::view

namespace StrokeStabilizer {
class Base;
class Active;
}  // namespace StrokeStabilizer

/**
 * @brief The stroke handler draws a stroke on a XojPageView
 */
class StrokeHandler: public InputHandler {
public:
    StrokeHandler(Control* control, const PageRef& page);
    ~StrokeHandler() override;

    void onSequenceCancelEvent() override;
    bool onMotionNotifyEvent(const PositionInputData& pos, double zoom) override;
    void onButtonReleaseEvent(const PositionInputData& pos, double zoom) override;
    void onButtonPressEvent(const PositionInputData& pos, double zoom) override;
    void onButtonDoublePressEvent(const PositionInputData& pos, double zoom) override;
    bool onKeyPressEvent(const KeyEvent& event) override;
    bool onKeyReleaseEvent(const KeyEvent& event) override;

    void paintTo(Point point);

    auto createView(xoj::view::Repaintable* parent) const -> std::unique_ptr<xoj::view::OverlayView> override;

    const std::shared_ptr<xoj::util::DispatchPool<xoj::view::StrokeToolView>>& getViewPool() const;

protected:
    void drawSegmentTo(const Point& point);

    void strokeRecognizerDetected(std::unique_ptr<Stroke> recognized, Layer* layer);

    /// Finalizes the stroke using the provided pressure and release timestamp.
    /// Returns true if the stroke geometry/pressures were resampled in place (requires full range redraw).
    bool finalizeStroke(double pressure, guint32 releaseTimestamp = 0);

protected:
    Point buttonDownPoint;  // used for tapSelect and filtering - never snapped to grid.
    SnapToGridInputHandler snappingHandler;

    bool hasPressure;

private:
    std::unique_ptr<StrokeStabilizer::Base> stabilizer;

    std::shared_ptr<xoj::util::DispatchPool<xoj::view::StrokeToolView>> viewPool;

    // Hold-to-Shape state (supports lines, arrows, circles, ellipses, rectangles, triangles, polygons, polylines)
    guint holdTimerId = 0;
    bool holdSnappedShape = false;
    bool recognitionRejected = false;
    bool shiftLineActive = false;
    Point shiftLineAnchor{};
    ShapeRecognizer::Kind snappedKind = ShapeRecognizer::Kind::None;
    Point holdAnchorStart{};
    Point holdSnapRefEnd{};
    Point holdFixedAnchor{};
    Point holdLastRawPos{};
    double holdSnappedWidth = 0.0;
    double preSnapBaseWidth = 0.0;
    double currentZoom = 1.0;
    Layer* strokeStartLayer = nullptr;
    std::vector<Point> preSnapPoints;
    std::vector<Point> snappedBasePoints;
    Range maxDirtyExtent;

    struct VelocitySample {
        Point pt{};
        guint32 timestamp = 0;
    };
    std::vector<VelocitySample> recentMotionSamples;
    double computeEndSpeedScreenPxPerMs(guint32 releaseTimestamp, guint32& outIdleMs) const;

    void cancelHoldTimer();
    void armHoldTimer();
    bool trySnapToShape();
    void updateSnappedShapeOnMotion(const Point& rawPagePt);
    void revertToPreSnapStroke();
    void applySnapToGridOnStroke(Stroke& target);
    static gboolean onHoldTimerFired(gpointer userData);

    friend class StrokeStabilizer::Active;

    static constexpr double MAX_WIDTH_VARIATION = 0.3;
};
