#include "ToolMenuHandler.h"

#include <algorithm>  // for max
#include <array>
#include <cmath>
#include <sstream>    // for istringstream

#include "control/Control.h"                         // for Control
#include "control/PageBackgroundChangeController.h"  // for PageBackgroundChangeController
#include "control/ScrollHandler.h"                   // for ScrollHandler
#include "control/actions/ActionDatabase.h"          // for ActionDatabase
#include "control/settings/Settings.h"               // for Settings
#include "gui/GladeGui.h"                            // for GladeGui
#include "gui/GladeSearchpath.h"
#include "gui/MainWindow.h"
#include "gui/ToolitemDragDrop.h"  // for ToolitemDragDrop
#include "gui/menus/popoverMenus/PageTypeSelectionPopover.h"
#include "gui/translate/AcademicTranslatePopover.h"
#include "gui/toolbarMenubar/model/ColorPalette.h"  // for Palette
#include "gui/toolbarMenubar/model/ToolbarData.h"   // for ToolbarData
#include "gui/toolbarMenubar/model/ToolbarEntry.h"  // for ToolbarEntry
#include "gui/toolbarMenubar/model/ToolbarItem.h"   // for ToolbarItem
#include "gui/toolbarMenubar/model/ToolbarModel.h"  // for ToolbarModel
#include "plugin/Plugin.h"                          // for ToolbarButtonEntr<
#include "util/GVariantTemplate.h"                  // for gVariantType
#include "util/GtkUtil.h"
#include "util/NamedColor.h"  // for NamedColor
#include "util/PathUtil.h"
#include "util/StringUtils.h"  // for StringUtils
#include "util/XojMsgBox.h"
#include "util/gtk4_helper.h"
#include "util/i18n.h"  // for _

#include "AbstractToolItem.h"            // for AbstractToolItem
#include "ColorSelectorToolItem.h"       // for ColorSelectorToolItem
#include "ColorToolItem.h"               // for ColorToolItem
#include "DrawingTypeComboToolButton.h"  // for DrawingTypeComboToolButton
#include "ToolButton.h"
#include "FontButton.h"                  // for FontButton
#include "PluginPlaceholderLabel.h"      // for PluginPlaceholderLabel
#include "PluginToolButton.h"            // for PluginToolButton
#include "SeparatorItem.h"
#include "SpacerItem.h"
#include "StylePopoverFactory.h"     // for ToolButtonWithStylePopover
#include "ToolButton.h"              // for ToolButton
#include "ToolPageLayer.h"           // for ToolPageLayer
#include "ToolPageSpinner.h"         // for ToolPageSpinner
#include "ToolPdfCombocontrol.h"     // for ToolPdfCombocontrol
#include "ToolSelectCombocontrol.h"  // for ToolSelectComboc...
#include "ToolZoomSlider.h"          // for ToolZoomSlider
#include "TooltipToolButton.h"       // for TooltipToolButton
#include "config-dev.h"              // for TOOLBAR_CONFIG
#include "config-features.h"         // for ENABLE_PLUGINS
#include "filesystem.h"              // for exists


using std::string;

namespace {
class SmartEraserPopoverFactory: public PopoverFactory {
public:
    explicit SmartEraserPopoverFactory(Control* control): control(control) {}

    GtkWidget* createPopover() const override {
        GtkWidget* popover = gtk_popover_new();
        gtk_style_context_add_class(gtk_widget_get_style_context(popover), "highlighter-opacity-popover");

        GtkWidget* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        gtk_widget_set_size_request(root, 268, -1);
        gtk_widget_set_margin_start(root, 14);
        gtk_widget_set_margin_end(root, 14);
        gtk_widget_set_margin_top(root, 12);
        gtk_widget_set_margin_bottom(root, 12);

        GtkWidget* title = gtk_label_new("智能橡皮擦");
        gtk_label_set_xalign(GTK_LABEL(title), 0.0f);
        gtk_style_context_add_class(gtk_widget_get_style_context(title), "hl-opacity-title");
        gtk_box_pack_start(GTK_BOX(root), title, FALSE, FALSE, 0);

        // Eraser size selector (all 5 sizes accessible from popover)
        GtkWidget* szHdr = gtk_label_new("橡皮大小");
        gtk_label_set_xalign(GTK_LABEL(szHdr), 0.0f);
        gtk_style_context_add_class(gtk_widget_get_style_context(szHdr), "hl-opacity-sub");
        gtk_box_pack_start(GTK_BOX(root), szHdr, FALSE, FALSE, 0);

        GtkWidget* szRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
        gtk_box_set_homogeneous(GTK_BOX(szRow), TRUE);
        struct SizeChip {
            ToolSize sz;
            const char* label;
        };
        static constexpr std::array<SizeChip, 5> kSizes{{
                {TOOL_SIZE_VERY_FINE, "极细"},
                {TOOL_SIZE_FINE, "细"},
                {TOOL_SIZE_MEDIUM, "中"},
                {TOOL_SIZE_THICK, "粗"},
                {TOOL_SIZE_VERY_THICK, "特粗"},
        }};
        struct EraserModeCtx {
            Control* ctrl;
            EraserType type;
            GtkWidget* popover;
            std::array<GtkWidget*, 3> btns{};
            std::array<GtkWidget*, 5> sizeBtns{};
            GtkWidget* chkHlOnly = nullptr;
            GtkWidget* chkAutoBack = nullptr;
            bool syncing = false;
        };

        GtkWidget* modeBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        struct ModeEntry {
            EraserType type;
            const char* label;
            const char* tip;
        };
        static constexpr std::array<ModeEntry, 3> kModes{{
                {ERASER_TYPE_DEFAULT, "局部标准擦", "按橡皮圆范围切分擦除笔迹"},
                {ERASER_TYPE_DELETE_STROKE, "整笔快速擦", "轻触一下删除整条笔迹"},
                {ERASER_TYPE_WHITEOUT, "涂白遮盖", "用纸面底色覆盖局部内容"},
        }};
        auto* ctx = new EraserModeCtx{this->control, ERASER_TYPE_DEFAULT, popover, {}, {}, nullptr, nullptr, false};

        auto syncActive = [](EraserModeCtx* c) {
            const EraserType cur = c->ctrl->getToolHandler()->getEraserType();
            for (size_t i = 0; i < kModes.size(); ++i) {
                GtkStyleContext* sc = gtk_widget_get_style_context(c->btns[i]);
                if (kModes[i].type == cur) {
                    gtk_style_context_add_class(sc, "active");
                } else {
                    gtk_style_context_remove_class(sc, "active");
                }
            }
            const ToolSize curSz = c->ctrl->getToolHandler()->getTool(TOOL_ERASER).getSize();
            for (size_t i = 0; i < kSizes.size(); ++i) {
                if (!c->sizeBtns[i]) continue;
                GtkStyleContext* sc = gtk_widget_get_style_context(c->sizeBtns[i]);
                if (kSizes[i].sz == curSz) {
                    gtk_style_context_add_class(sc, "hl-chip-active");
                } else {
                    gtk_style_context_remove_class(sc, "hl-chip-active");
                }
            }
        };

        for (size_t i = 0; i < kSizes.size(); ++i) {
            GtkWidget* sb = gtk_button_new_with_label(kSizes[i].label);
            gtk_button_set_relief(GTK_BUTTON(sb), GTK_RELIEF_NONE);
            gtk_widget_set_can_focus(sb, FALSE);
            gtk_style_context_add_class(gtk_widget_get_style_context(sb), "hl-opacity-chip");
            g_object_set_data(G_OBJECT(sb), "eraser-sz-val", GINT_TO_POINTER(static_cast<int>(kSizes[i].sz)));
            ctx->sizeBtns[i] = sb;
            g_signal_connect(sb, "clicked",
                             G_CALLBACK(+[](GtkButton* btn, gpointer p) {
                                 auto* c = static_cast<EraserModeCtx*>(p);
                                 const auto sz = static_cast<ToolSize>(
                                         GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "eraser-sz-val")));
                                 c->ctrl->getToolHandler()->selectTool(TOOL_ERASER);
                                 c->ctrl->getToolHandler()->setSize(sz);
                                 c->ctrl->getActionDatabase()->fireChangeActionState(Action::TOOL_SIZE, sz);
                                 for (size_t j = 0; j < kSizes.size(); ++j) {
                                     if (!c->sizeBtns[j]) continue;
                                     GtkStyleContext* sc = gtk_widget_get_style_context(c->sizeBtns[j]);
                                     if (kSizes[j].sz == sz) gtk_style_context_add_class(sc, "hl-chip-active");
                                     else gtk_style_context_remove_class(sc, "hl-chip-active");
                                 }
                             }),
                             ctx);
            gtk_box_pack_start(GTK_BOX(szRow), sb, TRUE, TRUE, 0);
        }
        gtk_box_pack_start(GTK_BOX(root), szRow, FALSE, FALSE, 0);

        for (size_t i = 0; i < kModes.size(); ++i) {
            GtkWidget* b = gtk_button_new_with_label(kModes[i].label);
            gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
            gtk_widget_set_can_focus(b, FALSE);
            gtk_widget_set_tooltip_text(b, kModes[i].tip);
            gtk_style_context_add_class(gtk_widget_get_style_context(b), "smart-eraser-mode-btn");
            if (GtkWidget* ch = gtk_bin_get_child(GTK_BIN(b)); GTK_IS_LABEL(ch)) {
                gtk_label_set_xalign(GTK_LABEL(ch), 0.0f);
            }
            ctx->btns[i] = b;
            g_object_set_data(G_OBJECT(b), "eraser-mode-val", GINT_TO_POINTER(static_cast<int>(kModes[i].type)));
            g_signal_connect(b, "clicked",
                             G_CALLBACK(+[](GtkButton* btn, gpointer p) {
                                 auto* c = static_cast<EraserModeCtx*>(p);
                                 const auto t = static_cast<EraserType>(
                                         GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "eraser-mode-val")));
                                 c->ctrl->getToolHandler()->setEraserType(t);
                                 c->ctrl->getToolHandler()->selectTool(TOOL_ERASER);
                                 c->ctrl->getToolHandler()->fireToolChanged();
                                 for (size_t j = 0; j < kModes.size(); ++j) {
                                     GtkStyleContext* sc = gtk_widget_get_style_context(c->btns[j]);
                                     if (kModes[j].type == t) gtk_style_context_add_class(sc, "active");
                                     else gtk_style_context_remove_class(sc, "active");
                                 }
                                 gtk_popover_popdown(GTK_POPOVER(c->popover));
                             }),
                             ctx);
            gtk_box_pack_start(GTK_BOX(modeBox), b, FALSE, FALSE, 0);
        }
        syncActive(ctx);
        g_signal_connect_data(popover, "destroy",
                              G_CALLBACK(+[](GtkWidget*, gpointer p) { delete static_cast<EraserModeCtx*>(p); }), ctx,
                              nullptr, GConnectFlags(0));
        gtk_box_pack_start(GTK_BOX(root), modeBox, FALSE, FALSE, 0);

        GtkWidget* sep = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
        gtk_box_pack_start(GTK_BOX(root), sep, FALSE, FALSE, 2);

        GtkWidget* chkHlOnly = gtk_check_button_new_with_label("只擦除荧光笔（保护钢笔字迹）");
        gtk_widget_set_can_focus(chkHlOnly, FALSE);
        gtk_style_context_add_class(gtk_widget_get_style_context(chkHlOnly), "translate-cfg-chk");
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(chkHlOnly),
                                     this->control->getSettings()->isEraserHighlighterOnly());
        ctx->chkHlOnly = chkHlOnly;
        g_signal_connect(chkHlOnly, "toggled",
                         G_CALLBACK(+[](GtkToggleButton* tb, gpointer p) {
                             auto* c = static_cast<EraserModeCtx*>(p);
                             if (c && !c->syncing && c->ctrl && c->ctrl->getSettings()) {
                                 c->ctrl->getSettings()->setEraserHighlighterOnly(
                                         gtk_toggle_button_get_active(tb) != FALSE);
                             }
                         }),
                         ctx);
        gtk_box_pack_start(GTK_BOX(root), chkHlOnly, FALSE, FALSE, 0);

        GtkWidget* chkAutoBack = gtk_check_button_new_with_label("擦完抬笔自动切回上一支笔");
        gtk_widget_set_can_focus(chkAutoBack, FALSE);
        gtk_style_context_add_class(gtk_widget_get_style_context(chkAutoBack), "translate-cfg-chk");
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(chkAutoBack),
                                     this->control->getSettings()->isEraserAutoSwitchBack());
        ctx->chkAutoBack = chkAutoBack;
        g_signal_connect(chkAutoBack, "toggled",
                         G_CALLBACK(+[](GtkToggleButton* tb, gpointer p) {
                             auto* c = static_cast<EraserModeCtx*>(p);
                             if (c && !c->syncing && c->ctrl && c->ctrl->getSettings()) {
                                 c->ctrl->getSettings()->setEraserAutoSwitchBack(
                                         gtk_toggle_button_get_active(tb) != FALSE);
                             }
                         }),
                         ctx);
        gtk_box_pack_start(GTK_BOX(root), chkAutoBack, FALSE, FALSE, 0);

        g_signal_connect(popover, "show",
                         G_CALLBACK(+[](GtkWidget*, gpointer p) {
                             auto* c = static_cast<EraserModeCtx*>(p);
                             if (!c || !c->ctrl) {
                                 return;
                             }
                             if (auto* w = c->ctrl->getWindow(); w && w->getTranslatePopover()) {
                                 w->getTranslatePopover()->hideIfUnpinned();
                             }
                             c->syncing = true;
                             const EraserType cur = c->ctrl->getToolHandler()->getEraserType();
                             for (size_t i = 0; i < kModes.size(); ++i) {
                                 GtkStyleContext* sc = gtk_widget_get_style_context(c->btns[i]);
                                 if (kModes[i].type == cur) {
                                     gtk_style_context_add_class(sc, "active");
                                 } else {
                                     gtk_style_context_remove_class(sc, "active");
                                 }
                             }
                             const ToolSize curSz = c->ctrl->getToolHandler()->getTool(TOOL_ERASER).getSize();
                             for (size_t i = 0; i < kSizes.size(); ++i) {
                                 if (!c->sizeBtns[i]) continue;
                                 GtkStyleContext* sc = gtk_widget_get_style_context(c->sizeBtns[i]);
                                 if (kSizes[i].sz == curSz) gtk_style_context_add_class(sc, "hl-chip-active");
                                 else gtk_style_context_remove_class(sc, "hl-chip-active");
                             }
                             if (c->ctrl->getSettings()) {
                                 if (c->chkHlOnly) {
                                     gtk_toggle_button_set_active(
                                             GTK_TOGGLE_BUTTON(c->chkHlOnly),
                                             c->ctrl->getSettings()->isEraserHighlighterOnly());
                                 }
                                 if (c->chkAutoBack) {
                                     gtk_toggle_button_set_active(
                                             GTK_TOGGLE_BUTTON(c->chkAutoBack),
                                             c->ctrl->getSettings()->isEraserAutoSwitchBack());
                                 }
                             }
                             c->syncing = false;
                         }),
                         ctx);

        gtk_container_add(GTK_CONTAINER(popover), root);
        gtk_widget_show_all(root);
        return popover;
    }

private:
    Control* control = nullptr;
};

class ShapeDrawingPopoverFactory: public PopoverFactory {
public:
    explicit ShapeDrawingPopoverFactory(Control* control): control(control) {}

    GtkWidget* createPopover() const override {
        GtkWidget* popover = gtk_popover_new();
        gtk_style_context_add_class(gtk_widget_get_style_context(popover), "shape-picker-popover");

        GtkWidget* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
        gtk_widget_set_size_request(root, 248, -1);
        gtk_widget_set_margin_start(root, 8);
        gtk_widget_set_margin_end(root, 8);
        gtk_widget_set_margin_top(root, 8);
        gtk_widget_set_margin_bottom(root, 8);

        GtkWidget* header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        GtkWidget* title = gtk_label_new("绘制常见图形");
        gtk_widget_set_halign(title, GTK_ALIGN_START);
        gtk_style_context_add_class(gtk_widget_get_style_context(title), "hl-opacity-title");
        GtkWidget* exitBtn = gtk_button_new_with_label("自由手写");
        gtk_button_set_relief(GTK_BUTTON(exitBtn), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(exitBtn, FALSE);
        gtk_style_context_add_class(gtk_widget_get_style_context(exitBtn), "shape-picker-freehand-btn");
        struct ExitFreehandCtx {
            Control* control;
            GtkWidget* popover;
        };
        g_signal_connect_data(
                exitBtn, "clicked",
                G_CALLBACK(+[](GtkButton*, gpointer p) {
                    auto* ctx = static_cast<ExitFreehandCtx*>(p);
                    ToolButton::setLastSelectedShapeType(0);
                    ctx->control->setToolDrawingType(DRAWING_TYPE_DEFAULT);
                    ToolButton::queueRepaintStationeryIcons();
                    gtk_popover_popdown(GTK_POPOVER(ctx->popover));
                }),
                new ExitFreehandCtx{this->control, popover},
                [](gpointer p, GClosure*) { delete static_cast<ExitFreehandCtx*>(p); },
                GConnectFlags(0));
        gtk_box_pack_start(GTK_BOX(header), title, TRUE, TRUE, 0);
        gtk_box_pack_end(GTK_BOX(header), exitBtn, FALSE, FALSE, 0);
        gtk_widget_set_margin_bottom(header, 4);
        gtk_box_pack_start(GTK_BOX(root), header, FALSE, FALSE, 0);

        struct ShapeSpec {
            DrawingType type;
            Action action;
            const char* label;
            bool isToggleOption;
        };
        static constexpr std::array<ShapeSpec, 8> kShapes{{
                {DRAWING_TYPE_LINE, Action::TOOL_DRAW_LINE, "直线", false},
                {DRAWING_TYPE_RECTANGLE, Action::TOOL_DRAW_RECTANGLE, "矩形", false},
                {DRAWING_TYPE_ELLIPSE, Action::TOOL_DRAW_ELLIPSE, "圆形 / 椭圆", false},
                {DRAWING_TYPE_ARROW, Action::TOOL_DRAW_ARROW, "单向箭头", false},
                {DRAWING_TYPE_DOUBLE_ARROW, Action::TOOL_DRAW_DOUBLE_ARROW, "双向箭头", false},
                {DRAWING_TYPE_COORDINATE_SYSTEM, Action::TOOL_DRAW_COORDINATE_SYSTEM, "直角坐标系", false},
                {DRAWING_TYPE_SPLINE, Action::TOOL_DRAW_SPLINE, "平滑曲线", false},
                {DRAWING_TYPE_SHAPE_RECOGNIZER, Action::TOOL_DRAW_SHAPE_RECOGNIZER, "一笔自动识别图形", true},
        }};

        struct PopState {
            Control* control = nullptr;
            GtkWidget* popover = nullptr;
            std::array<GtkWidget*, 8> checkAreas{};
            std::array<GtkWidget*, 8> rowBtns{};
            GtkWidget* fillCheckArea = nullptr;
            GtkWidget* fillRowBtn = nullptr;
        };
        auto* st = new PopState{this->control, popover};

        auto drawCheckGlyph = +[](GtkWidget* w, cairo_t* cr, gpointer p) -> gboolean {
            auto* ps = static_cast<PopState*>(p);
            const int key = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "shape-check-key"));
            const bool isBoolCheckbox = (key == 99 || key == static_cast<int>(DRAWING_TYPE_SHAPE_RECOGNIZER));
            bool checked = false;
            if (ps->control && ps->control->getToolHandler()) {
                ToolHandler* th = ps->control->getToolHandler();
                if (key == 99) {
                    checked = th->getActiveTool()->getFill();
                } else {
                    checked = (th->getDrawingType(SelectedTool::toolbar) == static_cast<DrawingType>(key));
                }
            }
            GtkWidget* top = gtk_widget_get_toplevel(ps->popover);
            const bool dark = top && gtk_style_context_has_class(gtk_widget_get_style_context(top), "darkMode");
            const double ww = gtk_widget_get_allocated_width(w);
            const double hh = gtk_widget_get_allocated_height(w);
            const double cx = ww * 0.5;
            const double cy = hh * 0.5;

            if (!isBoolCheckbox) {
                // Proper radio-dot indicator for mutually exclusive DrawingType options
                const double r = 6.8;
                cairo_arc(cr, cx, cy, r, 0.0, 2.0 * M_PI);
                if (checked) {
                    cairo_set_source_rgb(cr, dark ? 0x4E / 255.0 : 0x29 / 255.0, dark ? 0x84 / 255.0 : 0x5F / 255.0,
                                         dark ? 0xF0 / 255.0 : 0xCF / 255.0);
                    cairo_set_line_width(cr, 1.8);
                    cairo_stroke(cr);
                    cairo_arc(cr, cx, cy, 3.6, 0.0, 2.0 * M_PI);
                    cairo_fill(cr);
                } else {
                    if (dark) cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.30);
                    else cairo_set_source_rgba(cr, 0x3F / 255.0, 0x51 / 255.0, 0x6A / 255.0, 0.38);
                    cairo_set_line_width(cr, 1.4);
                    cairo_stroke(cr);
                }
                return FALSE;
            }

            // Rounded square checkbox for independent boolean toggles (shape recognizer / fill)
            const double sz = 15.0;
            const double x = (ww - sz) * 0.5;
            const double y = (hh - sz) * 0.5;
            const double r = 4.0;
            cairo_new_sub_path(cr);
            cairo_arc(cr, x + sz - r, y + r, r, -M_PI * 0.5, 0.0);
            cairo_arc(cr, x + sz - r, y + sz - r, r, 0.0, M_PI * 0.5);
            cairo_arc(cr, x + r, y + sz - r, r, M_PI * 0.5, M_PI);
            cairo_arc(cr, x + r, y + r, r, M_PI, M_PI * 1.5);
            cairo_close_path(cr);
            if (checked) {
                cairo_set_source_rgb(cr, dark ? 0x4E / 255.0 : 0x29 / 255.0, dark ? 0x84 / 255.0 : 0x5F / 255.0,
                                     dark ? 0xF0 / 255.0 : 0xCF / 255.0);
                cairo_fill(cr);
                cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
                cairo_set_line_width(cr, 1.9);
                cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
                cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
                cairo_move_to(cr, x + 3.6, y + 7.8);
                cairo_line_to(cr, x + 6.5, y + 10.6);
                cairo_line_to(cr, x + 11.4, y + 4.8);
                cairo_stroke(cr);
            } else {
                if (dark) {
                    cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.28);
                } else {
                    cairo_set_source_rgba(cr, 0x3F / 255.0, 0x51 / 255.0, 0x6A / 255.0, 0.36);
                }
                cairo_set_line_width(cr, 1.3);
                cairo_stroke(cr);
            }
            return FALSE;
        };

        auto drawShapeIcon = +[](GtkWidget* w, cairo_t* cr, gpointer p) -> gboolean {
            auto* ps = static_cast<PopState*>(p);
            const auto dt = static_cast<DrawingType>(GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "shape-icon-dt")));
            const bool active = ps->control && ps->control->getToolHandler() &&
                                (ps->control->getToolHandler()->getDrawingType(SelectedTool::toolbar) == dt);
            GtkWidget* top = gtk_widget_get_toplevel(ps->popover);
            const bool dark = top && gtk_style_context_has_class(gtk_widget_get_style_context(top), "darkMode");
            if (active) {
                cairo_set_source_rgb(cr, dark ? 0x99 / 255.0 : 0x29 / 255.0, dark ? 0xBC / 255.0 : 0x5F / 255.0,
                                     dark ? 1.0 : 0xCF / 255.0);
            } else if (dark) {
                cairo_set_source_rgb(cr, 0xCC / 255.0, 0xD5 / 255.0, 0xE3 / 255.0);
            } else {
                cairo_set_source_rgb(cr, 0x3F / 255.0, 0x51 / 255.0, 0x6A / 255.0);
            }
            const double ww = gtk_widget_get_allocated_width(w);
            const double hh = gtk_widget_get_allocated_height(w);
            const double sc = std::min(ww, hh) / 20.0;
            cairo_save(cr);
            cairo_translate(cr, (ww - 20.0 * sc) * 0.5, (hh - 20.0 * sc) * 0.5);
            cairo_scale(cr, sc, sc);
            cairo_set_line_width(cr, 1.8);
            cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
            cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
            switch (dt) {
                case DRAWING_TYPE_LINE:
                    cairo_move_to(cr, 3.5, 16.5);
                    cairo_line_to(cr, 16.5, 3.5);
                    cairo_stroke(cr);
                    cairo_arc(cr, 3.5, 16.5, 1.5, 0.0, 2.0 * M_PI);
                    cairo_arc(cr, 16.5, 3.5, 1.5, 0.0, 2.0 * M_PI);
                    cairo_fill(cr);
                    break;
                case DRAWING_TYPE_RECTANGLE:
                    cairo_rectangle(cr, 3.0, 4.5, 14.0, 11.0);
                    cairo_stroke(cr);
                    break;
                case DRAWING_TYPE_ELLIPSE:
                    cairo_arc(cr, 10.0, 10.0, 6.8, 0.0, 2.0 * M_PI);
                    cairo_stroke(cr);
                    break;
                case DRAWING_TYPE_ARROW:
                    cairo_move_to(cr, 3.5, 16.5);
                    cairo_line_to(cr, 16.0, 4.0);
                    cairo_move_to(cr, 10.5, 4.0);
                    cairo_line_to(cr, 16.0, 4.0);
                    cairo_line_to(cr, 16.0, 9.5);
                    cairo_stroke(cr);
                    break;
                case DRAWING_TYPE_DOUBLE_ARROW:
                    cairo_move_to(cr, 3.5, 16.5);
                    cairo_line_to(cr, 16.5, 3.5);
                    cairo_move_to(cr, 11.2, 3.5);
                    cairo_line_to(cr, 16.5, 3.5);
                    cairo_line_to(cr, 16.5, 8.8);
                    cairo_move_to(cr, 8.8, 16.5);
                    cairo_line_to(cr, 3.5, 16.5);
                    cairo_line_to(cr, 3.5, 11.2);
                    cairo_stroke(cr);
                    break;
                case DRAWING_TYPE_COORDINATE_SYSTEM:
                    cairo_move_to(cr, 4.0, 16.5);
                    cairo_line_to(cr, 4.0, 3.0);
                    cairo_move_to(cr, 2.2, 5.2);
                    cairo_line_to(cr, 4.0, 3.0);
                    cairo_line_to(cr, 5.8, 5.2);
                    cairo_move_to(cr, 3.2, 15.8);
                    cairo_line_to(cr, 17.0, 15.8);
                    cairo_move_to(cr, 14.8, 14.0);
                    cairo_line_to(cr, 17.0, 15.8);
                    cairo_line_to(cr, 14.8, 17.6);
                    cairo_stroke(cr);
                    break;
                case DRAWING_TYPE_SPLINE:
                    cairo_move_to(cr, 3.0, 15.0);
                    cairo_curve_to(cr, 6.5, 2.5, 13.5, 17.5, 17.0, 5.0);
                    cairo_stroke(cr);
                    break;
                case DRAWING_TYPE_SHAPE_RECOGNIZER:
                    cairo_rectangle(cr, 3.0, 7.0, 8.8, 8.8);
                    cairo_stroke(cr);
                    cairo_move_to(cr, 14.8, 3.0);
                    cairo_line_to(cr, 15.7, 5.3);
                    cairo_line_to(cr, 18.0, 6.2);
                    cairo_line_to(cr, 15.7, 7.1);
                    cairo_line_to(cr, 14.8, 9.4);
                    cairo_line_to(cr, 13.9, 7.1);
                    cairo_line_to(cr, 11.6, 6.2);
                    cairo_line_to(cr, 13.9, 5.3);
                    cairo_close_path(cr);
                    cairo_fill(cr);
                    break;
                default:
                    break;
            }
            cairo_restore(cr);
            return FALSE;
        };

        auto syncAll = [st]() {
            if (!st->control || !st->control->getToolHandler()) return;
            const DrawingType cur = st->control->getToolHandler()->getDrawingType(SelectedTool::toolbar);
            for (size_t i = 0; i < kShapes.size(); ++i) {
                if (st->checkAreas[i]) gtk_widget_queue_draw(st->checkAreas[i]);
                if (st->rowBtns[i]) {
                    GtkStyleContext* sc = gtk_widget_get_style_context(st->rowBtns[i]);
                    if (cur == kShapes[i].type) gtk_style_context_add_class(sc, "active");
                    else gtk_style_context_remove_class(sc, "active");
                }
            }
            if (st->fillCheckArea) gtk_widget_queue_draw(st->fillCheckArea);
            if (st->fillRowBtn) {
                GtkStyleContext* sc = gtk_widget_get_style_context(st->fillRowBtn);
                if (st->control->getToolHandler()->getActiveTool()->getFill()) gtk_style_context_add_class(sc, "active");
                else gtk_style_context_remove_class(sc, "active");
            }
        };

        // Compact 2-column grid for the 7 shape rows so drafting tools at the bottom stay visible at 150% DPI.
        GtkWidget* shapeGrid = gtk_grid_new();
        gtk_grid_set_row_spacing(GTK_GRID(shapeGrid), 2);
        gtk_grid_set_column_spacing(GTK_GRID(shapeGrid), 4);
        gtk_grid_set_column_homogeneous(GTK_GRID(shapeGrid), TRUE);
        gtk_box_pack_start(GTK_BOX(root), shapeGrid, FALSE, FALSE, 0);

        for (size_t i = 0; i < kShapes.size(); ++i) {
            if (i == 7) {
                GtkWidget* sep = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
                gtk_widget_set_margin_top(sep, 3);
                gtk_widget_set_margin_bottom(sep, 3);
                gtk_box_pack_start(GTK_BOX(root), sep, FALSE, FALSE, 0);
            }
            GtkWidget* btn = gtk_button_new();
            gtk_button_set_relief(GTK_BUTTON(btn), GTK_RELIEF_NONE);
            gtk_widget_set_can_focus(btn, FALSE);
            gtk_style_context_add_class(gtk_widget_get_style_context(btn), "shape-picker-row");
            GtkWidget* hb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);

            GtkWidget* chk = gtk_drawing_area_new();
            gtk_widget_set_size_request(chk, 16, 16);
            gtk_widget_set_valign(chk, GTK_ALIGN_CENTER);
            g_object_set_data(G_OBJECT(chk), "shape-check-key", GINT_TO_POINTER(static_cast<int>(kShapes[i].type)));
            g_signal_connect(chk, "draw", G_CALLBACK(drawCheckGlyph), st);

            GtkWidget* ico = gtk_drawing_area_new();
            gtk_widget_set_size_request(ico, 22, 22);
            gtk_widget_set_valign(ico, GTK_ALIGN_CENTER);
            g_object_set_data(G_OBJECT(ico), "shape-icon-dt", GINT_TO_POINTER(static_cast<int>(kShapes[i].type)));
            g_signal_connect(ico, "draw", G_CALLBACK(drawShapeIcon), st);

            GtkWidget* lbl = gtk_label_new(kShapes[i].label);
            gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
            gtk_box_pack_start(GTK_BOX(hb), chk, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(hb), ico, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(hb), lbl, TRUE, TRUE, 0);
            gtk_container_add(GTK_CONTAINER(btn), hb);

            struct ClickCtx {
                PopState* ps;
                DrawingType type;
                Action action;
                bool keepOpen;
            };
            g_signal_connect_data(
                    btn, "clicked",
                    G_CALLBACK(+[](GtkButton*, gpointer cp) {
                        auto* c = static_cast<ClickCtx*>(cp);
                        if (!c->ps->control || !c->ps->control->getToolHandler()) return;
                        const bool already = (c->ps->control->getToolHandler()->getDrawingType(SelectedTool::toolbar) ==
                                              c->type);
                        if (!already) {
                            ToolButton::setLastSelectedShapeType(static_cast<int>(c->type));
                        } else {
                            ToolButton::setLastSelectedShapeType(0);
                        }
                        c->ps->control->getActionDatabase()->fireChangeActionState(c->action, !already);
                        ToolButton::queueRepaintStationeryIcons();
                        gtk_widget_queue_draw(c->ps->popover);
                        if (!c->keepOpen) {
                            gtk_popover_popdown(GTK_POPOVER(c->ps->popover));
                        }
                    }),
                    new ClickCtx{st, kShapes[i].type, kShapes[i].action, kShapes[i].isToggleOption},
                    [](gpointer cp, GClosure*) { delete static_cast<ClickCtx*>(cp); }, GConnectFlags(0));

            st->checkAreas[i] = chk;
            st->rowBtns[i] = btn;
            if (i < 7) {
                gtk_grid_attach(GTK_GRID(shapeGrid), btn, static_cast<gint>(i % 2), static_cast<gint>(i / 2), 1, 1);
            } else {
                gtk_box_pack_start(GTK_BOX(root), btn, FALSE, FALSE, 0);
            }
        }

        // Fill toggle row (checkbox)
        GtkWidget* fillBtn = gtk_button_new();
        gtk_button_set_relief(GTK_BUTTON(fillBtn), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(fillBtn, FALSE);
        gtk_style_context_add_class(gtk_widget_get_style_context(fillBtn), "shape-picker-row");
        GtkWidget* fhb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 9);
        GtkWidget* fchk = gtk_drawing_area_new();
        gtk_widget_set_size_request(fchk, 18, 18);
        g_object_set_data(G_OBJECT(fchk), "shape-check-key", GINT_TO_POINTER(99));
        g_signal_connect(fchk, "draw", G_CALLBACK(drawCheckGlyph), st);
        GtkWidget* fLbl = gtk_label_new("图形半透明填充");
        gtk_label_set_xalign(GTK_LABEL(fLbl), 0.0f);
        gtk_box_pack_start(GTK_BOX(fhb), fchk, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(fhb), fLbl, TRUE, TRUE, 0);
        gtk_container_add(GTK_CONTAINER(fillBtn), fhb);
        g_signal_connect(fillBtn, "clicked",
                         G_CALLBACK(+[](GtkButton*, gpointer p) {
                             auto* ps = static_cast<PopState*>(p);
                             if (!ps->control || !ps->control->getToolHandler()) return;
                             const bool nextFill = !ps->control->getToolHandler()->getActiveTool()->getFill();
                             ps->control->getActionDatabase()->fireChangeActionState(Action::TOOL_FILL, nextFill);
                             gtk_widget_queue_draw(ps->fillCheckArea);
                             if (ps->fillRowBtn) {
                                 GtkStyleContext* sc = gtk_widget_get_style_context(ps->fillRowBtn);
                                 if (nextFill) gtk_style_context_add_class(sc, "active");
                                 else gtk_style_context_remove_class(sc, "active");
                             }
                         }),
                         st);
        st->fillCheckArea = fchk;
        st->fillRowBtn = fillBtn;
        gtk_box_pack_start(GTK_BOX(root), fillBtn, FALSE, FALSE, 0);

        // Fill opacity slider (10% - 100%)
        GtkWidget* fillOpHdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_widget_set_margin_start(fillOpHdr, 8);
        gtk_widget_set_margin_end(fillOpHdr, 6);
        GtkWidget* fillOpLbl = gtk_label_new("填充不透明度");
        gtk_label_set_xalign(GTK_LABEL(fillOpLbl), 0.0f);
        gtk_style_context_add_class(gtk_widget_get_style_context(fillOpLbl), "hl-opacity-sub");
        GtkWidget* fillOpVal = gtk_label_new("50%");
        gtk_style_context_add_class(gtk_widget_get_style_context(fillOpVal), "hl-opacity-sub");
        gtk_box_pack_start(GTK_BOX(fillOpHdr), fillOpLbl, TRUE, TRUE, 0);
        gtk_box_pack_end(GTK_BOX(fillOpHdr), fillOpVal, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(root), fillOpHdr, FALSE, FALSE, 0);

        GtkWidget* fillScale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 10.0, 100.0, 5.0);
        gtk_scale_set_draw_value(GTK_SCALE(fillScale), FALSE);
        gtk_widget_set_margin_start(fillScale, 6);
        gtk_widget_set_margin_end(fillScale, 6);
        gtk_range_set_value(GTK_RANGE(fillScale), 50.0);
        g_object_set_data(G_OBJECT(fillScale), "val-lbl", fillOpVal);
        g_signal_connect(fillScale, "value-changed",
                         G_CALLBACK(+[](GtkRange* r, gpointer p) {
                             auto* ps = static_cast<PopState*>(p);
                             if (!ps->control || !ps->control->getToolHandler()) return;
                             const int pct = std::clamp(static_cast<int>(std::lround(gtk_range_get_value(r))), 10, 100);
                             const int alpha = std::clamp(static_cast<int>(std::lround(pct * 2.55)), 25, 255);
                             if (auto* lbl = GTK_LABEL(g_object_get_data(G_OBJECT(r), "val-lbl"))) {
                                 gtk_label_set_text(lbl, (std::to_string(pct) + "%").c_str());
                             }
                             ToolHandler* th = ps->control->getToolHandler();
                             th->setPenFill(alpha);
                             th->setHighlighterFill(alpha);
                             th->fireToolChanged();
                         }),
                         st);
        gtk_box_pack_start(GTK_BOX(root), fillScale, FALSE, FALSE, 0);

        // Quick toggles for virtual drafting instruments (Setsquare & Compass)
        GtkWidget* geoSep = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
        gtk_widget_set_margin_top(geoSep, 4);
        gtk_widget_set_margin_bottom(geoSep, 2);
        gtk_box_pack_start(GTK_BOX(root), geoSep, FALSE, FALSE, 0);

        GtkWidget* geoRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_box_set_homogeneous(GTK_BOX(geoRow), TRUE);
        auto addGeoToggle = [&](const char* label, Action act) {
            GtkWidget* gb = gtk_button_new_with_label(label);
            gtk_button_set_relief(GTK_BUTTON(gb), GTK_RELIEF_NONE);
            gtk_widget_set_can_focus(gb, FALSE);
            gtk_style_context_add_class(gtk_widget_get_style_context(gb), "hl-opacity-chip");
            g_object_set_data(G_OBJECT(gb), "geo-act", GINT_TO_POINTER(static_cast<int>(act)));
            g_signal_connect(gb, "clicked",
                             G_CALLBACK(+[](GtkButton* b, gpointer p) {
                                 auto* ps = static_cast<PopState*>(p);
                                 const auto a = static_cast<Action>(
                                         GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "geo-act")));
                                 bool cur = false;
                                 if (auto actRef = ps->control->getActionDatabase()->getAction(a)) {
                                     if (GVariant* stVar = g_action_get_state(G_ACTION(actRef.get()))) {
                                         cur = g_variant_get_boolean(stVar) != FALSE;
                                         g_variant_unref(stVar);
                                     }
                                 }
                                 ps->control->getActionDatabase()->fireChangeActionState(a, !cur);
                                 gtk_popover_popdown(GTK_POPOVER(ps->popover));
                             }),
                             st);
            gtk_box_pack_start(GTK_BOX(geoRow), gb, TRUE, TRUE, 0);
        };
        addGeoToggle("三角板", Action::SETSQUARE);
        addGeoToggle("圆规", Action::COMPASS);
        gtk_box_pack_start(GTK_BOX(root), geoRow, FALSE, FALSE, 0);

        g_signal_connect(popover, "show",
                         G_CALLBACK(+[](GtkWidget*, gpointer p) {
                             auto* ps = static_cast<PopState*>(p);
                             if (!ps->control || !ps->control->getToolHandler()) return;
                             if (auto* w = ps->control->getWindow(); w && w->getTranslatePopover()) {
                                 w->getTranslatePopover()->hideIfUnpinned();
                             }
                             const DrawingType cur = ps->control->getToolHandler()->getDrawingType(SelectedTool::toolbar);
                             for (size_t i = 0; i < kShapes.size(); ++i) {
                                 if (ps->checkAreas[i]) gtk_widget_queue_draw(ps->checkAreas[i]);
                                 if (ps->rowBtns[i]) {
                                     GtkStyleContext* sc = gtk_widget_get_style_context(ps->rowBtns[i]);
                                     if (cur == kShapes[i].type) gtk_style_context_add_class(sc, "active");
                                     else gtk_style_context_remove_class(sc, "active");
                                 }
                             }
                             if (ps->fillCheckArea) gtk_widget_queue_draw(ps->fillCheckArea);
                             if (ps->fillRowBtn) {
                                 GtkStyleContext* sc = gtk_widget_get_style_context(ps->fillRowBtn);
                                 if (ps->control->getToolHandler()->getActiveTool()->getFill())
                                     gtk_style_context_add_class(sc, "active");
                                 else
                                     gtk_style_context_remove_class(sc, "active");
                             }
                         }),
                         st);
        g_signal_connect_data(
                popover, "destroy", G_CALLBACK(+[](GtkWidget*, gpointer) {}), st,
                [](gpointer p, GClosure*) { delete static_cast<PopState*>(p); }, GConnectFlags(0));

        (void)syncAll;
        gtk_container_add(GTK_CONTAINER(popover), root);
        gtk_widget_show_all(root);
        return popover;
    }

private:
    Control* control = nullptr;
};

class HighlighterOpacityPopoverFactory: public PopoverFactory {
public:
    explicit HighlighterOpacityPopoverFactory(Control* control): control(control) {}

    GtkWidget* createPopover() const override {
        GtkWidget* popover = gtk_popover_new();
        gtk_style_context_add_class(gtk_widget_get_style_context(popover), "highlighter-opacity-popover");

        GtkWidget* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        gtk_widget_set_size_request(root, 256, -1);
        gtk_widget_set_margin_start(root, 14);
        gtk_widget_set_margin_end(root, 14);
        gtk_widget_set_margin_top(root, 12);
        gtk_widget_set_margin_bottom(root, 12);

        // Tip shape toggle: Flat (paper line highlight) vs Round (freehand circling)
        GtkWidget* capTitle = gtk_label_new("荧光笔笔头");
        gtk_widget_set_halign(capTitle, GTK_ALIGN_START);
        gtk_style_context_add_class(gtk_widget_get_style_context(capTitle), "hl-opacity-title");
        gtk_box_pack_start(GTK_BOX(root), capTitle, FALSE, FALSE, 0);

        GtkWidget* capRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_box_set_homogeneous(GTK_BOX(capRow), TRUE);
        auto makeCapSampleBtn = [this](const char* label, bool flatCap) {
            GtkWidget* btn = gtk_button_new();
            gtk_button_set_relief(GTK_BUTTON(btn), GTK_RELIEF_NONE);
            gtk_widget_set_can_focus(btn, FALSE);
            gtk_style_context_add_class(gtk_widget_get_style_context(btn), "hl-opacity-chip");
            GtkWidget* hb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
            gtk_widget_set_halign(hb, GTK_ALIGN_CENTER);
            GtkWidget* glyph = gtk_drawing_area_new();
            gtk_widget_set_size_request(glyph, 22, 12);
            gtk_widget_set_valign(glyph, GTK_ALIGN_CENTER);
            struct CapGlyphCtx {
                Control* ctrl;
                bool flat;
            };
            g_signal_connect_data(
                    glyph, "draw",
                    G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer p) -> gboolean {
                        auto* cg = static_cast<CapGlyphCtx*>(p);
                        const double ww = gtk_widget_get_allocated_width(w);
                        const double hh = gtk_widget_get_allocated_height(w);
                        Color hlCol = ToolHandler::HIGHLIGHTER_SWATCHES[0].color;
                        if (cg->ctrl && cg->ctrl->getToolHandler()) {
                            hlCol = cg->ctrl->getToolHandler()->getTool(TOOL_HIGHLIGHTER).getColor();
                        }
                        cairo_set_source_rgba(cr, hlCol.red / 255.0, hlCol.green / 255.0, hlCol.blue / 255.0, 0.85);
                        cairo_set_line_width(cr, 7.0);
                        cairo_set_line_cap(cr, cg->flat ? CAIRO_LINE_CAP_BUTT : CAIRO_LINE_CAP_ROUND);
                        cairo_move_to(cr, cg->flat ? 2.0 : 5.0, hh * 0.5);
                        cairo_line_to(cr, cg->flat ? ww - 2.0 : ww - 5.0, hh * 0.5);
                        cairo_stroke(cr);
                        return FALSE;
                    }),
                    new CapGlyphCtx{this->control, flatCap},
                    [](gpointer p, GClosure*) { delete static_cast<CapGlyphCtx*>(p); }, GConnectFlags(0));
            GtkWidget* lbl = gtk_label_new(label);
            gtk_box_pack_start(GTK_BOX(hb), glyph, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(hb), lbl, FALSE, FALSE, 0);
            gtk_container_add(GTK_CONTAINER(btn), hb);
            return btn;
        };
        GtkWidget* btnFlat = makeCapSampleBtn("长方形（平头色带）", true);
        GtkWidget* btnRound = makeCapSampleBtn("圆形（圆头轨迹）", false);
        gtk_box_pack_start(GTK_BOX(capRow), btnFlat, TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(capRow), btnRound, TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(root), capRow, FALSE, FALSE, 0);

        // Header row: title + live percentage value + close button
        GtkWidget* header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        GtkWidget* title = gtk_label_new("荧光笔不透明度");
        gtk_style_context_add_class(gtk_widget_get_style_context(title), "hl-opacity-title");
        gtk_widget_set_halign(title, GTK_ALIGN_START);

        GtkWidget* valLabel = gtk_label_new("40%");
        gtk_style_context_add_class(gtk_widget_get_style_context(valLabel), "hl-opacity-value");
        gtk_widget_set_halign(valLabel, GTK_ALIGN_END);

        GtkWidget* closeBtn = gtk_button_new_with_label("×");
        gtk_button_set_relief(GTK_BUTTON(closeBtn), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(closeBtn, FALSE);
        gtk_style_context_add_class(gtk_widget_get_style_context(closeBtn), "hl-opacity-chip");
        g_signal_connect_swapped(closeBtn, "clicked", G_CALLBACK(gtk_popover_popdown), popover);

        gtk_box_pack_start(GTK_BOX(header), title, TRUE, TRUE, 0);
        gtk_box_pack_end(GTK_BOX(header), closeBtn, FALSE, FALSE, 0);
        gtk_box_pack_end(GTK_BOX(header), valLabel, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(root), header, FALSE, FALSE, 0);

        // Slider 20% ~ 70%
        GtkWidget* scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL,
                                                    ToolHandler::MIN_HIGHLIGHTER_OPACITY_PERCENT,
                                                    ToolHandler::MAX_HIGHLIGHTER_OPACITY_PERCENT, 1.0);
        gtk_scale_set_draw_value(GTK_SCALE(scale), FALSE);
        gtk_range_set_increments(GTK_RANGE(scale), 1.0, 5.0);
        gtk_widget_set_can_focus(scale, FALSE);
        gtk_box_pack_start(GTK_BOX(root), scale, FALSE, FALSE, 0);

        // Quick preset chips
        GtkWidget* presets = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_box_set_homogeneous(GTK_BOX(presets), TRUE);
        struct Preset {
            int pct;
            const char* label;
        };
        static constexpr std::array<Preset, 4> kPresets{{
                {25, "25%"},
                {40, "40% 默认"},
                {55, "55%"},
                {70, "70%"},
        }};
        std::array<GtkWidget*, 4> presetBtns{};
        for (size_t i = 0; i < kPresets.size(); ++i) {
            GtkWidget* b = gtk_button_new_with_label(kPresets[i].label);
            gtk_widget_set_can_focus(b, FALSE);
            gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
            gtk_style_context_add_class(gtk_widget_get_style_context(b), "hl-opacity-chip");
            g_object_set_data(G_OBJECT(b), "hl-preset-pct", GINT_TO_POINTER(kPresets[i].pct));
            gtk_box_pack_start(GTK_BOX(presets), b, TRUE, TRUE, 0);
            presetBtns[i] = b;
        }
        gtk_box_pack_start(GTK_BOX(root), presets, FALSE, FALSE, 0);

        // Live Multiply white-paper & crisp-black-text two-line preview box (formula + Chinese)
        GtkWidget* preview = gtk_drawing_area_new();
        gtk_widget_set_size_request(preview, 228, 56);
        gtk_box_pack_start(GTK_BOX(root), preview, FALSE, FALSE, 0);

        struct PopoverCtx {
            Control* ctrl = nullptr;
            GtkWidget* scale = nullptr;
            GtkWidget* valLabel = nullptr;
            GtkWidget* preview = nullptr;
            GtkWidget* btnFlat = nullptr;
            GtkWidget* btnRound = nullptr;
            std::array<GtkWidget*, 4> presetBtns{};
            bool syncing = false;
        };
        auto* ctx = new PopoverCtx{this->control, scale, valLabel, preview, btnFlat, btnRound, presetBtns, false};

        auto syncCapButtons = [](PopoverCtx* c) {
            const bool flat = c->ctrl && c->ctrl->getSettings() && c->ctrl->getSettings()->isHighlighterFlatCap();
            if (c->btnFlat) {
                GtkStyleContext* sc = gtk_widget_get_style_context(c->btnFlat);
                if (flat) gtk_style_context_add_class(sc, "hl-chip-active");
                else gtk_style_context_remove_class(sc, "hl-chip-active");
                gtk_widget_queue_draw(c->btnFlat);
            }
            if (c->btnRound) {
                GtkStyleContext* sc = gtk_widget_get_style_context(c->btnRound);
                if (!flat) gtk_style_context_add_class(sc, "hl-chip-active");
                else gtk_style_context_remove_class(sc, "hl-chip-active");
                gtk_widget_queue_draw(c->btnRound);
            }
        };
        syncCapButtons(ctx);
        g_signal_connect(btnFlat, "clicked",
                         G_CALLBACK(+[](GtkButton*, gpointer p) {
                             auto* c = static_cast<PopoverCtx*>(p);
                             if (c && c->ctrl) {
                                 if (auto* w = c->ctrl->getWindow()) {
                                     w->setHighlighterFlatCapMode(true);
                                 } else if (c->ctrl->getSettings()) {
                                     c->ctrl->getSettings()->setHighlighterFlatCap(true);
                                 }
                                 gtk_style_context_add_class(gtk_widget_get_style_context(c->btnFlat), "hl-chip-active");
                                 gtk_style_context_remove_class(gtk_widget_get_style_context(c->btnRound), "hl-chip-active");
                                 gtk_widget_queue_draw(c->preview);
                             }
                         }),
                         ctx);
        g_signal_connect(btnRound, "clicked",
                         G_CALLBACK(+[](GtkButton*, gpointer p) {
                             auto* c = static_cast<PopoverCtx*>(p);
                             if (c && c->ctrl) {
                                 if (auto* w = c->ctrl->getWindow()) {
                                     w->setHighlighterFlatCapMode(false);
                                 } else if (c->ctrl->getSettings()) {
                                     c->ctrl->getSettings()->setHighlighterFlatCap(false);
                                 }
                                 gtk_style_context_remove_class(gtk_widget_get_style_context(c->btnFlat), "hl-chip-active");
                                 gtk_style_context_add_class(gtk_widget_get_style_context(c->btnRound), "hl-chip-active");
                                 gtk_widget_queue_draw(c->preview);
                             }
                         }),
                         ctx);

        g_signal_connect_data(
                preview, "draw",
                G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer ptr) -> gboolean {
                    auto* c = static_cast<PopoverCtx*>(ptr);
                    const int pw = gtk_widget_get_allocated_width(w);
                    const int ph = gtk_widget_get_allocated_height(w);
                    const double rad = 9.0;

                    auto rrect = [cr](double x, double y, double rw, double rh, double r) {
                        cairo_new_sub_path(cr);
                        cairo_arc(cr, x + rw - r, y + r, r, -M_PI * 0.5, 0.0);
                        cairo_arc(cr, x + rw - r, y + rh - r, r, 0.0, M_PI * 0.5);
                        cairo_arc(cr, x + r, y + rh - r, r, M_PI * 0.5, M_PI);
                        cairo_arc(cr, x + r, y + r, r, M_PI, M_PI * 1.5);
                        cairo_close_path(cr);
                    };

                    // Crisp white paper backdrop
                    rrect(0.5, 0.5, pw - 1.0, ph - 1.0, rad);
                    cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
                    cairo_fill_preserve(cr);
                    cairo_set_source_rgba(cr, 0.141, 0.204, 0.290, 0.14);
                    cairo_set_line_width(cr, 1.0);
                    cairo_stroke(cr);

                    // Draw two sample lines: Georgia Italic formula + Chinese latency copy
                    auto drawSampleLine = [&](const char* txt, const char* fontStr, double cy, double fontPt,
                                              double bandW) {
                        PangoLayout* layout = pango_cairo_create_layout(cr);
                        PangoFontDescription* fd = pango_font_description_from_string(fontStr);
                        pango_font_description_set_absolute_size(fd, fontPt * PANGO_SCALE);
                        pango_layout_set_font_description(layout, fd);
                        pango_font_description_free(fd);
                        pango_layout_set_text(layout, txt, -1);
                        int tw = 0;
                        int th = 0;
                        pango_layout_get_pixel_size(layout, &tw, &th);
                        const double tx = (pw - tw) * 0.5;
                        const double ty = cy - th * 0.5;
                        cairo_set_source_rgb(cr, 0x20 / 255.0, 0x32 / 255.0, 0x4A / 255.0);
                        cairo_move_to(cr, tx, ty);
                        pango_cairo_show_layout(cr, layout);
                        g_object_unref(layout);

                        Color hlCol = ToolHandler::HIGHLIGHTER_SWATCHES[0].color;
                        double alpha = 0.40;
                        if (c && c->ctrl && c->ctrl->getToolHandler()) {
                            ToolHandler* thdl = c->ctrl->getToolHandler();
                            hlCol = thdl->getTool(TOOL_HIGHLIGHTER).getColor();
                            alpha = thdl->getHighlighterOpacityAlpha() / 255.0;
                        }
                        cairo_save(cr);
                        cairo_set_operator(cr, CAIRO_OPERATOR_MULTIPLY);
                        const bool isFlat = !c || !c->ctrl || !c->ctrl->getSettings() ||
                                            c->ctrl->getSettings()->isHighlighterFlatCap();
                        const double bx0 = std::max(16.0, tx - 4.0);
                        const double bx1 = std::min(static_cast<double>(pw - 16), tx + tw + 4.0);
                        cairo_set_line_width(cr, bandW);
                        cairo_set_line_cap(cr, isFlat ? CAIRO_LINE_CAP_BUTT : CAIRO_LINE_CAP_ROUND);
                        cairo_move_to(cr, bx0, cy);
                        cairo_line_to(cr, bx1, cy);
                        cairo_set_source_rgba(cr, hlCol.red / 255.0, hlCol.green / 255.0, hlCol.blue / 255.0, alpha);
                        cairo_stroke(cr);
                        cairo_restore(cr);
                    };

                    drawSampleLine("f(x) = x² + 1", "Georgia Italic, Times New Roman Italic", ph * 0.32, 13.5, 14.5);
                    drawSampleLine("峰值潜伏期约为 300 ms", "Microsoft YaHei UI", ph * 0.72, 11.8, 13.5);

                    return FALSE;
                }),
                ctx, [](gpointer p, GClosure*) { delete static_cast<PopoverCtx*>(p); }, GConnectFlags(0));

        g_signal_connect(scale, "value-changed",
                         G_CALLBACK(+[](GtkRange* r, gpointer ptr) {
                             auto* c = static_cast<PopoverCtx*>(ptr);
                             if (!c || c->syncing || !c->ctrl || !c->ctrl->getToolHandler()) {
                                 return;
                             }
                             const int val = static_cast<int>(std::lround(gtk_range_get_value(r)));
                             c->ctrl->getToolHandler()->setHighlighterOpacityPercent(val, true);
                             std::string txt = std::to_string(val) + "%";
                             gtk_label_set_text(GTK_LABEL(c->valLabel), txt.c_str());
                             for (GtkWidget* b: c->presetBtns) {
                                 const int bp = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "hl-preset-pct"));
                                 GtkStyleContext* sc = gtk_widget_get_style_context(b);
                                 if (bp == val) {
                                     gtk_style_context_add_class(sc, "hl-chip-active");
                                 } else {
                                     gtk_style_context_remove_class(sc, "hl-chip-active");
                                 }
                             }
                             gtk_widget_queue_draw(c->preview);
                         }),
                         ctx);

        for (GtkWidget* b: presetBtns) {
            g_signal_connect(b, "clicked",
                             G_CALLBACK(+[](GtkButton* btn, gpointer ptr) {
                                 auto* c = static_cast<PopoverCtx*>(ptr);
                                 if (!c || !c->ctrl || !c->ctrl->getToolHandler()) {
                                     return;
                                 }
                                 const int pct = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "hl-preset-pct"));
                                 c->ctrl->getToolHandler()->setHighlighterOpacityPercent(pct, true);
                                 c->syncing = true;
                                 gtk_range_set_value(GTK_RANGE(c->scale), pct);
                                 c->syncing = false;
                                 std::string txt = std::to_string(pct) + "%";
                                 gtk_label_set_text(GTK_LABEL(c->valLabel), txt.c_str());
                                 for (GtkWidget* pb: c->presetBtns) {
                                     const int bp = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(pb), "hl-preset-pct"));
                                     GtkStyleContext* sc = gtk_widget_get_style_context(pb);
                                     if (bp == pct) {
                                         gtk_style_context_add_class(sc, "hl-chip-active");
                                     } else {
                                         gtk_style_context_remove_class(sc, "hl-chip-active");
                                     }
                                 }
                                 gtk_widget_queue_draw(c->preview);
                             }),
                             ctx);
        }

        g_signal_connect(popover, "show",
                         G_CALLBACK(+[](GtkWidget*, gpointer ptr) {
                             auto* c = static_cast<PopoverCtx*>(ptr);
                             if (!c || !c->ctrl || !c->ctrl->getToolHandler()) {
                                 return;
                             }
                             if (auto* w = c->ctrl->getWindow(); w && w->getTranslatePopover()) {
                                 w->getTranslatePopover()->hideIfUnpinned();
                             }
                             const int pct = c->ctrl->getToolHandler()->getHighlighterOpacityPercent();
                             c->syncing = true;
                             gtk_range_set_value(GTK_RANGE(c->scale), pct);
                             c->syncing = false;
                             const bool flat = c->ctrl->getSettings() && c->ctrl->getSettings()->isHighlighterFlatCap();
                             if (c->btnFlat) {
                                 GtkStyleContext* sc = gtk_widget_get_style_context(c->btnFlat);
                                 if (flat) gtk_style_context_add_class(sc, "hl-chip-active");
                                 else gtk_style_context_remove_class(sc, "hl-chip-active");
                             }
                             if (c->btnRound) {
                                 GtkStyleContext* sc = gtk_widget_get_style_context(c->btnRound);
                                 if (!flat) gtk_style_context_add_class(sc, "hl-chip-active");
                                 else gtk_style_context_remove_class(sc, "hl-chip-active");
                             }
                             std::string txt = std::to_string(pct) + "%";
                             gtk_label_set_text(GTK_LABEL(c->valLabel), txt.c_str());
                             for (GtkWidget* pb: c->presetBtns) {
                                 const int bp = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(pb), "hl-preset-pct"));
                                 GtkStyleContext* sc = gtk_widget_get_style_context(pb);
                                 if (bp == pct) {
                                     gtk_style_context_add_class(sc, "hl-chip-active");
                                 } else {
                                     gtk_style_context_remove_class(sc, "hl-chip-active");
                                 }
                             }
                             gtk_widget_queue_draw(c->preview);
                         }),
                         ctx);

        gtk_popover_set_child(GTK_POPOVER(popover), root);
        gtk_widget_show_all(root);
        return popover;
    }

private:
    Control* control = nullptr;
};
}  // namespace

ToolMenuHandler::ToolMenuHandler(Control* control, GladeGui* gui):
        parent(GTK_WINDOW(gui->getWindow())),
        control(control),
        zoom(control->getZoomControl()),
        gui(gui),
        toolHandler(control->getToolHandler()),
        tbModel(std::make_unique<ToolbarModel>()),
        pageBackgroundChangeController(control->getPageBackgroundChangeController()),
        iconNameHelper(control->getSettings()),
        pageTypeSelectionPopup(std::make_unique<PageTypeSelectionPopover>(control, control->getSettings(),
                                                                          GTK_APPLICATION_WINDOW(parent))) {}

void ToolMenuHandler::populate(const GladeSearchpath* gladeSearchPath) {
    initToolItems();

    auto file = gladeSearchPath->findFile("", "toolbar.ini");
    if (!tbModel->parse(file, true, this->control->getPalette())) {
        std::string msg = FS(_F("Could not parse general toolbar.ini file: {1}\n"
                                "No Toolbars will be available") %
                             file.u8string());
        XojMsgBox::showErrorToUser(control->getGtkWindow(), msg);
    }

    file = Util::getConfigFile(TOOLBAR_CONFIG);
    if (fs::exists(file)) {
        if (!tbModel->parse(file, false, this->control->getPalette())) {
            string msg = FS(_F("Could not parse custom toolbar.ini file: {1}\n"
                               "Toolbars will not be available") %
                            file.u8string());
            XojMsgBox::showErrorToUser(control->getGtkWindow(), msg);
        }
    }
}

ToolMenuHandler::~ToolMenuHandler() = default;

void ToolMenuHandler::freeDynamicToolbarItems() { this->toolbarColorItems.clear(); }

void ToolMenuHandler::unloadToolbar(GtkWidget* toolbar) {
    for (int i = gtk_toolbar_get_n_items(GTK_TOOLBAR(toolbar)) - 1; i >= 0; i--) {
        GtkToolItem* tbItem = gtk_toolbar_get_nth_item(GTK_TOOLBAR(toolbar), i);
        gtk_container_remove(GTK_CONTAINER(toolbar), GTK_WIDGET(tbItem));
    }

    gtk_widget_hide(toolbar);
}

void ToolMenuHandler::load(const ToolbarData* d, GtkWidget* toolbar, const char* toolbarName, bool horizontal) {
    int count = 0;
    const auto palette = this->control->getPalette();

    const auto& recolorParams = control->getSettings()->getRecolorParameters();
    auto recolor = recolorParams.recolorizeMainView ? std::make_optional(recolorParams.recolor) : std::nullopt;

    for (const ToolbarEntry& e: d->contents) {
        if (e.getName() == toolbarName) {
            for (const ToolbarItem& dataItem: e.getItems()) {
                std::string name = dataItem.getName();

                if (!this->control->getAudioController() &&
                    (name == "AUDIO_RECORDING" || name == "AUDIO_SEEK_BACKWARDS" || name == "AUDIO_PAUSE_PLAYBACK" ||
                     name == "AUDIO_STOP_PLAYBACK" || name == "AUDIO_SEEK_FORWARDS" || name == "PLAY_OBJECT")) {
                    continue;
                }

                if (StringUtils::startsWith(name, "COLOR(") && StringUtils::endsWith(name, ")")) {
                    std::string arg = name.substr(6, name.length() - 7);

                    size_t paletteIndex{};
                    std::istringstream colorStream(arg);
                    colorStream >> paletteIndex;
                    if (!colorStream.eof() || colorStream.fail()) {
                        g_warning("Toolbar:COLOR(N) has wrong format: %s", arg.c_str());
                        continue;
                    }

                    count++;
                    const NamedColor& namedColor = palette.getColorAt(paletteIndex);
                    auto& item =
                            this->toolbarColorItems.emplace_back(std::make_unique<ColorToolItem>(namedColor, recolor));

                    auto it = item->createToolItem(horizontal);
                    gtk_toolbar_insert(GTK_TOOLBAR(toolbar), GTK_TOOL_ITEM(it.get()), -1);

                    const ToolType tbType = this->toolHandler ? this->toolHandler->getToolbarToolType() : TOOL_PEN;
                    const bool isHl = (tbType == TOOL_HIGHLIGHTER) ||
                                      (tbType != TOOL_PEN && this->toolHandler &&
                                       this->toolHandler->getLastWritingToolType() == TOOL_HIGHLIGHTER);
                    item->setPaletteMode(isHl, false);

                    ToolitemDragDrop::attachMetadataColor(it.get(), dataItem.getId(), paletteIndex, item.get());

                    continue;
                }

                bool found = false;
                for (auto& item: this->toolItems) {
                    if (name == item->getId()) {
                        count++;
                        auto it = item->createToolItem(horizontal);
                        gtk_toolbar_insert(GTK_TOOLBAR(toolbar), GTK_TOOL_ITEM(it.get()), -1);

                        ToolitemDragDrop::attachMetadata(it.get(), dataItem.getId(), item.get());

                        found = true;
                        break;
                    }
                }
                if (!found) {
                    g_warning("Toolbar item \"%s\" not found!", name.c_str());
                }
            }

            break;
        }
    }

    if (count == 0) {
        gtk_widget_hide(toolbar);
    } else {
        gtk_widget_show(toolbar);
    }
}

void ToolMenuHandler::removeColorToolItem(AbstractToolItem* it) {
    g_return_if_fail(it != nullptr);
    this->toolbarColorItems.erase(std::find_if(this->toolbarColorItems.begin(), this->toolbarColorItems.end(),
                                               [it](const auto& p) { return p.get() == it; }));
}

void ToolMenuHandler::addColorToolItem(std::unique_ptr<ColorToolItem> it) {
    g_return_if_fail(it != nullptr);
    this->toolbarColorItems.emplace_back(std::move(it));
}

template <class tool_item, class... Args>
tool_item& ToolMenuHandler::emplaceItem(Args&&... args) {
    return static_cast<tool_item&>(*toolItems.emplace_back(std::make_unique<tool_item>(std::forward<Args>(args)...)));
}

#ifdef ENABLE_PLUGINS
void ToolMenuHandler::addPluginItem(ToolbarButtonEntry* t) { emplaceItem<PluginToolButton>(t); }
void ToolMenuHandler::addPluginPlaceholderItem(ToolbarPlaceholderEntry* entry) {
    emplaceItem<PluginPlaceholderLabel>(entry);
}
#endif /* ENABLE_PLUGINS */


void ToolMenuHandler::initToolItems() {
    using Cat = AbstractToolItem::Category;
    /**
     * @brief Simple button, with a GTK stock icon name
     *      The corresponding action in ActionDatabase[action] should have no state (it can have a parameter)
     **/
    auto emplaceStockItem = [this](const char* name, Cat c, Action action, const char* icon, std::string description) {
        emplaceItem<ToolButton>(name, c, action, icon, description, false);
    };
    /**
     * @brief Simple button, with a custom loaded icon
     *      The corresponding action in ActionDatabase[action] should have no state (it can have a parameter)
     **/
    auto emplaceCustomItem = [this](const char* name, Cat c, Action action, const char* icon, std::string description) {
        emplaceItem<ToolButton>(name, c, action, iconName(icon), description, false);
    };

    /**
     * @brief Toggle button, with a GTK stock icon name
     *      The corresponding action in ActionDatabase[action] should have a boolean state and no parameter
     **/
    auto emplaceStockItemTgl = [this](const char* name, Cat c, Action action, const char* icon,
                                      std::string description) {
        emplaceItem<ToolButton>(name, c, action, icon, description, true);
    };

    /**
     * @brief Toggle button, with a custom loaded icon
     *      The corresponding action in ActionDatabase[action] should have a boolean state and no parameter
     **/
    auto emplaceCustomItemTgl = [this](const char* name, Cat c, Action action, const char* icon,
                                       std::string description) {
        emplaceItem<ToolButton>(name, c, action, iconName(icon), description, true);
    };

    /**
     * @brief Toggle button linked to others sharing the same action (with a custom loaded icon)
     *      The corresponding action in ActionDatabase[action] should have a state and a parameter. The button is "on"
     *when the action state matches `target`.
     **/
    auto emplaceStockItemWithTarget = [this](const char* name, Cat c, Action action, auto target, const char* icon,
                                             std::string description) {
        emplaceItem<ToolButton>(name, c, action, makeGVariant(target), icon, description);
    };

    /**
     * @brief Toggle button linked to others sharing the same action (with a custom loaded icon)
     *      The corresponding action in ActionDatabase[action] should have a state and a parameter. The button is "on"
     *when the action state matches `target`.
     **/
    auto emplaceCustomItemWithTarget = [this](const char* name, Cat c, Action action, auto target, const char* icon,
                                              std::string description) {
        emplaceItem<ToolButton>(name, c, action, makeGVariant(target), iconName(icon), description);
    };

    /**
     * @brief Simple button (with a custom loaded icon), with a popover menu to change parameters of the tool
     *      The corresponding action in ActionDatabase[action] should have no state (it can have a parameter)
     **/
    auto emplaceCustomItemWithPopover = [this](const char* name, Cat c, Action action, const char* icon,
                                               std::string description, const PopoverFactory* popover) {
        auto&& tb = emplaceItem<ToolButton>(name, c, action, iconName(icon), description, false);
        tb.setPopoverFactory(popover);
    };

    auto emplaceCustomItemWithTargetAndMenu = [this](const char* name, Cat c, Action action, auto target,
                                                     const char* icon, std::string description,
                                                     const PopoverFactory* popover) {
        auto&& tb = emplaceItem<ToolButton>(name, c, action, makeGVariant(target), iconName(icon), description);
        tb.setPopoverFactory(popover);
    };


    /*
     * Items ordered by menu, if possible.
     * There are some entries which are not available in the menu, like the Zoom slider
     * All menu items without tool icon are not listed here - they are connected by ActionDatabase
     */

    /*
     * Menu File
     * ------------------------------------------------------------------------
     */

    emplaceCustomItem("NEW", Cat::FILES, Action::NEW_FILE, "document-new", _("New Xournal"));
    emplaceCustomItem("OPEN", Cat::FILES, Action::OPEN, "document-open", _("Open file"));
    emplaceCustomItem("SAVE", Cat::FILES, Action::SAVE, "document-save", _("Save"));
    emplaceCustomItem("SAVEPDF", Cat::FILES, Action::EXPORT_AS_PDF, "document-export-pdf", _("Export as PDF"));
    emplaceCustomItem("PRINT", Cat::FILES, Action::PRINT, "document-print", _("Print"));

    /*
     * Menu Edit
     * ------------------------------------------------------------------------
     */

    // Undo / Redo Texts are updated
    emplaceItem<TooltipToolButton>(
            "UNDO", Cat::MISC, Action::UNDO, iconName("edit-undo"), _("Undo"),
            [undoredo = control->getUndoRedoHandler()]() { return undoredo->undoDescription(); });
    emplaceItem<TooltipToolButton>(
            "REDO", Cat::MISC, Action::REDO, iconName("edit-redo"), _("Redo"),
            [undoredo = control->getUndoRedoHandler()]() { return undoredo->redoDescription(); });

    emplaceCustomItem("CUT", Cat::MISC, Action::CUT, "edit-cut", _("Cut"));
    emplaceCustomItem("COPY", Cat::MISC, Action::COPY, "edit-copy", _("Copy"));
    emplaceCustomItem("PASTE", Cat::MISC, Action::PASTE, "edit-paste", _("Paste"));

    emplaceStockItem("SEARCH", Cat::MISC, Action::SEARCH, "edit-find", _("Search"));

    emplaceStockItem("DELETE", Cat::MISC, Action::DELETE, "edit-delete", _("Delete"));

    emplaceCustomItemTgl("ROTATION_SNAPPING", Cat::MISC, Action::ROTATION_SNAPPING, "snapping-rotation",
                         _("Rotation Snapping"));
    emplaceCustomItemTgl("GRID_SNAPPING", Cat::MISC, Action::GRID_SNAPPING, "snapping-grid", _("Grid Snapping"));

    /*
     * Menu View
     * ------------------------------------------------------------------------
     */

    emplaceCustomItemTgl("PAIRED_PAGES", Cat::NAVIGATION, Action::PAIRED_PAGES_MODE, "show-paired-pages",
                         _("Paired pages"));
    emplaceCustomItemTgl("PRESENTATION_MODE", Cat::NAVIGATION, Action::PRESENTATION_MODE, "presentation-mode",
                         _("Presentation mode"));
    emplaceCustomItemTgl("FULLSCREEN", Cat::NAVIGATION, Action::FULLSCREEN, "fullscreen", _("Toggle fullscreen"));
    emplaceCustomItemTgl("SHOW_SIDEBAR", Cat::NAVIGATION, Action::SHOW_SIDEBAR, "sidebar-show", _("Toggle sidebar"));

    emplaceCustomItem("MANAGE_TOOLBAR", Cat::MISC, Action::MANAGE_TOOLBAR, "toolbars-manage", _("Manage Toolbars"));
    emplaceCustomItem("CUSTOMIZE_TOOLBAR", Cat::MISC, Action::CUSTOMIZE_TOOLBAR, "toolbars-customize",
                      _("Customize Toolbars"));

    emplaceStockItem("ZOOM_OUT", Cat::NAVIGATION, Action::ZOOM_OUT, "zoom-out", _("Zoom out"));
    emplaceStockItem("ZOOM_IN", Cat::NAVIGATION, Action::ZOOM_IN, "zoom-in", _("Zoom in"));
    emplaceStockItemTgl("ZOOM_FIT", Cat::NAVIGATION, Action::ZOOM_FIT, "zoom-fit-best", _("Zoom fit to screen"));
    emplaceStockItem("ZOOM_100", Cat::NAVIGATION, Action::ZOOM_100, "zoom-original", _("Zoom to 100%"));

    /*
     * Menu Navigation
     * ------------------------------------------------------------------------
     */

    emplaceStockItem("GOTO_FIRST", Cat::NAVIGATION, Action::GOTO_FIRST, "go-first", _("Go to first page"));
    emplaceStockItem("GOTO_BACK", Cat::NAVIGATION, Action::GOTO_PREVIOUS, "go-previous", _("Back"));
    emplaceCustomItem("NAVIGATE_BACK", Cat::NAVIGATION, Action::NAVIGATE_BACK, "navigate-back", _("Jump back"));
    emplaceCustomItem("GOTO_PAGE", Cat::NAVIGATION, Action::GOTO_PAGE, "go-to", _("Go to page"));
    emplaceCustomItem("NAVIGATE_FORWARD", Cat::NAVIGATION, Action::NAVIGATE_FORWARD, "navigate-forward",
                      _("Jump forward"));
    emplaceStockItem("GOTO_NEXT", Cat::NAVIGATION, Action::GOTO_NEXT, "go-next", _("Next"));
    emplaceStockItem("GOTO_LAST", Cat::NAVIGATION, Action::GOTO_LAST, "go-last", _("Go to last page"));

    emplaceStockItem("GOTO_PREVIOUS_LAYER", Cat::NAVIGATION, Action::LAYER_GOTO_PREVIOUS, "go-previous",
                     _("Go to previous layer"));
    emplaceStockItem("GOTO_NEXT_LAYER", Cat::NAVIGATION, Action::LAYER_GOTO_NEXT, "go-next", _("Go to next layer"));
    emplaceStockItem("GOTO_TOP_LAYER", Cat::NAVIGATION, Action::LAYER_GOTO_TOP, "go-top", _("Go to top layer"));

    emplaceCustomItem("GOTO_NEXT_ANNOTATED_PAGE", Cat::NAVIGATION, Action::GOTO_NEXT_ANNOTATED_PAGE,
                      "page-annotated-next", _("Next annotated page"));

    /* Menu Journal
     * ------------------------------------------------------------------------
     */

    emplaceCustomItemWithPopover("INSERT_NEW_PAGE", Cat::TOOLS, Action::NEW_PAGE_AFTER, "page-add", _("Insert page"),
                                 this->pageTypeSelectionPopup.get());
    emplaceCustomItem("DELETE_CURRENT_PAGE", Cat::TOOLS, Action::DELETE_PAGE, "page-delete", _("Delete current page"));

    /*
     * Menu Tool
     * ------------------------------------------------------------------------
     */
    this->penLineStylePopover = std::make_unique<StylePopoverFactory>(
            Action::TOOL_PEN_LINE_STYLE,
            std::vector<StylePopoverFactory::Entry>{{_("standard"), iconName("line-style-plain"), "plain"},
                                                    {_("dashed"), iconName("line-style-dash"), "dash"},
                                                    {_("dash-/ dotted"), iconName("line-style-dash-dot"), "dashdot"},
                                                    {_("dotted"), iconName("line-style-dot"), "dot"}},
            this->control);
    emplaceCustomItemWithTargetAndMenu("PEN", Cat::TOOLS, Action::SELECT_TOOL, TOOL_PEN, "tool-pencil", _("Pen"),
                                       this->penLineStylePopover.get());

    this->eraserTypePopover = std::make_unique<SmartEraserPopoverFactory>(this->control);
    emplaceCustomItemWithTargetAndMenu("ERASER", Cat::TOOLS, Action::SELECT_TOOL, TOOL_ERASER, "tool-eraser",
                                       _("Eraser"), this->eraserTypePopover.get());

    // Add individual line styles as toolbar items
    emplaceCustomItemWithTarget("PLAIN", Cat::TOOLS, Action::TOOL_PEN_LINE_STYLE, "plain", "line-style-plain-with-pen",
                                _("standard"));
    emplaceCustomItemWithTarget("DASHED", Cat::TOOLS, Action::TOOL_PEN_LINE_STYLE, "dash", "line-style-dash-with-pen",
                                _("dashed"));
    emplaceCustomItemWithTarget("DASH-/ DOTTED", Cat::TOOLS, Action::TOOL_PEN_LINE_STYLE, "dashdot",
                                "line-style-dash-dot-with-pen", _("dash-/ dotted"));
    emplaceCustomItemWithTarget("DOTTED", Cat::TOOLS, Action::TOOL_PEN_LINE_STYLE, "dot", "line-style-dot-with-pen",
                                _("dotted"));


    this->highlighterPopover = std::make_unique<HighlighterOpacityPopoverFactory>(this->control);
    emplaceCustomItemWithTargetAndMenu("HIGHLIGHTER", Cat::TOOLS, Action::SELECT_TOOL, TOOL_HIGHLIGHTER,
                                       "tool-highlighter", _("Highlighter"), this->highlighterPopover.get());

    emplaceCustomItemWithTarget("TEXT", Cat::TOOLS, Action::SELECT_TOOL, TOOL_TEXT, "tool-text", _("Text"));
    emplaceCustomItemWithTarget("LINK", Cat::TOOLS, Action::SELECT_TOOL, TOOL_LINK, "tool-link", _("Add/Edit Link"));
    emplaceCustomItemWithTarget("MATH_TEX", Cat::TOOLS, Action::SELECT_TOOL, TOOL_LATEX, "tool-math-tex",
                                _("Add/Edit TeX"));
    emplaceCustomItemWithTarget("IMAGE", Cat::TOOLS, Action::SELECT_TOOL, TOOL_IMAGE, "tool-image", _("Image"));
    emplaceCustomItem("DEFAULT_TOOL", Cat::TOOLS, Action::SELECT_DEFAULT_TOOL, "default", _("Default Tool"));
    emplaceCustomItemWithTarget("SELECT_PDF_TEXT_LINEAR", Cat::SELECTION, Action::SELECT_TOOL,
                                TOOL_SELECT_PDF_TEXT_LINEAR, "select-pdf-text-ht", _("Select Linear PDF Text"));
    emplaceCustomItemWithTarget("SELECT_PDF_TEXT_RECT", Cat::SELECTION, Action::SELECT_TOOL, TOOL_SELECT_PDF_TEXT_RECT,
                                "select-pdf-text-area", _("Select PDF Text in Rectangle"));

    emplaceCustomItemTgl("SETSQUARE", Cat::MISC, Action::SETSQUARE, "setsquare", _("Setsquare"));
    emplaceCustomItemTgl("COMPASS", Cat::MISC, Action::COMPASS, "compass", _("Compass"));

    emplaceCustomItemTgl("TOGGLE_TOUCH_DRAWING", Cat::MISC, Action::TOGGLE_TOUCH_DRAWING, "touch-drawing",
                         _("Toggle Touch Drawing"));


    emplaceCustomItemTgl("SHAPE_RECOGNIZER", Cat::TOOLS, Action::TOOL_DRAW_SHAPE_RECOGNIZER, "shape-recognizer",
                         _("Shape Recognizer"));
    emplaceCustomItemTgl("DRAW_RECTANGLE", Cat::TOOLS, Action::TOOL_DRAW_RECTANGLE, "draw-rect", _("Draw Rectangle"));
    emplaceCustomItemTgl("DRAW_ELLIPSE", Cat::TOOLS, Action::TOOL_DRAW_ELLIPSE, "draw-ellipse", _("Draw Ellipse"));
    emplaceCustomItemTgl("DRAW_ARROW", Cat::TOOLS, Action::TOOL_DRAW_ARROW, "draw-arrow", _("Draw Arrow"));
    emplaceCustomItemTgl("DRAW_DOUBLE_ARROW", Cat::TOOLS, Action::TOOL_DRAW_DOUBLE_ARROW, "draw-double-arrow",
                         _("Draw Double Arrow"));
    emplaceCustomItemTgl("DRAW_COORDINATE_SYSTEM", Cat::TOOLS, Action::TOOL_DRAW_COORDINATE_SYSTEM,
                         "draw-coordinate-system", _("Draw Coordinate System"));
    this->shapeDrawingPopover = std::make_unique<ShapeDrawingPopoverFactory>(this->control);
    auto& rulerItem = emplaceItem<ToolButton>("RULER", Cat::TOOLS, Action::TOOL_DRAW_LINE, iconName("draw-line"),
                                              _("Draw Line"), true);
    rulerItem.setPopoverFactory(this->shapeDrawingPopover.get());
    emplaceCustomItemTgl("DRAW_SPLINE", Cat::TOOLS, Action::TOOL_DRAW_SPLINE, "draw-spline", _("Draw Spline"));

    emplaceCustomItemWithTarget("SELECT_REGION", Cat::SELECTION, Action::SELECT_TOOL, TOOL_SELECT_REGION,
                                "select-lasso", _("Select Region"));
    emplaceCustomItemWithTarget("SELECT_RECTANGLE", Cat::SELECTION, Action::SELECT_TOOL, TOOL_SELECT_RECT,
                                "select-rect", _("Select Rectangle"));
    emplaceCustomItemWithTarget("SELECT_MULTILAYER_REGION", Cat::SELECTION, Action::SELECT_TOOL,
                                TOOL_SELECT_MULTILAYER_REGION, "select-multilayer-lasso",
                                _("Select Multi-Layer Region"));
    emplaceCustomItemWithTarget("SELECT_MULTILAYER_RECTANGLE", Cat::SELECTION, Action::SELECT_TOOL,
                                TOOL_SELECT_MULTILAYER_RECT, "select-multilayer-rect",
                                _("Select Multi-Layer Rectangle"));
    emplaceCustomItemWithTarget("SELECT_OBJECT", Cat::SELECTION, Action::SELECT_TOOL, TOOL_SELECT_OBJECT,
                                "object-select", _("Select Object"));
    emplaceCustomItemWithTarget("VERTICAL_SPACE", Cat::SELECTION, Action::SELECT_TOOL, TOOL_VERTICAL_SPACE,
                                "vertical-space", _("Vertical Space"));
    emplaceCustomItemWithTarget("PLAY_OBJECT", Cat::SELECTION, Action::SELECT_TOOL, TOOL_PLAY_OBJECT, "object-play",
                                _("Play Object"));
    emplaceCustomItemWithTarget("HAND", Cat::SELECTION, Action::SELECT_TOOL, TOOL_HAND, "hand", _("Hand"));

    emplaceItem<FontButton>("SELECT_FONT", *control->getActionDatabase());
    emplaceStockItemTgl("FORMAT_JUSTIFY", Cat::TOOLS, Action::TEXT_JUSTIFY, "format-justify-fill", _("Justify text"));
    emplaceStockItemWithTarget("FORMAT_ALIGN_LEFT", Cat::TOOLS, Action::TEXT_ALIGNMENT, TextAlignment::LEFT,
                               "format-justify-left", _("Align text to the left"));
    emplaceStockItemWithTarget("FORMAT_ALIGN_CENTER", Cat::TOOLS, Action::TEXT_ALIGNMENT, TextAlignment::CENTER,
                               "format-justify-center", _("Center text"));
    emplaceStockItemWithTarget("FORMAT_ALIGN_RIGHT", Cat::TOOLS, Action::TEXT_ALIGNMENT, TextAlignment::RIGHT,
                               "format-justify-right", _("Align text to the right"));

    emplaceCustomItemTgl("AUDIO_RECORDING", Cat::AUDIO, Action::AUDIO_RECORD, "audio-record",
                         _("Record Audio / Stop Recording"));
    emplaceCustomItemTgl("AUDIO_PAUSE_PLAYBACK", Cat::AUDIO, Action::AUDIO_PAUSE_PLAYBACK, "audio-playback-pause",
                         _("Pause / Play"));
    emplaceCustomItem("AUDIO_STOP_PLAYBACK", Cat::AUDIO, Action::AUDIO_STOP_PLAYBACK, "audio-playback-stop", _("Stop"));
    emplaceCustomItem("AUDIO_SEEK_FORWARDS", Cat::AUDIO, Action::AUDIO_SEEK_FORWARDS, "audio-seek-forwards",
                      _("Forward"));
    emplaceCustomItem("AUDIO_SEEK_BACKWARDS", Cat::AUDIO, Action::AUDIO_SEEK_BACKWARDS, "audio-seek-backwards",
                      _("Back"));


    ///////////////////////////////////////////////////////////////////////////


    /*
     * Footer tools
     * ------------------------------------------------------------------------
     */
    toolPageSpinner = &emplaceItem<ToolPageSpinner>("PAGE_SPIN", iconNameHelper, control->getScrollHandler());

    emplaceItem<ToolZoomSlider>("ZOOM_SLIDER", zoom, iconNameHelper, *control->getActionDatabase());

    emplaceItem<ToolPageLayer>("LAYER", control->getLayerController(), iconNameHelper);

    /*
     * Non-menu items
     * ------------------------------------------------------------------------
     */

    /*
     * Color item - not in the menu
     * aka. COLOR_SELECT
     */
    emplaceItem<ColorSelectorToolItem>(*control->getActionDatabase());

    bool hideAudio = !this->control->getAudioController();
    emplaceItem<ToolSelectCombocontrol>("SELECT", this->iconNameHelper, *this->control->getActionDatabase(), hideAudio);
    emplaceItem<DrawingTypeComboToolButton>("DRAW", this->iconNameHelper, *this->control->getActionDatabase());
    emplaceItem<ToolPdfCombocontrol>("PDF_TOOL", this->iconNameHelper, *this->control->getActionDatabase());

    auto laserIcon = this->iconNameHelper.iconName("laser-pointer");
    emplaceItem<ComboToolButton>(
            "LASER_POINTER", Cat::TOOLS, laserIcon, _("Laser pointer"),
            ComboToolButton::Entries{{_("Pen"), laserIcon, TOOL_LASER_POINTER_PEN},
                                     {_("Highlighter"), laserIcon, TOOL_LASER_POINTER_HIGHLIGHTER}},
            this->control->getActionDatabase()->getAction(Action::SELECT_TOOL));

    // General tool configuration - working for every tool which support it
    emplaceCustomItemTgl("TOOL_FILL", Cat::TOOLS, Action::TOOL_FILL, "fill", _("Fill"));
    emplaceCustomItem("FILL_OPACITY", Cat::TOOLS, Action::TOOL_FILL_OPACITY, "fill-opacity", _("Fill Opacity"));

    emplaceCustomItemWithTarget("VERY_FINE", Cat::TOOLS, Action::TOOL_SIZE, TOOL_SIZE_VERY_FINE, "thickness-finer",
                                _("Very Fine"));
    emplaceCustomItemWithTarget("FINE", Cat::TOOLS, Action::TOOL_SIZE, TOOL_SIZE_FINE, "thickness-fine", _("Fine"));
    emplaceCustomItemWithTarget("MEDIUM", Cat::TOOLS, Action::TOOL_SIZE, TOOL_SIZE_MEDIUM, "thickness-medium",
                                _("Medium"));
    emplaceCustomItemWithTarget("THICK", Cat::TOOLS, Action::TOOL_SIZE, TOOL_SIZE_THICK, "thickness-thick", _("Thick"));
    emplaceCustomItemWithTarget("VERY_THICK", Cat::TOOLS, Action::TOOL_SIZE, TOOL_SIZE_VERY_THICK, "thickness-thicker",
                                _("Very Thick"));

    emplaceItem<SeparatorItem>("SEPARATOR");
    emplaceItem<SpacerItem>("SPACER");
}

void ToolMenuHandler::setPageInfo(size_t currentPage, size_t pageCount, size_t pdfpage) {
    if (this->toolPageSpinner) {
        this->toolPageSpinner->setPageInfo(currentPage, pageCount, pdfpage);
    }
}

auto ToolMenuHandler::getModel() -> ToolbarModel* { return this->tbModel.get(); }

auto ToolMenuHandler::getControl() -> Control* { return this->control; }

auto ToolMenuHandler::getToolItems() const -> const std::vector<std::unique_ptr<AbstractToolItem>>& {
    return this->toolItems;
}

auto ToolMenuHandler::getColorToolItems() const -> const std::vector<std::unique_ptr<ColorToolItem>>& {
    return this->toolbarColorItems;
}

auto ToolMenuHandler::iconName(const char* icon) -> std::string { return iconNameHelper.iconName(icon); }

void ToolMenuHandler::updateColorToolItems(const Palette& palette) {
    for (const auto& it: this->toolbarColorItems) {
        it->updateColor(palette);
    }
}

void ToolMenuHandler::updateColorToolItemsRecoloring(const std::optional<Recolor>& recolor) {
    for (const auto& it: this->toolbarColorItems) {
        it->updateSecondaryColor(recolor);
    }
}

void ToolMenuHandler::setHighlighterPaletteMode(bool isHighlighter, bool animate, bool flatHighlighterCap) {
    for (const auto& it: this->toolbarColorItems) {
        it->setPaletteMode(isHighlighter, animate, flatHighlighterCap);
    }
    ColorSelectorToolItem::setGlobalHighlighterMode(isHighlighter, animate);
}

void ToolMenuHandler::setDefaultNewPageType(const std::optional<PageType>& pt) {
    this->pageTypeSelectionPopup->setSelectedPT(pt);
    this->control->getPageBackgroundChangeController()->setPageTypeForNewPages(pt);
}
void ToolMenuHandler::setDefaultNewPaperSize(const std::optional<PaperSize>& paperSize) {
    this->pageTypeSelectionPopup->setSelectedPaperSize(paperSize);
}
