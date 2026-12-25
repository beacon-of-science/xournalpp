#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <gtk/gtk.h>

#include "gui/sidebar/AbstractSidebarPage.h"

class SidebarAnnotationsPage: public AbstractSidebarPage {
public:
    enum class FilterKind : uint8_t { All = 0, Highlight = 1, Underline = 2, Note = 3, TransNote = 4, Ink = 5 };

    explicit SidebarAnnotationsPage(Control* control);
    ~SidebarAnnotationsPage() override;

public:
    void enableSidebar() override;
    void disableSidebar() override;
    void layout() override;

    std::string getName() override;
    std::string getIconName() override;
    bool hasData() override;
    GtkWidget* getWidget() override;

    void documentChanged(DocumentChangeType type) override;
    void selectPageNr(size_t page, size_t pdfPage) override;

    void rebuildList();

private:
    void exportMarkdownSummary();
    void updateTypeChipStyles();
    void rebuildColorFilterRow(const std::vector<uint32_t>& colors);

    GtkWidget* rootBox = nullptr;
    GtkWidget* countLabel = nullptr;
    GtkWidget* searchEntry = nullptr;
    GtkWidget* exportBtn = nullptr;
    GtkWidget* typeRow = nullptr;
    GtkWidget* typeBtns[6]{};
    GtkWidget* colorRow = nullptr;
    GtkWidget* listBox = nullptr;
    GtkWidget* scrollWin = nullptr;

    FilterKind activeFilter = FilterKind::All;
    std::optional<uint32_t> activeColorRgb;
    bool enabled = false;
};
