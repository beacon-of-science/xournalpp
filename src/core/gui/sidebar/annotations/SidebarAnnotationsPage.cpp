#include "SidebarAnnotationsPage.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <sstream>
#include <vector>

#include "control/Control.h"
#include "control/NavigationHistory.h"
#include "control/ScrollHandler.h"
#include "control/settings/Settings.h"
#include "gui/DpiScale.h"
#include "gui/MainWindow.h"
#include "gui/PageView.h"
#include "gui/XournalView.h"
#include "gui/sidebar/Sidebar.h"
#include "model/Document.h"
#include "model/Layer.h"
#include "model/PageRef.h"
#include "model/Stroke.h"
#include "model/XojPage.h"
#include "undo/StickyNoteUndoAction.h"
#include "undo/TextMarkupUndoAction.h"
#include "undo/UndoRedoHandler.h"

namespace {
std::string pathToUtf8(const std::filesystem::path& p) {
    const auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

std::string lowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

uint32_t rgbOf(Color c) { return static_cast<uint32_t>(c) & 0x00FFFFFFU; }

std::string colorHex(uint32_t rgb) {
    char buf[16]{};
    std::snprintf(buf, sizeof(buf), "#%06X", rgb & 0x00FFFFFFU);
    return buf;
}

const char* markupKindLabel(PdfMarkupKind k) {
    switch (k) {
        case PdfMarkupKind::Highlight:
            return "高亮";
        case PdfMarkupKind::Underline:
            return "下划线";
        case PdfMarkupKind::StrikeOut:
            return "删除线";
    }
    return "标记";
}

std::string formatLocalNow() {
    std::time_t now = std::time(nullptr);
    auto* tm = std::localtime(&now);
    char buf[32]{};
    if (tm && std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", tm)) {
        return buf;
    }
    return "";
}

std::string extractTimeHHMM(const std::string& modDate) {
    // Supports "YYYY-MM-DD HH:MM" or PDF "D:YYYYMMDDHHMMSS..."
    if (modDate.size() >= 16 && modDate[10] == ' ' && modDate[13] == ':') {
        return modDate.substr(11, 5);
    }
    if (modDate.size() >= 14 && modDate[0] == 'D' && modDate[1] == ':') {
        return modDate.substr(10, 2) + ":" + modDate.substr(12, 2);
    }
    return "";
}

void drawRoundedRect(cairo_t* cr, double x, double y, double w, double h, double r) {
    r = std::min({r, w * 0.5, h * 0.5});
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI * 0.5, 0.0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0.0, M_PI * 0.5);
    cairo_arc(cr, x + r, y + h - r, r, M_PI * 0.5, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, M_PI * 1.5);
    cairo_close_path(cr);
}

enum class BadgeKind { Highlight, Underline, StrikeOut, Note, TransNote, Ink };

GtkWidget* makeTypeBadge(BadgeKind kind, uint32_t rgb, int szPx) {
    GtkWidget* da = gtk_drawing_area_new();
    gtk_widget_set_size_request(da, szPx, szPx);
    gtk_widget_set_valign(da, GTK_ALIGN_CENTER);
    struct BadgeCtx {
        BadgeKind kind;
        uint32_t rgb;
    };
    g_signal_connect_data(
            da, "draw",
            G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer p) -> gboolean {
                auto* ctx = static_cast<BadgeCtx*>(p);
                const double ww = gtk_widget_get_allocated_width(w);
                const double hh = gtk_widget_get_allocated_height(w);
                const double r = ((ctx->rgb >> 16) & 0xFFU) / 255.0;
                const double g = ((ctx->rgb >> 8) & 0xFFU) / 255.0;
                const double b = (ctx->rgb & 0xFFU) / 255.0;
                const double lum = 0.2126 * r + 0.7152 * g + 0.0722 * b;
                GtkWidget* top = gtk_widget_get_toplevel(w);
                const bool dark =
                        top && gtk_style_context_has_class(gtk_widget_get_style_context(top), "darkMode");

                // Soft rounded-square backdrop adapted for both light and dark sidebars
                drawRoundedRect(cr, 0.5, 0.5, ww - 1.0, hh - 1.0, 6.5);
                if (dark) {
                    if (ctx->kind == BadgeKind::Highlight) {
                        cairo_set_source_rgba(cr, r, g, b, 0.24);
                    } else if (ctx->kind == BadgeKind::Note) {
                        cairo_set_source_rgba(cr, 0x4A / 255.0, 0xDE / 255.0, 0x80 / 255.0, 0.16);
                    } else if (ctx->kind == BadgeKind::Ink) {
                        cairo_set_source_rgba(cr, 0x7A / 255.0, 0xA7 / 255.0, 0xFF / 255.0, 0.18);
                    } else if (ctx->kind == BadgeKind::TransNote) {
                        cairo_set_source_rgba(cr, 0xB3 / 255.0, 0x92 / 255.0, 0xFF / 255.0, 0.18);
                    } else if (lum < 0.28) {
                        cairo_set_source_rgba(cr, 0xCB / 255.0, 0xD5 / 255.0, 0xE1 / 255.0, 0.16);
                    } else {
                        cairo_set_source_rgba(cr, r, g, b, 0.24);
                    }
                } else {
                    if (ctx->kind == BadgeKind::Highlight) {
                        cairo_set_source_rgba(cr, r, g, b, 0.22);
                    } else if (ctx->kind == BadgeKind::Note) {
                        cairo_set_source_rgba(cr, 0x2F / 255.0, 0x9E / 255.0, 0x62 / 255.0, 0.14);
                    } else if (ctx->kind == BadgeKind::Ink) {
                        cairo_set_source_rgba(cr, 0x29 / 255.0, 0x5F / 255.0, 0xCF / 255.0, 0.12);
                    } else if (ctx->kind == BadgeKind::TransNote) {
                        cairo_set_source_rgba(cr, 0x6D / 255.0, 0x4A / 255.0, 0xDF / 255.0, 0.13);
                    } else {
                        cairo_set_source_rgba(cr, r, g, b, 0.16);
                    }
                }
                cairo_fill(cr);

                const double sc = std::min(ww, hh) * 0.60 / 24.0;
                cairo_save(cr);
                cairo_translate(cr, (ww - 24.0 * sc) * 0.5, (hh - 24.0 * sc) * 0.5);
                cairo_scale(cr, sc, sc);

                if (dark) {
                    if (ctx->kind == BadgeKind::Note) {
                        cairo_set_source_rgb(cr, 0x4A / 255.0, 0xDE / 255.0, 0x80 / 255.0);
                    } else if (ctx->kind == BadgeKind::Ink) {
                        cairo_set_source_rgb(cr, 0x8A / 255.0, 0xB4 / 255.0, 0xFF / 255.0);
                    } else if (ctx->kind == BadgeKind::TransNote) {
                        cairo_set_source_rgb(cr, 0xC4 / 255.0, 0xB5 / 255.0, 0xFD / 255.0);
                    } else if (lum < 0.38) {
                        cairo_set_source_rgb(cr, 0xD1 / 255.0, 0xDC / 255.0, 0xEB / 255.0);
                    } else {
                        cairo_set_source_rgb(cr, std::min(1.0, r * 1.15 + 0.18), std::min(1.0, g * 1.15 + 0.18),
                                             std::min(1.0, b * 1.15 + 0.18));
                    }
                } else {
                    if (ctx->kind == BadgeKind::Note) {
                        cairo_set_source_rgb(cr, 0x25 / 255.0, 0x80 / 255.0, 0x4E / 255.0);
                    } else if (ctx->kind == BadgeKind::Ink) {
                        cairo_set_source_rgb(cr, 0x29 / 255.0, 0x5F / 255.0, 0xCF / 255.0);
                    } else if (ctx->kind == BadgeKind::TransNote) {
                        cairo_set_source_rgb(cr, 0x5E / 255.0, 0x3F / 255.0, 0xC4 / 255.0);
                    } else if (lum > 0.72) {
                        cairo_set_source_rgb(cr, r * 0.62, g * 0.52, b * 0.28);
                    } else {
                        cairo_set_source_rgb(cr, r * 0.85, g * 0.85, b * 0.85);
                    }
                }

                cairo_set_line_width(cr, 2.0);
                cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
                cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

                switch (ctx->kind) {
                    case BadgeKind::Highlight:
                        cairo_move_to(cr, 4, 14);
                        cairo_line_to(cr, 14, 4);
                        cairo_line_to(cr, 20, 10);
                        cairo_line_to(cr, 10, 20);
                        cairo_close_path(cr);
                        cairo_move_to(cr, 6, 16);
                        cairo_line_to(cr, 3, 19);
                        cairo_line_to(cr, 5, 21);
                        cairo_line_to(cr, 8, 18);
                        cairo_move_to(cr, 14, 21);
                        cairo_line_to(cr, 21, 21);
                        cairo_stroke(cr);
                        break;
                    case BadgeKind::Underline:
                        cairo_move_to(cr, 6, 3);
                        cairo_line_to(cr, 6, 10);
                        cairo_arc_negative(cr, 12, 10, 6, M_PI, 0.0);
                        cairo_line_to(cr, 18, 3);
                        cairo_move_to(cr, 4, 21);
                        cairo_line_to(cr, 20, 21);
                        cairo_stroke(cr);
                        break;
                    case BadgeKind::StrikeOut:
                        cairo_move_to(cr, 6, 6);
                        cairo_line_to(cr, 18, 6);
                        cairo_move_to(cr, 12, 6);
                        cairo_line_to(cr, 12, 19);
                        cairo_move_to(cr, 3, 13);
                        cairo_line_to(cr, 21, 13);
                        cairo_stroke(cr);
                        break;
                    case BadgeKind::Note:
                        cairo_move_to(cr, 5, 4);
                        cairo_line_to(cr, 19, 4);
                        cairo_curve_to(cr, 20.5, 4, 21, 4.8, 21, 6);
                        cairo_line_to(cr, 21, 15);
                        cairo_curve_to(cr, 21, 16.5, 20.2, 17, 19, 17);
                        cairo_line_to(cr, 11, 17);
                        cairo_line_to(cr, 6, 21);
                        cairo_line_to(cr, 6, 17);
                        cairo_line_to(cr, 5, 17);
                        cairo_curve_to(cr, 3.5, 17, 3, 16.2, 3, 15);
                        cairo_line_to(cr, 3, 6);
                        cairo_curve_to(cr, 3, 4.5, 3.8, 4, 5, 4);
                        cairo_move_to(cr, 7, 9);
                        cairo_line_to(cr, 17, 9);
                        cairo_move_to(cr, 7, 13);
                        cairo_line_to(cr, 13, 13);
                        cairo_stroke(cr);
                        break;
                    case BadgeKind::TransNote:
                        cairo_move_to(cr, 3, 6);
                        cairo_line_to(cr, 15, 6);
                        cairo_move_to(cr, 9, 3);
                        cairo_line_to(cr, 9, 6);
                        cairo_move_to(cr, 5, 9);
                        cairo_curve_to(cr, 6.3, 12.3, 8.7, 14.7, 12, 16);
                        cairo_move_to(cr, 13, 6);
                        cairo_curve_to(cr, 11.7, 12, 7.7, 16, 3, 18);
                        cairo_move_to(cr, 13, 21);
                        cairo_line_to(cr, 17.5, 10);
                        cairo_line_to(cr, 22, 21);
                        cairo_move_to(cr, 15, 17);
                        cairo_line_to(cr, 20, 17);
                        cairo_stroke(cr);
                        break;
                    case BadgeKind::Ink:
                        cairo_move_to(cr, 4, 16);
                        cairo_line_to(cr, 16, 4);
                        cairo_curve_to(cr, 17.5, 2.5, 19.5, 2.5, 20.5, 4);
                        cairo_curve_to(cr, 21.5, 5.5, 21.5, 6.5, 20, 8);
                        cairo_line_to(cr, 8, 20);
                        cairo_line_to(cr, 3, 21);
                        cairo_close_path(cr);
                        cairo_move_to(cr, 14, 6);
                        cairo_line_to(cr, 18, 10);
                        cairo_stroke(cr);
                        break;
                }
                cairo_restore(cr);
                return FALSE;
            }),
            new BadgeCtx{kind, rgb}, [](gpointer p, GClosure*) { delete static_cast<BadgeCtx*>(p); },
            GConnectFlags(0));
    return da;
}

GtkWidget* makeColorAccentStrip(uint32_t rgb, int widthPx) {
    GtkWidget* da = gtk_drawing_area_new();
    gtk_widget_set_size_request(da, widthPx, -1);
    gtk_widget_set_vexpand(da, FALSE);
    gtk_widget_set_valign(da, GTK_ALIGN_FILL);
    gtk_widget_set_margin_end(da, 8);
    g_object_set_data(G_OBJECT(da), "strip-rgb", GUINT_TO_POINTER(rgb & 0x00FFFFFFU));
    g_signal_connect(da, "draw",
                     G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer) -> gboolean {
                         const uint32_t c = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(w), "strip-rgb"));
                         const double r = ((c >> 16) & 0xFFU) / 255.0;
                         const double g = ((c >> 8) & 0xFFU) / 255.0;
                         const double b = (c & 0xFFU) / 255.0;
                         const double ww = std::max(2.0, static_cast<double>(gtk_widget_get_allocated_width(w)));
                         const double hh = std::max(8.0, static_cast<double>(gtk_widget_get_allocated_height(w)));
                         drawRoundedRect(cr, 0.0, 1.0, ww, hh - 2.0, ww * 0.5);
                         cairo_set_source_rgb(cr, r, g, b);
                         cairo_fill(cr);
                         return FALSE;
                     }),
                     nullptr);
    return da;
}

GtkWidget* makeColorDot(uint32_t rgb, bool active, int px) {
    GtkWidget* da = gtk_drawing_area_new();
    gtk_widget_set_size_request(da, px, px);
    gtk_widget_set_valign(da, GTK_ALIGN_CENTER);
    struct DotCtx {
        uint32_t rgb;
        bool active;
    };
    g_signal_connect_data(
            da, "draw",
            G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer p) -> gboolean {
                auto* d = static_cast<DotCtx*>(p);
                const double r = ((d->rgb >> 16) & 0xFFU) / 255.0;
                const double g = ((d->rgb >> 8) & 0xFFU) / 255.0;
                const double b = (d->rgb & 0xFFU) / 255.0;
                const double ww = gtk_widget_get_allocated_width(w);
                const double hh = gtk_widget_get_allocated_height(w);
                const double cx = ww * 0.5;
                const double cy = hh * 0.5;
                const double rad = std::min(ww, hh) * 0.42;

                if (d->active) {
                    cairo_arc(cr, cx, cy, rad + 1.5, 0.0, 2.0 * M_PI);
                    cairo_set_source_rgba(cr, 0x29 / 255.0, 0x5F / 255.0, 0xCF / 255.0, 0.72);
                    cairo_set_line_width(cr, 1.4);
                    cairo_stroke(cr);
                }

                cairo_arc(cr, cx, cy, rad - (d->active ? 0.5 : 0.0), 0.0, 2.0 * M_PI);
                cairo_set_source_rgb(cr, r, g, b);
                cairo_fill_preserve(cr);
                cairo_set_source_rgba(cr, 0.12, 0.18, 0.28, 0.22);
                cairo_set_line_width(cr, 0.9);
                cairo_stroke(cr);

                if (d->active) {
                    const double lum = 0.2126 * r + 0.7152 * g + 0.0722 * b;
                    if (lum > 0.72) {
                        cairo_set_source_rgb(cr, 0x20 / 255.0, 0x32 / 255.0, 0x4A / 255.0);
                    } else {
                        cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
                    }
                    cairo_set_line_width(cr, 1.6);
                    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
                    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
                    cairo_move_to(cr, cx - 3.0, cy + 0.2);
                    cairo_line_to(cr, cx - 0.8, cy + 2.4);
                    cairo_line_to(cr, cx + 3.2, cy - 2.2);
                    cairo_stroke(cr);
                }
                return FALSE;
            }),
            new DotCtx{rgb & 0x00FFFFFFU, active}, [](gpointer p, GClosure*) { delete static_cast<DotCtx*>(p); },
            GConnectFlags(0));
    return da;
}

GtkWidget* makeFilterSliderIcon(int szPx) {
    GtkWidget* da = gtk_drawing_area_new();
    gtk_widget_set_size_request(da, szPx, szPx);
    gtk_widget_set_halign(da, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(da, GTK_ALIGN_CENTER);
    g_signal_connect(da, "draw",
                     G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer) -> gboolean {
                         const double ww = gtk_widget_get_allocated_width(w);
                         const double hh = gtk_widget_get_allocated_height(w);
                         const double sc = std::min(ww, hh) / 24.0;
                         GtkStyleContext* ctx = gtk_widget_get_style_context(w);
                         GdkRGBA col{};
                         gtk_style_context_get_color(ctx, gtk_widget_get_state_flags(w), &col);
                         cairo_save(cr);
                         cairo_translate(cr, (ww - 24.0 * sc) * 0.5, (hh - 24.0 * sc) * 0.5);
                         cairo_scale(cr, sc, sc);
                         cairo_set_source_rgba(cr, col.red, col.green, col.blue, col.alpha);
                         cairo_set_line_width(cr, 1.85);
                         cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
                         // Matches Studio-Tools-SVG line/filter.svg
                         cairo_move_to(cr, 3, 7);
                         cairo_line_to(cr, 8, 7);
                         cairo_move_to(cr, 12, 7);
                         cairo_line_to(cr, 21, 7);
                         cairo_move_to(cr, 3, 17);
                         cairo_line_to(cr, 13, 17);
                         cairo_move_to(cr, 17, 17);
                         cairo_line_to(cr, 21, 17);
                         cairo_new_sub_path(cr);
                         cairo_arc(cr, 10, 7, 2, 0, 2 * M_PI);
                         cairo_new_sub_path(cr);
                         cairo_arc(cr, 15, 17, 2, 0, 2 * M_PI);
                         cairo_stroke(cr);
                         cairo_restore(cr);
                         return FALSE;
                     }),
                     nullptr);
    return da;
}

GtkWidget* makeOrderIcon(int szPx) {
    GtkWidget* da = gtk_drawing_area_new();
    gtk_widget_set_size_request(da, szPx, szPx);
    gtk_widget_set_valign(da, GTK_ALIGN_CENTER);
    g_signal_connect(da, "draw",
                     G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer) -> gboolean {
                         const double ww = gtk_widget_get_allocated_width(w);
                         const double hh = gtk_widget_get_allocated_height(w);
                         const double sc = std::min(ww, hh) / 24.0;
                         GtkStyleContext* ctx = gtk_widget_get_style_context(w);
                         GdkRGBA col{};
                         gtk_style_context_get_color(ctx, gtk_widget_get_state_flags(w), &col);
                         cairo_save(cr);
                         cairo_translate(cr, (ww - 24.0 * sc) * 0.5, (hh - 24.0 * sc) * 0.5);
                         cairo_scale(cr, sc, sc);
                         cairo_set_source_rgba(cr, col.red, col.green, col.blue, col.alpha);
                         cairo_set_line_width(cr, 1.8);
                         cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
                         cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
                         // Matches Studio-Tools-SVG line/order.svg
                         cairo_move_to(cr, 6, 20);
                         cairo_line_to(cr, 6, 4);
                         cairo_move_to(cr, 2, 8);
                         cairo_line_to(cr, 6, 4);
                         cairo_line_to(cr, 10, 8);
                         cairo_move_to(cr, 13, 6);
                         cairo_line_to(cr, 22, 6);
                         cairo_move_to(cr, 13, 12);
                         cairo_line_to(cr, 20, 12);
                         cairo_move_to(cr, 13, 18);
                         cairo_line_to(cr, 18, 18);
                         cairo_stroke(cr);
                         cairo_restore(cr);
                         return FALSE;
                     }),
                     nullptr);
    return da;
}

enum class AnnotGlyph { Edit, Delete };

GtkWidget* makeAnnotActionIcon(AnnotGlyph glyph, int szPx) {
    GtkWidget* da = gtk_drawing_area_new();
    gtk_widget_set_size_request(da, szPx, szPx);
    gtk_widget_set_halign(da, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(da, GTK_ALIGN_CENTER);
    g_object_set_data(G_OBJECT(da), "annot-glyph", GINT_TO_POINTER(static_cast<int>(glyph)));
    g_signal_connect(
            da, "draw",
            G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer) -> gboolean {
                const auto g = static_cast<AnnotGlyph>(GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "annot-glyph")));
                const double ww = gtk_widget_get_allocated_width(w);
                const double hh = gtk_widget_get_allocated_height(w);
                GtkStyleContext* sc = gtk_widget_get_style_context(w);
                GdkRGBA col{};
                gtk_style_context_get_color(sc, gtk_widget_get_state_flags(w), &col);
                cairo_set_source_rgba(cr, col.red, col.green, col.blue, col.alpha);
                const double s = std::min(ww, hh) / 16.0;
                cairo_translate(cr, (ww - 16.0 * s) * 0.5, (hh - 16.0 * s) * 0.5);
                cairo_scale(cr, s, s);
                cairo_set_line_width(cr, 1.45);
                cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
                cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
                if (g == AnnotGlyph::Edit) {
                    cairo_move_to(cr, 3.0, 11.2);
                    cairo_line_to(cr, 10.6, 3.6);
                    cairo_line_to(cr, 12.6, 5.6);
                    cairo_line_to(cr, 5.0, 13.2);
                    cairo_line_to(cr, 2.6, 13.6);
                    cairo_close_path(cr);
                    cairo_stroke(cr);
                    cairo_move_to(cr, 9.2, 5.0);
                    cairo_line_to(cr, 11.2, 7.0);
                    cairo_stroke(cr);
                } else {
                    cairo_move_to(cr, 3.2, 4.6);
                    cairo_line_to(cr, 12.8, 4.6);
                    cairo_move_to(cr, 6.2, 4.6);
                    cairo_line_to(cr, 6.6, 2.9);
                    cairo_line_to(cr, 9.4, 2.9);
                    cairo_line_to(cr, 9.8, 4.6);
                    cairo_move_to(cr, 4.4, 4.6);
                    cairo_line_to(cr, 5.0, 13.2);
                    cairo_line_to(cr, 11.0, 13.2);
                    cairo_line_to(cr, 11.6, 4.6);
                    cairo_move_to(cr, 6.8, 7.2);
                    cairo_line_to(cr, 6.8, 10.8);
                    cairo_move_to(cr, 9.2, 7.2);
                    cairo_line_to(cr, 9.2, 10.8);
                    cairo_stroke(cr);
                }
                return FALSE;
            }),
            nullptr);
    return da;
}

struct InkPolyline {
    std::vector<std::pair<double, double>> pts;
    uint32_t rgb = 0x295FCFU;
    double width = 1.6;
    bool isHighlighter = false;
};

struct InkCluster {
    size_t pageIdx = 0;
    size_t clusterIdx = 0;
    double x1 = 0.0, y1 = 0.0, x2 = 0.0, y2 = 0.0;
    size_t strokeCount = 0;
    std::vector<InkPolyline> polylines;
};

struct UnifiedItem {
    enum class Kind { Markup, Note, InkCluster };
    Kind kind = Kind::Markup;
    std::string key;
    size_t pageIdx = 0;
    double topY = 0.0;
    std::string modDate;
    std::string author;
    PdfTextMarkup markup;
    PdfStickyNote note;
    InkCluster ink;
};

struct SnapMarkup {
    size_t pageIdx = 0;
    PdfTextMarkup data;
};
struct SnapNote {
    size_t pageIdx = 0;
    PdfStickyNote data;
};

GtkWidget* makeInkThumbnailWidget(const InkCluster& cluster, int wPx, int hPx) {
    GtkWidget* da = gtk_drawing_area_new();
    gtk_widget_set_size_request(da, wPx, hPx);
    gtk_widget_set_hexpand(da, TRUE);
    auto* copy = new InkCluster(cluster);
    g_signal_connect_data(
            da, "draw",
            G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer p) -> gboolean {
                auto* cl = static_cast<InkCluster*>(p);
                const double ww = gtk_widget_get_allocated_width(w);
                const double hh = gtk_widget_get_allocated_height(w);
                if (ww < 10.0 || hh < 10.0 || cl->polylines.empty()) {
                    return FALSE;
                }
                const double pad = 4.0;
                const double bw = std::max(8.0, cl->x2 - cl->x1);
                const double bh = std::max(8.0, cl->y2 - cl->y1);
                const double scale = std::min((ww - pad * 2.0) / bw, (hh - pad * 2.0) / bh);
                const double ox = (ww - bw * scale) * 0.5 - cl->x1 * scale;
                const double oy = (hh - bh * scale) * 0.5 - cl->y1 * scale;

                cairo_save(cr);
                cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
                cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
                for (const auto& pl: cl->polylines) {
                    if (pl.pts.empty()) continue;
                    const double r = ((pl.rgb >> 16) & 0xFFU) / 255.0;
                    const double g = ((pl.rgb >> 8) & 0xFFU) / 255.0;
                    const double b = (pl.rgb & 0xFFU) / 255.0;
                    cairo_set_source_rgba(cr, r, g, b, pl.isHighlighter ? 0.42 : 0.96);
                    cairo_set_line_width(cr, std::clamp(pl.width * scale, pl.isHighlighter ? 3.5 : 1.35, 6.0));
                    cairo_move_to(cr, pl.pts.front().first * scale + ox, pl.pts.front().second * scale + oy);
                    if (pl.pts.size() == 1) {
                        cairo_line_to(cr, pl.pts.front().first * scale + ox + 0.5, pl.pts.front().second * scale + oy);
                    } else {
                        for (size_t i = 1; i < pl.pts.size(); ++i) {
                            cairo_line_to(cr, pl.pts[i].first * scale + ox, pl.pts[i].second * scale + oy);
                        }
                    }
                    cairo_stroke(cr);
                }
                cairo_restore(cr);
                return FALSE;
            }),
            copy, [](gpointer p, GClosure*) { delete static_cast<InkCluster*>(p); }, GConnectFlags(0));
    return da;
}

std::vector<InkCluster> clusterPageStrokes(size_t pageIdx, const PageRef& page) {
    struct RawStrokeBox {
        InkPolyline pl;
        double x1, y1, x2, y2;
    };
    std::vector<RawStrokeBox> raws;
    for (const Layer* layer: page->getLayersView()) {
        for (const auto& elem: layer->getElementsView()) {
            if (elem->getType() != ELEMENT_STROKE) continue;
            const auto* s = static_cast<const Stroke*>(elem);
            const auto& pts = s->getPointVector();
            if (pts.empty()) continue;

            RawStrokeBox rb{};
            rb.pl.rgb = rgbOf(s->getColor());
            rb.pl.width = s->getWidth();
            rb.pl.isHighlighter = (s->getToolType() == StrokeTool::HIGHLIGHTER);
            rb.x1 = std::numeric_limits<double>::max();
            rb.y1 = std::numeric_limits<double>::max();
            rb.x2 = -std::numeric_limits<double>::max();
            rb.y2 = -std::numeric_limits<double>::max();

            // Downsample long strokes for snappy thumbnail Cairo draws
            const size_t step = std::max<size_t>(1, pts.size() / 48);
            for (size_t i = 0; i < pts.size(); i += step) {
                rb.pl.pts.emplace_back(pts[i].x, pts[i].y);
                rb.x1 = std::min(rb.x1, pts[i].x);
                rb.y1 = std::min(rb.y1, pts[i].y);
                rb.x2 = std::max(rb.x2, pts[i].x);
                rb.y2 = std::max(rb.y2, pts[i].y);
            }
            if ((pts.size() - 1) % step != 0) {
                const auto& last = pts.back();
                rb.pl.pts.emplace_back(last.x, last.y);
                rb.x1 = std::min(rb.x1, last.x);
                rb.y1 = std::min(rb.y1, last.y);
                rb.x2 = std::max(rb.x2, last.x);
                rb.y2 = std::max(rb.y2, last.y);
            }
            raws.push_back(std::move(rb));
        }
    }

    if (raws.empty()) {
        return {};
    }

    // Simple union-find clustering for strokes whose boxes come within 38pt of each other
    const double pad = 38.0;
    std::vector<size_t> parent(raws.size());
    for (size_t i = 0; i < raws.size(); ++i) parent[i] = i;
    auto findRoot = [&](size_t x) {
        while (parent[x] != x) {
            parent[x] = parent[parent[x]];
            x = parent[x];
        }
        return x;
    };
    auto unite = [&](size_t a, size_t b) {
        a = findRoot(a);
        b = findRoot(b);
        if (a != b) parent[b] = a;
    };
    for (size_t i = 0; i < raws.size(); ++i) {
        for (size_t j = i + 1; j < raws.size(); ++j) {
            const bool overlap = (raws[i].x1 - pad <= raws[j].x2) && (raws[i].x2 + pad >= raws[j].x1) &&
                                 (raws[i].y1 - pad <= raws[j].y2) && (raws[i].y2 + pad >= raws[j].y1);
            if (overlap) {
                unite(i, j);
            }
        }
    }

    std::map<size_t, InkCluster> grouped;
    for (size_t i = 0; i < raws.size(); ++i) {
        const size_t root = findRoot(i);
        auto& cl = grouped[root];
        if (cl.strokeCount == 0) {
            cl.pageIdx = pageIdx;
            cl.x1 = raws[i].x1;
            cl.y1 = raws[i].y1;
            cl.x2 = raws[i].x2;
            cl.y2 = raws[i].y2;
        } else {
            cl.x1 = std::min(cl.x1, raws[i].x1);
            cl.y1 = std::min(cl.y1, raws[i].y1);
            cl.x2 = std::max(cl.x2, raws[i].x2);
            cl.y2 = std::max(cl.y2, raws[i].y2);
        }
        cl.strokeCount += 1;
        if (cl.polylines.size() < 40) {
            cl.polylines.push_back(std::move(raws[i].pl));
        }
    }

    std::vector<InkCluster> result;
    result.reserve(grouped.size());
    size_t idx = 0;
    for (auto& [k, cl]: grouped) {
        (void)k;
        cl.clusterIdx = idx++;
        result.push_back(std::move(cl));
    }
    std::sort(result.begin(), result.end(), [](const InkCluster& a, const InkCluster& b) {
        return a.y1 < b.y1;
    });
    return result;
}
}  // namespace

SidebarAnnotationsPage::SidebarAnnotationsPage(Control* control): AbstractSidebarPage(control) {
    GtkWidget* refWin = (control && control->getWindow()) ? control->getWindow()->getWindow() : nullptr;
    this->rootBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->rootBox), "annot-scholarly-root");

    GtkWidget* topPad = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(8.0, refWin));
    const int padSide = StudioDpi::dp(12.0, refWin);
    gtk_widget_set_margin_start(topPad, padSide);
    gtk_widget_set_margin_end(topPad, padSide);
    gtk_widget_set_margin_top(topPad, StudioDpi::dp(10.0, refWin));
    gtk_widget_set_margin_bottom(topPad, StudioDpi::dp(6.0, refWin));

    // Row 1: Rounded search box + subtle line/filter.svg sliders icon button
    GtkWidget* topRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(6.0, refWin));
    this->searchEntry = gtk_search_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(this->searchEntry), "搜索批注");
    gtk_widget_set_tooltip_text(this->searchEntry, "搜索批注原文、备注、作者或页码");
    gtk_widget_set_hexpand(this->searchEntry, TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->searchEntry), "sidebar-annot-search");
    g_signal_connect(this->searchEntry, "search-changed",
                     G_CALLBACK(+[](GtkSearchEntry*, gpointer selfPtr) {
                         static_cast<SidebarAnnotationsPage*>(selfPtr)->rebuildList();
                     }),
                     this);

    this->moreBtn = gtk_button_new();
    gtk_container_add(GTK_CONTAINER(this->moreBtn), makeFilterSliderIcon(StudioDpi::dp(18.0, refWin)));
    gtk_button_set_relief(GTK_BUTTON(this->moreBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->moreBtn, FALSE);
    gtk_widget_set_tooltip_text(this->moreBtn, "更多筛选（下划线 / 译注 / 作者 / 导出）");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->moreBtn), "sidebar-annot-filter-icon-btn");
    g_signal_connect(this->moreBtn, "clicked",
                     G_CALLBACK(+[](GtkButton* btn, gpointer selfPtr) {
                         static_cast<SidebarAnnotationsPage*>(selfPtr)->openMoreMenu(GTK_WIDGET(btn));
                     }),
                     this);

    gtk_box_pack_start(GTK_BOX(topRow), this->searchEntry, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(topRow), this->moreBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(topPad), topRow, FALSE, FALSE, 0);

    // Row 2: Compact single-row filter pills: [全部 N] [高亮] [便签] [手写]
    this->typeRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(4.0, refWin));
    gtk_style_context_add_class(gtk_widget_get_style_context(this->typeRow), "sidebar-annot-single-filter-row");

    struct TypeSpec {
        const char* label;
        FilterKind kind;
    };
    static const TypeSpec kSpecs[4] = {
            {"全部", FilterKind::All},
            {"高亮", FilterKind::Highlight},
            {"便签", FilterKind::Note},
            {"手写", FilterKind::Ink},
    };
    struct TypeCtx {
        SidebarAnnotationsPage* self;
        FilterKind kind;
    };
    for (int i = 0; i < 4; ++i) {
        GtkWidget* btn = gtk_button_new_with_label(kSpecs[i].label);
        gtk_button_set_relief(GTK_BUTTON(btn), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(btn, FALSE);
        gtk_style_context_add_class(gtk_widget_get_style_context(btn), "sidebar-annot-pill");
        g_signal_connect_data(
                btn, "clicked",
                G_CALLBACK(+[](GtkButton*, gpointer p) {
                    auto* ctx = static_cast<TypeCtx*>(p);
                    ctx->self->activeFilter = ctx->kind;
                    ctx->self->updateTypeChipStyles();
                    ctx->self->rebuildList();
                }),
                new TypeCtx{this, kSpecs[i].kind}, [](gpointer p, GClosure*) { delete static_cast<TypeCtx*>(p); },
                GConnectFlags(0));
        gtk_box_pack_start(GTK_BOX(this->typeRow), btn, FALSE, FALSE, 0);
        this->typeBtns[i] = btn;
    }
    gtk_box_pack_start(GTK_BOX(topPad), this->typeRow, FALSE, FALSE, 0);
    updateTypeChipStyles();

    // Row 3: Dynamic color filter dots (hidden when fewer than 2 colors)
    this->colorRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(6.0, refWin));
    gtk_widget_set_margin_top(this->colorRow, StudioDpi::dp(1.0, refWin));
    gtk_box_pack_start(GTK_BOX(topPad), this->colorRow, FALSE, FALSE, 0);

    // Inline undo banner shown after deleting an annotation
    this->undoRevealer = gtk_revealer_new();
    gtk_revealer_set_transition_type(GTK_REVEALER(this->undoRevealer), GTK_REVEALER_TRANSITION_TYPE_SLIDE_DOWN);
    gtk_revealer_set_transition_duration(GTK_REVEALER(this->undoRevealer), 150);
    gtk_revealer_set_reveal_child(GTK_REVEALER(this->undoRevealer), FALSE);

    GtkWidget* undoBar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(6.0, refWin));
    gtk_style_context_add_class(gtk_widget_get_style_context(undoBar), "sidebar-annot-undo-bar");
    this->undoLabel = gtk_label_new("已删除 1 条批注");
    gtk_label_set_xalign(GTK_LABEL(this->undoLabel), 0.0f);
    GtkWidget* undoBtn = gtk_button_new_with_label("撤销");
    gtk_button_set_relief(GTK_BUTTON(undoBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(undoBtn, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(undoBtn), "sidebar-annot-export");
    g_signal_connect(undoBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<SidebarAnnotationsPage*>(selfPtr);
                         self->hideUndoBanner();
                         if (self->control && self->control->getUndoRedoHandler()) {
                             self->control->getUndoRedoHandler()->undo();
                         }
                         self->rebuildList();
                     }),
                     this);
    gtk_box_pack_start(GTK_BOX(undoBar), this->undoLabel, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(undoBar), undoBtn, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(this->undoRevealer), undoBar);
    gtk_box_pack_start(GTK_BOX(topPad), this->undoRevealer, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(this->rootBox), topPad, FALSE, FALSE, 0);

    // Hidden legacy count label handle kept for compatibility
    this->countLabel = gtk_label_new("0");

    // Scrollable scholarly annotation stream
    this->scrollWin = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(this->scrollWin), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(this->scrollWin, TRUE);

    this->listBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(2.0, refWin));
    gtk_widget_set_margin_start(this->listBox, padSide);
    gtk_widget_set_margin_end(this->listBox, padSide);
    gtk_widget_set_margin_bottom(this->listBox, StudioDpi::dp(10.0, refWin));
    gtk_widget_set_vexpand(this->listBox, FALSE);
    gtk_widget_set_valign(this->listBox, GTK_ALIGN_START);
    gtk_container_add(GTK_CONTAINER(this->scrollWin), this->listBox);
    gtk_box_pack_start(GTK_BOX(this->rootBox), this->scrollWin, TRUE, TRUE, 0);

    // Dedicated 44px bottom footer bar: [按页码排序] ... [⋯]
    GtkWidget* footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(6.0, refWin));
    gtk_style_context_add_class(gtk_widget_get_style_context(footer), "annot-footer-bar");
    gtk_widget_set_size_request(footer, -1, StudioDpi::dp(44.0, refWin));

    this->sortToggleBtn = gtk_button_new();
    gtk_button_set_relief(GTK_BUTTON(this->sortToggleBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->sortToggleBtn, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->sortToggleBtn), "annot-footer-btn");
    GtkWidget* sortHb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
    gtk_box_pack_start(GTK_BOX(sortHb), makeOrderIcon(StudioDpi::dp(14.0, refWin)), FALSE, FALSE, 0);
    this->sortLabel = gtk_label_new("按页码排序");
    gtk_box_pack_start(GTK_BOX(sortHb), this->sortLabel, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(this->sortToggleBtn), sortHb);
    g_signal_connect(this->sortToggleBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<SidebarAnnotationsPage*>(selfPtr);
                         self->sortMode = (self->sortMode == SortMode::Position) ? SortMode::ModDateDesc
                                                                                 : SortMode::Position;
                         if (self->sortLabel) {
                             gtk_label_set_text(GTK_LABEL(self->sortLabel),
                                                self->sortMode == SortMode::Position ? "按页码排序" : "按时间排序");
                         }
                         self->rebuildList();
                     }),
                     this);

    GtkWidget* footerMore = gtk_button_new_with_label("⋯");
    gtk_button_set_relief(GTK_BUTTON(footerMore), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(footerMore, FALSE);
    gtk_widget_set_tooltip_text(footerMore, "导出摘要或筛选作者");
    gtk_style_context_add_class(gtk_widget_get_style_context(footerMore), "annot-footer-btn");
    g_signal_connect(footerMore, "clicked",
                     G_CALLBACK(+[](GtkButton* btn, gpointer selfPtr) {
                         static_cast<SidebarAnnotationsPage*>(selfPtr)->openMoreMenu(GTK_WIDGET(btn));
                     }),
                     this);

    gtk_box_pack_start(GTK_BOX(footer), this->sortToggleBtn, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(footer), footerMore, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(this->rootBox), footer, FALSE, FALSE, 0);

    gtk_widget_show_all(this->rootBox);
}

SidebarAnnotationsPage::~SidebarAnnotationsPage() {
    if (this->undoHideTimerId != 0) {
        g_source_remove(this->undoHideTimerId);
        this->undoHideTimerId = 0;
    }
}

void SidebarAnnotationsPage::showUndoBanner(const std::string& msg) {
    if (this->undoLabel) {
        gtk_label_set_text(GTK_LABEL(this->undoLabel), msg.c_str());
    }
    if (this->undoRevealer) {
        gtk_revealer_set_reveal_child(GTK_REVEALER(this->undoRevealer), TRUE);
    }
    if (this->undoHideTimerId != 0) {
        g_source_remove(this->undoHideTimerId);
    }
    this->undoHideTimerId = g_timeout_add(
            6000,
            +[](gpointer selfPtr) -> gboolean {
                auto* self = static_cast<SidebarAnnotationsPage*>(selfPtr);
                self->undoHideTimerId = 0;
                self->hideUndoBanner();
                return G_SOURCE_REMOVE;
            },
            this);
}

void SidebarAnnotationsPage::hideUndoBanner() {
    if (this->undoHideTimerId != 0) {
        g_source_remove(this->undoHideTimerId);
        this->undoHideTimerId = 0;
    }
    if (this->undoRevealer) {
        gtk_revealer_set_reveal_child(GTK_REVEALER(this->undoRevealer), FALSE);
    }
}

void SidebarAnnotationsPage::openMoreMenu(GtkWidget* anchorWidget) {
    GtkWidget* menu = gtk_menu_new();

    // Extended type filters (Underline / TransNote)
    struct ExtFilter {
        const char* label;
        FilterKind kind;
    };
    static const ExtFilter kExt[6] = {
            {"全部批注", FilterKind::All},
            {"仅高亮", FilterKind::Highlight},
            {"划线", FilterKind::Underline},
            {"仅便签", FilterKind::Note},
            {"仅译注", FilterKind::TransNote},
            {"仅手写", FilterKind::Ink},
    };
    struct ExtCtx {
        SidebarAnnotationsPage* self;
        FilterKind kind;
    };
    for (const auto& ef: kExt) {
        GtkWidget* mi = gtk_check_menu_item_new_with_label(ef.label);
        gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(mi), this->activeFilter == ef.kind);
        g_signal_connect_data(
                mi, "activate",
                G_CALLBACK(+[](GtkMenuItem*, gpointer cp) {
                    auto* c = static_cast<ExtCtx*>(cp);
                    c->self->activeFilter = c->kind;
                    c->self->updateTypeChipStyles();
                    c->self->rebuildList();
                }),
                new ExtCtx{this, ef.kind}, [](gpointer cp, GClosure*) { delete static_cast<ExtCtx*>(cp); },
                GConnectFlags(0));
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
    }

    gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());

    GtkWidget* sortPos = gtk_check_menu_item_new_with_label("按页码位置排序");
    gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(sortPos), this->sortMode == SortMode::Position);
    g_signal_connect(sortPos, "activate",
                     G_CALLBACK(+[](GtkMenuItem*, gpointer p) {
                         auto* self = static_cast<SidebarAnnotationsPage*>(p);
                         self->sortMode = SortMode::Position;
                         if (self->sortLabel) gtk_label_set_text(GTK_LABEL(self->sortLabel), "按页码排序");
                         self->rebuildList();
                     }),
                     this);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), sortPos);

    GtkWidget* sortTime = gtk_check_menu_item_new_with_label("按修改时间排序");
    gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(sortTime), this->sortMode == SortMode::ModDateDesc);
    g_signal_connect(sortTime, "activate",
                     G_CALLBACK(+[](GtkMenuItem*, gpointer p) {
                         auto* self = static_cast<SidebarAnnotationsPage*>(p);
                         self->sortMode = SortMode::ModDateDesc;
                         if (self->sortLabel) gtk_label_set_text(GTK_LABEL(self->sortLabel), "按时间排序");
                         self->rebuildList();
                     }),
                     this);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), sortTime);

    if (!this->cachedAuthors.empty()) {
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
        GtkWidget* allAuthor = gtk_check_menu_item_new_with_label("全部作者");
        gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(allAuthor), this->authorFilter.empty());
        g_signal_connect(allAuthor, "activate",
                         G_CALLBACK(+[](GtkMenuItem*, gpointer p) {
                             auto* self = static_cast<SidebarAnnotationsPage*>(p);
                             self->authorFilter.clear();
                             self->rebuildList();
                         }),
                         this);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), allAuthor);

        struct AuthorCtx {
            SidebarAnnotationsPage* self;
            std::string name;
        };
        for (const auto& a: this->cachedAuthors) {
            GtkWidget* mi = gtk_check_menu_item_new_with_label(("作者：" + a).c_str());
            gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(mi), this->authorFilter == a);
            g_signal_connect_data(
                    mi, "activate",
                    G_CALLBACK(+[](GtkMenuItem*, gpointer cp) {
                        auto* c = static_cast<AuthorCtx*>(cp);
                        c->self->authorFilter = c->name;
                        c->self->rebuildList();
                    }),
                    new AuthorCtx{this, a}, [](gpointer cp, GClosure*) { delete static_cast<AuthorCtx*>(cp); },
                    GConnectFlags(0));
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
        }
    }

    gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
    GtkWidget* miExport = gtk_menu_item_new_with_label("导出 Markdown 摘要");
    g_signal_connect(miExport, "activate",
                     G_CALLBACK(+[](GtkMenuItem*, gpointer p) {
                         static_cast<SidebarAnnotationsPage*>(p)->exportMarkdownSummary();
                     }),
                     this);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), miExport);

    gtk_widget_show_all(menu);
    g_signal_connect(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), nullptr);
    gtk_menu_popup_at_widget(GTK_MENU(menu), anchorWidget, GDK_GRAVITY_SOUTH_EAST, GDK_GRAVITY_NORTH_EAST, nullptr);
}

void SidebarAnnotationsPage::enableSidebar() {
    this->enabled = true;
    rebuildList();
}

void SidebarAnnotationsPage::disableSidebar() { this->enabled = false; }

void SidebarAnnotationsPage::layout() {}

std::string SidebarAnnotationsPage::getName() { return "批注"; }

std::string SidebarAnnotationsPage::getIconName() { return "xopp-sidebar-index"; }

bool SidebarAnnotationsPage::hasData() { return true; }

GtkWidget* SidebarAnnotationsPage::getWidget() { return this->rootBox; }

void SidebarAnnotationsPage::documentChanged(DocumentChangeType) {
    if (this->enabled) {
        rebuildList();
    }
}

void SidebarAnnotationsPage::selectPageNr(size_t, size_t) {}

void SidebarAnnotationsPage::updateTypeChipStyles() {
    static const FilterKind kKinds[4] = {FilterKind::All, FilterKind::Highlight, FilterKind::Note, FilterKind::Ink};
    for (int i = 0; i < 4; ++i) {
        if (!this->typeBtns[i]) continue;
        GtkStyleContext* sc = gtk_widget_get_style_context(this->typeBtns[i]);
        const bool isAct = (this->activeFilter == kKinds[i]) ||
                           (i == 1 && this->activeFilter == FilterKind::Underline) ||
                           (i == 2 && this->activeFilter == FilterKind::TransNote);
        if (isAct) {
            gtk_style_context_add_class(sc, "active");
        } else {
            gtk_style_context_remove_class(sc, "active");
        }
    }
}

void SidebarAnnotationsPage::rebuildColorFilterRow(const std::vector<uint32_t>& colors) {
    if (!this->colorRow) {
        return;
    }
    GList* children = gtk_container_get_children(GTK_CONTAINER(this->colorRow));
    for (GList* l = children; l != nullptr; l = l->next) {
        gtk_widget_destroy(GTK_WIDGET(l->data));
    }
    g_list_free(children);

    if (colors.size() < 2 && !this->activeColorRgb.has_value()) {
        gtk_widget_hide(this->colorRow);
        return;
    }
    if (this->activeColorRgb.has_value() &&
        std::find(colors.begin(), colors.end(), *this->activeColorRgb) == colors.end()) {
        this->activeColorRgb.reset();
    }

    struct ColorCtx {
        SidebarAnnotationsPage* self;
        std::optional<uint32_t> rgb;
    };

    const int dotPx = StudioDpi::dp(18.0, this->rootBox);
    for (uint32_t rgb: colors) {
        const bool isAct = this->activeColorRgb.has_value() && *this->activeColorRgb == rgb;
        GtkWidget* cBtn = gtk_button_new();
        gtk_button_set_relief(GTK_BUTTON(cBtn), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(cBtn, FALSE);
        gtk_widget_set_tooltip_text(cBtn, isAct ? "点击取消颜色筛选" : colorHex(rgb).c_str());
        gtk_style_context_add_class(gtk_widget_get_style_context(cBtn), "sidebar-annot-color-dot");
        if (isAct) {
            gtk_style_context_add_class(gtk_widget_get_style_context(cBtn), "active");
        }
        gtk_container_add(GTK_CONTAINER(cBtn), makeColorDot(rgb, isAct, dotPx));
        g_signal_connect_data(
                cBtn, "clicked",
                G_CALLBACK(+[](GtkButton*, gpointer p) {
                    auto* ctx = static_cast<ColorCtx*>(p);
                    if (ctx->self->activeColorRgb == ctx->rgb) {
                        ctx->self->activeColorRgb.reset();
                    } else {
                        ctx->self->activeColorRgb = ctx->rgb;
                    }
                    ctx->self->rebuildList();
                }),
                new ColorCtx{this, rgb}, [](gpointer p, GClosure*) { delete static_cast<ColorCtx*>(p); },
                GConnectFlags(0));
        gtk_box_pack_start(GTK_BOX(this->colorRow), cBtn, FALSE, FALSE, 0);
    }
    gtk_widget_show_all(this->colorRow);
}

void SidebarAnnotationsPage::exportMarkdownSummary() {
    if (!this->control || !this->control->getDocument()) {
        return;
    }
    Document* doc = this->control->getDocument();
    std::filesystem::path srcPath;
    std::string docTitle;
    std::vector<SnapMarkup> markups;
    std::vector<SnapNote> notes;
    std::vector<std::pair<size_t, size_t>> inkCounts;

    doc->lock_shared();
    srcPath = doc->getEvMetadataFilename();
    if (srcPath.empty()) srcPath = doc->getPdfFilepath();
    if (srcPath.empty()) srcPath = doc->getFilepath();
    docTitle = srcPath.empty() ? "未命名文档" : pathToUtf8(srcPath.filename());
    if (docTitle.empty()) docTitle = "未命名文档";

    const size_t nPages = doc->getPageCount();
    for (size_t i = 0; i < nPages; ++i) {
        PageRef pg = doc->getPage(i);
        for (const auto& m: pg->getTextMarkups()) markups.push_back({i, m});
        for (const auto& n: pg->getStickyNotes()) notes.push_back({i, n});
        size_t cnt = 0;
        for (const Layer* layer: pg->getLayersView()) {
            for (const auto& elem: layer->getElementsView()) {
                if (elem->getType() == ELEMENT_STROKE) ++cnt;
            }
        }
        if (cnt > 0) inkCounts.emplace_back(i, cnt);
    }
    doc->unlock_shared();

    std::ostringstream md;
    md << "# " << docTitle << " · 批注摘要\n\n";
    md << "- 导出时间：" << formatLocalNow() << "\n";
    md << "- 统计：文本标记 " << markups.size() << " 条 · 便签/译注 " << notes.size() << " 条\n\n";

    for (size_t i = 0; i < nPages; ++i) {
        bool hasAny = false;
        for (const auto& m: markups) if (m.pageIdx == i) hasAny = true;
        for (const auto& n: notes) if (n.pageIdx == i) hasAny = true;
        for (const auto& k: inkCounts) if (k.first == i) hasAny = true;
        if (!hasAny) continue;

        md << "## 第 " << (i + 1) << " 页\n\n";
        for (const auto& m: markups) {
            if (m.pageIdx != i) continue;
            md << "- **[" << markupKindLabel(m.data.kind) << "]** (" << colorHex(rgbOf(m.data.color)) << ")";
            if (!m.data.author.empty()) md << " · " << m.data.author;
            md << "\n";
            if (!m.data.quoteText.empty()) md << "  > " << m.data.quoteText << "\n";
            if (!m.data.noteText.empty()) md << "  - 备注：" << m.data.noteText << "\n";
        }
        for (const auto& n: notes) {
            if (n.pageIdx != i) continue;
            md << "- **[" << (n.data.isTranslationNote ? "译注" : "便签") << "]** (" << colorHex(rgbOf(n.data.color))
               << ")";
            if (!n.data.author.empty()) md << " · " << n.data.author;
            md << "\n";
            if (!n.data.quoteText.empty()) md << "  > " << n.data.quoteText << "\n";
            if (!n.data.noteText.empty()) md << "  " << n.data.noteText << "\n";
        }
        for (const auto& k: inkCounts) {
            if (k.first != i) continue;
            md << "- **[手写]** " << k.second << " 笔手绘批注\n";
        }
        md << "\n";
    }

    const std::string outText = md.str();
    gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), outText.c_str(),
                           static_cast<gint>(outText.size()));

    std::filesystem::path outPath;
    if (!srcPath.empty() && srcPath.has_parent_path()) {
        const std::string fn = pathToUtf8(srcPath.stem()) + "-批注摘要.md";
        outPath = srcPath.parent_path() / std::filesystem::path(reinterpret_cast<const char8_t*>(fn.c_str()));
    } else if (const char* home = g_get_user_special_dir(G_USER_DIRECTORY_DESKTOP)) {
        const std::string fn = "批注摘要.md";
        outPath = std::filesystem::path(reinterpret_cast<const char8_t*>(home)) /
                  std::filesystem::path(reinterpret_cast<const char8_t*>(fn.c_str()));
    }

    bool wrote = false;
    if (!outPath.empty()) {
        std::ofstream ofs(outPath, std::ios::binary | std::ios::trunc);
        if (ofs) {
            ofs.write(outText.data(), static_cast<std::streamsize>(outText.size()));
            wrote = ofs.good();
        }
    }

    if (auto* win = this->control->getWindow()) {
        win->showQuickToolToast(wrote ? ("已导出 " + pathToUtf8(outPath.filename()) + " 并复制") : "批注摘要已复制到剪贴板",
                                Color{0xFF295FCFU}, false);
    }
}

void SidebarAnnotationsPage::rebuildList() {
    if (!this->listBox || !this->control || !this->control->getDocument()) {
        return;
    }

    std::vector<UnifiedItem> items;
    std::vector<uint32_t> uniqueColors;
    std::vector<std::string> authors;
    auto pushColor = [&](Color c) {
        const uint32_t rgb = rgbOf(c);
        if (std::find(uniqueColors.begin(), uniqueColors.end(), rgb) == uniqueColors.end()) {
            uniqueColors.push_back(rgb);
        }
    };
    auto pushAuthor = [&](const std::string& a) {
        if (!a.empty() && std::find(authors.begin(), authors.end(), a) == authors.end()) {
            authors.push_back(a);
        }
    };

    Document* doc = this->control->getDocument();
    doc->lock_shared();
    const size_t nPages = doc->getPageCount();
    for (size_t i = 0; i < nPages; ++i) {
        PageRef page = doc->getPage(i);
        for (const auto& m: page->getTextMarkups()) {
            pushColor(m.color);
            pushAuthor(m.author);
            double topY = 0.0;
            if (!m.quads.empty()) {
                topY = m.quads.front().y1;
                for (const auto& q: m.quads) {
                    topY = std::min(topY, std::min(q.y1, q.y2));
                }
            }
            UnifiedItem u;
            u.kind = UnifiedItem::Kind::Markup;
            u.key = "M:" + std::to_string(i) + ":" + m.id;
            u.pageIdx = i;
            u.topY = topY;
            u.modDate = m.modDate;
            u.author = m.author;
            u.markup = m;
            items.push_back(std::move(u));
        }
        for (const auto& n: page->getStickyNotes()) {
            pushColor(n.color);
            pushAuthor(n.author);
            UnifiedItem u;
            u.kind = UnifiedItem::Kind::Note;
            u.key = "N:" + std::to_string(i) + ":" + n.id;
            u.pageIdx = i;
            u.topY = n.y;
            u.modDate = n.modDate;
            u.author = n.author;
            u.note = n;
            items.push_back(std::move(u));
        }
        auto clusters = clusterPageStrokes(i, page);
        for (auto& cl: clusters) {
            UnifiedItem u;
            u.kind = UnifiedItem::Kind::InkCluster;
            u.key = "I:" + std::to_string(i) + ":" + std::to_string(cl.clusterIdx);
            u.pageIdx = i;
            u.topY = cl.y1;
            u.ink = std::move(cl);
            items.push_back(std::move(u));
        }
    }
    doc->unlock_shared();

    this->cachedAuthors = std::move(authors);
    if (!this->authorFilter.empty() &&
        std::find(this->cachedAuthors.begin(), this->cachedAuthors.end(), this->authorFilter) ==
                this->cachedAuthors.end()) {
        this->authorFilter.clear();
    }

    if (this->sortMode == SortMode::ModDateDesc) {
        std::stable_sort(items.begin(), items.end(), [](const UnifiedItem& a, const UnifiedItem& b) {
            if (a.modDate != b.modDate) return a.modDate > b.modDate;
            if (a.pageIdx != b.pageIdx) return a.pageIdx < b.pageIdx;
            return a.topY < b.topY;
        });
    } else {
        std::stable_sort(items.begin(), items.end(), [](const UnifiedItem& a, const UnifiedItem& b) {
            if (a.pageIdx != b.pageIdx) return a.pageIdx < b.pageIdx;
            return a.topY < b.topY;
        });
    }

    // Update "全部 <count>" chip label dynamically
    if (this->typeBtns[0]) {
        const std::string allTxt = "全部 " + std::to_string(items.size());
        gtk_button_set_label(GTK_BUTTON(this->typeBtns[0]), allTxt.c_str());
    }

    rebuildColorFilterRow(uniqueColors);

    GList* children = gtk_container_get_children(GTK_CONTAINER(this->listBox));
    for (GList* l = children; l != nullptr; l = l->next) {
        gtk_widget_destroy(GTK_WIDGET(l->data));
    }
    g_list_free(children);

    const std::string filter = lowerAscii(gtk_entry_get_text(GTK_ENTRY(this->searchEntry)));
    std::vector<const UnifiedItem*> filtered;
    filtered.reserve(items.size());

    for (const auto& u: items) {
        if (!this->authorFilter.empty() && u.author != this->authorFilter) continue;

        if (u.kind == UnifiedItem::Kind::Markup) {
            if (this->activeColorRgb.has_value() && rgbOf(u.markup.color) != *this->activeColorRgb) continue;
            if (this->activeFilter == FilterKind::Highlight && u.markup.kind != PdfMarkupKind::Highlight) continue;
            if (this->activeFilter == FilterKind::Underline && u.markup.kind != PdfMarkupKind::Underline &&
                u.markup.kind != PdfMarkupKind::StrikeOut) continue;
            if (this->activeFilter == FilterKind::Note || this->activeFilter == FilterKind::TransNote ||
                this->activeFilter == FilterKind::Ink) continue;
            const std::string hay = lowerAscii(std::string(markupKindLabel(u.markup.kind)) + " " + u.markup.author +
                                               " " + u.markup.quoteText + " " + u.markup.noteText + " " +
                                               std::to_string(u.pageIdx + 1));
            if (!filter.empty() && hay.find(filter) == std::string::npos) continue;
        } else if (u.kind == UnifiedItem::Kind::Note) {
            if (this->activeColorRgb.has_value() && rgbOf(u.note.color) != *this->activeColorRgb) continue;
            if (this->activeFilter == FilterKind::Highlight || this->activeFilter == FilterKind::Underline ||
                this->activeFilter == FilterKind::Ink) continue;
            if (this->activeFilter == FilterKind::Note && u.note.isTranslationNote) continue;
            if (this->activeFilter == FilterKind::TransNote && !u.note.isTranslationNote) continue;
            const std::string hay = lowerAscii(std::string(u.note.isTranslationNote ? "译注" : "便签") + " " +
                                               u.note.author + " " + u.note.quoteText + " " + u.note.noteText + " " +
                                               std::to_string(u.pageIdx + 1));
            if (!filter.empty() && hay.find(filter) == std::string::npos) continue;
        } else {
            if (this->activeColorRgb.has_value()) continue;
            if (this->activeFilter != FilterKind::All && this->activeFilter != FilterKind::Ink) continue;
            const std::string hay = lowerAscii("手写 " + std::to_string(u.pageIdx + 1));
            if (!filter.empty() && hay.find(filter) == std::string::npos) continue;
        }
        filtered.push_back(&u);
    }

    // Default first card highlighted so scholarly layout reads clearly when opened
    if (this->activeItemKey.empty() && !filtered.empty()) {
        this->activeItemKey = filtered.front()->key;
    }

    struct JumpCtx {
        SidebarAnnotationsPage* self;
        std::string key;
        size_t pageIdx;
        double targetX;
        double targetY;
        XojPdfRectangle pulseRect;
        bool openMarkup;
        bool openNote;
    };
    struct DeleteCtx {
        SidebarAnnotationsPage* self;
        size_t pageIdx;
        std::string id;
        bool isNote;
    };

    auto connectJump = [](GtkWidget* btn, JumpCtx* ctx) {
        auto onJump = +[](GtkButton*, gpointer ptr) {
            auto* c = static_cast<JumpCtx*>(ptr);
            c->self->activeItemKey = c->key;
            if (auto* nav = c->self->control->getNavigationHistory()) {
                nav->recordNavPoint();
            }
            c->self->control->getScrollHandler()->scrollToPage(
                    c->pageIdx, XojPdfRectangle{0.0, std::max(0.0, c->targetY - 36.0), -1.0, c->targetY + 24.0});
            if (MainWindow* win = c->self->control->getWindow()) {
                if (c->pulseRect.x2 > c->pulseRect.x1 && c->pulseRect.y2 > c->pulseRect.y1) {
                    win->flashTargetRect(c->pageIdx, c->pulseRect);
                }
                // Narrow window auto-collapse (keep open if docked translation is pinned)
                if (win->getWindow() && c->self->control->getSidebar() &&
                    !c->self->control->getSidebar()->isDockedTranslationActive()) {
                    const int winW = gtk_widget_get_allocated_width(win->getWindow());
                    const int sbW = c->self->control->getSettings()
                                            ? c->self->control->getSettings()->getSidebarWidth()
                                            : 266;
                    if (winW > 100 && (winW - sbW) < 600) {
                        win->setSidebarVisible(false);
                    }
                }
            }
            if ((c->openMarkup || c->openNote) && c->self->control->getWindow() &&
                c->self->control->getWindow()->getXournal()) {
                struct OpenPopCtx {
                    XournalView* xoj;
                    size_t pageIdx;
                    double x;
                    double y;
                    bool openMarkup;
                };
                auto* oc = new OpenPopCtx{c->self->control->getWindow()->getXournal(), c->pageIdx, c->targetX,
                                          c->targetY, c->openMarkup};
                g_idle_add(
                        +[](gpointer data) -> gboolean {
                            auto* o = static_cast<OpenPopCtx*>(data);
                            if (XojPageView* pv = o->xoj->getViewFor(o->pageIdx)) {
                                if (o->openMarkup) pv->tryOpenTextMarkupAt(o->x, o->y);
                                else pv->tryOpenStickyNoteAt(o->x, o->y);
                            }
                            delete o;
                            return G_SOURCE_REMOVE;
                        },
                        oc);
            } else {
                c->self->rebuildList();
            }
        };
        g_signal_connect_data(
                btn, "clicked", G_CALLBACK(onJump), ctx, [](gpointer p, GClosure*) { delete static_cast<JumpCtx*>(p); },
                GConnectFlags(0));
    };

    auto onDelete = +[](GtkButton*, gpointer ptr) {
        auto* ctx = static_cast<DeleteCtx*>(ptr);
        Document* d = ctx->self->control->getDocument();
        PageRef targetPage;
        if (ctx->isNote) {
            std::optional<PdfStickyNote> prev;
            d->lock();
            if (ctx->pageIdx < d->getPageCount()) {
                targetPage = d->getPage(ctx->pageIdx);
                if (const auto* existing = targetPage->findStickyNoteById(ctx->id)) prev = *existing;
                targetPage->removeStickyNote(ctx->id);
            }
            d->unlock();
            if (targetPage && prev) {
                ctx->self->control->getUndoRedoHandler()->addUndoAction(
                        std::make_unique<StickyNoteUndoAction>(targetPage, prev, std::nullopt, "删除页内便签"));
                targetPage->firePageChanged();
                ctx->self->showUndoBanner("已删除 1 条便签");
            }
        } else {
            std::optional<PdfTextMarkup> prev;
            d->lock();
            if (ctx->pageIdx < d->getPageCount()) {
                targetPage = d->getPage(ctx->pageIdx);
                if (const auto* existing = targetPage->findTextMarkupById(ctx->id)) prev = *existing;
                targetPage->removeTextMarkup(ctx->id);
            }
            d->unlock();
            if (targetPage && prev) {
                ctx->self->control->getUndoRedoHandler()->addUndoAction(
                        std::make_unique<TextMarkupUndoAction>(targetPage, prev, std::nullopt, "删除文本标记"));
                targetPage->firePageChanged();
                ctx->self->showUndoBanner("已删除 1 条文本标记");
            }
        }
        if (ctx->self->control->getWindow() && ctx->self->control->getWindow()->getXournal()) {
            gtk_widget_queue_draw(ctx->self->control->getWindow()->getXournal()->getWidget());
        }
        ctx->self->rebuildList();
    };

    size_t lastPageHeader = std::numeric_limits<size_t>::max();
    const int badgePx = StudioDpi::dp(23.0, this->rootBox);
    const int icoSz = StudioDpi::dp(13.0, this->rootBox);
    const int stripW = StudioDpi::dp(3.0, this->rootBox);

    for (const auto* up: filtered) {
        const auto& u = *up;

        // Page grouping divider ("第 N 页" + thin hairline)
        if (this->sortMode == SortMode::Position && u.pageIdx != lastPageHeader) {
            lastPageHeader = u.pageIdx;
            GtkWidget* pgHdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
            gtk_style_context_add_class(gtk_widget_get_style_context(pgHdr), "annot-page-divider");
            GtkWidget* pgLbl = gtk_label_new(("第 " + std::to_string(u.pageIdx + 1) + " 页").c_str());
            gtk_style_context_add_class(gtk_widget_get_style_context(pgLbl), "annot-page-label");
            GtkWidget* rule = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
            gtk_widget_set_valign(rule, GTK_ALIGN_CENTER);
            gtk_widget_set_hexpand(rule, TRUE);
            gtk_style_context_add_class(gtk_widget_get_style_context(rule), "annot-page-rule");
            gtk_box_pack_start(GTK_BOX(pgHdr), pgLbl, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(pgHdr), rule, TRUE, TRUE, 0);
            gtk_box_pack_start(GTK_BOX(this->listBox), pgHdr, FALSE, FALSE, 0);
        }

        const bool isHot = (u.key == this->activeItemKey);
        GtkWidget* cardBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        gtk_style_context_add_class(gtk_widget_get_style_context(cardBox), "annot-card");
        if (isHot) {
            gtk_style_context_add_class(gtk_widget_get_style_context(cardBox), "hot");
        }

        if (u.kind == UnifiedItem::Kind::Markup) {
            const auto& m = u.markup;
            const uint32_t colRgb = rgbOf(m.color);
            double ax = 24.0, ay = 24.0;
            XojPdfRectangle pr{0, 0, 0, 0};
            if (!m.quads.empty()) {
                pr = {m.quads.front().x1, m.quads.front().y1, m.quads.front().x2, m.quads.front().y2};
                for (const auto& q: m.quads) {
                    pr.x1 = std::min(pr.x1, std::min(q.x1, q.x2));
                    pr.y1 = std::min(pr.y1, std::min(q.y1, q.y2));
                    pr.x2 = std::max(pr.x2, std::max(q.x1, q.x2));
                    pr.y2 = std::max(pr.y2, std::max(q.y1, q.y2));
                }
                ax = (m.quads.front().x1 + m.quads.front().x2) * 0.5;
                ay = (m.quads.front().y1 + m.quads.front().y2) * 0.5;
            }

            GtkWidget* body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
            GtkWidget* hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 7);
            const BadgeKind bk = (m.kind == PdfMarkupKind::Underline) ? BadgeKind::Underline
                                 : (m.kind == PdfMarkupKind::StrikeOut) ? BadgeKind::StrikeOut
                                                                        : BadgeKind::Highlight;
            gtk_box_pack_start(GTK_BOX(hdr), makeTypeBadge(bk, colRgb, badgePx), FALSE, FALSE, 0);
            GtkWidget* typeLbl = gtk_label_new(markupKindLabel(m.kind));
            gtk_style_context_add_class(gtk_widget_get_style_context(typeLbl), "annot-card-type");
            gtk_box_pack_start(GTK_BOX(hdr), typeLbl, FALSE, FALSE, 0);

            const std::string hhmm = extractTimeHHMM(m.modDate);
            if (!hhmm.empty()) {
                GtkWidget* tLbl = gtk_label_new(hhmm.c_str());
                gtk_style_context_add_class(gtk_widget_get_style_context(tLbl), "annot-card-time");
                gtk_box_pack_end(GTK_BOX(hdr), tLbl, FALSE, FALSE, 0);
            }
            gtk_box_pack_start(GTK_BOX(body), hdr, FALSE, FALSE, 0);

            if (!m.quoteText.empty()) {
                GtkWidget* qRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
                gtk_box_pack_start(GTK_BOX(qRow), makeColorAccentStrip(colRgb, stripW), FALSE, FALSE, 0);
                GtkWidget* qLbl = gtk_label_new(m.quoteText.c_str());
                gtk_label_set_xalign(GTK_LABEL(qLbl), 0.0f);
                gtk_label_set_ellipsize(GTK_LABEL(qLbl), PANGO_ELLIPSIZE_END);
                gtk_label_set_lines(GTK_LABEL(qLbl), 3);
                gtk_label_set_line_wrap(GTK_LABEL(qLbl), TRUE);
                gtk_style_context_add_class(gtk_widget_get_style_context(qLbl), "annot-quote");
                gtk_box_pack_start(GTK_BOX(qRow), qLbl, TRUE, TRUE, 0);
                gtk_box_pack_start(GTK_BOX(body), qRow, FALSE, FALSE, 0);
            }
            if (!m.noteText.empty()) {
                GtkWidget* nLbl = gtk_label_new(m.noteText.c_str());
                gtk_label_set_xalign(GTK_LABEL(nLbl), 0.0f);
                gtk_label_set_ellipsize(GTK_LABEL(nLbl), PANGO_ELLIPSIZE_END);
                gtk_label_set_lines(GTK_LABEL(nLbl), 3);
                gtk_label_set_line_wrap(GTK_LABEL(nLbl), TRUE);
                gtk_style_context_add_class(gtk_widget_get_style_context(nLbl), "annot-note-text");
                gtk_box_pack_start(GTK_BOX(body), nLbl, FALSE, FALSE, 0);
            }

            GtkWidget* jumpBtn = gtk_button_new();
            gtk_button_set_relief(GTK_BUTTON(jumpBtn), GTK_RELIEF_NONE);
            gtk_widget_set_can_focus(jumpBtn, FALSE);
            gtk_style_context_add_class(gtk_widget_get_style_context(jumpBtn), "annot-jump-btn");
            gtk_container_add(GTK_CONTAINER(jumpBtn), body);
            connectJump(jumpBtn, new JumpCtx{this, u.key, u.pageIdx, ax, ay, pr, false, false});
            gtk_box_pack_start(GTK_BOX(cardBox), jumpBtn, TRUE, TRUE, 0);

            if (isHot) {
                GtkWidget* actRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
                gtk_widget_set_halign(actRow, GTK_ALIGN_END);
                GtkWidget* btnEdit = gtk_button_new();
                gtk_container_add(GTK_CONTAINER(btnEdit), makeAnnotActionIcon(AnnotGlyph::Edit, icoSz));
                gtk_button_set_relief(GTK_BUTTON(btnEdit), GTK_RELIEF_NONE);
                gtk_widget_set_can_focus(btnEdit, FALSE);
                gtk_widget_set_tooltip_text(btnEdit, "定位并编辑");
                gtk_style_context_add_class(gtk_widget_get_style_context(btnEdit), "sidebar-annot-act");
                connectJump(btnEdit, new JumpCtx{this, u.key, u.pageIdx, ax, ay, pr, true, false});

                GtkWidget* btnDel = gtk_button_new();
                gtk_container_add(GTK_CONTAINER(btnDel), makeAnnotActionIcon(AnnotGlyph::Delete, icoSz));
                gtk_button_set_relief(GTK_BUTTON(btnDel), GTK_RELIEF_NONE);
                gtk_widget_set_can_focus(btnDel, FALSE);
                gtk_widget_set_tooltip_text(btnDel, "删除");
                gtk_style_context_add_class(gtk_widget_get_style_context(btnDel), "sidebar-annot-del");
                g_signal_connect_data(
                        btnDel, "clicked", G_CALLBACK(onDelete), new DeleteCtx{this, u.pageIdx, m.id, false},
                        [](gpointer p, GClosure*) { delete static_cast<DeleteCtx*>(p); }, GConnectFlags(0));
                gtk_box_pack_start(GTK_BOX(actRow), btnEdit, FALSE, FALSE, 0);
                gtk_box_pack_start(GTK_BOX(actRow), btnDel, FALSE, FALSE, 0);
                gtk_box_pack_start(GTK_BOX(cardBox), actRow, FALSE, FALSE, 0);
            }
        } else if (u.kind == UnifiedItem::Kind::Note) {
            const auto& note = u.note;
            const uint32_t colRgb = rgbOf(note.color);
            const XojPdfRectangle pr{note.x, note.y, note.x + 22.0, note.y + 22.0};

            GtkWidget* body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
            GtkWidget* hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 7);
            const BadgeKind bk = note.isTranslationNote ? BadgeKind::TransNote : BadgeKind::Note;
            gtk_box_pack_start(GTK_BOX(hdr), makeTypeBadge(bk, colRgb, badgePx), FALSE, FALSE, 0);
            GtkWidget* typeLbl = gtk_label_new(note.isTranslationNote ? "译注" : "便签");
            gtk_style_context_add_class(gtk_widget_get_style_context(typeLbl), "annot-card-type");
            gtk_box_pack_start(GTK_BOX(hdr), typeLbl, FALSE, FALSE, 0);

            const std::string hhmm = extractTimeHHMM(note.modDate);
            if (!hhmm.empty()) {
                GtkWidget* tLbl = gtk_label_new(hhmm.c_str());
                gtk_style_context_add_class(gtk_widget_get_style_context(tLbl), "annot-card-time");
                gtk_box_pack_end(GTK_BOX(hdr), tLbl, FALSE, FALSE, 0);
            }
            gtk_box_pack_start(GTK_BOX(body), hdr, FALSE, FALSE, 0);

            if (!note.quoteText.empty()) {
                GtkWidget* qRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
                gtk_box_pack_start(GTK_BOX(qRow), makeColorAccentStrip(colRgb, stripW), FALSE, FALSE, 0);
                GtkWidget* qLbl = gtk_label_new(note.quoteText.c_str());
                gtk_label_set_xalign(GTK_LABEL(qLbl), 0.0f);
                gtk_label_set_ellipsize(GTK_LABEL(qLbl), PANGO_ELLIPSIZE_END);
                gtk_label_set_lines(GTK_LABEL(qLbl), 2);
                gtk_label_set_line_wrap(GTK_LABEL(qLbl), TRUE);
                gtk_style_context_add_class(gtk_widget_get_style_context(qLbl), "annot-quote");
                gtk_box_pack_start(GTK_BOX(qRow), qLbl, TRUE, TRUE, 0);
                gtk_box_pack_start(GTK_BOX(body), qRow, FALSE, FALSE, 0);
            }
            GtkWidget* nLbl = gtk_label_new(note.noteText.empty() ? "（空便签）" : note.noteText.c_str());
            gtk_label_set_xalign(GTK_LABEL(nLbl), 0.0f);
            gtk_label_set_ellipsize(GTK_LABEL(nLbl), PANGO_ELLIPSIZE_END);
            gtk_label_set_lines(GTK_LABEL(nLbl), 4);
            gtk_label_set_line_wrap(GTK_LABEL(nLbl), TRUE);
            gtk_style_context_add_class(gtk_widget_get_style_context(nLbl), "annot-note-text");
            gtk_box_pack_start(GTK_BOX(body), nLbl, FALSE, FALSE, 0);

            GtkWidget* jumpBtn = gtk_button_new();
            gtk_button_set_relief(GTK_BUTTON(jumpBtn), GTK_RELIEF_NONE);
            gtk_widget_set_can_focus(jumpBtn, FALSE);
            gtk_style_context_add_class(gtk_widget_get_style_context(jumpBtn), "annot-jump-btn");
            gtk_container_add(GTK_CONTAINER(jumpBtn), body);
            connectJump(jumpBtn, new JumpCtx{this, u.key, u.pageIdx, note.x + 8.0, note.y + 8.0, pr, false, false});
            gtk_box_pack_start(GTK_BOX(cardBox), jumpBtn, TRUE, TRUE, 0);

            if (isHot) {
                GtkWidget* actRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
                gtk_widget_set_halign(actRow, GTK_ALIGN_END);
                GtkWidget* btnEdit = gtk_button_new();
                gtk_container_add(GTK_CONTAINER(btnEdit), makeAnnotActionIcon(AnnotGlyph::Edit, icoSz));
                gtk_button_set_relief(GTK_BUTTON(btnEdit), GTK_RELIEF_NONE);
                gtk_widget_set_can_focus(btnEdit, FALSE);
                gtk_widget_set_tooltip_text(btnEdit, "定位并编辑");
                gtk_style_context_add_class(gtk_widget_get_style_context(btnEdit), "sidebar-annot-act");
                connectJump(btnEdit, new JumpCtx{this, u.key, u.pageIdx, note.x + 8.0, note.y + 8.0, pr, false, true});

                GtkWidget* btnDel = gtk_button_new();
                gtk_container_add(GTK_CONTAINER(btnDel), makeAnnotActionIcon(AnnotGlyph::Delete, icoSz));
                gtk_button_set_relief(GTK_BUTTON(btnDel), GTK_RELIEF_NONE);
                gtk_widget_set_can_focus(btnDel, FALSE);
                gtk_widget_set_tooltip_text(btnDel, "删除");
                gtk_style_context_add_class(gtk_widget_get_style_context(btnDel), "sidebar-annot-del");
                g_signal_connect_data(
                        btnDel, "clicked", G_CALLBACK(onDelete), new DeleteCtx{this, u.pageIdx, note.id, true},
                        [](gpointer p, GClosure*) { delete static_cast<DeleteCtx*>(p); }, GConnectFlags(0));
                gtk_box_pack_start(GTK_BOX(actRow), btnEdit, FALSE, FALSE, 0);
                gtk_box_pack_start(GTK_BOX(actRow), btnDel, FALSE, FALSE, 0);
                gtk_box_pack_start(GTK_BOX(cardBox), actRow, FALSE, FALSE, 0);
            }
        } else {
            // Real freehand ink cluster card with Cairo vector thumbnail!
            const auto& cl = u.ink;
            const XojPdfRectangle pr{cl.x1, cl.y1, cl.x2, cl.y2};

            GtkWidget* body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
            GtkWidget* hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 7);
            gtk_box_pack_start(GTK_BOX(hdr), makeTypeBadge(BadgeKind::Ink, 0x295FCFU, badgePx), FALSE, FALSE, 0);
            GtkWidget* typeLbl = gtk_label_new("手写");
            gtk_style_context_add_class(gtk_widget_get_style_context(typeLbl), "annot-card-type");
            gtk_box_pack_start(GTK_BOX(hdr), typeLbl, FALSE, FALSE, 0);

            GtkWidget* cntLbl = gtk_label_new((std::to_string(cl.strokeCount) + " 笔").c_str());
            gtk_style_context_add_class(gtk_widget_get_style_context(cntLbl), "annot-card-time");
            gtk_box_pack_end(GTK_BOX(hdr), cntLbl, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(body), hdr, FALSE, FALSE, 0);

            GtkWidget* thumbFrame = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
            gtk_style_context_add_class(gtk_widget_get_style_context(thumbFrame), "annot-ink-thumb");
            gtk_box_pack_start(GTK_BOX(thumbFrame), makeInkThumbnailWidget(cl, 196, 52), TRUE, TRUE, 0);
            gtk_box_pack_start(GTK_BOX(body), thumbFrame, FALSE, FALSE, 0);

            GtkWidget* jumpBtn = gtk_button_new();
            gtk_button_set_relief(GTK_BUTTON(jumpBtn), GTK_RELIEF_NONE);
            gtk_widget_set_can_focus(jumpBtn, FALSE);
            gtk_style_context_add_class(gtk_widget_get_style_context(jumpBtn), "annot-jump-btn");
            gtk_container_add(GTK_CONTAINER(jumpBtn), body);
            connectJump(jumpBtn,
                        new JumpCtx{this, u.key, u.pageIdx, (cl.x1 + cl.x2) * 0.5, cl.y1, pr, false, false});
            gtk_box_pack_start(GTK_BOX(cardBox), jumpBtn, TRUE, TRUE, 0);
        }

        gtk_box_pack_start(GTK_BOX(this->listBox), cardBox, FALSE, FALSE, 0);
    }

    if (filtered.empty()) {
        GtkWidget* emptyLbl = gtk_label_new(items.empty() ? "暂无批注\n划词高亮、便签或手写将自动汇聚于此"
                                                          : "当前筛选条件下暂无匹配批注");
        gtk_label_set_justify(GTK_LABEL(emptyLbl), GTK_JUSTIFY_CENTER);
        gtk_widget_set_margin_top(emptyLbl, 28);
        gtk_style_context_add_class(gtk_widget_get_style_context(emptyLbl), "sidebar-annot-empty");
        gtk_box_pack_start(GTK_BOX(this->listBox), emptyLbl, FALSE, FALSE, 0);
    }

    gtk_widget_show_all(this->listBox);
}
