#include "CreatePreviewImage.h"

#include <cmath>

#include "model/PageType.h"  // for PageType
#include "util/Color.h"      // for Color
#include "util/raii/CairoWrappers.h"
#include "util/raii/GObjectSPtr.h"
#include "view/background/BackgroundView.h"  // for BackgroundView

namespace {
void addRoundedPreviewPath(cairo_t* cr, double x, double y, double w, double h, double r) {
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI * 0.5, 0.0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0.0, M_PI * 0.5);
    cairo_arc(cr, x + r, y + h - r, r, M_PI * 0.5, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, M_PI * 1.5);
    cairo_close_path(cr);
}
}  // namespace

namespace xoj::helper {
auto createPreviewImage(const PageType& pt) -> GtkWidget* {
    const double zoom = 0.5;

    xoj::util::CairoSurfaceSPtr surface(cairo_image_surface_create(CAIRO_FORMAT_ARGB32, PREVIEW_WIDTH, PREVIEW_HEIGHT),
                                        xoj::util::adopt);
    xoj::util::CairoSPtr crSPtr(cairo_create(surface.get()), xoj::util::adopt);
    auto cr = crSPtr.get();

    // Rounded card mask + crisp hairline border matching Modern Studio paper cards
    cairo_save(cr);
    addRoundedPreviewPath(cr, 1.0, 1.0, PREVIEW_WIDTH - 2.0, PREVIEW_HEIGHT - 2.0, 7.0);
    cairo_clip(cr);

    cairo_scale(cr, zoom, zoom);
    auto bgView = xoj::view::BackgroundView::createRuled(PREVIEW_WIDTH / zoom, PREVIEW_HEIGHT / zoom, Colors::white, pt,
                                                         1. / zoom);
    bgView->draw(cr);
    cairo_restore(cr);

    cairo_identity_matrix(cr);
    cairo_set_line_width(cr, 1.4);
    cairo_set_source_rgb(cr, 0.796, 0.835, 0.882);  // #CBD5E1
    addRoundedPreviewPath(cr, 1.0, 1.0, PREVIEW_WIDTH - 2.0, PREVIEW_HEIGHT - 2.0, 7.0);
    cairo_stroke(cr);

    xoj::util::GObjectSPtr<GdkPixbuf> pixbuf(
            gdk_pixbuf_get_from_surface(surface.get(), 0, 0, PREVIEW_WIDTH, PREVIEW_HEIGHT), xoj::util::adopt);
    return gtk_image_new_from_pixbuf(pixbuf.get());
}
};  // namespace xoj::helper
