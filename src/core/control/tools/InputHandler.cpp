#include "InputHandler.h"

#include <cmath>    // for hypot
#include <cstddef>  // for size_t

#include <glib.h>  // for g_get_monotonic_time

#include "control/AudioController.h"  // for AudioController
#include "control/Control.h"          // for Control
#include "control/ToolEnums.h"        // for TOOL_ERASER, TOOL_HIGHLIGHTER
#include "control/ToolHandler.h"      // for ToolHandler
#include "control/settings/Settings.h"
#include "model/Point.h"              // for Point, Point::NO_PRESSURE
#include "model/Stroke.h"             // for Stroke, StrokeTool::ERASER, STR...
#include "util/Color.h"               // for Color
#include "util/safe_casts.h"          // for as_unsigned

#include "filesystem.h"  // for path

InputHandler::InputHandler(Control* control, const PageRef& page): control(control), page(page) {}

InputHandler::~InputHandler() = default;

auto InputHandler::getStroke() const -> Stroke* { return stroke.get(); }

auto InputHandler::createStroke(Control* control) -> std::unique_ptr<Stroke> {
    ToolHandler* h = control->getToolHandler();

    auto s = std::make_unique<Stroke>();
    s->setWidth(h->getThickness());
    s->setColor(h->getColor());
    s->setFill(h->getFill());
    s->setLineStyle(h->getLineStyle());

    if (h->getToolType() == TOOL_PEN) {
        s->setToolType(StrokeTool::PEN);

#ifdef ENABLE_AUDIO
        if (auto* audioController = control->getAudioController(); audioController && audioController->isRecording()) {
            fs::path audioFilename = audioController->getAudioFilename();
            size_t sttime = audioController->getStartTime();
            size_t milliseconds = (as_unsigned(g_get_monotonic_time() / 1000) - sttime);
            s->setTimestamp(milliseconds);
            s->setAudioFilename(audioFilename);
        }
#endif
    } else if (h->getToolType() == TOOL_HIGHLIGHTER) {
        s->setToolType(StrokeTool::HIGHLIGHTER);
        if (control->getSettings() && control->getSettings()->isHighlighterFlatCap()) {
            s->setStrokeCapStyle(StrokeCapStyle::BUTT);
        } else {
            s->setStrokeCapStyle(StrokeCapStyle::ROUND);
        }
    } else if (h->getToolType() == TOOL_ERASER) {
        s->setToolType(StrokeTool::ERASER);
        // Whiteout thickness matches circular eraser cursor DIAMETER (2 * halfEraserSize)
        s->setWidth(h->getThickness() * 2.0);
        // Match active reading paper tint or page background color instead of harsh #FFFFFF scar
        Color coverCol = Colors::white;
        if (control->getSettings()) {
            switch (control->getSettings()->getReadingPaperTheme()) {
                case 1:
                    coverCol = Color(0xFFFFFEFAU);
                    break;
                case 2:
                    coverCol = Color(0xFFF8F3E8U);
                    break;
                case 3:
                    coverCol = Color(0xFFF1F3F5U);
                    break;
                default:
                    break;
            }
        }
        s->setColor(coverCol);
    } else if (h->getToolType() == TOOL_LASER_POINTER_PEN) {
        s->setToolType(StrokeTool::PEN);
    } else if (h->getToolType() == TOOL_LASER_POINTER_HIGHLIGHTER) {
        s->setToolType(StrokeTool::HIGHLIGHTER);
    }

    return s;
}

auto InputHandler::validMotion(Point p, Point q) -> bool {
    return std::hypot(p.x - q.x, p.y - q.y) >= PIXEL_MOTION_THRESHOLD;
}
