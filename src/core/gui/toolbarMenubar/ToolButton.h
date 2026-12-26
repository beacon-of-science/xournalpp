/*
 * Xournal++
 *
 * Part of the customizable toolbars
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <functional>
#include <memory>
#include <string>  // for string, allocator
#include <vector>

#include <gtk/gtk.h>  // for GtkWidget

#include "enums/Action.enum.h"  // for Action
#include "gui/PopoverFactory.h"
#include "util/Color.h"
#include "util/raii/GVariantSPtr.h"

#include "AbstractToolItem.h"  // for AbstractToolItem


class ToolButton: public AbstractToolItem {
public:
    struct ThicknessPreviewState {
        Color color{0xFF222F40U};
        bool isHighlighter = false;
        bool isEraser = false;
        bool flatHighlighterCap = true;
        bool darkMode = false;
        double highlighterAlpha = 0.40;
        bool reduceMotion = false;
        std::vector<double> dashes;
    };

    struct StationeryColorState {
        Color penColor{0xFF295FCFU};
        Color highlighterColor{0xFFF3CE45U};
        bool flatHighlighterCap = true;
        bool penFilled = false;
        bool hlFilled = false;
        bool reduceMotion = false;
        bool darkMode = false;
        int activeDrawingType = 0;   // DrawingType enum value (0 = default freehand)
        int displayDrawingType = 0;  // Active or last-selected DrawingType for icon display
    };

    ToolButton(std::string id, Category cat, Action action, std::string iconName, std::string description, bool toggle);
    ToolButton(std::string id, Category cat, Action action, GVariant* target, std::string iconName,
               std::string description);
    ~ToolButton() override = default;

    /// Optional callback returning active pen dash pattern (empty = solid or non-pen tool)
    static void setActiveDashProvider(std::function<std::vector<double>()> provider);
    static void setThicknessPreviewProvider(std::function<ThicknessPreviewState()> provider);
    static void queueRepaintThicknessButtons();
    static void setStationeryColorProvider(std::function<StationeryColorState()> provider);
    static void queueRepaintStationeryIcons();
    static void setLastSelectedShapeType(int drawingType);
    static int getLastSelectedShapeType();

public:
    std::string getToolDisplayName() const override;
    void setPopoverFactory(const PopoverFactory* factory);

protected:
    xoj::util::WidgetSPtr createItem(bool horizontal) override;

    GtkWidget* getNewToolIcon() const override;

protected:
    std::string iconName;
    std::string description;
    /// @brief If set, a MenuButton is added with this popover
    const PopoverFactory* popoverFactory = nullptr;
    Action action;
    /// @brief If set, the action target value the button corresponds to
    xoj::util::GVariantSPtr target;
    /// @brief Whether or not the button is a ToggleButton.
    bool toggle;
};
