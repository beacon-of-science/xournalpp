#include "SidebarPreviewLayerEntry.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>

#include <gdk/gdk.h>      // for GdkEvent, GDK_BUTTON_PRESS, GdkEve...
#include <glib-object.h>  // for G_CALLBACK, g_signal_connect, g_si...

#include "control/Control.h"
#include "control/layer/LayerController.h"
#include "gui/DpiScale.h"
#include "model/Layer.h"
#include "model/XojPage.h"
#include "undo/LayerPropertyUndoAction.h"
#include "undo/UndoRedoHandler.h"
#include "util/gtk4_helper.h"
#include "util/safe_casts.h"

#include "SidebarPreviewLayers.h"  // for SidebarPreviewLayers

namespace {
Control* getControlFromEntryWidget(GtkWidget* widget) {
    if (!widget) {
        return nullptr;
    }
    GtkWidget* top = gtk_widget_get_toplevel(widget);
    if (!top || !GTK_IS_WINDOW(top)) {
        return nullptr;
    }
    return static_cast<Control*>(g_object_get_data(G_OBJECT(top), "xopp-control"));
}

void formatOpacityPct(GtkWidget* label, double opacity01) {
    if (!label || !GTK_IS_LABEL(label)) {
        return;
    }
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%d%%", static_cast<int>(std::lround(opacity01 * 100.0)));
    gtk_label_set_text(GTK_LABEL(label), buf);
}

const char* blendModeShortName(Layer::BlendMode mode) {
    switch (mode) {
        case Layer::BlendMode::Multiply:
            return "叠底";
        case Layer::BlendMode::Screen:
            return "滤色";
        default:
            return "正常";
    }
}

gboolean drawEyeGlyph(GtkWidget* widget, cairo_t* cr, gpointer data) {
    auto* btn = GTK_TOGGLE_BUTTON(data);
    const bool visible = btn && gtk_toggle_button_get_active(btn) != FALSE;
    const double ww = gtk_widget_get_allocated_width(widget);
    const double hh = gtk_widget_get_allocated_height(widget);
    const double sc = std::min(ww, hh) / 18.0;
    GtkStyleContext* ctx = gtk_widget_get_style_context(widget);
    GdkRGBA col{};
    gtk_style_context_get_color(ctx, gtk_widget_get_state_flags(widget), &col);

    cairo_save(cr);
    cairo_translate(cr, (ww - 18.0 * sc) * 0.5, (hh - 18.0 * sc) * 0.5);
    cairo_scale(cr, sc, sc);
    cairo_set_source_rgba(cr, col.red, col.green, col.blue, visible ? col.alpha : col.alpha * 0.55);
    cairo_set_line_width(cr, 1.55);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

    // Eye outline
    cairo_move_to(cr, 1.8, 9.0);
    cairo_curve_to(cr, 4.2, 4.5, 13.8, 4.5, 16.2, 9.0);
    cairo_curve_to(cr, 13.8, 13.5, 4.2, 13.5, 1.8, 9.0);
    cairo_close_path(cr);
    cairo_stroke(cr);

    if (visible) {
        cairo_arc(cr, 9.0, 9.0, 2.35, 0.0, 2.0 * M_PI);
        cairo_stroke(cr);
    } else {
        cairo_move_to(cr, 3.0, 15.0);
        cairo_line_to(cr, 15.0, 3.0);
        cairo_stroke(cr);
    }
    cairo_restore(cr);
    return FALSE;
}

gboolean drawLockGlyph(GtkWidget* widget, cairo_t* cr, gpointer data) {
    auto* btn = GTK_TOGGLE_BUTTON(data);
    const bool locked = btn && gtk_toggle_button_get_active(btn) != FALSE;
    const double ww = gtk_widget_get_allocated_width(widget);
    const double hh = gtk_widget_get_allocated_height(widget);
    const double sc = std::min(ww, hh) / 18.0;
    GtkStyleContext* ctx = gtk_widget_get_style_context(widget);
    GdkRGBA col{};
    gtk_style_context_get_color(ctx, gtk_widget_get_state_flags(widget), &col);

    cairo_save(cr);
    cairo_translate(cr, (ww - 18.0 * sc) * 0.5, (hh - 18.0 * sc) * 0.5);
    cairo_scale(cr, sc, sc);
    cairo_set_source_rgba(cr, col.red, col.green, col.blue, locked ? col.alpha : col.alpha * 0.52);
    cairo_set_line_width(cr, 1.55);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

    // Padlock body
    const double bx = 4.2, by = 8.4, bw = 9.6, bh = 7.0, r = 1.6;
    cairo_new_sub_path(cr);
    cairo_arc(cr, bx + bw - r, by + r, r, -M_PI * 0.5, 0.0);
    cairo_arc(cr, bx + bw - r, by + bh - r, r, 0.0, M_PI * 0.5);
    cairo_arc(cr, bx + r, by + bh - r, r, M_PI * 0.5, M_PI);
    cairo_arc(cr, bx + r, by + r, r, M_PI, M_PI * 1.5);
    cairo_close_path(cr);
    cairo_stroke(cr);

    // Shackle (closed when locked, raised/open when unlocked)
    if (locked) {
        cairo_arc(cr, 9.0, 6.6, 2.7, M_PI, 0.0);
        cairo_move_to(cr, 6.3, 6.6);
        cairo_line_to(cr, 6.3, 8.4);
        cairo_move_to(cr, 11.7, 6.6);
        cairo_line_to(cr, 11.7, 8.4);
        cairo_stroke(cr);
    } else {
        cairo_arc(cr, 9.0, 5.8, 2.7, M_PI, -0.35);
        cairo_move_to(cr, 6.3, 5.8);
        cairo_line_to(cr, 6.3, 8.4);
        cairo_stroke(cr);
    }
    cairo_restore(cr);
    return FALSE;
}
}  // namespace


SidebarPreviewLayerEntry::SidebarPreviewLayerEntry(SidebarPreviewLayers* sidebar, const PageRef& page,
                                                   Layer::Index layerId, const std::string& layerName, bool stacked):
        SidebarPreviewBaseEntry(sidebar, page),
        sidebar(sidebar),
        layerId(layerId),
        box(gtk_box_new(GTK_ORIENTATION_VERTICAL, 0), xoj::util::adopt),
        stacked(stacked) {
    GtkWidget* root = this->box.get();
    gtk_widget_set_hexpand(root, TRUE);
    GtkStyleContext* rootSc = gtk_widget_get_style_context(root);
    gtk_style_context_add_class(rootSc, "studio-layer-card");
    if (layerId == 0) {
        gtk_style_context_add_class(rootSc, "layer-card-bg");
    }

    // Top row: [Thumb Button] [Layer Title & Status Hit Button] [Lock Icon] [Eye Icon]
    // All buttons are flat siblings (never nested GtkButtons) for clean GTK3 hit-testing.
    GtkWidget* topRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(8.0, root));
    gtk_widget_set_margin_start(topRow, StudioDpi::dp(8.0, root));
    gtk_widget_set_margin_end(topRow, StudioDpi::dp(8.0, root));
    gtk_widget_set_margin_top(topRow, StudioDpi::dp(7.0, root));
    gtk_widget_set_margin_bottom(topRow, StudioDpi::dp(7.0, root));
    gtk_widget_set_valign(topRow, GTK_ALIGN_CENTER);

    // Compact thumbnail button (uses base class button wired to draw/click/context-menu)
    gtk_button_set_relief(GTK_BUTTON(this->button.get()), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->button.get(), FALSE);
    gtk_widget_set_valign(this->button.get(), GTK_ALIGN_CENTER);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->button.get()), "layer-thumb-btn");
    updateSize();

    // Middle title + live status summary button (selects layer on left-click, opens context menu on right-click)
    GtkWidget* infoBtn = gtk_button_new();
    gtk_button_set_relief(GTK_BUTTON(infoBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(infoBtn, FALSE);
    gtk_widget_set_hexpand(infoBtn, TRUE);
    gtk_widget_set_valign(infoBtn, GTK_ALIGN_CENTER);
    gtk_style_context_add_class(gtk_widget_get_style_context(infoBtn), "layer-select-hit");

    GtkWidget* textCol = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(1.0, root));
    gtk_widget_set_valign(textCol, GTK_ALIGN_CENTER);
    GtkWidget* nameLbl = gtk_label_new(layerName.c_str());
    gtk_label_set_xalign(GTK_LABEL(nameLbl), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(nameLbl), PANGO_ELLIPSIZE_END);
    gtk_style_context_add_class(gtk_widget_get_style_context(nameLbl), "layer-card-title");

    this->metaLabel = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(this->metaLabel), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(this->metaLabel), PANGO_ELLIPSIZE_END);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->metaLabel), "layer-card-meta");

    gtk_box_pack_start(GTK_BOX(textCol), nameLbl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(textCol), this->metaLabel, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(infoBtn), textCol);

    auto onInfoClick = +[](GtkButton*, gpointer selfPtr) {
        static_cast<SidebarPreviewLayerEntry*>(selfPtr)->mouseButtonPressCallback();
    };
    auto onInfoPress = +[](GtkWidget*, GdkEvent* event, gpointer selfPtr) -> gboolean {
        if (event && event->type == GDK_BUTTON_PRESS && reinterpret_cast<GdkEventButton*>(event)->button == 3) {
            auto* self = static_cast<SidebarPreviewLayerEntry*>(selfPtr);
            self->mouseButtonPressCallback();
            self->sidebar->openPreviewContextMenu(event);
            return TRUE;
        }
        return FALSE;
    };
    g_signal_connect(infoBtn, "clicked", G_CALLBACK(onInfoClick), this);
    g_signal_connect_after(infoBtn, "button-press-event", G_CALLBACK(onInfoPress), this);

    // Right icon actions container
    GtkWidget* iconRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(2.0, root));
    gtk_widget_set_valign(iconRow, GTK_ALIGN_CENTER);

    const int iconBtnSz = StudioDpi::dp(28.0, root);
    const int glyphSz = StudioDpi::dp(16.0, root);

    if (layerId > 0) {
        Layer* layerPtr = page->getLayers().at(layerId - 1);
        this->layerRawPtr = layerPtr;

        this->lockBtn = gtk_toggle_button_new();
        gtk_button_set_relief(GTK_BUTTON(this->lockBtn), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(this->lockBtn, FALSE);
        gtk_widget_set_size_request(this->lockBtn, iconBtnSz, iconBtnSz);
        gtk_widget_set_tooltip_text(this->lockBtn, "锁定图层内容（仍可调整透明度与混合模式）");
        gtk_style_context_add_class(gtk_widget_get_style_context(this->lockBtn), "layer-icon-toggle");
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(this->lockBtn), layerPtr->isLocked());
        GtkWidget* lockIco = gtk_drawing_area_new();
        gtk_widget_set_size_request(lockIco, glyphSz, glyphSz);
        gtk_widget_set_halign(lockIco, GTK_ALIGN_CENTER);
        gtk_widget_set_valign(lockIco, GTK_ALIGN_CENTER);
        g_signal_connect(lockIco, "draw", G_CALLBACK(drawLockGlyph), this->lockBtn);
        gtk_container_add(GTK_CONTAINER(this->lockBtn), lockIco);

        auto onLockToggled = +[](GtkToggleButton* tb, gpointer d) {
            auto* self = static_cast<SidebarPreviewLayerEntry*>(d);
            if (!self || self->layerId == 0 || !self->page || self->layerId > self->page->getLayerCount()) {
                return;
            }
            Layer* l = self->page->getLayers().at(self->layerId - 1);
            if (!l || !self->sidebar || !self->sidebar->getLayerController()) return;
            const bool on = gtk_toggle_button_get_active(tb) != FALSE;
            self->sidebar->getLayerController()->setLayerLocked(self->page, l, self->layerId, on, true);
            gtk_widget_queue_draw(GTK_WIDGET(tb));
            self->refreshMetaSummary();
        };
        g_signal_connect(this->lockBtn, "toggled", G_CALLBACK(onLockToggled), this);
        gtk_box_pack_start(GTK_BOX(iconRow), this->lockBtn, FALSE, FALSE, 0);
    }

    this->cbVisible = gtk_toggle_button_new();
    gtk_button_set_relief(GTK_BUTTON(this->cbVisible), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->cbVisible, FALSE);
    gtk_widget_set_size_request(this->cbVisible, iconBtnSz, iconBtnSz);
    gtk_widget_set_tooltip_text(this->cbVisible, "显示 / 隐藏图层");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->cbVisible), "layer-icon-toggle");
    GtkWidget* eyeIco = gtk_drawing_area_new();
    gtk_widget_set_size_request(eyeIco, glyphSz, glyphSz);
    gtk_widget_set_halign(eyeIco, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(eyeIco, GTK_ALIGN_CENTER);
    g_signal_connect(eyeIco, "draw", G_CALLBACK(drawEyeGlyph), this->cbVisible);
    gtk_container_add(GTK_CONTAINER(this->cbVisible), eyeIco);

    this->callbackId = g_signal_connect(
            this->cbVisible, "toggled", G_CALLBACK(+[](GtkToggleButton* btn, gpointer d) {
                auto* self = static_cast<SidebarPreviewLayerEntry*>(d);
                const bool check = gtk_toggle_button_get_active(btn) != FALSE;
                GtkStyleContext* sc = gtk_widget_get_style_context(self->box.get());
                if (check) gtk_style_context_remove_class(sc, "layer-muted");
                else gtk_style_context_add_class(sc, "layer-muted");
                gtk_widget_queue_draw(GTK_WIDGET(btn));
                self->refreshMetaSummary();
                (dynamic_cast<SidebarPreviewLayers*>(self->sidebar))->layerVisibilityChanged(self->layerId, check);
            }),
            this);
    gtk_box_pack_start(GTK_BOX(iconRow), this->cbVisible, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(topRow), this->button.get(), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(topRow), infoBtn, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(topRow), iconRow, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(root), topRow, FALSE, FALSE, 0);

    // Collapsible controls drawer for annotation layers (layerId > 0) with GtkSizeGroup alignment
    if (layerId > 0) {
        Layer* layerPtr = this->layerRawPtr;

        this->controlsContainer = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(6.0, root));
        gtk_style_context_add_class(gtk_widget_get_style_context(this->controlsContainer), "layer-controls-drawer");
        gtk_widget_set_no_show_all(this->controlsContainer, FALSE);

        GtkSizeGroup* lblGroup = gtk_size_group_new(GTK_SIZE_GROUP_HORIZONTAL);

        // Row 1: 透度 [========(o)] 100%
        GtkWidget* ctrlRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(8.0, root));
        GtkWidget* opLbl = gtk_label_new("透度");
        gtk_label_set_xalign(GTK_LABEL(opLbl), 0.0f);
        gtk_style_context_add_class(gtk_widget_get_style_context(opLbl), "layer-param-label");
        gtk_size_group_add_widget(lblGroup, opLbl);

        GtkWidget* opScale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 5.0, 100.0, 5.0);
        gtk_scale_set_draw_value(GTK_SCALE(opScale), FALSE);
        gtk_widget_set_hexpand(opScale, TRUE);
        gtk_widget_set_valign(opScale, GTK_ALIGN_CENTER);
        gtk_style_context_add_class(gtk_widget_get_style_context(opScale), "studio-slider");
        gtk_style_context_add_class(gtk_widget_get_style_context(opScale), "layer-opacity-slider");
        gtk_widget_set_tooltip_text(opScale, "图层不透明度");
        const double initOpacity = layerPtr->getOpacity();
        gtk_range_set_value(GTK_RANGE(opScale), initOpacity * 100.0);

        this->opacityPctLabel = gtk_label_new("");
        gtk_label_set_width_chars(GTK_LABEL(this->opacityPctLabel), 4);
        gtk_label_set_xalign(GTK_LABEL(this->opacityPctLabel), 1.0f);
        gtk_style_context_add_class(gtk_widget_get_style_context(this->opacityPctLabel), "layer-opacity-pct");
        formatOpacityPct(this->opacityPctLabel, initOpacity);

        gtk_widget_add_events(opScale, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK);
        auto onOpPress = +[](GtkWidget*, GdkEventButton*, gpointer d) -> gboolean {
            auto* self = static_cast<SidebarPreviewLayerEntry*>(d);
            if (self) {
                self->opacityDragging = true;
                self->endOpacityUndoMerge();
            }
            return FALSE;
        };
        auto onOpRelease = +[](GtkWidget*, GdkEventButton*, gpointer d) -> gboolean {
            auto* self = static_cast<SidebarPreviewLayerEntry*>(d);
            if (self) {
                self->opacityDragging = false;
                if (self->opacityRedrawIdleId != 0) {
                    g_source_remove(self->opacityRedrawIdleId);
                    self->opacityRedrawIdleId = 0;
                    if (auto* sb = dynamic_cast<SidebarPreviewLayers*>(self->sidebar)) {
                        sb->layerOpacityChanged();
                    }
                }
                self->endOpacityUndoMerge();
            }
            return FALSE;
        };
        auto onOpChanged = +[](GtkRange* r, gpointer d) {
            auto* self = static_cast<SidebarPreviewLayerEntry*>(d);
            if (!self || self->layerId == 0 || !self->page || self->layerId > self->page->getLayerCount()) {
                return;
            }
            Layer* l = self->page->getLayers().at(self->layerId - 1);
            if (!l || l != self->layerRawPtr || !self->sidebar || !self->sidebar->getLayerController()) return;
            const double oldOp = l->getOpacity();
            const double newOp = gtk_range_get_value(r) / 100.0;
            if (std::abs(newOp - oldOp) < 1e-4) {
                return;
            }
            self->sidebar->getLayerController()->setLayerOpacity(self->page, l, newOp);
            formatOpacityPct(self->opacityPctLabel, l->getOpacity());
            self->refreshMetaSummary();
            self->scheduleOpacityRedraw();

            // Merge ONLY during an active pointer drag AND while this action stays at the top past any save point.
            if (Control* ctrl = getControlFromEntryWidget(self->box.get())) {
                if (auto* undo = ctrl->getUndoRedoHandler()) {
                    if (self->opacityDragging && self->activeOpacityUndo &&
                        undo->tryMergeTopAction(self->activeOpacityUndo,
                                                [&]() { self->activeOpacityUndo->updateNewOpacity(newOp); })) {
                        // Merged atomically under UndoRedoHandler leaf lock.
                    } else {
                        self->endOpacityUndoMerge();
                        auto act = std::make_unique<LayerOpacityUndoAction>(self->page, l, oldOp, newOp);
                        if (self->opacityDragging) {
                            LayerOpacityUndoAction* rawPtr = act.get();
                            std::weak_ptr<bool> weakAlive = self->aliveToken;
                            rawPtr->setOnDestroyCallback([self, weakAlive, rawPtr]() {
                                if (auto alive = weakAlive.lock(); alive && *alive && self->activeOpacityUndo == rawPtr) {
                                    self->activeOpacityUndo = nullptr;
                                }
                            });
                            self->activeOpacityUndo = rawPtr;
                        }
                        undo->addUndoAction(std::move(act));
                    }
                }
            }
        };
        auto onGrabBroken = +[](GtkWidget*, GdkEventGrabBroken*, gpointer d) -> gboolean {
            auto* self = static_cast<SidebarPreviewLayerEntry*>(d);
            if (self) {
                self->opacityDragging = false;
                if (self->opacityRedrawIdleId != 0) {
                    g_source_remove(self->opacityRedrawIdleId);
                    self->opacityRedrawIdleId = 0;
                    if (auto* sb = dynamic_cast<SidebarPreviewLayers*>(self->sidebar)) {
                        sb->layerOpacityChanged();
                    }
                }
                self->endOpacityUndoMerge();
            }
            return FALSE;
        };
        g_signal_connect(opScale, "button-press-event", G_CALLBACK(onOpPress), this);
        g_signal_connect(opScale, "button-release-event", G_CALLBACK(onOpRelease), this);
        g_signal_connect(opScale, "grab-broken-event", G_CALLBACK(onGrabBroken), this);
        g_signal_connect(opScale, "value-changed", G_CALLBACK(onOpChanged), this);

        gtk_box_pack_start(GTK_BOX(ctrlRow), opLbl, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(ctrlRow), opScale, TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(ctrlRow), this->opacityPctLabel, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(this->controlsContainer), ctrlRow, FALSE, FALSE, 0);

        // Row 2: 混合 [ 正常 | 叠底 | 滤色 ]
        GtkWidget* blendRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(8.0, root));
        GtkWidget* blendLbl = gtk_label_new("混合");
        gtk_label_set_xalign(GTK_LABEL(blendLbl), 0.0f);
        gtk_style_context_add_class(gtk_widget_get_style_context(blendLbl), "layer-param-label");
        gtk_size_group_add_widget(lblGroup, blendLbl);
        g_object_unref(lblGroup);

        GtkWidget* segBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
        gtk_box_set_homogeneous(GTK_BOX(segBox), TRUE);
        gtk_widget_set_hexpand(segBox, TRUE);
        gtk_style_context_add_class(gtk_widget_get_style_context(segBox), "status-layout-seg");
        gtk_style_context_add_class(gtk_widget_get_style_context(segBox), "layer-blend-seg");

        static constexpr const char* BLEND_LABELS[3] = {"正常", "叠底", "滤色"};
        static constexpr const char* BLEND_TIPS[3] = {"正常叠加", "正片叠底（适合荧光笔与扫描底稿）",
                                                      "滤色（适合暗色背景反白提亮）"};
        for (int i = 0; i < 3; ++i) {
            GtkWidget* b = gtk_button_new_with_label(BLEND_LABELS[i]);
            gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
            gtk_widget_set_can_focus(b, FALSE);
            gtk_widget_set_tooltip_text(b, BLEND_TIPS[i]);
            gtk_style_context_add_class(gtk_widget_get_style_context(b), "status-layout-btn");
            gtk_style_context_add_class(gtk_widget_get_style_context(b), "layer-blend-btn");
            g_object_set_data(G_OBJECT(b), "blend-mode-idx", GINT_TO_POINTER(i));
            auto onBlendClicked = +[](GtkButton* btn, gpointer d) {
                auto* self = static_cast<SidebarPreviewLayerEntry*>(d);
                if (!self || self->layerId == 0 || !self->page || self->layerId > self->page->getLayerCount()) {
                    return;
                }
                Layer* l = self->page->getLayers().at(self->layerId - 1);
                auto* sb = dynamic_cast<SidebarPreviewLayers*>(self->sidebar);
                if (!l || !sb || !sb->getLayerController()) return;
                const int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "blend-mode-idx"));
                if (idx < 0 || idx > 2) return;
                const auto oldMode = l->getBlendMode();
                const auto newMode = static_cast<Layer::BlendMode>(idx);
                if (oldMode == newMode) return;
                sb->getLayerController()->setLayerBlendMode(self->page, l, newMode, true);
                self->syncBlendButtons(newMode);
                self->refreshMetaSummary();
                sb->layerOpacityChanged();
            };
            g_signal_connect(b, "clicked", G_CALLBACK(onBlendClicked), this);
            gtk_box_pack_start(GTK_BOX(segBox), b, TRUE, TRUE, 0);
            this->blendBtns[i] = b;
        }
        syncBlendButtons(layerPtr->getBlendMode());

        gtk_box_pack_start(GTK_BOX(blendRow), blendLbl, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(blendRow), segBox, TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(this->controlsContainer), blendRow, FALSE, FALSE, 0);

        this->controlsRevealer = gtk_revealer_new();
        gtk_revealer_set_transition_type(GTK_REVEALER(this->controlsRevealer), GTK_REVEALER_TRANSITION_TYPE_SLIDE_DOWN);
        gtk_revealer_set_transition_duration(GTK_REVEALER(this->controlsRevealer), 0);
        gtk_container_add(GTK_CONTAINER(this->controlsRevealer), this->controlsContainer);
        gtk_widget_show_all(this->controlsContainer);
        gtk_revealer_set_reveal_child(GTK_REVEALER(this->controlsRevealer), this->selected ? TRUE : FALSE);
        gboolean animEnabled = TRUE;
        if (GtkSettings* gs = gtk_settings_get_default()) {
            g_object_get(gs, "gtk-enable-animations", &animEnabled, nullptr);
        }
        gtk_revealer_set_transition_duration(GTK_REVEALER(this->controlsRevealer), animEnabled ? 160 : 0);
        gtk_box_pack_start(GTK_BOX(root), this->controlsRevealer, FALSE, FALSE, 0);
    }

    refreshMetaSummary();
    gtk_widget_show_all(root);
}

int SidebarPreviewLayerEntry::getContentInset() const { return 2; }

void SidebarPreviewLayerEntry::updateSize() {
    std::lock_guard<std::mutex> lock(this->drawingMutex);
    this->DPIscaling = std::max(1, gtk_widget_get_scale_factor(this->button.get()));
    this->imageWidth = std::clamp(round_cast<int>(page->getWidth() * sidebar->getZoom()) + 4, 24, 96);
    this->imageHeight = std::clamp(round_cast<int>(page->getHeight() * sidebar->getZoom()) + 4, 24, 100);
    gtk_widget_set_size_request(this->button.get(), this->imageWidth, this->imageHeight);
}

void SidebarPreviewLayerEntry::paint(cairo_t* cr) {
    const double left = 2.0;
    const double top = 2.0;
    const double w = std::max(4.0, static_cast<double>(this->imageWidth) - 4.0);
    const double h = std::max(4.0, static_cast<double>(this->imageHeight) - 4.0);

    GtkWidget* toplevel = gtk_widget_get_toplevel(this->button.get());
    const bool dark = toplevel && gtk_style_context_has_class(gtk_widget_get_style_context(toplevel), "darkMode");

    // Clean mini paper surface / subtle frame (no heavy drop shadow inside compact card)
    cairo_save(cr);
    cairo_rectangle(cr, left, top, w, h);
    if (dark) {
        cairo_set_source_rgb(cr, 0x26 / 255.0, 0x2E / 255.0, 0x3D / 255.0);
    } else {
        cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
    }
    cairo_fill(cr);
    cairo_restore(cr);

    this->drawingMutex.lock();
    bool doRepaint = false;
    if (!this->buffer) {
        drawLoadingPage();
        doRepaint = true;
    }
    cairo_set_source_surface(cr, this->buffer.get(), 0, 0);
    cairo_paint(cr);
    this->drawingMutex.unlock();

    cairo_save(cr);
    if (this->selected) {
        cairo_set_source_rgb(cr, dark ? 0x6B / 255.0 : 0x29 / 255.0, dark ? 0xA1 / 255.0 : 0x5F / 255.0,
                             dark ? 1.0 : 0xCF / 255.0);
        cairo_set_line_width(cr, 1.6);
    } else {
        cairo_set_source_rgb(cr, dark ? 0x3A / 255.0 : 0xCB / 255.0, dark ? 0x45 / 255.0 : 0xD5 / 255.0,
                             dark ? 0x58 / 255.0 : 0xE1 / 255.0);
        cairo_set_line_width(cr, 1.0);
    }
    cairo_rectangle(cr, left - 0.5, top - 0.5, w + 1.0, h + 1.0);
    cairo_stroke(cr);
    cairo_restore(cr);

    if (doRepaint) {
        repaint();
    }
}

void SidebarPreviewLayerEntry::refreshMetaSummary() {
    if (!this->metaLabel || !GTK_IS_LABEL(this->metaLabel)) {
        return;
    }
    if (this->layerId == 0) {
        const bool vis = !this->cbVisible || gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(this->cbVisible)) != FALSE;
        gtk_label_set_text(GTK_LABEL(this->metaLabel), vis ? "文档底稿" : "文档底稿 · 已隐藏");
        return;
    }
    if (!this->page || this->layerId > this->page->getLayerCount()) {
        return;
    }
    Layer* l = this->page->getLayers().at(this->layerId - 1);
    if (!l) {
        return;
    }
    char pctBuf[16];
    std::snprintf(pctBuf, sizeof(pctBuf), "%d%%", static_cast<int>(std::lround(l->getOpacity() * 100.0)));
    std::string summary = std::string(pctBuf) + " · " + blendModeShortName(l->getBlendMode());
    if (l->isLocked()) {
        summary = "已锁 · " + summary;
    }
    if (this->cbVisible && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(this->cbVisible)) == FALSE) {
        summary += " · 已隐藏";
    }
    gtk_label_set_text(GTK_LABEL(this->metaLabel), summary.c_str());
}

void SidebarPreviewLayerEntry::syncBlendButtons(Layer::BlendMode mode) {
    const int activeIdx = static_cast<int>(mode);
    for (int i = 0; i < 3; ++i) {
        if (!this->blendBtns[i]) continue;
        GtkStyleContext* sc = gtk_widget_get_style_context(this->blendBtns[i]);
        if (i == activeIdx) {
            gtk_style_context_add_class(sc, "active");
        } else {
            gtk_style_context_remove_class(sc, "active");
        }
    }
}

void SidebarPreviewLayerEntry::scheduleOpacityRedraw() {
    if (this->opacityRedrawIdleId != 0) {
        return;
    }
    this->opacityRedrawIdleId = g_idle_add(
            +[](gpointer ud) -> gboolean {
                auto* self = static_cast<SidebarPreviewLayerEntry*>(ud);
                self->opacityRedrawIdleId = 0;
                if (auto* sb = dynamic_cast<SidebarPreviewLayers*>(self->sidebar)) {
                    sb->layerOpacityChanged();
                }
                return G_SOURCE_REMOVE;
            },
            this);
}

void SidebarPreviewLayerEntry::endOpacityUndoMerge() {
    if (this->activeOpacityUndo) {
        this->activeOpacityUndo->setOnDestroyCallback(nullptr);
        this->activeOpacityUndo = nullptr;
    }
}

SidebarPreviewLayerEntry::~SidebarPreviewLayerEntry() {
    if (this->aliveToken) {
        *this->aliveToken = false;
    }
    endOpacityUndoMerge();
    if (this->opacityRedrawIdleId != 0) {
        g_source_remove(this->opacityRedrawIdleId);
        this->opacityRedrawIdleId = 0;
    }
    GtkWidget* w = this->getWidget();
    GtkWidget* parent = w ? gtk_widget_get_parent(w) : nullptr;
    if (parent && GTK_IS_CONTAINER(parent) && !gtk_widget_in_destruction(parent)) {
        gtk_container_remove(GTK_CONTAINER(parent), w);
    }
}

void SidebarPreviewLayerEntry::mouseButtonPressCallback() {
    (dynamic_cast<SidebarPreviewLayers*>(sidebar))->layerSelected(layerId);
}

auto SidebarPreviewLayerEntry::getRenderType() const -> PreviewRenderType {
    return stacked ? RENDER_TYPE_PAGE_LAYERSTACK : RENDER_TYPE_PAGE_LAYER;
}

auto SidebarPreviewLayerEntry::getHeight() const -> int {
    int minH = 0;
    int natH = 0;
    if (this->box && GTK_IS_WIDGET(this->box.get())) {
        gtk_widget_get_preferred_height(this->box.get(), &minH, &natH);
    }
    return std::max(imageHeight + 14, std::max(minH, natH));
}

auto SidebarPreviewLayerEntry::getLayer() const -> Layer::Index { return layerId; }

auto SidebarPreviewLayerEntry::getWidget() const -> GtkWidget* { return this->box.get(); }

void SidebarPreviewLayerEntry::setVisibleCheckbox(bool enabled) {
    g_signal_handler_block(this->cbVisible, this->callbackId);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(this->cbVisible), enabled);
    g_signal_handler_unblock(this->cbVisible, this->callbackId);
    GtkStyleContext* sc = gtk_widget_get_style_context(this->box.get());
    if (enabled) gtk_style_context_remove_class(sc, "layer-muted");
    else gtk_style_context_add_class(sc, "layer-muted");
    gtk_widget_queue_draw(this->cbVisible);
    refreshMetaSummary();
}

void SidebarPreviewLayerEntry::setSelected(bool selected) {
    SidebarPreviewBaseEntry::setSelected(selected);
    if (this->box) {
        GtkStyleContext* sc = gtk_widget_get_style_context(this->box.get());
        if (selected) gtk_style_context_add_class(sc, "selected");
        else gtk_style_context_remove_class(sc, "selected");
    }
    if (!this->controlsRevealer) {
        return;
    }
    gboolean animEnabled = TRUE;
    if (GtkSettings* gs = gtk_settings_get_default()) {
        g_object_get(gs, "gtk-enable-animations", &animEnabled, nullptr);
    }
    gtk_revealer_set_transition_duration(GTK_REVEALER(this->controlsRevealer), animEnabled ? 160 : 0);
    gtk_revealer_set_reveal_child(GTK_REVEALER(this->controlsRevealer), selected ? TRUE : FALSE);
}
