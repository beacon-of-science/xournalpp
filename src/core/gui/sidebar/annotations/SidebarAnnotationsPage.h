#pragma once

#include <string>

#include <gtk/gtk.h>

#include "gui/sidebar/AbstractSidebarPage.h"

class SidebarAnnotationsPage: public AbstractSidebarPage {
public:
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
    GtkWidget* rootBox = nullptr;
    GtkWidget* countLabel = nullptr;
    GtkWidget* searchEntry = nullptr;
    GtkWidget* listBox = nullptr;
    GtkWidget* scrollWin = nullptr;
    bool enabled = false;
};
