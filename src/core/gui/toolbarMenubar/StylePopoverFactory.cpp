#include "StylePopoverFactory.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <utility>  // for move

#include <glib.h>
#include <gtk/gtk.h>

#include "control/Control.h"
#include "control/ToolEnums.h"
#include "control/ToolHandler.h"
#include "control/actions/ActionDatabase.h"
#include "control/settings/Settings.h"
#include "control/tools/StrokeStabilizerEnum.h"
#include "gui/MainWindow.h"
#include "model/StrokeStyle.h"
#include "util/Color.h"
#include "util/GtkUtil.h"
#include "util/gtk4_helper.h"


StylePopoverFactory::StylePopoverFactory(Action styleAction, std::vector<Entry> entries, Control* control):
        entries(std::move(entries)), styleAction(styleAction), control(control) {}

GtkWidget* StylePopoverFactory::createPopover() const {
    GtkWidget* popover = gtk_popover_new();
    gtk_style_context_add_class(gtk_widget_get_style_context(popover), "highlighter-opacity-popover");

    GtkWidget* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
    gtk_widget_set_size_request(root, 248, -1);
    gtk_widget_set_margin_start(root, 10);
    gtk_widget_set_margin_end(root, 10);
    gtk_widget_set_margin_top(root, 8);
    gtk_widget_set_margin_bottom(root, 8);
    gtk_popover_set_child(GTK_POPOVER(popover), root);

    GtkWidget* title = gtk_label_new("钢笔线型与手感");
    gtk_label_set_xalign(GTK_LABEL(title), 0.0f);
    gtk_style_context_add_class(gtk_widget_get_style_context(title), "hl-opacity-title");
    gtk_box_pack_start(GTK_BOX(root), title, FALSE, FALSE, 0);

    struct PenCtx {
        Control* ctrl = nullptr;
        std::array<GtkWidget*, 5> szBtns{};
        std::array<GtkWidget*, 4> stabBtns{};
        std::array<GtkWidget*, 4> curveBtns{};
        std::array<GtkWidget*, Settings::FAVORITE_PEN_COUNT> favBtns{};
        std::array<GtkWidget*, Settings::FAVORITE_PEN_COUNT> favDots{};
        int pendingSaveSlot = -1;
        gint64 pendingSaveUs = 0;

        void syncFavSlots() {
            if (!ctrl) return;
            MainWindow* mw = ctrl->getWindow();
            if (!mw) return;
            mw->syncFavoritePenSelection();
            const int activeSlot = mw->getActiveFavoritePenSlot();
            for (size_t j = 0; j < Settings::FAVORITE_PEN_COUNT; ++j) {
                if (favBtns[j]) {
                    GtkStyleContext* sc = gtk_widget_get_style_context(favBtns[j]);
                    if (static_cast<int>(j) == activeSlot) {
                        gtk_style_context_add_class(sc, "active");
                    } else {
                        gtk_style_context_remove_class(sc, "active");
                    }
                }
                if (favDots[j]) {
                    gtk_widget_queue_draw(favDots[j]);
                }
            }
        }
    };
    PenCtx* ctx = this->control ? new PenCtx{this->control} : nullptr;

    // Favorite pen quick slots (left-click to apply, double right-click to overwrite safely without nested popovers)
    if (ctx) {
        GtkWidget* favLbl = gtk_label_new("收藏笔槽（数字键 1–4 切换，右键两次存入）");
        gtk_label_set_xalign(GTK_LABEL(favLbl), 0.0f);
        gtk_style_context_add_class(gtk_widget_get_style_context(favLbl), "hl-opacity-sub");
        gtk_box_pack_start(GTK_BOX(root), favLbl, FALSE, FALSE, 0);

        GtkWidget* favRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_box_set_homogeneous(GTK_BOX(favRow), TRUE);
        for (size_t i = 0; i < Settings::FAVORITE_PEN_COUNT; ++i) {
            GtkWidget* fb = gtk_button_new();
            gtk_button_set_relief(GTK_BUTTON(fb), GTK_RELIEF_NONE);
            gtk_widget_set_can_focus(fb, FALSE);
            gtk_style_context_add_class(gtk_widget_get_style_context(fb), "hl-opacity-chip");
            gtk_style_context_add_class(gtk_widget_get_style_context(fb), "fav-pen-slot");
            ctx->favBtns[i] = fb;
            GtkWidget* inner = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
            gtk_widget_set_halign(inner, GTK_ALIGN_CENTER);
            GtkWidget* dot = gtk_drawing_area_new();
            gtk_widget_set_size_request(dot, 12, 12);
            gtk_widget_set_valign(dot, GTK_ALIGN_CENTER);
            g_object_set_data(G_OBJECT(dot), "fav-slot-idx", GINT_TO_POINTER(static_cast<int>(i)));
            g_object_set_data(G_OBJECT(dot), "fav-ctrl", this->control);
            ctx->favDots[i] = dot;

            auto onFavDotDraw = +[](GtkWidget* w, cairo_t* cr, gpointer) -> gboolean {
                auto* ctrl = static_cast<Control*>(g_object_get_data(G_OBJECT(w), "fav-ctrl"));
                const size_t slot = static_cast<size_t>(GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "fav-slot-idx")));
                uint32_t col = 0xFF222F40U;
                if (ctrl && ctrl->getSettings()) {
                    col = ctrl->getSettings()->getFavoritePen(slot).color;
                }
                const double ww = gtk_widget_get_allocated_width(w);
                const double hh = gtk_widget_get_allocated_height(w);
                const double r = std::min(ww, hh) * 0.42;
                cairo_arc(cr, ww * 0.5, hh * 0.5, r, 0.0, 2.0 * M_PI);
                cairo_set_source_rgb(cr, ((col >> 16) & 0xFFU) / 255.0, ((col >> 8) & 0xFFU) / 255.0,
                                     (col & 0xFFU) / 255.0);
                cairo_fill_preserve(cr);
                cairo_set_source_rgba(cr, 0.2, 0.2, 0.2, 0.30);
                cairo_set_line_width(cr, 0.9);
                cairo_stroke(cr);
                return TRUE;
            };
            g_signal_connect(dot, "draw", G_CALLBACK(onFavDotDraw), nullptr);
            char slotTxt[8];
            std::snprintf(slotTxt, sizeof(slotTxt), "%zu", i + 1);
            gtk_box_pack_start(GTK_BOX(inner), dot, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(inner), gtk_label_new(slotTxt), FALSE, FALSE, 0);
            gtk_container_add(GTK_CONTAINER(fb), inner);
            gtk_widget_set_tooltip_text(fb, "左键应用收藏笔 · 2.5秒内连续右键两次存入当前钢笔");
            g_object_set_data(G_OBJECT(fb), "fav-slot-idx", GINT_TO_POINTER(static_cast<int>(i)));

            auto onFavClick = +[](GtkButton* b, gpointer p) {
                auto* c = static_cast<PenCtx*>(p);
                const size_t slot = static_cast<size_t>(GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "fav-slot-idx")));
                if (!c || !c->ctrl) return;
                c->pendingSaveSlot = -1;
                if (MainWindow* mw = c->ctrl->getWindow()) {
                    mw->applyFavoritePenSlot(slot);
                    c->syncFavSlots();
                }
            };
            auto onFavPress = +[](GtkWidget* w, GdkEventButton* ev, gpointer p) -> gboolean {
                if (!ev || ev->button != 3) return FALSE;
                auto* c = static_cast<PenCtx*>(p);
                const int slotIdx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "fav-slot-idx"));
                if (!c || !c->ctrl || slotIdx < 0) return TRUE;
                const size_t slot = static_cast<size_t>(slotIdx);
                if (MainWindow* mw = c->ctrl->getWindow()) {
                    const gint64 nowUs = g_get_monotonic_time();
                    // Two-step right-click confirm prevents accidental overwrites without risking nested GtkPopover UAF.
                    if (c->pendingSaveSlot == slotIdx && (nowUs - c->pendingSaveUs) <= 2500000) {
                        c->pendingSaveSlot = -1;
                        mw->saveCurrentToFavoritePenSlot(slot);
                        c->syncFavSlots();
                        const auto preset = c->ctrl->getSettings()
                                                    ? c->ctrl->getSettings()->getFavoritePen(slot)
                                                    : Settings::FavoritePenPreset{};
                        mw->showQuickToolToast("已存入收藏笔槽 " + std::to_string(slot + 1), Color(preset.color), false);
                    } else {
                        c->pendingSaveSlot = slotIdx;
                        c->pendingSaveUs = nowUs;
                        mw->showQuickToolToast("再次右键确认将当前钢笔存入槽位 " + std::to_string(slot + 1),
                                               Color{0xFFF59E0BU}, false);
                    }
                }
                return TRUE;
            };
            g_signal_connect(fb, "clicked", G_CALLBACK(onFavClick), ctx);
            g_signal_connect(fb, "button-press-event", G_CALLBACK(onFavPress), ctx);
            gtk_box_pack_start(GTK_BOX(favRow), fb, TRUE, TRUE, 0);
        }
        gtk_box_pack_start(GTK_BOX(root), favRow, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(root), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 0);
    }

    // Compact 2x2 grid for pen line styles so the entire card (including pressure curves) fits cleanly at 150% DPI.
    GtkWidget* grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 2);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 4);
    gtk_grid_set_column_homogeneous(GTK_GRID(grid), TRUE);
    size_t styleIdx = 0;
#if GTK_MAJOR_VERSION == 3
    GtkRadioButton* group = nullptr;
    const char* actionName = Action_toString(styleAction);
    auto appendItem = [&](const StylePopoverFactory::Entry& e) {
        GtkWidget* btn = gtk_radio_button_new_from_widget(group);
        group = GTK_RADIO_BUTTON(btn);
        gtk_style_context_add_class(gtk_widget_get_style_context(btn), "shape-picker-row");
        xoj::util::gtk::setRadioButtonActionName(GTK_RADIO_BUTTON(btn), "win", actionName);
        g_signal_connect_object(btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer pop) {
                                    gtk_popover_popdown(GTK_POPOVER(pop));
                                }),
                                popover, GConnectFlags(0));
#else
    std::string actionName = std::string("win.") + Action_toString(Action::TOOL_PEN_LINE_STYLE);
    auto appendItem = [&](const StylePopoverFactory::Entry& e) {
        GtkWidget* btn = gtk_check_button_new_with_label(e.name.c_str());
        gtk_actionable_set_action_name(GTK_ACTIONABLE(btn), actionName.c_str());
        g_signal_connect_object(btn, "toggled", G_CALLBACK(+[](GtkCheckButton*, gpointer pop){
            gtk_popover_popdown(GTK_POPOVER(pop));}), popover, GConnectFlags(0));
#endif
        gtk_actionable_set_action_target_value(GTK_ACTIONABLE(btn), e.target.get());
        if (!e.icon.empty()) {
            GtkWidget* hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
            gtk_box_append(GTK_BOX(hbox), gtk_image_new_from_icon_name(e.icon.c_str(), GTK_ICON_SIZE_LARGE_TOOLBAR));
            gtk_box_append(GTK_BOX(hbox), gtk_label_new(e.name.c_str()));
            gtk_button_set_child(GTK_BUTTON(btn), hbox);
        } else {
            gtk_button_set_label(GTK_BUTTON(btn), e.name.c_str());
        }
        gtk_grid_attach(GTK_GRID(grid), btn, static_cast<gint>(styleIdx % 2), static_cast<gint>(styleIdx / 2), 1, 1);
        ++styleIdx;
    };

    for (const auto& e: entries) {
        appendItem(e);
    }
    gtk_box_pack_start(GTK_BOX(root), grid, FALSE, FALSE, 0);

    if (this->control) {
        GtkWidget* sep1 = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
        gtk_box_pack_start(GTK_BOX(root), sep1, FALSE, FALSE, 0);

        GtkWidget* szLbl = gtk_label_new("粗细档位");
        gtk_label_set_xalign(GTK_LABEL(szLbl), 0.0f);
        gtk_style_context_add_class(gtk_widget_get_style_context(szLbl), "hl-opacity-sub");
        gtk_box_pack_start(GTK_BOX(root), szLbl, FALSE, FALSE, 0);

        static constexpr std::array<std::pair<ToolSize, const char*>, 5> kSizes{{
                {TOOL_SIZE_VERY_FINE, "极细"},
                {TOOL_SIZE_FINE, "细"},
                {TOOL_SIZE_MEDIUM, "中"},
                {TOOL_SIZE_THICK, "粗"},
                {TOOL_SIZE_VERY_THICK, "特粗"},
        }};
        GtkWidget* szRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
        gtk_box_set_homogeneous(GTK_BOX(szRow), TRUE);
        for (size_t i = 0; i < kSizes.size(); ++i) {
            GtkWidget* sb = gtk_button_new_with_label(kSizes[i].second);
            gtk_button_set_relief(GTK_BUTTON(sb), GTK_RELIEF_NONE);
            gtk_widget_set_can_focus(sb, FALSE);
            gtk_style_context_add_class(gtk_widget_get_style_context(sb), "hl-opacity-chip");
            g_object_set_data(G_OBJECT(sb), "pen-sz-val", GINT_TO_POINTER(static_cast<int>(kSizes[i].first)));
            ctx->szBtns[i] = sb;
            g_signal_connect(sb, "clicked",
                             G_CALLBACK(+[](GtkButton* b, gpointer p) {
                                 auto* c = static_cast<PenCtx*>(p);
                                 const auto sz = static_cast<ToolSize>(
                                         GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "pen-sz-val")));
                                 c->ctrl->getToolHandler()->selectTool(TOOL_PEN);
                                 c->ctrl->getToolHandler()->setSize(sz);
                                 c->ctrl->getActionDatabase()->fireChangeActionState(Action::TOOL_SIZE, sz);
                                 for (size_t j = 0; j < kSizes.size(); ++j) {
                                     GtkStyleContext* sc = gtk_widget_get_style_context(c->szBtns[j]);
                                     if (kSizes[j].first == sz) gtk_style_context_add_class(sc, "hl-chip-active");
                                     else gtk_style_context_remove_class(sc, "hl-chip-active");
                                 }
                                 c->syncFavSlots();
                             }),
                             ctx);
            gtk_box_pack_start(GTK_BOX(szRow), sb, TRUE, TRUE, 0);
        }
        gtk_box_pack_start(GTK_BOX(root), szRow, FALSE, FALSE, 0);

        GtkWidget* stabLbl = gtk_label_new("笔迹防抖");
        gtk_label_set_xalign(GTK_LABEL(stabLbl), 0.0f);
        gtk_style_context_add_class(gtk_widget_get_style_context(stabLbl), "hl-opacity-sub");
        gtk_box_pack_start(GTK_BOX(root), stabLbl, FALSE, FALSE, 0);

        struct StabPreset {
            const char* label;
            StrokeStabilizer::AveragingMethod method;
            double sigma;
            size_t bufSize;
        };
        static constexpr std::array<StabPreset, 4> kStabs{{
                {"关闭", StrokeStabilizer::AveragingMethod::NONE, 0.5, 20},
                {"轻度", StrokeStabilizer::AveragingMethod::VELOCITY_GAUSSIAN, 0.35, 10},
                {"标准", StrokeStabilizer::AveragingMethod::VELOCITY_GAUSSIAN, 0.60, 16},
                {"强力", StrokeStabilizer::AveragingMethod::VELOCITY_GAUSSIAN, 1.05, 24},
        }};
        GtkWidget* stabRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
        gtk_box_set_homogeneous(GTK_BOX(stabRow), TRUE);
        for (size_t i = 0; i < kStabs.size(); ++i) {
            GtkWidget* b = gtk_button_new_with_label(kStabs[i].label);
            gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
            gtk_widget_set_can_focus(b, FALSE);
            gtk_style_context_add_class(gtk_widget_get_style_context(b), "hl-opacity-chip");
            g_object_set_data(G_OBJECT(b), "stab-idx", GINT_TO_POINTER(static_cast<int>(i)));
            ctx->stabBtns[i] = b;
            g_signal_connect(b, "clicked",
                             G_CALLBACK(+[](GtkButton* btn, gpointer p) {
                                 auto* c = static_cast<PenCtx*>(p);
                                 const size_t idx = static_cast<size_t>(
                                         GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "stab-idx")));
                                 if (Settings* s = c->ctrl->getSettings(); s && idx < kStabs.size()) {
                                     s->setStabilizerAveragingMethod(kStabs[idx].method);
                                     s->setStabilizerSigma(kStabs[idx].sigma);
                                     s->setStabilizerBuffersize(kStabs[idx].bufSize);
                                 }
                                 for (size_t j = 0; j < kStabs.size(); ++j) {
                                     GtkStyleContext* sc = gtk_widget_get_style_context(c->stabBtns[j]);
                                     if (j == idx) gtk_style_context_add_class(sc, "hl-chip-active");
                                     else gtk_style_context_remove_class(sc, "hl-chip-active");
                                 }
                                 c->syncFavSlots();
                             }),
                             ctx);
            gtk_box_pack_start(GTK_BOX(stabRow), b, TRUE, TRUE, 0);
        }
        gtk_box_pack_start(GTK_BOX(root), stabRow, FALSE, FALSE, 0);

        GtkWidget* curveLbl = gtk_label_new("压感曲线");
        gtk_label_set_xalign(GTK_LABEL(curveLbl), 0.0f);
        gtk_style_context_add_class(gtk_widget_get_style_context(curveLbl), "hl-opacity-sub");
        gtk_box_pack_start(GTK_BOX(root), curveLbl, FALSE, FALSE, 0);

        static constexpr std::array<std::pair<Settings::PenPressureCurve, const char*>, 4> kCurves{{
                {Settings::PenPressureCurve::Soft, "柔软"},
                {Settings::PenPressureCurve::Standard, "标准"},
                {Settings::PenPressureCurve::Firm, "硬朗"},
                {Settings::PenPressureCurve::Fineliner, "定宽"},
        }};
        GtkWidget* curveRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
        gtk_box_set_homogeneous(GTK_BOX(curveRow), TRUE);
        for (size_t i = 0; i < kCurves.size(); ++i) {
            GtkWidget* cb = gtk_button_new_with_label(kCurves[i].second);
            gtk_button_set_relief(GTK_BUTTON(cb), GTK_RELIEF_NONE);
            gtk_widget_set_can_focus(cb, FALSE);
            gtk_style_context_add_class(gtk_widget_get_style_context(cb), "hl-opacity-chip");
            g_object_set_data(G_OBJECT(cb), "curve-idx", GINT_TO_POINTER(static_cast<int>(i)));
            ctx->curveBtns[i] = cb;
            auto onCurveClick = +[](GtkButton* btn, gpointer p) {
                auto* c = static_cast<PenCtx*>(p);
                const size_t idx = static_cast<size_t>(GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "curve-idx")));
                if (Settings* s = c->ctrl->getSettings(); s && idx < kCurves.size()) {
                    s->setPenPressureCurve(kCurves[idx].first);
                }
                for (size_t j = 0; j < kCurves.size(); ++j) {
                    GtkStyleContext* sc = gtk_widget_get_style_context(c->curveBtns[j]);
                    if (j == idx) gtk_style_context_add_class(sc, "hl-chip-active");
                    else gtk_style_context_remove_class(sc, "hl-chip-active");
                }
                c->syncFavSlots();
            };
            g_signal_connect(cb, "clicked", G_CALLBACK(onCurveClick), ctx);
            gtk_box_pack_start(GTK_BOX(curveRow), cb, TRUE, TRUE, 0);
        }
        gtk_box_pack_start(GTK_BOX(root), curveRow, FALSE, FALSE, 0);

        auto onPopoverShow = +[](GtkWidget*, gpointer p) {
            auto* c = static_cast<PenCtx*>(p);
            if (!c || !c->ctrl) return;
            const ToolSize curSz = c->ctrl->getToolHandler()->getTool(TOOL_PEN).getSize();
            for (size_t j = 0; j < kSizes.size(); ++j) {
                GtkStyleContext* sc = gtk_widget_get_style_context(c->szBtns[j]);
                if (kSizes[j].first == curSz) gtk_style_context_add_class(sc, "hl-chip-active");
                else gtk_style_context_remove_class(sc, "hl-chip-active");
            }
            int activeStab = 0;
            if (Settings* s = c->ctrl->getSettings();
                s && s->getStabilizerAveragingMethod() != StrokeStabilizer::AveragingMethod::NONE) {
                const double sig = s->getStabilizerSigma();
                activeStab = (sig < 0.48) ? 1 : ((sig < 0.82) ? 2 : 3);
            }
            for (size_t j = 0; j < kStabs.size(); ++j) {
                GtkStyleContext* sc = gtk_widget_get_style_context(c->stabBtns[j]);
                if (static_cast<int>(j) == activeStab) gtk_style_context_add_class(sc, "hl-chip-active");
                else gtk_style_context_remove_class(sc, "hl-chip-active");
            }
            const auto curCurve = c->ctrl->getSettings() ? c->ctrl->getSettings()->getPenPressureCurve()
                                                         : Settings::PenPressureCurve::Standard;
            for (size_t j = 0; j < kCurves.size(); ++j) {
                GtkStyleContext* sc = gtk_widget_get_style_context(c->curveBtns[j]);
                if (kCurves[j].first == curCurve) gtk_style_context_add_class(sc, "hl-chip-active");
                else gtk_style_context_remove_class(sc, "hl-chip-active");
            }
            c->pendingSaveSlot = -1;
            c->syncFavSlots();
        };
        g_signal_connect(popover, "show", G_CALLBACK(onPopoverShow), ctx);
        g_signal_connect_data(popover, "destroy",
                              G_CALLBACK(+[](GtkWidget*, gpointer p) { delete static_cast<PenCtx*>(p); }), ctx,
                              nullptr, GConnectFlags(0));
    }

    gtk_widget_show_all(root);
    return popover;
}
