/*
 * Xournal++ Studio
 *
 * Full-window gallery grid overview for all document pages.
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <cstddef>
#include <functional>

#include "SidebarPreviewPages.h"

class PageGridOverview: public SidebarPreviewPages {
public:
    enum class GridSizeTier { Compact = 0, Standard = 1, Large = 2 };

    PageGridOverview(Control* control, std::function<void()> onCloseRequested);
    ~PageGridOverview() override;

    void openOverview(size_t currentPageIdx);
    void closeOverview();
    void requestClose();
    void setSizeTier(GridSizeTier tier);

    bool isSingleColumnMode() const override { return false; }
    int getGridHorizontalGap() const override;
    int getGridVerticalGap() const override;
    void updatePreviews() override;
    void pageSizeChanged(size_t page) override;
    void pageChanged(size_t page) override;
    void pageSelected(size_t page) override;
    void pageInserted(size_t page) override;
    void pageDeleted(size_t page) override;

protected:
    std::unique_ptr<SidebarPreviewBaseEntry> createPageEntry(const PageRef& page, size_t index) override;
    void updateZoomForSidebarWidth(double width) override;

private:
    void buildHeaderStrip();
    void refreshSummaryLabel();
    void syncTierButtons();

    bool dirty = true;
    std::function<void()> onCloseRequested;
    std::shared_ptr<bool> aliveToken = std::make_shared<bool>(true);
    GridSizeTier sizeTier = GridSizeTier::Standard;
    GtkWidget* lbPageSummary = nullptr;
    GtkWidget* tierBtns[3]{};
};
