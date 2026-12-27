#include "SidebarLayout.h"

#include <algorithm>  // for max
#include <vector>     // for vector

#include <gtk/gtk.h>  // for GTK_FIXED, gtk_fixed_move

#include "util/gtk4_helper.h"
#include "util/safe_casts.h"  // for as_unsigned

#include "gui/DpiScale.h"
#include "SidebarPreviewBase.h"       // for SidebarPreviewBase
#include "SidebarPreviewBaseEntry.h"  // for SidebarPreviewBaseEntry

class SidebarRow {
public:
    explicit SidebarRow(int width) {
        this->width = width;
        this->currentWidth = 0;
    }

    ~SidebarRow() { clear(); }


    auto isSpaceFor(SidebarPreviewBaseEntry* p) -> bool {
        if (this->list.empty()) {
            return true;
        }

        if (this->currentWidth + p->getWidth() < width) {
            return true;
        }
        return false;
    }

    void add(SidebarPreviewBaseEntry* p) {
        this->list.push_back(p);
        this->currentWidth += p->getWidth();
    }

    void clear() {
        this->list.clear();
        this->currentWidth = 0;
    }

    auto getCount() -> size_t { return this->list.size(); }

    auto getWidth() const -> int { return this->currentWidth; }

    auto placeAt(int y, GtkFixed* layout) -> int {
        int height = 0;
        int x = std::max(6, (this->width - this->currentWidth) / 2);

        for (SidebarPreviewBaseEntry* p: this->list) { height = std::max(height, p->getHeight()); }


        for (SidebarPreviewBaseEntry* p: this->list) {
            int currentY = (height - p->getHeight()) / 2;

            gtk_fixed_move(layout, p->getWidget(), x, y + currentY);

            x += p->getWidth();
        }


        return height + 16;
    }

private:
    int width;
    int currentWidth;

    std::vector<SidebarPreviewBaseEntry*> list;
};

void SidebarLayout::layout(SidebarPreviewBase* sidebar) {
    const int containerW = gtk_widget_get_width(sidebar->scrollableBox.get());
    const int vGap = sidebar->getGridVerticalGap();
    GtkFixed* w = sidebar->miniaturesContainer.get();

    if (sidebar->isSingleColumnMode()) {
        int y = 14;
        int maxW = 0;
        for (auto& p: sidebar->previews) {
            const int ew = p->getWidth();
            const int eh = p->getHeight();
            const int x = std::max(6, (containerW - ew) / 2);
            gtk_fixed_move(w, p->getWidget(), x, y);
            y += eh + vGap;
            maxW = std::max(maxW, ew);
        }
        gtk_widget_set_size_request(GTK_WIDGET(w), maxW, y);
        gtk_widget_show_all(GTK_WIDGET(w));
        return;
    }

    // Multi-column centered gallery grid for full-window PageGridOverview
    const int hGap = sidebar->getGridHorizontalGap();
    const int sidePad = StudioDpi::dp(24.0, sidebar->scrollableBox.get());
    const int availRowW = std::max(120, containerW - sidePad * 2);

    struct GridRow {
        std::vector<SidebarPreviewBaseEntry*> entries;
        int rowW = 0;
        int rowH = 0;
    };
    std::vector<GridRow> rows;
    GridRow cur;
    for (auto& p: sidebar->previews) {
        const int ew = p->getWidth();
        const int eh = p->getHeight();
        const int addW = cur.entries.empty() ? ew : (hGap + ew);
        if (!cur.entries.empty() && cur.rowW + addW > availRowW) {
            rows.push_back(std::move(cur));
            cur = GridRow{};
            cur.entries.push_back(p.get());
            cur.rowW = ew;
            cur.rowH = eh;
        } else {
            cur.entries.push_back(p.get());
            cur.rowW += addW;
            cur.rowH = std::max(cur.rowH, eh);
        }
    }
    if (!cur.entries.empty()) {
        rows.push_back(std::move(cur));
    }

    int y = 22;
    int maxRowW = 0;
    if (!rows.empty()) {
        const int firstRowStartX = std::max(sidePad, (containerW - rows[0].rowW) / 2);
        for (size_t ri = 0; ri < rows.size(); ++ri) {
            const auto& r = rows[ri];
            const bool isLastShortRow = (rows.size() > 1 && ri + 1 == rows.size() && r.rowW < rows[0].rowW);
            int x = isLastShortRow ? firstRowStartX : std::max(sidePad, (containerW - r.rowW) / 2);
            for (SidebarPreviewBaseEntry* entry: r.entries) {
                gtk_fixed_move(w, entry->getWidget(), x, y);
                x += entry->getWidth() + hGap;
            }
            y += r.rowH + vGap;
            maxRowW = std::max(maxRowW, r.rowW);
        }
    }

    gtk_widget_set_size_request(GTK_WIDGET(w), maxRowW + sidePad * 2, y + 8);
    gtk_widget_show_all(GTK_WIDGET(w));
}
