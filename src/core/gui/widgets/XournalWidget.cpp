#include "XournalWidget.h"

#include <algorithm>  // for max
#include <cmath>      // for NAN
#include <optional>   // for optional
#include <vector>     // for vector

#include <cairo.h>    // for cairo_restore, cairo_save
#include <gdk/gdk.h>  // for GdkRectangle, GdkWindowAttr

#include "control/Control.h"                // for Control
#include "control/settings/Settings.h"      // for Settings
#include "control/tools/EditSelection.h"    // for EditSelection
#include "gui/Layout.h"                     // for Layout
#include "gui/LegacyRedrawable.h"           // for Redrawable
#include "gui/MainWindow.h"                 // for MainWindow
#include "gui/PageView.h"                   // for XojPageView
#include "gui/ScrollProfiler.h"
#include "gui/Shadow.h"                     // for Shadow
#include "gui/XournalView.h"                // for XournalView
#include "gui/inputdevices/InputContext.h"  // for InputContext
#include "gui/scroll/ScrollHandling.h"      // for ScrollHandling
#include "model/Element.h"
#include "model/Layer.h"
#include "model/PageType.h"
#include "model/XojPage.h"
#include "util/Color.h"                     // for cairo_set_source_rgbi
#include "util/Rectangle.h"                 // for Rectangle

#include "config-debug.h"  // for DEBUG_DRAW_WIDGET

/*
 * Declares:
 *      static void gtk_xournal_class_init(GtkXournalClass*);
 *      static void gtk_xournal_init(GtkXournal*);
 * Defines
 *      gtk_xournal_parent_class (pointer to GtkWidgetClass instance)
 *      GType gtk_xournal_get_type();
 */
G_DEFINE_TYPE_WITH_CODE(GtkXournal, gtk_xournal, GTK_TYPE_WIDGET, G_IMPLEMENT_INTERFACE(GTK_TYPE_SCROLLABLE, NULL))

static void gtk_xournal_get_preferred_width(GtkWidget* widget, gint* minimal_width, gint* natural_width);
static void gtk_xournal_get_preferred_height(GtkWidget* widget, gint* minimal_height, gint* natural_height);
static void gtk_xournal_size_allocate(GtkWidget* widget, GtkAllocation* allocation);
static void gtk_xournal_realize(GtkWidget* widget);
static auto gtk_xournal_draw(GtkWidget* widget, cairo_t* cr) -> gboolean;
static void gtk_xournal_dispose(GObject* object);

static void gtk_xournal_set_property(GObject* object, guint prop_id, const GValue* value, GParamSpec* pspec);
static void gtk_xournal_get_property(GObject* object, guint prop_id, GValue* value, GParamSpec* pspec);

auto gtk_xournal_new(XournalView* view, InputContext* inputContext, GtkAdjustment* vadj, GtkAdjustment* hadj)
        -> GtkWidget* {
    GtkXournal* xoj = GTK_XOURNAL(g_object_new(gtk_xournal_get_type(), nullptr));
    xoj->view = view;
    xoj->scrollHandling = inputContext->getScrollHandling();
    xoj->layout = new Layout(view, inputContext->getScrollHandling());
    xoj->selection = nullptr;
    xoj->input = inputContext;

    // Scrollable interface
    xoj->vadjustment = GTK_ADJUSTMENT(g_object_ref(vadj));
    xoj->hadjustment = GTK_ADJUSTMENT(g_object_ref(hadj));
    xoj->vscroll_policy = GTK_SCROLL_NATURAL;
    xoj->hscroll_policy = GTK_SCROLL_NATURAL;


    xoj->input->connect(GTK_WIDGET(xoj));

    return GTK_WIDGET(xoj);
}

enum { PROP_0, PROP_HADJUSTMENT, PROP_VADJUSTMENT, PROP_HSCROLL_POLICY, PROP_VSCROLL_POLICY };

static void gtk_xournal_class_init(GtkXournalClass* cptr) {
    auto* widget_class = reinterpret_cast<GtkWidgetClass*>(cptr);

    widget_class->realize = gtk_xournal_realize;
    widget_class->get_preferred_width = gtk_xournal_get_preferred_width;
    widget_class->get_preferred_height = gtk_xournal_get_preferred_height;
    widget_class->size_allocate = gtk_xournal_size_allocate;

    widget_class->draw = gtk_xournal_draw;

#ifdef DEBUG_DRAW_WIDGET
    widget_class->queue_draw_region = +[](GtkWidget* w, const cairo_region_t* reg) {
        cairo_rectangle_int_t r;
        cairo_region_get_extents(reg, &r);
        auto width = gtk_widget_get_allocated_width(w);
        auto height = gtk_widget_get_allocated_height(w);

        printf("   * queue_draw_region: %d x %d + (%d ; %d) out of %d x %d\n", r.width, r.height, r.x, r.y, width,
               height);
        GTK_WIDGET_CLASS(gtk_xournal_parent_class)->queue_draw_region(w, reg);
    };
#endif

    G_OBJECT_CLASS(cptr)->dispose = gtk_xournal_dispose;

    // Scrollable interface
    G_OBJECT_CLASS(cptr)->set_property = gtk_xournal_set_property;
    G_OBJECT_CLASS(cptr)->get_property = gtk_xournal_get_property;
    g_object_class_override_property(G_OBJECT_CLASS(cptr), PROP_HADJUSTMENT, "hadjustment");
    g_object_class_override_property(G_OBJECT_CLASS(cptr), PROP_VADJUSTMENT, "vadjustment");
    g_object_class_override_property(G_OBJECT_CLASS(cptr), PROP_HSCROLL_POLICY, "hscroll-policy");
    g_object_class_override_property(G_OBJECT_CLASS(cptr), PROP_VSCROLL_POLICY, "vscroll-policy");
}

auto gtk_xournal_get_visible_area(GtkWidget* widget, const XojPageView* p) -> xoj::util::Rectangle<double>* {
    if (!p || !p->isVisible()) {
        return nullptr;
    }

    g_return_val_if_fail(widget != nullptr, nullptr);
    g_return_val_if_fail(GTK_IS_XOURNAL(widget), nullptr);

    GtkXournal* xournal = GTK_XOURNAL(widget);

    GtkAdjustment* vadj = xournal->scrollHandling->getVertical();
    GtkAdjustment* hadj = xournal->scrollHandling->getHorizontal();

    GdkRectangle r2;
    r2.x = static_cast<int>(gtk_adjustment_get_value(hadj));
    r2.y = static_cast<int>(gtk_adjustment_get_value(vadj));
    r2.width = static_cast<int>(gtk_adjustment_get_page_size(hadj));
    r2.height = static_cast<int>(gtk_adjustment_get_page_size(vadj));

    GdkRectangle r1;
    auto pos = p->getPixelPosition();
    r1.x = pos.x;
    r1.y = pos.y;
    r1.width = p->getDisplayWidth();
    r1.height = p->getDisplayHeight();

    GdkRectangle r3 = {0, 0, 0, 0};
    gdk_rectangle_intersect(&r1, &r2, &r3);

    if (r3.width == 0 && r3.height == 0) {
        return nullptr;
    }

    r3.x -= r1.x;
    r3.y -= r1.y;

    double zoom = xournal->view->getZoom();

    if (r3.x < 0 || r3.y < 0) {
        g_warning("XournalWidget:gtk_xournal_get_visible_area: intersection rectangle coordinates are negative which "
                  "should never happen");
    }

    return new xoj::util::Rectangle<double>(std::max(r3.x, 0) / zoom, std::max(r3.y, 0) / zoom, r3.width / zoom,
                                            r3.height / zoom);
}

auto gtk_xournal_get_layout(GtkWidget* widget) -> Layout* {
    g_return_val_if_fail(widget != nullptr, nullptr);
    g_return_val_if_fail(GTK_IS_XOURNAL(widget), nullptr);

    GtkXournal* xournal = GTK_XOURNAL(widget);
    return xournal->layout;
}

static void gtk_xournal_init(GtkXournal* xournal) {
    GtkWidget* widget = GTK_WIDGET(xournal);

    gtk_widget_set_can_focus(widget, true);
}

static void gtk_xournal_get_preferred_width(GtkWidget* widget, gint* minimal_width, gint* natural_width) {
    g_return_if_fail(GTK_IS_XOURNAL(widget));
    GtkXournal* xournal = GTK_XOURNAL(widget);
    g_return_if_fail(xournal->layout);
    *minimal_width = *natural_width = xournal->layout->getMinimalPixelWidth();
}

static void gtk_xournal_get_preferred_height(GtkWidget* widget, gint* minimal_height, gint* natural_height) {
    g_return_if_fail(GTK_IS_XOURNAL(widget));
    GtkXournal* xournal = GTK_XOURNAL(widget);
    g_return_if_fail(xournal->layout);
    *minimal_height = *natural_height = xournal->layout->getMinimalPixelHeight();
}

/**
 * This method is called while scrolling or after the XournalWidget size has changed
 */
static void gtk_xournal_size_allocate(GtkWidget* widget, GtkAllocation* allocation) {
    g_return_if_fail(widget != nullptr);
    g_return_if_fail(GTK_IS_XOURNAL(widget));
    g_return_if_fail(allocation != nullptr);

    gtk_widget_set_allocation(widget, allocation);

    if (gtk_widget_get_realized(widget)) {
        gdk_window_move_resize(gtk_widget_get_window(widget), allocation->x, allocation->y, allocation->width,
                               allocation->height);
    }

    GtkXournal* xournal = GTK_XOURNAL(widget);

    gtk_adjustment_set_page_size(xournal->hadjustment, allocation->width);
    gtk_adjustment_set_page_size(xournal->vadjustment, allocation->height);

    gtk_xournal_get_layout(widget)->recomputeCenteringPadding(allocation->width, allocation->height);
}

static void gtk_xournal_realize(GtkWidget* widget) {
    GdkWindowAttr attributes;

    g_return_if_fail(widget != nullptr);
    g_return_if_fail(GTK_IS_XOURNAL(widget));

    gtk_widget_set_realized(widget, true);

    gtk_widget_set_hexpand(widget, true);
    gtk_widget_set_vexpand(widget, true);

    GtkAllocation allocation;
    gtk_widget_get_allocation(widget, &allocation);
    attributes.window_type = GDK_WINDOW_CHILD;
    attributes.x = allocation.x;
    attributes.y = allocation.y;
    attributes.width = allocation.width;
    attributes.height = allocation.height;

    attributes.wclass = GDK_INPUT_OUTPUT;
    attributes.event_mask = gtk_widget_get_events(widget) | GDK_EXPOSURE_MASK;

    gint attributes_mask = GDK_WA_X | GDK_WA_Y;

    GdkWindow* win = gdk_window_new(gtk_widget_get_parent_window(widget), &attributes, attributes_mask);
    gtk_widget_set_window(widget, win);
    gtk_widget_register_window(widget, win);
}

static void gtk_xournal_draw_shadow(GtkXournal* xournal, cairo_t* cr, int left, int top, int width, int height,
                                    bool /*selected*/, bool opaquePaper) {
    Settings* settings = xournal->view->getControl()->getSettings();
    const bool showShadow = settings->isShowPageShadow();
    GtkWidget* toplevel = gtk_widget_get_toplevel(GTK_WIDGET(xournal));
    const bool dark =
            toplevel && gtk_style_context_has_class(gtk_widget_get_style_context(toplevel), "darkMode");

    if (showShadow) {
        // Soft multi-layer ambient shadow matching prototype (0 12px 28px rgba(24, 38, 63, 0.08))
        const struct ShadowLayer {
            double spread;
            double offsetY;
            double alpha;
        } layers[] = {
                {10.0, 6.0, 0.018},
                {6.0, 4.0, 0.025},
                {3.0, 2.0, 0.032},
                {1.0, 1.0, 0.040},
        };
        cairo_save(cr);
        cairo_matrix_t m;
        cairo_get_matrix(cr, &m);
        const bool canUseEdgeStrips =
                opaquePaper && width > 12 && height > 12 && m.xx >= 1.0 && m.yy >= 1.0 && m.xy == 0.0 && m.yx == 0.0;
        for (const auto& l: layers) {
            const double alpha = dark ? l.alpha * 2.8 : l.alpha;
            cairo_set_source_rgba(cr, 0.094, 0.149, 0.247, alpha);
            if (canUseEdgeStrips) {
                // Four non-overlapping edge strips whose inner seam stays under the opaque page.
                // Outer edges keep exact subpixel geometry; hidden seams snap inward to the device grid.
                double a = left + 3.0;
                double b = top + 3.0;
                double c = left + width - 3.0;
                double d = top + height - 3.0;
                cairo_user_to_device(cr, &a, &b);
                cairo_user_to_device(cr, &c, &d);
                a = std::ceil(a);
                b = std::ceil(b);
                c = std::floor(c);
                d = std::floor(d);
                cairo_device_to_user(cr, &a, &b);
                cairo_device_to_user(cr, &c, &d);
                if (a < c && b < d) {
                    auto strip = [&](double x0, double y0, double x1, double y1) {
                        cairo_rectangle(cr, x0, y0, x1 - x0, y1 - y0);
                        cairo_fill(cr);
                    };
                    const double x0 = left - l.spread;
                    const double y0 = top + l.offsetY - l.spread * 0.6;
                    const double x1 = x0 + width + l.spread * 2.0;
                    const double y1 = y0 + height + l.spread * 1.6;
                    strip(x0, y0, x1, b);
                    strip(x0, d, x1, y1);
                    strip(x0, b, a, d);
                    strip(c, b, x1, d);
                    continue;
                }
            }
            cairo_rectangle(cr, left - l.spread, top + l.offsetY - l.spread * 0.6, width + l.spread * 2.0,
                            height + l.spread * 1.6);
            cairo_fill(cr);
        }
        cairo_restore(cr);
    }

    // Subtle neutral 1px paper edge on every canvas page (blue selection ring stays in sidebar only)
    cairo_save(cr);
    if (dark) {
        cairo_set_source_rgb(cr, 0.180, 0.212, 0.267);  // #2E3644
    } else {
        cairo_set_source_rgb(cr, 0.855, 0.878, 0.906);  // #DAE0E7
    }
    cairo_set_line_width(cr, 1.0);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_SQUARE);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_MITER);
    cairo_rectangle(cr, left - 0.5, top - 0.5, width + 1.0, height + 1.0);
    cairo_stroke(cr);
    cairo_restore(cr);
}

void gtk_xournal_repaint_area(GtkWidget* widget, int x1, int y1, int x2, int y2) {
    g_return_if_fail(widget != nullptr);
    g_return_if_fail(GTK_IS_XOURNAL(widget));

    Range rg(x1, y1, x2, y2);
    if (!rg.isValid()) {
        return;
    }

    Range visible(xoj::util::Rectangle<double>(gtk_adjustment_get_value(GTK_XOURNAL(widget)->hadjustment),
                                               gtk_adjustment_get_value(GTK_XOURNAL(widget)->vadjustment),
                                               gtk_adjustment_get_page_size(GTK_XOURNAL(widget)->hadjustment),
                                               gtk_adjustment_get_page_size(GTK_XOURNAL(widget)->vadjustment)));

    rg = visible.intersect(rg);
    if (rg.empty()) {
        return;
    }

    rg.translate(-visible.minX, -visible.minY);
    int minX = floor_cast<int>(rg.minX);
    int minY = floor_cast<int>(rg.minY);
    int width = ceil_cast<int>(rg.maxX) - minX;
    int height = ceil_cast<int>(rg.maxY) - minY;

    gtk_widget_queue_draw_area(widget, minX, minY, width, height);
}

static auto gtk_xournal_draw(GtkWidget* widget, cairo_t* cr) -> gboolean {
    g_return_val_if_fail(widget != nullptr, false);
    g_return_val_if_fail(GTK_IS_XOURNAL(widget), false);


#ifdef DEBUG_DRAW_WIDGET
    {
        double x1 = NAN, x2 = NAN, y1 = NAN, y2 = NAN;
        cairo_clip_extents(cr, &x1, &y1, &x2, &y2);
        printf("$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$\n\n"
               "      DRAW  %d x %d + (%d ; %d)\n\n"
               "$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$$&&&&&&&&&&&&&&&&&&&&&&\n",
               round_cast<int>(x2 - x1), round_cast<int>(y2 - y1), round_cast<int>(x1), round_cast<int>(y1));
    }
#endif

    GtkXournal* xournal = GTK_XOURNAL(widget);
    const gint64 drawStartUs = g_get_monotonic_time();
    const double curV = gtk_adjustment_get_value(xournal->vadjustment);
    ScrollProfiler::instance().record(ScrollProfileEvent::DrawBegin, curV, 0.0, 0);

    cairo_translate(cr, -gtk_adjustment_get_value(xournal->hadjustment), -curV);

    Range clip;
    cairo_clip_extents(cr, &clip.minX, &clip.minY, &clip.maxX, &clip.maxY);

    // Draw background (adapt any light canvas cleanly to dark slate #161B23 matching v7 palette)
    Settings* settings = xournal->view->getControl()->getSettings();
    Color bg = settings->getBackgroundColor();
    auto* win = xournal->view->getControl()->getWindow();
    if (win && win->isDarkTheme() && bg.getRelativeLuminance() > 0.72) {
        bg = Color(0xFF161B23U);
    }
    Util::cairo_set_source_rgbi(cr, bg);
    cairo_paint(cr);

    // Add a padding for the shadow of the pages
    clip.addPadding(10);

    const auto& views = xournal->view->getViewPages();
    // Store the pages to release the layout mutex ASAP
    std::vector<std::pair<size_t, xoj::util::Point<int>>> pages;
    xournal->layout->forEachEntriesIntersectingRange(
            clip, [&](size_t index, const Range&, xoj::util::Point<int> pos) { pages.emplace_back(index, pos); });

    for (auto [index, pos]: pages) {
        const auto& pv = views[index];
        int pw = pv->getDisplayWidth();
        int ph = pv->getDisplayHeight();
        const auto& pageModel = pv->getPage();
        const bool opaquePaper = pv->hasBuffer() && pageModel &&
                                 (pageModel->getBackgroundType().isPdfPage() ||
                                  pageModel->getBackgroundColor().alpha == 0xFFU);

        gtk_xournal_draw_shadow(xournal, cr, pos.x, pos.y, pw, ph, pv->isSelected(), opaquePaper);

        cairo_save(cr);
        cairo_translate(cr, pos.x, pos.y);

        pv->paintPage(cr, nullptr);
        cairo_restore(cr);
    }

    if (xournal->selection) {
        cairo_save(cr);
        double zoom = xournal->view->getZoom();

        auto pos = xournal->selection->getView()->getPixelPosition();
        cairo_translate(cr, pos.x, pos.y);

        xournal->selection->paint(cr, zoom);
        cairo_restore(cr);
    }

    // Clip page recoloring strictly to non-image page regions excluding inserted images so photos never invert
    std::optional<Recolor> recolor = settings->getRecolorParameters().recolorizeMainView ?
                                             std::make_optional(settings->getRecolorParameters().recolor) :
                                             std::nullopt;
    if (recolor) {
        struct RecolorRect {
            double x1, y1, x2, y2;
        };
        auto subtractRect = [](const std::vector<RecolorRect>& input, const RecolorRect& hole) {
            std::vector<RecolorRect> out;
            out.reserve(input.size() + 3);
            for (const auto& r: input) {
                if (hole.x2 <= r.x1 || hole.x1 >= r.x2 || hole.y2 <= r.y1 || hole.y1 >= r.y2) {
                    out.push_back(r);
                    continue;
                }
                if (hole.y1 > r.y1) {
                    out.push_back({r.x1, r.y1, r.x2, hole.y1});
                }
                if (hole.y2 < r.y2) {
                    out.push_back({r.x1, hole.y2, r.x2, r.y2});
                }
                const double midY1 = std::max(r.y1, hole.y1);
                const double midY2 = std::min(r.y2, hole.y2);
                if (hole.x1 > r.x1) {
                    out.push_back({r.x1, midY1, hole.x1, midY2});
                }
                if (hole.x2 < r.x2) {
                    out.push_back({hole.x2, midY1, r.x2, midY2});
                }
            }
            return out;
        };

        const double zoom = xournal->view->getZoom();
        std::vector<RecolorRect> clipRects;
        for (auto [index, pos]: pages) {
            const auto& pv = views[index];
            ConstPageRef page = pv->getPage();
            if (!page || page->getBackgroundType().format == PageTypeFormat::Image) {
                continue;
            }
            const double px = static_cast<double>(pos.x);
            const double py = static_cast<double>(pos.y);
            std::vector<RecolorRect> pageRects;
            pageRects.push_back({px, py, px + pv->getDisplayWidth(), py + pv->getDisplayHeight()});
            for (const Layer* layer: page->getLayersView()) {
                if (!layer->isVisible()) {
                    continue;
                }
                for (const auto& elem: layer->getElementsView()) {
                    if (elem->getType() == ELEMENT_IMAGE) {
                        const auto bb = elem->getBoundingBox();
                        const double ix1 = px + bb.x * zoom;
                        const double iy1 = py + bb.y * zoom;
                        const double ix2 = ix1 + bb.width * zoom;
                        const double iy2 = iy1 + bb.height * zoom;
                        pageRects = subtractRect(pageRects, {ix1, iy1, ix2, iy2});
                        if (pageRects.empty()) {
                            break;
                        }
                    }
                }
                if (pageRects.empty()) {
                    break;
                }
            }
            clipRects.insert(clipRects.end(), pageRects.begin(), pageRects.end());
        }
        if (!clipRects.empty()) {
            cairo_save(cr);
            for (const auto& r: clipRects) {
                cairo_rectangle(cr, r.x1, r.y1, r.x2 - r.x1, r.y2 - r.y1);
            }
            cairo_clip(cr);
            recolor->recolorCurrentCairoRegion(cr);
            cairo_restore(cr);
        }
    }

    const gint64 drawEndUs = g_get_monotonic_time();
    const gint64 drawCostUs = drawEndUs - drawStartUs;
    if (xournal->layout) {
        xournal->layout->notifyDrawCompleted(drawStartUs, drawEndUs, drawCostUs);
    }
    ScrollProfiler::instance().record(ScrollProfileEvent::DrawEnd, curV, static_cast<double>(drawCostUs),
                                      static_cast<int>(pages.size()));

    return true;
}

static void gtk_xournal_dispose(GObject* object) {
    g_return_if_fail(object != nullptr);
    g_return_if_fail(GTK_IS_XOURNAL(object));
    GtkXournal* xournal = GTK_XOURNAL(object);

    if (xournal->vadjustment) {
        g_object_unref(xournal->vadjustment);
        xournal->vadjustment = nullptr;
    }
    if (xournal->hadjustment) {
        g_object_unref(xournal->hadjustment);
        xournal->hadjustment = nullptr;
    }

    delete xournal->selection;
    xournal->selection = nullptr;

    if (xournal->layout) {
        xournal->layout->cancelSmoothScroll();
    }
    delete xournal->layout;
    xournal->layout = nullptr;

    delete xournal->input;
    xournal->input = nullptr;

    G_OBJECT_CLASS(gtk_xournal_parent_class)->dispose(object);
}

static void gtk_xournal_set_property(GObject* object, guint prop_id, const GValue* value, GParamSpec* pspec) {
    GtkXournal* xournal = GTK_XOURNAL(object);

    switch (prop_id) {
        case PROP_HADJUSTMENT:
            xournal->hadjustment = GTK_ADJUSTMENT(g_value_get_object(value));
            break;
        case PROP_VADJUSTMENT:
            xournal->vadjustment = GTK_ADJUSTMENT(g_value_get_object(value));
            break;
        case PROP_HSCROLL_POLICY:
            if (xournal->hscroll_policy != g_value_get_enum(value)) {
                xournal->hscroll_policy = static_cast<GtkScrollablePolicy>(g_value_get_enum(value));
                gtk_widget_queue_resize(GTK_WIDGET(xournal));
                g_object_notify_by_pspec(object, pspec);
            }
            break;
        case PROP_VSCROLL_POLICY:
            if (xournal->vscroll_policy != g_value_get_enum(value)) {
                xournal->vscroll_policy = static_cast<GtkScrollablePolicy>(g_value_get_enum(value));
                gtk_widget_queue_resize(GTK_WIDGET(xournal));
                g_object_notify_by_pspec(object, pspec);
            }
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}
static void gtk_xournal_get_property(GObject* object, guint prop_id, GValue* value, GParamSpec* pspec) {
    GtkXournal* xournal = GTK_XOURNAL(object);

    switch (prop_id) {
        case PROP_HADJUSTMENT:
            g_value_set_object(value, xournal->hadjustment);
            break;
        case PROP_VADJUSTMENT:
            g_value_set_object(value, xournal->vadjustment);
            break;
        case PROP_HSCROLL_POLICY:
            g_value_set_enum(value, xournal->hscroll_policy);
            break;
        case PROP_VSCROLL_POLICY:
            g_value_set_enum(value, xournal->vscroll_policy);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}
