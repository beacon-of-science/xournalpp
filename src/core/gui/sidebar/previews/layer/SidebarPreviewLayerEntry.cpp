#include "SidebarPreviewLayerEntry.h"

#include <cmath>
#include <cstdio>
#include <memory>

#include <gdk/gdk.h>      // for GdkEvent, GDK_BUTTON_PRESS, GdkEve...
#include <glib-object.h>  // for G_CALLBACK, g_signal_connect, g_si...

#include "control/Control.h"
#include "gui/Shadow.h"  // for Shadow
#include "model/Layer.h"
#include "model/XojPage.h"
#include "undo/LayerPropertyUndoAction.h"
#include "undo/UndoRedoHandler.h"
#include "util/gtk4_helper.h"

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
}  // namespace


SidebarPreviewLayerEntry::SidebarPreviewLayerEntry(SidebarPreviewLayers* sidebar, const PageRef& page,
                                                   Layer::Index layerId, const std::string& layerName, bool stacked):
        SidebarPreviewBaseEntry(sidebar, page),
        sidebar(sidebar),
        layerId(layerId),
        box(gtk_box_new(GTK_ORIENTATION_VERTICAL, 4), xoj::util::adopt),
        stacked(stacked) {

#if GTK_CHECK_VERSION(4, 8, 0)
    cbVisible = gtk_check_button_new();
    GtkWidget* lbl = gtk_label_new(layerName.c_str());
    gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);
    gtk_check_button_set_child(GTK_CHECK_BUTTON(cbVisible), lbl);
#else
    cbVisible = gtk_check_button_new_with_label(layerName.c_str());
#endif

    callbackId = g_signal_connect(
            cbVisible, "toggled", G_CALLBACK(+[](GtkCheckButton* btn, gpointer d) {
                auto* self = static_cast<SidebarPreviewLayerEntry*>(d);
                bool check = gtk_check_button_get_active(btn);
                (dynamic_cast<SidebarPreviewLayers*>(self->sidebar))->layerVisibilityChanged(self->layerId, check);
            }),
            this);
    gtk_widget_set_margin_start(cbVisible, Shadow::getShadowTopLeftSize());
    gtk_widget_set_margin_top(cbVisible, 2);

    toolbarHeight = 32 + Shadow::getShadowTopLeftSize();
    gtk_box_append(GTK_BOX(box.get()), this->button.get());
    gtk_box_append(GTK_BOX(box.get()), cbVisible);

    // Compact lock toggle, opacity slider & blend mode controls for each annotation layer (layerId > 0)
    if (layerId > 0) {
        Layer* layerPtr = page->getLayers().at(layerId - 1);
        this->layerRawPtr = layerPtr;

        this->controlsContainer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        gtk_widget_set_no_show_all(this->controlsContainer, FALSE);

        GtkWidget* ctrlRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_widget_set_margin_start(ctrlRow, Shadow::getShadowTopLeftSize());
        gtk_widget_set_margin_end(ctrlRow, Shadow::getShadowTopLeftSize());
        gtk_widget_set_margin_top(ctrlRow, 2);

        GtkWidget* lockBtn = gtk_toggle_button_new_with_label(layerPtr->isLocked() ? "已锁" : "锁定");
        gtk_button_set_relief(GTK_BUTTON(lockBtn), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(lockBtn, FALSE);
        gtk_style_context_add_class(gtk_widget_get_style_context(lockBtn), "layer-lock-btn");
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(lockBtn), layerPtr->isLocked());
        auto onLockToggled = +[](GtkToggleButton* tb, gpointer d) {
            auto* self = static_cast<SidebarPreviewLayerEntry*>(d);
            if (!self || self->layerId == 0 || !self->page || self->layerId > self->page->getLayerCount()) {
                return;
            }
            Layer* l = self->page->getLayers().at(self->layerId - 1);
            if (!l) return;
            const bool oldLocked = l->isLocked();
            const bool on = gtk_toggle_button_get_active(tb) != FALSE;
            l->setLocked(on);
            gtk_button_set_label(GTK_BUTTON(tb), on ? "已锁" : "锁定");
            if (oldLocked != on) {
                if (Control* ctrl = getControlFromEntryWidget(self->box.get())) {
                    if (on && self->page->getSelectedLayerId() == self->layerId) {
                        ctrl->clearSelectionEndText();
                    }
                    if (auto* undo = ctrl->getUndoRedoHandler()) {
                        undo->addUndoAction(std::make_unique<LayerLockedUndoAction>(self->page, l, oldLocked, on));
                    }
                }
            }
        };
        g_signal_connect(lockBtn, "toggled", G_CALLBACK(onLockToggled), this);

        GtkWidget* opScale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 5.0, 100.0, 5.0);
        gtk_scale_set_draw_value(GTK_SCALE(opScale), FALSE);
        gtk_widget_set_valign(opScale, GTK_ALIGN_CENTER);
        gtk_style_context_add_class(gtk_widget_get_style_context(opScale), "studio-slider");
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
            if (!self || self->layerId == 0 || !self->page || self->layerId > self->page->getLayerCount()) {
                return FALSE;
            }
            Layer* l = self->page->getLayers().at(self->layerId - 1);
            if (!l) return FALSE;
            self->opacityDragging = true;
            if (!self->hasPendingOpacityUndo) {
                self->pendingOldOpacity = l->getOpacity();
                self->pendingNewOpacity = self->pendingOldOpacity;
                self->hasPendingOpacityUndo = true;
            }
            if (self->opacityCommitTimerId != 0) {
                g_source_remove(self->opacityCommitTimerId);
                self->opacityCommitTimerId = 0;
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
                self->commitPendingOpacityUndo();
            }
            return FALSE;
        };
        auto onOpChanged = +[](GtkRange* r, gpointer d) {
            auto* self = static_cast<SidebarPreviewLayerEntry*>(d);
            if (!self || self->layerId == 0 || !self->page || self->layerId > self->page->getLayerCount()) {
                return;
            }
            Layer* l = self->page->getLayers().at(self->layerId - 1);
            if (!l) return;
            const double oldOp = l->getOpacity();
            const double newOp = gtk_range_get_value(r) / 100.0;
            if (!self->hasPendingOpacityUndo) {
                self->pendingOldOpacity = oldOp;
                self->hasPendingOpacityUndo = true;
            }
            self->pendingNewOpacity = newOp;
            l->setOpacity(newOp);
            formatOpacityPct(self->opacityPctLabel, l->getOpacity());
            self->scheduleOpacityRedraw();

            if (!self->opacityDragging) {
                if (self->opacityCommitTimerId != 0) {
                    g_source_remove(self->opacityCommitTimerId);
                }
                auto commitCb = +[](gpointer ud) -> gboolean {
                    auto* e = static_cast<SidebarPreviewLayerEntry*>(ud);
                    e->opacityCommitTimerId = 0;
                    e->commitPendingOpacityUndo();
                    return G_SOURCE_REMOVE;
                };
                self->opacityCommitTimerId = g_timeout_add(250, commitCb, self);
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
                self->commitPendingOpacityUndo();
            }
            return FALSE;
        };
        g_signal_connect(opScale, "button-press-event", G_CALLBACK(onOpPress), this);
        g_signal_connect(opScale, "button-release-event", G_CALLBACK(onOpRelease), this);
        g_signal_connect(opScale, "grab-broken-event", G_CALLBACK(onGrabBroken), this);
        g_signal_connect(opScale, "value-changed", G_CALLBACK(onOpChanged), this);

        gtk_box_pack_start(GTK_BOX(ctrlRow), lockBtn, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(ctrlRow), opScale, TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(ctrlRow), this->opacityPctLabel, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(this->controlsContainer), ctrlRow, FALSE, FALSE, 0);

        GtkWidget* blendRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_widget_set_margin_start(blendRow, Shadow::getShadowTopLeftSize());
        gtk_widget_set_margin_end(blendRow, Shadow::getShadowTopLeftSize());
        gtk_widget_set_margin_bottom(blendRow, 6);
        GtkWidget* blendLbl = gtk_label_new("混合");
        gtk_style_context_add_class(gtk_widget_get_style_context(blendLbl), "hl-opacity-sub");

        GtkWidget* segBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
        gtk_box_set_homogeneous(GTK_BOX(segBox), TRUE);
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
                if (!l || !sb) return;
                const int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "blend-mode-idx"));
                if (idx < 0 || idx > 2) return;
                const auto oldMode = l->getBlendMode();
                const auto newMode = static_cast<Layer::BlendMode>(idx);
                if (oldMode == newMode) return;
                l->setBlendMode(newMode);
                self->syncBlendButtons(newMode);
                sb->layerOpacityChanged();
                if (Control* ctrl = getControlFromEntryWidget(self->box.get())) {
                    if (auto* undo = ctrl->getUndoRedoHandler()) {
                        undo->addUndoAction(
                                std::make_unique<LayerBlendModeUndoAction>(self->page, l, oldMode, newMode));
                    }
                }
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
        gtk_box_append(GTK_BOX(box.get()), this->controlsRevealer);
    }

    gtk_widget_show_all(box.get());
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

void SidebarPreviewLayerEntry::stopRevealTick() {
    if (this->revealTickId != 0) {
        if (this->box && GTK_IS_WIDGET(this->box.get()) && !gtk_widget_in_destruction(this->box.get())) {
            gtk_widget_remove_tick_callback(this->box.get(), this->revealTickId);
        }
        this->revealTickId = 0;
    }
}

void SidebarPreviewLayerEntry::commitPendingOpacityUndo() {
    if (this->opacityCommitTimerId != 0) {
        g_source_remove(this->opacityCommitTimerId);
        this->opacityCommitTimerId = 0;
    }
    if (!this->hasPendingOpacityUndo) {
        return;
    }
    this->hasPendingOpacityUndo = false;
    if (this->layerId == 0 || !this->page || this->layerId > this->page->getLayerCount()) {
        return;
    }
    if (std::abs(this->pendingNewOpacity - this->pendingOldOpacity) < 1e-4) {
        return;
    }
    Layer* l = this->page->getLayers().at(this->layerId - 1);
    if (!l || l != this->layerRawPtr) {
        return;
    }
    if (Control* ctrl = getControlFromEntryWidget(this->box.get())) {
        if (auto* undo = ctrl->getUndoRedoHandler()) {
            undo->addUndoAction(std::make_unique<LayerOpacityUndoAction>(this->page, l, this->pendingOldOpacity,
                                                                         this->pendingNewOpacity));
        }
    }
}

SidebarPreviewLayerEntry::~SidebarPreviewLayerEntry() {
    stopRevealTick();
    if (this->opacityRedrawIdleId != 0) {
        g_source_remove(this->opacityRedrawIdleId);
        this->opacityRedrawIdleId = 0;
    }
    // Only cancel pending timer on destroy; never push undo actions during rebuildLayerMenu() (which undo/redo invokes).
    if (this->opacityCommitTimerId != 0) {
        g_source_remove(this->opacityCommitTimerId);
        this->opacityCommitTimerId = 0;
    }
    this->hasPendingOpacityUndo = false;
    GtkWidget* w = this->getWidget();
    GtkWidget* parent = w ? gtk_widget_get_parent(w) : nullptr;
    if (parent && GTK_IS_FIXED(parent)) {
        gtk_fixed_remove(GTK_FIXED(parent), w);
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
    return std::max(imageHeight + toolbarHeight, std::max(minH, natH) + 6);
}

auto SidebarPreviewLayerEntry::getLayer() const -> Layer::Index { return layerId; }

auto SidebarPreviewLayerEntry::getWidget() const -> GtkWidget* { return this->box.get(); }

/**
 * Set the value of the visible checkbox
 */
void SidebarPreviewLayerEntry::setVisibleCheckbox(bool enabled) {
    g_signal_handler_block(cbVisible, callbackId);
    gtk_check_button_set_active(GTK_CHECK_BUTTON(cbVisible), enabled);
    g_signal_handler_unblock(cbVisible, callbackId);
}

void SidebarPreviewLayerEntry::setSelected(bool selected) {
    SidebarPreviewBaseEntry::setSelected(selected);
    if (!this->controlsRevealer) {
        return;
    }
    gboolean animEnabled = TRUE;
    if (GtkSettings* gs = gtk_settings_get_default()) {
        g_object_get(gs, "gtk-enable-animations", &animEnabled, nullptr);
    }
    gtk_revealer_set_transition_duration(GTK_REVEALER(this->controlsRevealer), animEnabled ? 160 : 0);
    gtk_revealer_set_reveal_child(GTK_REVEALER(this->controlsRevealer), selected ? TRUE : FALSE);
    this->revealTarget = selected;

    if (!animEnabled || !this->box || !gtk_widget_get_realized(this->box.get())) {
        stopRevealTick();
        if (this->sidebar) {
            this->sidebar->layout();
        }
        return;
    }
    this->revealStartUs = g_get_monotonic_time();
    if (this->revealTickId == 0) {
        this->revealTickId = gtk_widget_add_tick_callback(
                this->box.get(),
                +[](GtkWidget*, GdkFrameClock*, gpointer ud) -> gboolean {
                    auto* self = static_cast<SidebarPreviewLayerEntry*>(ud);
                    if (self->sidebar) {
                        self->sidebar->layout();
                    }
                    const gboolean curRevealed =
                            self->controlsRevealer
                                    ? gtk_revealer_get_child_revealed(GTK_REVEALER(self->controlsRevealer))
                                    : (self->revealTarget ? TRUE : FALSE);
                    const gint64 elapsedUs = g_get_monotonic_time() - self->revealStartUs;
                    if ((elapsedUs >= 175000 && curRevealed == (self->revealTarget ? TRUE : FALSE)) ||
                        elapsedUs >= 260000) {
                        if (self->sidebar) {
                            self->sidebar->layout();
                        }
                        self->revealTickId = 0;
                        return G_SOURCE_REMOVE;
                    }
                    return G_SOURCE_CONTINUE;
                },
                this, nullptr);
    }
}
