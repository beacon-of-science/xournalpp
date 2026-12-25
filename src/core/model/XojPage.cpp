#include "XojPage.h"

#include <algorithm>  // for find, transform
#include <iterator>   // for back_insert_iterator, back_inserter, begin
#include <utility>    // for move

#include "model/Layer.h"     // for Layer, Layer::Index
#include "model/PageType.h"  // for PageType, PageTypeFormat, PageTypeForma...
#include "util/Assert.h"     // for xoj_assert
#include "util/i18n.h"       // for _

#include "BackgroundImage.h"  // for BackgroundImage

XojPage::XojPage(double width, double height, bool suppressLayerCreation):
        width(width), height(height), bgType(PageTypeFormat::Lined) {
    if (!suppressLayerCreation) {
        // ensure at least one valid layer exists
        this->addLayer(new Layer());
        this->currentLayer = 1;
    }
}

XojPage::~XojPage() {
    for (Layer* l: this->layer) {
        delete l;
    }
    this->layer.clear();
}

XojPage::XojPage(XojPage const& page):
        backgroundImage(page.backgroundImage),
        width(page.width),
        height(page.height),
        currentLayer(page.currentLayer),
        bgType(page.bgType),
        pdfBackgroundPage(page.pdfBackgroundPage),
        backgroundColor(page.backgroundColor),
        stickyNotes(page.stickyNotes),
        textMarkups(page.textMarkups) {
    this->layer.reserve(page.layer.size());
    std::transform(begin(page.layer), end(page.layer), std::back_inserter(this->layer),
                   [](auto* layer) { return layer->clone(); });
}

auto XojPage::clone() -> XojPage* { return new XojPage(*this); }

void XojPage::addLayer(Layer* layer) {
    this->layer.push_back(layer);
    this->currentLayer = npos;
}

void XojPage::insertLayer(Layer* layer, Layer::Index index) {
    if (index >= this->layer.size()) {
        addLayer(layer);
        return;
    }

    this->layer.insert(std::next(this->layer.begin(), static_cast<ptrdiff_t>(index)), layer);
    this->currentLayer = index + 1;
}

void XojPage::removeLayer(Layer* l) {
    if (auto it = std::find(layer.begin(), layer.end(), l); it != layer.end()) {
        this->layer.erase(it);
    }
    this->currentLayer = npos;
    // ensure at least one valid layer exists
    if (layer.empty()) {
        addLayer(new Layer());
    }
}

void XojPage::setSelectedLayerId(Layer::Index id) { this->currentLayer = id; }

auto XojPage::getLayers() -> std::vector<Layer*>& { return this->layer; }

auto XojPage::getLayersView() const -> xoj::util::PointerContainerView<std::vector<Layer*>> { return this->layer; }

auto XojPage::getLayerCount() const -> Layer::Index { return this->layer.size(); }

/**
 * Layer ID 0 = Background, Layer ID 1 = Layer 1
 */
auto XojPage::getSelectedLayerId() -> Layer::Index {
    if (this->currentLayer == npos) {
        this->currentLayer = this->layer.size();
    }

    return this->currentLayer;
}

void XojPage::setLayerVisible(Layer::Index layerId, bool visible) {
    if (layerId == 0) {
        backgroundVisible = visible;
        return;
    }

    layerId--;
    if (layerId >= this->layer.size()) {
        return;
    }

    this->layer[layerId]->setVisible(visible);
}

auto XojPage::isLayerVisible(Layer::Index layerId) const -> bool {
    if (layerId == 0) {
        return backgroundVisible;
    }

    layerId--;
    if (layerId >= this->layer.size()) {
        return false;
    }

    return this->layer[layerId]->isVisible();
}

void XojPage::setBackgroundPdfPageNr(size_t page) {
    this->pdfBackgroundPage = page;
    this->bgType.format = PageTypeFormat::Pdf;
    this->bgType.config = "";
}

void XojPage::setBackgroundColor(Color color) { this->backgroundColor = color; }

auto XojPage::getBackgroundColor() const -> Color { return this->backgroundColor; }

void XojPage::setSize(double width, double height) {
    this->width = width;
    this->height = height;
}

auto XojPage::getWidth() const -> double { return this->width; }

auto XojPage::getHeight() const -> double { return this->height; }

auto XojPage::getPdfPageNr() const -> size_t { return this->pdfBackgroundPage; }

auto XojPage::isAnnotated() const -> bool {
    if (!this->stickyNotes.empty() || !this->textMarkups.empty()) {
        return true;
    }
    for (Layer* l: this->layer) {
        if (l->isAnnotated()) {
            return true;
        }
    }
    return false;
}

const std::vector<PdfStickyNote>& XojPage::getStickyNotes() const { return this->stickyNotes; }

std::vector<PdfStickyNote>& XojPage::getStickyNotesMutable() { return this->stickyNotes; }

void XojPage::addOrUpdateStickyNote(const PdfStickyNote& note) {
    if (!note.id.empty()) {
        for (auto& existing: this->stickyNotes) {
            if (existing.id == note.id) {
                existing = note;
                return;
            }
        }
    }
    this->stickyNotes.push_back(note);
}

bool XojPage::removeStickyNote(const std::string& id) {
    const auto oldSize = this->stickyNotes.size();
    this->stickyNotes.erase(
            std::remove_if(this->stickyNotes.begin(), this->stickyNotes.end(),
                           [&](const PdfStickyNote& n) { return n.id == id; }),
            this->stickyNotes.end());
    return this->stickyNotes.size() != oldSize;
}

const PdfStickyNote* XojPage::findStickyNoteById(const std::string& id) const {
    for (const auto& n: this->stickyNotes) {
        if (n.id == id) {
            return &n;
        }
    }
    return nullptr;
}

const std::vector<PdfTextMarkup>& XojPage::getTextMarkups() const { return this->textMarkups; }

std::vector<PdfTextMarkup>& XojPage::getTextMarkupsMutable() { return this->textMarkups; }

void XojPage::addOrUpdateTextMarkup(const PdfTextMarkup& markup) {
    if (!markup.id.empty()) {
        for (auto& existing: this->textMarkups) {
            if (existing.id == markup.id) {
                existing = markup;
                return;
            }
        }
    }
    this->textMarkups.push_back(markup);
}

bool XojPage::removeTextMarkup(const std::string& id) {
    const auto oldSize = this->textMarkups.size();
    this->textMarkups.erase(
            std::remove_if(this->textMarkups.begin(), this->textMarkups.end(),
                           [&](const PdfTextMarkup& m) { return m.id == id; }),
            this->textMarkups.end());
    return this->textMarkups.size() != oldSize;
}

const PdfTextMarkup* XojPage::findTextMarkupById(const std::string& id) const {
    for (const auto& m: this->textMarkups) {
        if (m.id == id) {
            return &m;
        }
    }
    return nullptr;
}

void XojPage::setBackgroundType(const PageType& bgType) {
    this->bgType = bgType;

    if (!bgType.isPdfPage()) {
        this->pdfBackgroundPage = npos;
    }
    if (!bgType.isImagePage()) {
        this->backgroundImage.free();
    }
}

auto XojPage::getBackgroundType() const -> const PageType& { return this->bgType; }

auto XojPage::getBackgroundImage() -> BackgroundImage& { return this->backgroundImage; }
auto XojPage::getBackgroundImage() const -> const BackgroundImage& { return this->backgroundImage; }

void XojPage::setBackgroundImage(BackgroundImage img) { this->backgroundImage = std::move(img); }

auto XojPage::getSelectedLayer() -> Layer* {
    xoj_assert(!layer.empty());
    size_t layer = getSelectedLayerId();

    if (layer > 0) {
        layer--;
    }

    return this->layer[layer];
}

auto XojPage::getBackgroundName() const -> std::string { return backgroundName.value_or(_("Background")); }

auto XojPage::backgroundHasName() const -> bool { return backgroundName.has_value(); }

void XojPage::setBackgroundName(const std::string& newName) { backgroundName = newName; }

auto XojPage::getHighlighterOperator() const -> cairo_operator_t {
    const auto& bgType = this->getBackgroundType();

    // PDF and Image backgrounds default to light-canvas blending
    return bgType.isSpecial() ? CAIRO_OPERATOR_MULTIPLY : this->getBackgroundColor().getHighlighterOperator();
}
