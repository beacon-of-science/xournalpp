#include "StylePopoverFactory.h"

#include <array>
#include <utility>  // for move

#include <glib.h>
#include <gtk/gtk.h>

#include "control/Control.h"
#include "control/ToolEnums.h"
#include "control/ToolHandler.h"
#include "control/actions/ActionDatabase.h"
#include "control/settings/Settings.h"
#include "control/tools/StrokeStabilizerEnum.h"
#include "util/GtkUtil.h"
#include "util/gtk4_helper.h"


StylePopoverFactory::StylePopoverFactory(Action styleAction, std::vector<Entry> entries, Control* control):
        entries(std::move(entries)), styleAction(styleAction), control(control) {}

GtkWidget* StylePopoverFactory::createPopover() const {
    GtkWidget* popover = gtk_popover_new();
    gtk_style_context_add_class(gtk_widget_get_style_context(popover), "highlighter-opacity-popover");

    GtkWidget* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_size_request(root, 244, -1);
    gtk_widget_set_margin_start(root, 12);
    gtk_widget_set_margin_end(root, 12);
    gtk_widget_set_margin_top(root, 10);
    gtk_widget_set_margin_bottom(root, 10);
    gtk_popover_set_child(GTK_POPOVER(popover), root);

    GtkWidget* title = gtk_label_new("钢笔线型与手感");
    gtk_label_set_xalign(GTK_LABEL(title), 0.0f);
    gtk_style_context_add_class(gtk_widget_get_style_context(title), "hl-opacity-title");
    gtk_box_pack_start(GTK_BOX(root), title, FALSE, FALSE, 0);

    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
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
            GtkWidget* hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
            gtk_box_append(GTK_BOX(hbox), gtk_image_new_from_icon_name(e.icon.c_str(), GTK_ICON_SIZE_LARGE_TOOLBAR));
            gtk_box_append(GTK_BOX(hbox), gtk_label_new(e.name.c_str()));
            gtk_button_set_child(GTK_BUTTON(btn), hbox);
        } else {
            gtk_button_set_label(GTK_BUTTON(btn), e.name.c_str());
        }
        gtk_box_append(GTK_BOX(box), btn);
    };

    for (const auto& e: entries) {
        appendItem(e);
    }
    gtk_box_pack_start(GTK_BOX(root), box, FALSE, FALSE, 0);

    if (this->control) {
        GtkWidget* sep1 = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
        gtk_box_pack_start(GTK_BOX(root), sep1, FALSE, FALSE, 0);

        GtkWidget* szLbl = gtk_label_new("粗细档位");
        gtk_label_set_xalign(GTK_LABEL(szLbl), 0.0f);
        gtk_style_context_add_class(gtk_widget_get_style_context(szLbl), "hl-opacity-sub");
        gtk_box_pack_start(GTK_BOX(root), szLbl, FALSE, FALSE, 0);

        struct PenCtx {
            Control* ctrl = nullptr;
            std::array<GtkWidget*, 5> szBtns{};
            std::array<GtkWidget*, 4> stabBtns{};
        };
        auto* ctx = new PenCtx{this->control};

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
                             }),
                             ctx);
            gtk_box_pack_start(GTK_BOX(stabRow), b, TRUE, TRUE, 0);
        }
        gtk_box_pack_start(GTK_BOX(root), stabRow, FALSE, FALSE, 0);

        g_signal_connect(popover, "show",
                         G_CALLBACK(+[](GtkWidget*, gpointer p) {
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
                         }),
                         ctx);
        g_signal_connect_data(popover, "destroy",
                              G_CALLBACK(+[](GtkWidget*, gpointer p) { delete static_cast<PenCtx*>(p); }), ctx,
                              nullptr, GConnectFlags(0));
    }

    gtk_widget_show_all(root);
    return popover;
}
