#include "util/XojMsgBox.h"

#include <string>
#include <utility>  // for move

#include <glib-object.h>  // for g_object_set_property, g_value_init, g_valu...
#include <glib.h>         // for g_free, g_markup_escape_text, g_error_free

#include "util/PopupWindowWrapper.h"
#include "util/Util.h"
#include "util/gtk4_helper.h"
#include "util/i18n.h"  // for _, FS, _F
#include "util/raii/CStringWrapper.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <gdk/gdkwin32.h>
#include <shellapi.h>  // for ShellExecute
#ifdef DELETE
#undef DELETE
#endif
#ifdef ERROR
#undef ERROR
#endif
#endif

GtkWindow* defaultWindow = nullptr;
XojMsgBox::CustomSheetHandler g_customSheetHandler = nullptr;
XojMsgBox::PopupStylerFn g_popupWindowStyler = nullptr;

namespace {
#ifdef _WIN32
void syncDialogDarkTitleBar(GtkWidget* dialog, bool dark) {
    if (!dialog || !gtk_widget_get_realized(dialog)) {
        return;
    }
    GdkWindow* gdkWin = gtk_widget_get_window(dialog);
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
}
#endif

void findButtonsAndStyle(GtkDialog* dialog, GtkWidget* container) {
    if (!container || !GTK_IS_CONTAINER(container)) {
        return;
    }
    GList* children = gtk_container_get_children(GTK_CONTAINER(container));
    for (GList* it = children; it != nullptr; it = it->next) {
        GtkWidget* w = GTK_WIDGET(it->data);
        if (GTK_IS_BUTTON(w)) {
            gtk_widget_set_can_focus(w, TRUE);
            const char* rawLabel = gtk_button_get_label(GTK_BUTTON(w));
            std::string label = rawLabel ? rawLabel : "";
            const int response = gtk_dialog_get_response_for_widget(dialog, w);
            GtkStyleContext* ctx = gtk_widget_get_style_context(w);
            const bool isDanger = label.find("不保存") != std::string::npos || label.find("丢弃") != std::string::npos ||
                                  label.find("Discard") != std::string::npos || label.find("删除") != std::string::npos ||
                                  label.find("Delete") != std::string::npos;
            const bool isPrimary = !isDanger && (response == GTK_RESPONSE_OK || response == GTK_RESPONSE_YES ||
                                                 response == GTK_RESPONSE_ACCEPT || response == 1);
            if (isDanger) {
                gtk_style_context_add_class(ctx, "dialog-btn-danger");
                if (GTK_IS_BUTTON_BOX(container)) {
                    gtk_button_box_set_child_secondary(GTK_BUTTON_BOX(container), w, TRUE);
                }
            } else if (isPrimary) {
                gtk_style_context_add_class(ctx, "dialog-btn-primary");
                gtk_dialog_set_default_response(dialog, response);
            } else {
                gtk_style_context_add_class(ctx, "dialog-btn-secondary");
            }
        } else if (GTK_IS_CONTAINER(w)) {
            findButtonsAndStyle(dialog, w);
        }
    }
    g_list_free(children);
}

void applyModernDialogStyling(GtkWidget* dialog, GtkWindow* parent) {
    if (!dialog) {
        return;
    }
    GtkWindow* refWin = parent ? parent : defaultWindow;
    const bool isDark =
            refWin && gtk_style_context_has_class(gtk_widget_get_style_context(GTK_WIDGET(refWin)), "darkMode");

    gtk_window_set_title(GTK_WINDOW(dialog), "Xournal++");
    gtk_window_set_resizable(GTK_WINDOW(dialog), FALSE);
    gtk_window_set_position(GTK_WINDOW(dialog), GTK_WIN_POS_CENTER_ON_PARENT);
    gtk_widget_set_size_request(dialog, 470, -1);

    GtkStyleContext* ctx = gtk_widget_get_style_context(dialog);
    gtk_style_context_add_class(ctx, "modern-msg-dialog");
    if (isDark) {
        gtk_style_context_add_class(ctx, "darkMode");
    }

#ifdef _WIN32
    g_signal_connect_after(dialog, "realize",
                           G_CALLBACK(+[](GtkWidget* w, gpointer darkPtr) {
                               syncDialogDarkTitleBar(w, darkPtr != nullptr);
                           }),
                           isDark ? reinterpret_cast<gpointer>(1) : nullptr);
#endif

    // Detach GTK's "linked" button box style so buttons render as distinct rounded pills with spacing
#ifdef __GNUC__
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif
    GtkWidget* actionArea = gtk_dialog_get_action_area(GTK_DIALOG(dialog));
#ifdef __GNUC__
#pragma GCC diagnostic pop
#endif
    if (actionArea) {
        GtkStyleContext* aaCtx = gtk_widget_get_style_context(actionArea);
        gtk_style_context_remove_class(aaCtx, "linked");
        if (GTK_IS_BOX(actionArea)) {
            gtk_box_set_spacing(GTK_BOX(actionArea), 12);
        }
        if (GTK_IS_BUTTON_BOX(actionArea)) {
            gtk_button_box_set_layout(GTK_BUTTON_BOX(actionArea), GTK_BUTTONBOX_END);
        }
        findButtonsAndStyle(GTK_DIALOG(dialog), actionArea);
    }
}
}  // namespace

XojMsgBox::XojMsgBox(GtkDialog* dialog, xoj::util::move_only_function<void(int)> callback, CallbackPolicy pol):
        window(reinterpret_cast<GtkWindow*>(dialog)), callback(std::move(callback)), policy(pol) {
    this->signalId =
            g_signal_connect(dialog, "response", G_CALLBACK(+[](GtkDialog* dialog, int response, gpointer data) {
                                 auto* self = static_cast<XojMsgBox*>(data);

                                 if (self->policy == IMMEDIATE) {
                                     self->callback(response);
                                 } else {  // POSTPONED
                                     // We sometimes need to call gtk_window_close() before invoking the callback,
                                     // because if the callback pops up another dialog, the first one won't close...
                                     // But since gtk_window_close() triggers the destruction of *self, we first move
                                     // the callback
                                     Util::execInUiThread([cb = std::move(self->callback), r = response]() { cb(r); });
                                 }

                                 // Closing the window causes another "response" signal, which we want to ignore
                                 g_signal_handler_disconnect(dialog, self->signalId);
                                 gtk_window_close(self->getWindow());  // Destroys *self. Beware!
                             }),
                             this);
}


void XojMsgBox::setCustomSheetHandler(CustomSheetHandler handler) { g_customSheetHandler = handler; }

void XojMsgBox::setPopupWindowStyler(PopupStylerFn fn) { g_popupWindowStyler = fn; }

auto XojMsgBox::getPopupWindowStyler() -> PopupStylerFn { return g_popupWindowStyler; }

/**
 * Set window for messages without window
 */
void XojMsgBox::setDefaultWindow(GtkWindow* win) { defaultWindow = win; }

void XojMsgBox::showMarkupMessageToUser(GtkWindow* win, const std::string_view& markupTitle, const std::string& msg,
                                        GtkMessageType type) {
    if (win == nullptr) {
        win = defaultWindow;
    }

    if (g_customSheetHandler != nullptr && type != GTK_MESSAGE_ERROR) {
        std::vector<Button> buttons = {{_("OK"), GTK_RESPONSE_OK}};
        xoj::util::move_only_function<void(int)> noop = [](int) {};
        if (g_customSheetHandler(win, std::string(markupTitle), msg, buttons, noop)) {
            return;
        }
    }

    GtkWidget* dialog = gtk_message_dialog_new_with_markup(win, GTK_DIALOG_MODAL, type, GTK_BUTTONS_OK, nullptr);

    gtk_message_dialog_set_markup(GTK_MESSAGE_DIALOG(dialog), markupTitle.data());

    if (!msg.empty()) {
        gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog), "%s", msg.c_str());
    }

    applyModernDialogStyling(dialog, win);
    xoj::popup::PopupWindowWrapper<XojMsgBox> popup(GTK_DIALOG(dialog));
    popup.show(win);
}

void XojMsgBox::showMessageToUser(GtkWindow* win, const std::string& title, const std::string& msg,
                                  GtkMessageType type) {
    auto escapedTitle = xoj::util::OwnedCString::assumeOwnership(g_markup_escape_text(title.c_str(), -1));
    showMarkupMessageToUser(win, escapedTitle.get(), msg, type);
}

void XojMsgBox::showMessageToUser(GtkWindow* win, const std::string& msg, GtkMessageType type) {
    showMessageToUser(win, msg, std::string(), type);
}

void XojMsgBox::showErrorToUser(GtkWindow* win, const std::string& msg) {
    showMessageToUser(win, msg, GTK_MESSAGE_ERROR);
    g_warning("%s", msg.c_str());
}

void XojMsgBox::askQuestion(GtkWindow* win, const std::string& maintext, const std::string& secondarytext,
                            const std::vector<Button>& buttons, xoj::util::move_only_function<void(int)> callback) {

    auto formattedMsg = xoj::util::OwnedCString::assumeOwnership(g_markup_escape_text(maintext.c_str(), -1));
    askQuestionWithMarkup(win, std::string_view(formattedMsg), secondarytext, buttons, std::move(callback));
}

void XojMsgBox::askQuestionWithMarkup(GtkWindow* win, std::string_view maintext, const std::string& secondarytext,
                                      const std::vector<Button>& buttons,
                                      xoj::util::move_only_function<void(int)> callback) {
    if (win == nullptr) {
        win = defaultWindow;
    }

    if (g_customSheetHandler != nullptr &&
        g_customSheetHandler(win, std::string(maintext), secondarytext, buttons, callback)) {
        return;
    }

    GtkWidget* dialog =
            gtk_message_dialog_new_with_markup(win, GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE, nullptr);

    for (auto& b: buttons) {
        gtk_dialog_add_button(GTK_DIALOG(dialog), b.label.c_str(), b.response);
    }

    gtk_message_dialog_set_markup(GTK_MESSAGE_DIALOG(dialog), maintext.data());

    if (!secondarytext.empty()) {
        gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog), "%s", secondarytext.c_str());
    }

    applyModernDialogStyling(dialog, win);
    xoj::popup::PopupWindowWrapper<XojMsgBox> popup(GTK_DIALOG(dialog), std::move(callback));
    popup.show(win);
}

void XojMsgBox::showErrorAndQuit(std::string& msg, int exitCode) {
    GtkWidget* dialog = gtk_message_dialog_new_with_markup(defaultWindow, GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR,
                                                           GTK_BUTTONS_OK, nullptr);

    gtk_message_dialog_set_markup(GTK_MESSAGE_DIALOG(dialog), msg.c_str());
    applyModernDialogStyling(dialog, defaultWindow);

    // We use a hack to ensure the app does not exit until the user has read the error message and closed the popup
    bool done = false;

    xoj::popup::PopupWindowWrapper<XojMsgBox> popup(GTK_DIALOG(dialog), [&done](int) { done = true; });

    popup.show(defaultWindow);

    while (!done) {
        // Let the main loop run so the popup pops up and can be interacted with
        g_main_context_iteration(g_main_context_default(), true);
    }

    exit(exitCode);
}

void XojMsgBox::showPluginMessage(const std::string& pluginName, const std::string& msg, bool error) {
    auto header = std::string("Xournal++ Plugin «") + pluginName + "»";
    auto escapedHeader = xoj::util::OwnedCString::assumeOwnership(g_markup_escape_text(header.c_str(), -1));
    header = (error ? std::string("<b>Error in </b>") : "") + escapedHeader.get();

    showMarkupMessageToUser(nullptr, header, msg, error ? GTK_MESSAGE_ERROR : GTK_MESSAGE_INFO);
}

auto XojMsgBox::askPluginQuestion(const std::string& pluginName, const std::string& msg,
                                  const std::vector<Button>& buttons, bool error) -> int {
    /*
     * Todo(gtk4): Remove this function entirely.
     */
    std::string header = "<i>Warning: The plugin interface function msgbox() is deprecated and will soon be removed. "
                         "Please adapt your plugin to use the function openDialog() instead</i>\n\n";
    header += (error ? std::string("<b>Error in </b>") : "") + std::string("Xournal++ Plugin «") + pluginName + "»";

    GtkWidget* dialog = gtk_message_dialog_new_with_markup(defaultWindow, GTK_DIALOG_MODAL,
                                                           error ? GTK_MESSAGE_ERROR : GTK_MESSAGE_QUESTION,
                                                           GTK_BUTTONS_NONE, nullptr);

    gtk_message_dialog_set_markup(GTK_MESSAGE_DIALOG(dialog), header.c_str());

    if (defaultWindow != nullptr) {
        gtk_window_set_transient_for(GTK_WINDOW(dialog), defaultWindow);
    }

    GValue val = G_VALUE_INIT;
    g_value_init(&val, G_TYPE_STRING);
    g_value_set_string(&val, msg.c_str());
    g_object_set_property(G_OBJECT(dialog), "secondary-text", &val);
    g_value_unset(&val);

    for (auto& b: buttons) {
        gtk_dialog_add_button(GTK_DIALOG(dialog), b.label.c_str(), b.response);
    }

    applyModernDialogStyling(dialog, defaultWindow);
    int res = gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
    return res;
}

void XojMsgBox::replaceFileQuestion(GtkWindow* win, fs::path file,
                                    xoj::util::move_only_function<void(const fs::path&)> writeTofile) {
    if (!fs::exists(file)) {
        writeTofile(file);
        return;
    }

    GtkWidget* dialog = gtk_message_dialog_new(
            win, GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE, "%s",
            FS(_F("The file {1} already exists! Do you want to replace it?") % file.filename().u8string()).c_str());
    if (win != nullptr) {
        gtk_window_set_transient_for(GTK_WINDOW(dialog), win);
    }
    gtk_dialog_add_button(GTK_DIALOG(dialog), _("Select another name"), GTK_RESPONSE_CANCEL);
    gtk_dialog_add_button(GTK_DIALOG(dialog), _("Replace"), GTK_RESPONSE_OK);

    applyModernDialogStyling(dialog, win);
    xoj::popup::PopupWindowWrapper<XojMsgBox> popup(
            GTK_DIALOG(dialog), [overwrite = std::move(writeTofile), file = std::move(file)](int response) mutable {
                if (response == GTK_RESPONSE_OK) {
                    overwrite(file);
                }
            });
    popup.show(win);
}

constexpr auto* XOJ_HELP = "https://xournalpp.github.io/community/help/";

void XojMsgBox::showHelp(GtkWindow* win) { openURL(win, XOJ_HELP); }

void XojMsgBox::openURL(GtkWindow* win, const char* url) {
#ifdef _WIN32
    // gvfs is not in MSYS repositories, so we can't use gtk_show_uri_on_window.
    // Instead, we use the native API.
    ShellExecute(nullptr, "open", url, nullptr, nullptr, SW_SHOW);
#else
    GError* error = nullptr;
    gtk_show_uri_on_window(win, url, gtk_get_current_event_time(), &error);

    if (error) {
        std::string msg = FS(_F("Unable to open the link: {1}\n{2}") % url % error->message);
        XojMsgBox::showErrorToUser(win, msg);

        g_error_free(error);
    }
#endif
}
