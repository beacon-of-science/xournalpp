#include "ModernDialogStyler.h"

#include "gui/DpiScale.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include <pango/pango.h>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <gdk/gdkwin32.h>
#ifdef DELETE
#undef DELETE
#endif
#ifdef ERROR
#undef ERROR
#endif
#endif

namespace {
#ifdef _WIN32
void syncDialogDwmChrome(GtkWidget* win, bool dark) {
    if (!win || !gtk_widget_get_realized(win)) {
        return;
    }
    GdkWindow* gdkWin = gtk_widget_get_window(win);
    if (!gdkWin || !GDK_IS_WIN32_WINDOW(gdkWin)) {
        return;
    }
    HWND hwnd = gdk_win32_window_get_impl_hwnd(gdkWin);
    if (!hwnd) {
        return;
    }
    HMODULE dwmapi = GetModuleHandleW(L"dwmapi.dll");
    if (!dwmapi) {
        dwmapi = LoadLibraryW(L"dwmapi.dll");
    }
    if (!dwmapi) {
        return;
    }
    using DwmSetWindowAttributeFn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
    auto setAttr = reinterpret_cast<DwmSetWindowAttributeFn>(GetProcAddress(dwmapi, "DwmSetWindowAttribute"));
    if (!setAttr) {
        return;
    }
    BOOL useDark = dark ? TRUE : FALSE;
    if (FAILED(setAttr(hwnd, 20, &useDark, sizeof(useDark)))) {
        setAttr(hwnd, 19, &useDark, sizeof(useDark));
    }
    DWORD roundPref = 2;  // DWMWCP_ROUND
    setAttr(hwnd, 33, &roundPref, sizeof(roundPref));
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
}
#endif

bool detectDarkMode(GtkWindow* parent) {
    if (parent && gtk_style_context_has_class(gtk_widget_get_style_context(GTK_WIDGET(parent)), "darkMode")) {
        return true;
    }
    if (GtkSettings* gs = gtk_settings_get_default()) {
        gboolean preferDark = FALSE;
        g_object_get(gs, "gtk-application-prefer-dark-theme", &preferDark, nullptr);
        if (preferDark) {
            return true;
        }
    }
    return false;
}

std::string stripItalicTags(const std::string& input, bool& hadItalic) {
    std::string out = input;
    auto replaceAll = [&](const std::string& from, const std::string& to) {
        size_t pos = 0;
        while ((pos = out.find(from, pos)) != std::string::npos) {
            out.replace(pos, from.size(), to);
            pos += to.size();
            hadItalic = true;
        }
    };
    replaceAll("<i>", "");
    replaceAll("</i>", "");
    replaceAll("<span style=\"italic\">", "<span>");
    replaceAll("<span font_style=\"italic\">", "<span>");
    return out;
}

void normalizeLabelStyle(GtkLabel* label) {
    if (!label) {
        return;
    }
    const char* rawText = gtk_label_get_label(label);
    std::string txt = rawText ? rawText : "";
    bool hadItalic = false;

    if (gtk_label_get_use_markup(label) && !txt.empty()) {
        std::string cleaned = stripItalicTags(txt, hadItalic);
        if (hadItalic) {
            gtk_label_set_markup(label, cleaned.c_str());
        }
    }

    if (PangoAttrList* attrs = gtk_label_get_attributes(label)) {
        PangoAttrList* copy = pango_attr_list_copy(attrs);
        PangoAttrIterator* it = pango_attr_list_get_iterator(copy);
        if (it) {
            do {
                if (PangoAttribute* styleAttr = pango_attr_iterator_get(it, PANGO_ATTR_STYLE)) {
                    auto* intAttr = reinterpret_cast<PangoAttrInt*>(styleAttr);
                    if (intAttr->value == PANGO_STYLE_ITALIC || intAttr->value == PANGO_STYLE_OBLIQUE) {
                        hadItalic = true;
                        intAttr->value = PANGO_STYLE_NORMAL;
                    }
                }
            } while (pango_attr_iterator_next(it));
            pango_attr_iterator_destroy(it);
        }
        if (hadItalic) {
            gtk_label_set_attributes(label, copy);
        }
        pango_attr_list_unref(copy);
    }

    if (hadItalic) {
        gtk_style_context_add_class(gtk_widget_get_style_context(GTK_WIDGET(label)), "studio-setting-hint");
        gtk_label_set_line_wrap(label, TRUE);
    } else if (txt.find("(this may not work") != std::string::npos || txt.size() > 72) {
        // Soften dense prose helper labels without touching concise control labels
        gtk_style_context_add_class(gtk_widget_get_style_context(GTK_WIDGET(label)), "studio-setting-hint");
    }
}

void styleActionButton(GtkButton* btn, GtkDialog* dialog) {
    if (!btn) {
        return;
    }
    gtk_widget_set_can_focus(GTK_WIDGET(btn), TRUE);
    const char* rawLabel = gtk_button_get_label(btn);
    std::string label = rawLabel ? rawLabel : "";

    // Strip legacy stock dialog-ok / dialog-cancel icons on primary/secondary buttons
    auto stripIfMatch = [&](std::initializer_list<const char*> variants, const char* canonical) -> bool {
        for (const char* v: variants) {
            if (label == v) {
                gtk_button_set_image(btn, nullptr);
                gtk_button_set_always_show_image(btn, FALSE);
                if (canonical && label != canonical) {
                    gtk_button_set_label(btn, canonical);
                    label = canonical;
                }
                return true;
            }
        }
        return false;
    };
    if (!stripIfMatch({"Ok", "OK", "_OK", "_Ok", "确定", "确定(_O)", "_确定"}, "确定") &&
        !stripIfMatch({"Cancel", "_Cancel", "取消", "取消(_C)", "_取消"}, "取消") &&
        !stripIfMatch({"Close", "_Close", "关闭", "关闭(_C)", "_关闭"}, "关闭") &&
        !stripIfMatch({"Apply", "_Apply", "应用", "应用(_A)"}, "应用")) {
        stripIfMatch({"Save", "_Save", "保存", "保存(_S)"}, "保存");
    }

    GtkStyleContext* ctx = gtk_widget_get_style_context(GTK_WIDGET(btn));
    if (gtk_style_context_has_class(ctx, "dialog-btn-primary") ||
        gtk_style_context_has_class(ctx, "dialog-btn-secondary") ||
        gtk_style_context_has_class(ctx, "dialog-btn-danger")) {
        return;
    }

    int resp = GTK_RESPONSE_NONE;
    if (dialog) {
        resp = gtk_dialog_get_response_for_widget(dialog, GTK_WIDGET(btn));
    }
    const char* name = gtk_widget_get_name(GTK_WIDGET(btn));
    std::string wname = name ? name : "";

    const bool isDanger = label.find("删除") != std::string::npos || label.find("不保存") != std::string::npos ||
                          label.find("Delete") != std::string::npos || label.find("Discard") != std::string::npos;
    const bool isPrimary = !isDanger && (label == "确定" || label == "保存" || label == "导出" || label == "应用" ||
                                         label == "替换" || label == "Export" || label == "Save" || label == "Apply" ||
                                         wname == "btOk" || resp == GTK_RESPONSE_OK || resp == GTK_RESPONSE_YES ||
                                         resp == GTK_RESPONSE_ACCEPT);
    if (isDanger) {
        gtk_style_context_add_class(ctx, "dialog-btn-danger");
    } else if (isPrimary) {
        gtk_style_context_add_class(ctx, "dialog-btn-primary");
    } else {
        gtk_style_context_add_class(ctx, "dialog-btn-secondary");
    }
}

bool isStandaloneActionButton(GtkWidget* w, GtkDialog* dialog) {
    if (!GTK_IS_BUTTON(w)) {
        return false;
    }
    GtkWidget* parent = gtk_widget_get_parent(w);
    if (!parent || !GTK_IS_BOX(parent) ||
        gtk_orientable_get_orientation(GTK_ORIENTABLE(parent)) != GTK_ORIENTATION_VERTICAL) {
        return false;
    }
    const char* name = gtk_widget_get_name(w);
    if (name && (std::strcmp(name, "closebutton") == 0 || std::strcmp(name, "btClose") == 0 ||
                 std::strcmp(name, "btOk") == 0)) {
        return true;
    }
    if (dialog && gtk_dialog_get_response_for_widget(dialog, w) != GTK_RESPONSE_NONE) {
        return true;
    }
    return false;
}

bool containsPrefsLeftNotebook(GtkWidget* w) {
    if (!w) {
        return false;
    }
    if (GTK_IS_NOTEBOOK(w) && gtk_notebook_get_tab_pos(GTK_NOTEBOOK(w)) == GTK_POS_LEFT &&
        gtk_notebook_get_n_pages(GTK_NOTEBOOK(w)) >= 8) {
        return true;
    }
    if (GTK_IS_CONTAINER(w)) {
        GList* children = gtk_container_get_children(GTK_CONTAINER(w));
        for (GList* it = children; it != nullptr; it = it->next) {
            if (containsPrefsLeftNotebook(GTK_WIDGET(it->data))) {
                g_list_free(children);
                return true;
            }
        }
        g_list_free(children);
    }
    return false;
}

void relaxScrolledMinWidth(GtkWidget* w) {
    if (!w) {
        return;
    }
    if (GTK_IS_SCROLLED_WINDOW(w)) {
        auto* sw = GTK_SCROLLED_WINDOW(w);
        if (gtk_scrolled_window_get_min_content_width(sw) > 760) {
            gtk_scrolled_window_set_min_content_width(sw, 760);
        }
    }
    if (GTK_IS_CONTAINER(w)) {
        GList* children = gtk_container_get_children(GTK_CONTAINER(w));
        for (GList* it = children; it != nullptr; it = it->next) {
            relaxScrolledMinWidth(GTK_WIDGET(it->data));
        }
        g_list_free(children);
    }
}

void styleActionBar(GtkBox* box, GtkDialog* dialog) {
    if (!box) {
        return;
    }
    GtkStyleContext* ctx = gtk_widget_get_style_context(GTK_WIDGET(box));
    gtk_style_context_remove_class(ctx, "linked");
    gtk_style_context_add_class(ctx, "studio-dialog-actionbar");
    gtk_box_set_homogeneous(box, FALSE);
    gtk_box_set_spacing(box, 12);
    gtk_widget_set_margin_top(GTK_WIDGET(box), 14);
    gtk_widget_set_margin_bottom(GTK_WIDGET(box), 2);
    if (GTK_IS_BUTTON_BOX(box)) {
        gtk_button_box_set_layout(GTK_BUTTON_BOX(box), GTK_BUTTONBOX_END);
    }

    GList* children = gtk_container_get_children(GTK_CONTAINER(box));
    for (GList* it = children; it != nullptr; it = it->next) {
        if (GTK_IS_BUTTON(it->data)) {
            styleActionButton(GTK_BUTTON(it->data), dialog);
        }
    }
    g_list_free(children);
}

bool isButtonBarBox(GtkWidget* w) {
    if (!GTK_IS_BOX(w) || gtk_orientable_get_orientation(GTK_ORIENTABLE(w)) != GTK_ORIENTATION_HORIZONTAL) {
        return false;
    }
    const char* name = gtk_widget_get_name(w);
    if (name && (std::strcmp(name, "buttonBox") == 0 || std::strcmp(name, "dialog-action-area") == 0)) {
        return true;
    }
    if (gtk_style_context_has_class(gtk_widget_get_style_context(w), "dialog-action-area")) {
        return true;
    }
    GList* children = gtk_container_get_children(GTK_CONTAINER(w));
    int btnCount = 0;
    bool allButtons = true;
    bool hasOkOrCancel = false;
    for (GList* it = children; it != nullptr; it = it->next) {
        if (!GTK_IS_BUTTON(it->data)) {
            allButtons = false;
            break;
        }
        btnCount++;
        const char* lbl = gtk_button_get_label(GTK_BUTTON(it->data));
        if (lbl) {
            std::string s(lbl);
            if (s == "Ok" || s == "OK" || s == "_OK" || s == "_Ok" || s == "Cancel" || s == "_Cancel" ||
                s == "Close" || s == "_Close" || s == "确定" || s == "确定(_O)" || s == "取消" ||
                s == "取消(_C)" || s == "关闭" || s == "关闭(_C)" || s == "Export" || s == "Save") {
                hasOkOrCancel = true;
            }
        }
    }
    g_list_free(children);
    return allButtons && btnCount >= 1 && btnCount <= 4 && hasOkOrCancel;
}

void enhancePrefsNotebook(GtkNotebook* nb) {
    if (!nb) {
        return;
    }
    GtkStyleContext* nbCtx = gtk_widget_get_style_context(GTK_WIDGET(nb));
    if (gtk_notebook_get_tab_pos(nb) == GTK_POS_LEFT) {
        gtk_style_context_add_class(nbCtx, "studio-prefs-notebook");
    } else {
        gtk_style_context_add_class(nbCtx, "studio-top-notebook");
    }
    gtk_notebook_set_show_border(nb, FALSE);

    const int nPages = gtk_notebook_get_n_pages(nb);
    if (gtk_notebook_get_tab_pos(nb) == GTK_POS_LEFT) {
        const std::pair<const char*, const char*> tabLabels[] = {
                {"Load / Save", "加载与保存"}, {"加载/保存", "加载与保存"},
                {"Input System", "输入系统"},  {"输入系统", "输入系统"},
                {"Mouse", "鼠标"},             {"Stylus", "手写笔"},
                {"触控笔", "手写笔"},          {"Touchscreen", "触控屏"},
                {"触摸屏", "触控屏"},          {"View", "外观与视图"},
                {"视图", "外观与视图"},        {"Zoom", "缩放"},
                {"Drawing Area", "画布与纸张"}, {"绘图区域", "画布与纸张"},
                {"Tools", "工具"},             {"Audio Recording", "音频录制"},
                {"音频录音", "音频录制"},      {"LaTeX", "LaTeX 公式"},
                {"Language", "语言"},          {"Palette", "调色板"}};
        for (int i = 0; i < nPages; ++i) {
            GtkWidget* page = gtk_notebook_get_nth_page(nb, i);
            GtkWidget* tabLabel = gtk_notebook_get_tab_label(nb, page);
            if (GTK_IS_LABEL(tabLabel)) {
                const char* txt = gtk_label_get_text(GTK_LABEL(tabLabel));
                if (txt) {
                    for (const auto& kv: tabLabels) {
                        if (std::strcmp(txt, kv.first) == 0) {
                            gtk_label_set_text(GTK_LABEL(tabLabel), kv.second);
                            break;
                        }
                    }
                }
                gtk_label_set_xalign(GTK_LABEL(tabLabel), 0.0f);
                gtk_widget_set_size_request(tabLabel, StudioDpi::dp(102.0, GTK_WIDGET(nb)), -1);
                gtk_style_context_add_class(gtk_widget_get_style_context(tabLabel), "studio-prefs-tab-label");
            }
            if (page && gtk_widget_get_margin_start(page) < StudioDpi::dp(11.0, GTK_WIDGET(nb))) {
                const int mh = StudioDpi::dp(13.0, GTK_WIDGET(nb));
                const int mv = StudioDpi::dp(10.0, GTK_WIDGET(nb));
                gtk_widget_set_margin_start(page, mh);
                gtk_widget_set_margin_end(page, mh);
                gtk_widget_set_margin_top(page, mv);
                gtk_widget_set_margin_bottom(page, mv);
            }
        }
    }
}

void walkAndStyle(GtkWidget* w, GtkDialog* dialog) {
    if (!w) {
        return;
    }

    if (GTK_IS_NOTEBOOK(w)) {
        enhancePrefsNotebook(GTK_NOTEBOOK(w));
    } else if (GTK_IS_FRAME(w)) {
        gtk_frame_set_shadow_type(GTK_FRAME(w), GTK_SHADOW_NONE);
        GtkStyleContext* fCtx = gtk_widget_get_style_context(w);
        gtk_style_context_add_class(fCtx, "studio-section-card");
        if (GtkWidget* lw = gtk_frame_get_label_widget(GTK_FRAME(w))) {
            gtk_style_context_add_class(gtk_widget_get_style_context(lw), "studio-section-title");
            if (GTK_IS_LABEL(lw)) {
                gtk_widget_set_margin_bottom(lw, 6);
            }
        }
        if (GtkWidget* child = gtk_bin_get_child(GTK_BIN(w))) {
            if (gtk_widget_get_margin_start(child) < 14) {
                gtk_widget_set_margin_start(child, 14);
                gtk_widget_set_margin_end(child, 14);
                gtk_widget_set_margin_top(child, 12);
                gtk_widget_set_margin_bottom(child, 14);
            }
        }
    } else if (GTK_IS_GRID(w)) {
        if (gtk_grid_get_row_spacing(GTK_GRID(w)) < 10) {
            gtk_grid_set_row_spacing(GTK_GRID(w), 12);
        }
        if (gtk_grid_get_column_spacing(GTK_GRID(w)) < 14) {
            gtk_grid_set_column_spacing(GTK_GRID(w), 16);
        }
    } else if (GTK_IS_LABEL(w)) {
        normalizeLabelStyle(GTK_LABEL(w));
    } else if (isButtonBarBox(w)) {
        styleActionBar(GTK_BOX(w), dialog);
        return;
    } else if (isStandaloneActionButton(w, dialog)) {
        styleActionButton(GTK_BUTTON(w), dialog);
        gtk_style_context_add_class(gtk_widget_get_style_context(w), "studio-standalone-action-btn");
        gtk_widget_set_halign(w, GTK_ALIGN_END);
        gtk_widget_set_margin_top(w, 10);
        return;
    }

    if (GTK_IS_CONTAINER(w)) {
        GList* children = gtk_container_get_children(GTK_CONTAINER(w));
        for (GList* it = children; it != nullptr; it = it->next) {
            walkAndStyle(GTK_WIDGET(it->data), dialog);
        }
        g_list_free(children);
    }
}

void localizeWindowTitleIfKnown(GtkWindow* win) {
    const char* rawTitle = gtk_window_get_title(win);
    if (!rawTitle) {
        return;
    }
    std::string t(rawTitle);
    if (t == "Settings" || t == "Xournal++ Preferences" || t == "Xournal++ 首选项") {
        gtk_window_set_title(win, "偏好设置");
    } else if (t == "About Xournal++" || t == "关于Xournal++") {
        gtk_window_set_title(win, "关于 Xournal++");
    } else if (t == "Configure new page template" || t == "Page Template") {
        gtk_window_set_title(win, "页面模板设置");
    } else if (t == "Page Format" || t == "Paper Format" || t == "纸张格式") {
        gtk_window_set_title(win, "纸张格式与尺寸");
    } else if (t == "Export PDF" || t == "Export") {
        gtk_window_set_title(win, "导出文档");
    } else if (t == "Manage Toolbars" || t == "Manage Toolbar") {
        gtk_window_set_title(win, "管理工具栏");
    } else if (t == "Customize Toolbar" || t == "Customize Toolbars") {
        gtk_window_set_title(win, "自定义工具栏");
    } else if (t == "Plugins" || t == "Plugin Manager") {
        gtk_window_set_title(win, "插件管理");
    } else if (t == "Go to Page" || t == "Go to page") {
        gtk_window_set_title(win, "跳转到页面");
    } else if (t == "Rename Layer" || t == "Rename selected layer") {
        gtk_window_set_title(win, "重命名图层");
    } else if (t == "Select opacity" || t == "Opacity settings") {
        gtk_window_set_title(win, "调整不透明度");
    } else if (t == "Known devices") {
        gtk_window_set_title(win, "输入设备列表");
    } else if (t == "Insert Latex" || t == "Edit LaTeX") {
        gtk_window_set_title(win, "编辑 LaTeX 公式");
    } else if (t == "Manage Links" || t == "Edit Link") {
        gtk_window_set_title(win, "编辑链接");
    } else if (t == "Select font") {
        gtk_window_set_title(win, "选择字体");
    } else if (t == "Select color") {
        gtk_window_set_title(win, "选择颜色");
    }
}
}  // namespace

void ModernDialogStyler::apply(GtkWindow* win, GtkWindow* parent) {
    if (!win || !GTK_IS_WINDOW(win)) {
        return;
    }

    // Never touch native file chooser dialogs
    if (GTK_IS_FILE_CHOOSER_DIALOG(win)) {
        return;
    }

    const bool dark = detectDarkMode(parent);
    GtkStyleContext* ctx = gtk_widget_get_style_context(GTK_WIDGET(win));
    gtk_style_context_add_class(ctx, "modern-studio-dialog");
    if (dark) {
        gtk_style_context_add_class(ctx, "darkMode");
    } else {
        gtk_style_context_remove_class(ctx, "darkMode");
    }

#ifdef _WIN32
    if (gtk_widget_get_realized(GTK_WIDGET(win))) {
        syncDialogDwmChrome(GTK_WIDGET(win), dark);
    }
#endif

    if (g_object_get_data(G_OBJECT(win), "studio-dialog-styled") != nullptr) {
        return;
    }
    g_object_set_data(G_OBJECT(win), "studio-dialog-styled", GINT_TO_POINTER(1));

    // Replace legacy Glade icon-name (e.g. yellow lightbulb on about.glade) with default Studio app icon
    gtk_window_set_icon_name(win, nullptr);
    if (GList* defIcons = gtk_window_get_default_icon_list()) {
        gtk_window_set_icon_list(win, defIcons);
        g_list_free(defIcons);
    }

#ifdef _WIN32
    g_signal_connect_after(win, "realize",
                           G_CALLBACK(+[](GtkWidget* w, gpointer darkPtr) {
                               syncDialogDwmChrome(w, darkPtr != nullptr);
                           }),
                           dark ? reinterpret_cast<gpointer>(1) : nullptr);
#endif

    localizeWindowTitleIfKnown(win);

    GtkWidget* rootChild = gtk_bin_get_child(GTK_BIN(win));
    const char* title = gtk_window_get_title(win);
    const std::string titleStr = title ? title : "";
    const bool isPrefs = (titleStr == "偏好设置" || titleStr.find("Preferences") != std::string::npos ||
                          titleStr.find("首选项") != std::string::npos || containsPrefsLeftNotebook(rootChild));
    const bool isAbout = (titleStr.find("关于") != std::string::npos || titleStr.find("About") != std::string::npos);
    const bool isCustomize = (titleStr == "自定义工具栏" || titleStr.find("Customize Toolbar") != std::string::npos);

    if (isPrefs) {
        gtk_window_set_title(win, "偏好设置");
        if (rootChild) {
            relaxScrolledMinWidth(rootChild);
        }
        GtkWidget* dpiRef = parent ? GTK_WIDGET(parent) : GTK_WIDGET(win);
        gtk_widget_set_size_request(GTK_WIDGET(win), StudioDpi::dp(750.0, dpiRef), StudioDpi::dp(490.0, dpiRef));
        gtk_window_set_default_size(win, StudioDpi::dp(800.0, dpiRef), StudioDpi::dp(540.0, dpiRef));
        gtk_window_set_resizable(win, TRUE);
        gtk_style_context_add_class(ctx, "studio-prefs-window");
    } else if (isAbout) {
        GtkWidget* dpiRef = parent ? GTK_WIDGET(parent) : GTK_WIDGET(win);
        gtk_window_set_default_size(win, StudioDpi::dp(420.0, dpiRef), StudioDpi::dp(350.0, dpiRef));
        gtk_style_context_add_class(ctx, "studio-about-window");
    } else if (isCustomize) {
        GtkWidget* dpiRef = parent ? GTK_WIDGET(parent) : GTK_WIDGET(win);
        gtk_window_set_default_size(win, StudioDpi::dp(510.0, dpiRef), StudioDpi::dp(380.0, dpiRef));
    }

    if (rootChild) {
        if (gtk_widget_get_margin_start(rootChild) < 16) {
            gtk_widget_set_margin_start(rootChild, isPrefs ? 16 : 22);
            gtk_widget_set_margin_end(rootChild, isPrefs ? 18 : 22);
            gtk_widget_set_margin_top(rootChild, isPrefs ? 14 : 20);
            gtk_widget_set_margin_bottom(rootChild, isPrefs ? 16 : 20);
        }
        walkAndStyle(rootChild, GTK_IS_DIALOG(win) ? GTK_DIALOG(win) : nullptr);
    }
}
