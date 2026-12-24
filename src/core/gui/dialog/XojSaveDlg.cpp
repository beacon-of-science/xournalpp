#include "XojSaveDlg.h"

#include <optional>

#include "control/settings/Settings.h"
#include "util/PathUtil.h"            // for fromGFile, toGFile
#include "util/PopupWindowWrapper.h"  // for PopupWindowWrapper
#include "util/StringUtils.h"         // for toLowerCase
#include "util/Util.h"
#include "util/XojMsgBox.h"
#include "util/gtk4_helper.h"         // for gtk_file_chooser_set_current_folder
#include "util/i18n.h"                // for _
#include "util/raii/GObjectSPtr.h"    // for GObjectSPtr
#include "util/raii/GtkWindowUPtr.h"  // for GtkWindowUPtr

#include "FileChooserFiltersHelper.h"

static fs::path applyDefaultExtension(fs::path p, const char* ext) {
    if (!ext || !*ext) {
        return p;
    }
    const std::string dotExt = std::string(".") + ext;
    Util::clearExtensions(p, dotExt);
    p += dotExt;
    return p;
}

static GtkNativeDialog* makeWindow(Settings* settings, fs::path suggestedPath, const char* windowTitle,
                                   const char* buttonLabel) {
    auto* dialog =
            gtk_file_chooser_native_new(windowTitle, nullptr, GTK_FILE_CHOOSER_ACTION_SAVE, buttonLabel, _("_Cancel"));

#if GTK_MAJOR_VERSION == 3
    // On GTK4, this is enabled by default and can no longer be configured.
    gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(dialog), true);
#endif

    if (!suggestedPath.empty()) {
        fs::path parentDir = suggestedPath.parent_path();
        if (parentDir.empty()) {
            const char* docs = g_get_user_special_dir(G_USER_DIRECTORY_DOCUMENTS);
            const char* fallback = (docs && *docs) ? docs : g_get_home_dir();
            if (fallback && *fallback) {
                parentDir = Util::fromGFilename(fallback);
            }
        }
        if (!parentDir.empty()) {
            gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(dialog), Util::toGFile(parentDir).get(), nullptr);
        }
        gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(dialog),
                                          Util::toGFilename(suggestedPath.filename()).c_str());
    }
    if (settings && !settings->getLastOpenPath().empty()) {
        gtk_file_chooser_add_shortcut_folder(GTK_FILE_CHOOSER(dialog), Util::toGFile(settings->getLastOpenPath()).get(),
                                             nullptr);
    }

    return GTK_NATIVE_DIALOG(dialog);
}

xoj::SaveExportDialog::SaveExportDialog(Settings* settings, fs::path suggestedPath, const char* windowTitle,
                                        const char* buttonLabel,
                                        xoj::util::move_only_function<void(std::optional<fs::path>)> callback):
        window(makeWindow(settings, std::move(suggestedPath), windowTitle, buttonLabel)),
        callback(std::move(callback)) {
    this->signalId = g_signal_connect(
            window.get(), "response", G_CALLBACK(+[](GtkNativeDialog* win, int response, gpointer data) {
                auto* self = static_cast<SaveExportDialog*>(data);
                auto* fc = GTK_FILE_CHOOSER(win);
                if (response == GTK_RESPONSE_ACCEPT) {
                    auto file = Util::fromGFile(
                            xoj::util::GObjectSPtr<GFile>(gtk_file_chooser_get_file(fc), xoj::util::adopt).get());
                    if (!file.empty()) {
                        std::string chosenExt = self->defaultExtension;
                        GtkFileFilter* active = gtk_file_chooser_get_filter(fc);
                        for (const auto& [flt, ext]: self->filterExtensions) {
                            if (flt == active) {
                                chosenExt = ext;
                                break;
                            }
                        }
                        const std::string lowerChosen = StringUtils::toLowerCase(chosenExt);
                        if (!lowerChosen.empty()) {
                            if (lowerChosen == "pdf") {
                                if (!Util::hasPdfFileExt(file) && !Util::hasXournalFileExt(file)) {
                                    file += ".pdf";
                                }
                            } else if (lowerChosen == "xopp") {
                                if (!Util::hasXournalFileExt(file)) {
                                    file += ".xopp";
                                }
                            } else {
                                const std::string dotExt = "." + lowerChosen;
                                if (StringUtils::toLowerCase(file.extension().string()) != dotExt) {
                                    file += dotExt;
                                }
                            }
                        }
                    }
                    self->callback(file);
                } else {
                    self->callback(std::nullopt);
                }
                delete self;
            }),
            this);
}

GtkFileFilter* xoj::SaveExportDialog::registerFilter(const FileType& ft, bool setActive) {
    GtkFileFilter* filter = xoj::addFilterForFile(getFileChooser(), ft);
    this->filterExtensions.emplace_back(filter, ft.extension ? ft.extension : "");
    if (setActive) {
        gtk_file_chooser_set_filter(getFileChooser(), filter);
        this->defaultExtension = ft.extension ? ft.extension : "";
    }
    return filter;
}

xoj::SaveExportDialog::SaveExportDialog(Settings* settings, fs::path suggestedPath, const char* windowTitle,
                                        const char* buttonLabel, const FileType& filetype,
                                        xoj::util::move_only_function<void(std::optional<fs::path>)> callback):
        SaveExportDialog(settings, applyDefaultExtension(std::move(suggestedPath), filetype.extension), windowTitle,
                         buttonLabel, std::move(callback)) {
    registerFilter(filetype, true);
}

void xoj::SaveExportDialog::showSaveFileDialog(GtkWindow* parent, Settings* settings, fs::path suggestedPath,
                                               xoj::util::move_only_function<void(std::optional<fs::path>)> callback) {
    auto popup = xoj::popup::PopupWindowWrapper<SaveExportDialog>(settings, std::move(suggestedPath), _("Save File"),
                                                                  _("Save"), xoj::FileTypes::PDF, std::move(callback));
    popup.getPopup()->registerFilter(xoj::FileTypes::XOPP, false);
    popup.showNative(parent);
}

void xoj::SaveExportDialog::showExportFileDialog(
        GtkWindow* parent, Settings* settings, fs::path suggestedPath, const FileType& filetype,
        xoj::util::move_only_function<void(std::optional<fs::path>)> callback) {
    auto popup = xoj::popup::PopupWindowWrapper<SaveExportDialog>(settings, std::move(suggestedPath), _("Export File"),
                                                                  _("Export"), filetype, std::move(callback));
    popup.showNative(parent);
}
