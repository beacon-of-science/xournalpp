/*
 * Xournal++
 *
 * The Sidebar
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <cstddef>  // for size_t
#include <memory>   // for unique_ptr
#include <vector>   // for vector

#include <gtk/gtk.h>  // for GtkWidget, Gtk...

#include "gui/StudioSpring.h"
#include "model/DocumentChangeType.h"  // for DocumentChange...
#include "model/DocumentListener.h"    // for DocumentListener

class AbstractSidebarPage;
class Control;
class GladeGui;
class SidebarTabButton;

class Sidebar: public DocumentListener {
public:
    Sidebar(GladeGui* gui, Control* control);
    ~Sidebar() override;

private:
    void initTabs(GtkWidget* sidebarContents);
    void addTab(std::unique_ptr<AbstractSidebarPage> tab);

public:
    /**
     * Layout sidebar
     */
    void layout();

    /**
     * Freeze/unfreeze miniature relayout during slide drawer animation
     */
    void setAnimating(bool animating);

    /**
     * A page was selected, so also select this page in the sidebar
     */
    void selectPageNr(size_t page, size_t pdfPage);

    Control* getControl();

    /**
     * Temporary disable Sidebar (e.g. while saving)
     */
    void setTmpDisabled(bool disabled);

    /**
     * Saves the current size to the settings
     */
    void saveSize();

    /**
     * Get how many pages are contained in this sidebar
     *
     * Todo: it makes no sense to expose this, as the caller has no way of knowing what those pages correspond to
     */
    [[deprecated]] size_t getNumberOfTabs() const;

    /**
     * Get index of the currently selected page
     *
     * Todo: it makes no sense to expose this, as the caller has no way of knowing what this number corresponds to
     */
    [[deprecated]] size_t getSelectedTab() const;

    /**
     * Sets the current selected tab
     *
     * Todo: this should be private
     */
    void setSelectedTab(size_t tab);
    void refreshAnnotationsTab();

    void showDockedTranslation(GtkWidget* panel);
    void hideDockedTranslation();
    bool isDockedTranslationActive() const { return this->dockedTranslationActive; }

public:
    // DocumentListener interface
    void documentChanged(DocumentChangeType type) override;

private:
    static void buttonClicked(GtkButton* button, SidebarTabButton* buttonData);
    static gboolean onSegDraw(GtkWidget* widget, cairo_t* cr, gpointer userData);
    static gboolean onSegTick(GtkWidget* widget, GdkFrameClock* clock, gpointer userData);

    void updateVisibleTabs();
    bool findActiveSegRect(GdkRectangle& outRect) const;
    void startSegTickIfNeeded();
    void stopSegTick();

private:
    Control* control = nullptr;

    std::vector<std::unique_ptr<AbstractSidebarPage>> tabs;

    GtkWidget* lbSidebarTitle = nullptr;
    GtkBox* tbSelectTab = nullptr;
    GtkWidget* buttonCloseSidebar = nullptr;
    GtkWidget* sidebarContents = nullptr;
    GtkWidget* sidebarStack = nullptr;
    GtkWidget* visibleTab = nullptr;
    GtkWidget* dockedTranslationWidget = nullptr;
    bool dockedTranslationActive = false;

    size_t currentTabIdx{0};

    // Segmented control fluid spring active underline animation state
    gulong segDrawHandlerId = 0;
    guint segTickId = 0;
    gint64 segLastTimeUs = 0;
    bool segHasCurrent = false;
    bool segHasTarget = false;
    StudioSpring::State segCenterX{};
    StudioSpring::State segWidthSpring{};
    double segCurrY = 0.0;
    double segCurrH = 0.0;
    double segTargetY = 0.0;
    double segTargetH = 0.0;
};

class SidebarTabButton {
public:
    SidebarTabButton(Sidebar* sidebar, size_t index, AbstractSidebarPage* page);

public:
    Sidebar* sidebar = nullptr;
    size_t index = 0;
    AbstractSidebarPage* page = nullptr;
};
