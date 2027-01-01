#include "InplacePdfPersistence.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <locale>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <cairo-pdf.h>
#include <glib.h>

#include "config-features.h"
#include "config.h"

#ifdef ENABLE_QPDF
#include <qpdf/Buffer.hh>
#include <qpdf/QPDF.hh>
#include <qpdf/QPDFObjectHandle.hh>
#include <qpdf/QPDFPageDocumentHelper.hh>
#include <qpdf/QPDFPageObjectHelper.hh>
#include <qpdf/QPDFWriter.hh>
#endif

#include "control/Control.h"
#include "control/xojfile/LoadHandler.h"
#include "control/xojfile/SaveHandler.h"
#include "model/Document.h"
#include "model/Element.h"
#include "model/Layer.h"
#include "model/LineStyle.h"
#include "model/PageRef.h"
#include "model/PageType.h"
#include "model/Point.h"
#include "model/Stroke.h"
#include "model/StrokeContour.h"
#include "model/XojPage.h"
#include "pdf/base/UniversalPdfNoteFormat.h"
#include "pdf/base/XojCairoPdfExport.h"
#include "pdf/base/XojPdfDocument.h"
#include "util/Color.h"
#include "util/OutputStream.h"
#include "util/StringUtils.h"
#include "util/Util.h"
#include "util/i18n.h"
#include "util/serdesstream.h"
#include "view/DocumentView.h"
#include "view/StrokeView.h"
#include "view/StrokeViewHelper.h"
#include "view/View.h"
#include "view/background/BackgroundFlags.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#ifdef DELETE
#undef DELETE
#endif
#else
#include <unistd.h>
#endif

namespace {

constexpr auto KEY_PROJECT_STREAM = "/XournalppProjectStream";
constexpr auto KEY_NATIVE_INK_VER = "/XournalppNativeInkVersion";
constexpr auto KEY_OVERLAY_TAG = "/XournalppOverlay";
constexpr auto KEY_INSERTED_PAGE_TAG = "/XournalppInsertedPage";
constexpr auto KEY_ANNOT_TAG = "/XournalppAnnot";
constexpr auto KEY_NOTE_TAG = "/XournalppNote";
constexpr auto KEY_NOTE_QUOTE = "/XoppQuote";
constexpr auto KEY_NOTE_RAW_TEXT = "/XoppRawText";
constexpr auto KEY_NOTE_PLAIN_SNAP = "/XoppPlainSnap";
constexpr auto KEY_NOTE_HEADER_SNAP = "/XoppHeaderSnap";
constexpr auto KEY_NOTE_ORIG_COLOR = "/XoppOrigColor";
constexpr auto KEY_NOTE_EXPORT_COLOR = "/XoppExportColor";
constexpr auto KEY_EXPORTED_NOTE_IDS = "/XoppExportedNoteIds";
constexpr auto KEY_ANNOT_PTS = "/XoppPts";
constexpr auto KEY_BAKED_INK_SEQS = "/XoppBakedInkSeqs";
constexpr auto INK_NM_PREFIX = "xopp-ink-";
constexpr double STICKY_NOTE_ICON_SIZE = 20.0;

/// Encodes a UTF-8 string into a PDF UTF-16BE string with FE FF BOM so Edge / Acrobat show CJK cleanly.
std::string encodePdfUtf16BeBom(const std::string& utf8) {
    std::string out;
    out.push_back(static_cast<char>(0xFE));
    out.push_back(static_cast<char>(0xFF));
    const char* cur = utf8.c_str();
    const char* end = cur + utf8.size();
    while (cur < end) {
        gunichar cp = g_utf8_get_char_validated(cur, static_cast<gssize>(end - cur));
        if (cp == static_cast<gunichar>(-1) || cp == static_cast<gunichar>(-2)) {
            ++cur;
            continue;
        }
        cur = g_utf8_next_char(cur);
        if (cp <= 0xFFFFU) {
            out.push_back(static_cast<char>((cp >> 8U) & 0xFFU));
            out.push_back(static_cast<char>(cp & 0xFFU));
        } else if (cp <= 0x10FFFFU) {
            const uint32_t v = cp - 0x10000U;
            const uint16_t hi = static_cast<uint16_t>(0xD800U + ((v >> 10U) & 0x3FFU));
            const uint16_t lo = static_cast<uint16_t>(0xDC00U + (v & 0x3FFU));
            out.push_back(static_cast<char>((hi >> 8U) & 0xFFU));
            out.push_back(static_cast<char>(hi & 0xFFU));
            out.push_back(static_cast<char>((lo >> 8U) & 0xFFU));
            out.push_back(static_cast<char>(lo & 0xFFU));
        }
    }
    return out;
}

std::string decodePdfStringUtf8(QPDFObjectHandle h) {
    if (!h.isString()) {
        return {};
    }
    const std::string raw = h.getStringValue();
    if (raw.size() >= 2 && static_cast<unsigned char>(raw[0]) == 0xFE && static_cast<unsigned char>(raw[1]) == 0xFF) {
        std::string out;
        for (size_t i = 2; i + 1 < raw.size(); i += 2) {
            uint32_t u = (static_cast<uint32_t>(static_cast<unsigned char>(raw[i])) << 8U) |
                         static_cast<uint32_t>(static_cast<unsigned char>(raw[i + 1]));
            if (u >= 0xD800U && u <= 0xDBFFU) {
                if (i + 3 < raw.size()) {
                    uint32_t u2 = (static_cast<uint32_t>(static_cast<unsigned char>(raw[i + 2])) << 8U) |
                                  static_cast<uint32_t>(static_cast<unsigned char>(raw[i + 3]));
                    if (u2 >= 0xDC00U && u2 <= 0xDFFFU) {
                        u = 0x10000U + (((u - 0xD800U) << 10U) | (u2 - 0xDC00U));
                        i += 2;
                    } else {
                        u = 0xFFFDU;
                    }
                } else {
                    u = 0xFFFDU;
                }
            } else if (u >= 0xDC00U && u <= 0xDFFFU) {
                u = 0xFFFDU;
            }
            char buf[6]{};
            int n = g_unichar_to_utf8(static_cast<gunichar>(u), buf);
            out.append(buf, static_cast<size_t>(n));
        }
        return out;
    }
    return h.getUTF8Value();
}

class MemoryOutputStream: public OutputStream {
public:
    explicit MemoryOutputStream(std::string& target): out(target) {}
    void write(const char* data, size_t len) override { out.append(data, len); }
    void close() override {}

private:
    std::string& out;
};

#ifdef ENABLE_QPDF
std::string createPdfModDateNow() {
    std::time_t now = std::time(nullptr);
    auto* tm = std::gmtime(&now);
    std::string buf(30, 0);
    if (tm && std::strftime(buf.data(), buf.size(), "D:%Y%m%d%H%M%SZ", tm)) {
        buf.resize(std::strlen(buf.c_str()));
        return buf;
    }
    return {};
}

std::string writeQpdfToMemory(QPDF& pdf) {
    QPDFWriter writer(pdf);
    writer.setOutputMemory();
    writer.write();
    std::shared_ptr<Buffer> buf = writer.getBufferSharedPointer();
    if (!buf || buf->getSize() == 0) {
        return {};
    }
    return std::string(reinterpret_cast<const char*>(buf->getBuffer()), buf->getSize());
}

bool hasOverlayTag(QPDFObjectHandle obj) {
    if (!obj.isStream()) {
        return false;
    }
    QPDFObjectHandle dict = obj.getDict();
    return dict.hasKey(KEY_OVERLAY_TAG) && dict.getKey(KEY_OVERLAY_TAG).isBool() &&
           dict.getKey(KEY_OVERLAY_TAG).getBoolValue();
}

bool isBoolTrue(QPDFObjectHandle dict, const char* key) {
    return dict.isDictionary() && dict.hasKey(key) && dict.getKey(key).isBool() && dict.getKey(key).getBoolValue();
}

struct PdfPageTransform {
    double llx = 0.0;
    double lly = 0.0;
    double urx = 595.0;
    double ury = 842.0;
    int rot = 0;
    double sx = 1.0;
    double sy = 1.0;

    static PdfPageTransform fromPage(QPDFPageObjectHelper& page, double xojPageW, double xojPageH) {
        PdfPageTransform tf;
        QPDFObjectHandle crop = page.getCropBox();
        if (crop.isArray() && crop.getArrayNItems() == 4) {
            auto r = crop.getArrayAsRectangle();
            tf.llx = std::min(r.llx, r.urx);
            tf.lly = std::min(r.lly, r.ury);
            tf.urx = std::max(r.llx, r.urx);
            tf.ury = std::max(r.lly, r.ury);
        }
        QPDFObjectHandle rotObj = page.getAttribute("/Rotate", false);
        if (rotObj.isInteger()) {
            tf.rot = static_cast<int>(((rotObj.getIntValue() % 360) + 360) % 360);
            if (tf.rot != 90 && tf.rot != 180 && tf.rot != 270) {
                tf.rot = 0;
            }
        }
        const double cropW = std::max(1.0, tf.urx - tf.llx);
        const double cropH = std::max(1.0, tf.ury - tf.lly);
        const double dispW = (tf.rot == 90 || tf.rot == 270) ? cropH : cropW;
        const double dispH = (tf.rot == 90 || tf.rot == 270) ? cropW : cropH;
        tf.sx = dispW / std::max(1.0, xojPageW);
        tf.sy = dispH / std::max(1.0, xojPageH);
        return tf;
    }

    std::pair<double, double> toPdf(double x, double y) const {
        const double dx = x * sx;
        const double dy = y * sy;
        switch (rot) {
            case 90:
                return {llx + dy, lly + dx};
            case 180:
                return {urx - dx, lly + dy};
            case 270:
                return {urx - dy, ury - dx};
            default:
                return {llx + dx, ury - dy};
        }
    }

    std::pair<double, double> toXoj(double px, double py) const {
        switch (rot) {
            case 90:
                return {(py - lly) / sx, (px - llx) / sy};
            case 180:
                return {(urx - px) / sx, (py - lly) / sy};
            case 270:
                return {(ury - py) / sx, (urx - px) / sy};
            default:
                return {(px - llx) / sx, (ury - py) / sy};
        }
    }

    double widthScale() const { return (sx + sy) * 0.5; }
};

struct ExtractedInkAnnot {
    bool isXoppAnnot = false;
    bool hasValidSeq = false;
    size_t xoppSeq = 0;
    size_t recordedPts = 0;
    Color color{0xff000000U};
    double alpha = 1.0;
    double lineWidth = 1.41;
    int lineCap = 1;  // PDF cap: 0=BUTT, 1=ROUND, 2=SQUARE
    std::vector<std::vector<std::pair<double, double>>> pdfSubpaths;
};

struct ExtractedStickyNote {
    std::string id;
    std::string noteText;
    std::string diskPlainLf;
    std::string headerSnap;
    std::string author;
    std::string quoteText;
    Color color{0xFFFFDC33U};
    Color diskColor{0xFFFFDC33U};
    bool hasExportColor = false;
    uint32_t exportRgb = 0;
    bool hasOrigColor = false;
    bool hasPrivateSnapshot = false;
    bool fromExternalPdf = false;
    bool isXoppTagged = false;
    bool isTranslationNote = false;
    bool hasExternalTextEdit = false;
    bool hasExternalColorEdit = false;
    std::string origPdfKey;
    bool hasRect = false;
    double rectX1 = 0.0;
    double rectY1 = 0.0;
    double rectX2 = 0.0;
    double rectY2 = 0.0;
};

struct ExtractedTextMarkup {
    std::string id;
    PdfMarkupKind kind = PdfMarkupKind::Highlight;
    Color color{0xFFFFDC33U};
    double opacity = 0.42;
    std::string noteText;
    std::string author;
    std::string quoteText;
    bool fromExternalPdf = false;
    std::string origPdfKey;
    std::vector<std::array<double, 4>> pdfRects;  // {minX, minY, maxX, maxY}
};

struct PageInkSnapshot {
    bool wasInsertedNotePage = false;
    size_t cleanPdfBgIdx = npos;
    size_t diskPageIdx = 0;
    PdfPageTransform transform;
    std::vector<ExtractedInkAnnot> annots;
    std::vector<ExtractedStickyNote> notes;
    std::unordered_set<std::string> exportedNoteIds;
    std::vector<ExtractedTextMarkup> markups;
};

std::string makeObjKey(QPDFObjectHandle obj) {
    if (!obj.isIndirect()) {
        return {};
    }
    return std::to_string(obj.getObjectID()) + ":" + std::to_string(obj.getGeneration());
}

std::string makePageSubtypeNmKey(size_t origPageIdx, const std::string& subtype, const std::string& nm) {
    return "p" + std::to_string(origPageIdx) + ":" + subtype + ":" + nm;
}

bool hasCjkLegacyBloatedPdfRect(const PdfTextMarkup& m, size_t rectCount, double w, double h, double& outEffH) {
    if (rectCount != 1 || m.quoteText.empty() || w <= 2.0 || h <= 2.0) {
        return false;
    }
    size_t cjkCount = 0;
    size_t visCount = 0;
    const char* p = m.quoteText.c_str();
    while (*p != '\0') {
        const gunichar uc = g_utf8_get_char(p);
        if (uc != ' ' && uc != '\t' && uc != '\n' && uc != '\r') {
            ++visCount;
            if ((uc >= 0x3400 && uc <= 0x9FFF) || (uc >= 0xF900 && uc <= 0xFAFF) ||
                (uc >= 0x20000 && uc <= 0x2FA1F)) {
                ++cjkCount;
            }
        }
        p = g_utf8_next_char(p);
    }
    if (cjkCount == 0 || visCount < 2) {
        return false;
    }
    const double estEm = w / static_cast<double>(visCount);
    if (estEm > 3.0 && h > estEm * 1.24) {
        outEffH = estEm * 1.10;
        return true;
    }
    return false;
}

void buildMarkupAppearanceStream(QPDF& pdf, QPDFObjectHandle& annot, const PdfTextMarkup& m,
                                 const std::vector<std::array<double, 4>>& pdfRects, double rx1, double ry1,
                                 double rx2, double ry2) {
    const double cr = m.color.red / 255.0;
    const double cg = m.color.green / 255.0;
    const double cb = m.color.blue / 255.0;
    const bool isHl = (m.kind == PdfMarkupKind::Highlight);
    const double alpha = std::clamp(m.opacity, isHl ? 0.18 : 0.40, 1.0);

    QPDFObjectHandle bboxArr = QPDFObjectHandle::newArray(std::vector<QPDFObjectHandle>{
            QPDFObjectHandle::newReal(rx1, 2), QPDFObjectHandle::newReal(ry1, 2),
            QPDFObjectHandle::newReal(rx2, 2), QPDFObjectHandle::newReal(ry2, 2)});

    QPDFObjectHandle gsDict = QPDFObjectHandle::newDictionary();
    gsDict.replaceKey("/Type", QPDFObjectHandle::newName("/ExtGState"));
    gsDict.replaceKey("/CA", QPDFObjectHandle::newReal(alpha, 3));
    gsDict.replaceKey("/ca", QPDFObjectHandle::newReal(alpha, 3));
    gsDict.replaceKey("/BM", QPDFObjectHandle::newName(isHl ? "/Multiply" : "/Normal"));

    QPDFObjectHandle gsMap = QPDFObjectHandle::newDictionary();
    gsMap.replaceKey("/GS0", gsDict);
    QPDFObjectHandle apRes = QPDFObjectHandle::newDictionary();
    apRes.replaceKey("/ExtGState", gsMap);

    std::ostringstream ap;
    ap.imbue(std::locale::classic());
    ap << std::fixed << std::setprecision(2);
    if (isHl) {
        // Isolate opaque highlight rects inside a Transparency Group so overlapping lines never double-darken
        // in external PDF viewers before multiplying once with /GS0 alpha.
        std::ostringstream geom;
        geom.imbue(std::locale::classic());
        geom << std::fixed << std::setprecision(2);
        geom << cr << " " << cg << " " << cb << " rg\n";
        for (const auto& r: pdfRects) {
            geom << r[0] << " " << r[1] << " " << (r[2] - r[0]) << " " << (r[3] - r[1]) << " re f\n";
        }
        QPDFObjectHandle groupDict = QPDFObjectHandle::newDictionary();
        groupDict.replaceKey("/Type", QPDFObjectHandle::newName("/Group"));
        groupDict.replaceKey("/S", QPDFObjectHandle::newName("/Transparency"));
        groupDict.replaceKey("/CS", QPDFObjectHandle::newName("/DeviceRGB"));

        QPDFObjectHandle fm = pdf.newStream(geom.str());
        QPDFObjectHandle fmDict = fm.getDict();
        fmDict.replaceKey("/Type", QPDFObjectHandle::newName("/XObject"));
        fmDict.replaceKey("/Subtype", QPDFObjectHandle::newName("/Form"));
        fmDict.replaceKey("/BBox", bboxArr);
        fmDict.replaceKey("/Group", groupDict);
        fmDict.replaceKey("/Resources", QPDFObjectHandle::newDictionary());

        QPDFObjectHandle xobjMap = QPDFObjectHandle::newDictionary();
        xobjMap.replaceKey("/Fm0", pdf.makeIndirectObject(fm));
        apRes.replaceKey("/XObject", xobjMap);

        ap << "q\n/GS0 gs /Fm0 Do\nQ\n";
    } else {
        ap << "q\n/GS0 gs\n";
        ap << cr << " " << cg << " " << cb << " RG\n";
        ap << "1 J\n";
        const bool isUl = (m.kind == PdfMarkupKind::Underline);
        for (const auto& r: pdfRects) {
            const double w = std::max(1.0, r[2] - r[0]);
            const double h = std::max(1.0, r[3] - r[1]);
            double effH = h;
            double effBottom = r[1];
            if (hasCjkLegacyBloatedPdfRect(m, pdfRects.size(), w, h, effH)) {
                const double excess = h - effH;
                effBottom = r[1] + excess * 0.355;
            }
            const double lw = isUl ? std::clamp(effH * 0.072, 1.0, 1.70) : std::clamp(effH * 0.068, 0.95, 1.55);
            const double ly = isUl ? (effBottom + std::max(0.45, lw * 0.45)) : (effBottom + effH * 0.49);
            ap << lw << " w " << r[0] << " " << ly << " m " << r[2] << " " << ly << " l S\n";
        }
        ap << "Q\n";
    }

    QPDFObjectHandle apStream = pdf.newStream(ap.str());
    QPDFObjectHandle apDict = apStream.getDict();
    apDict.replaceKey("/Type", QPDFObjectHandle::newName("/XObject"));
    apDict.replaceKey("/Subtype", QPDFObjectHandle::newName("/Form"));
    apDict.replaceKey("/BBox", bboxArr);
    apDict.replaceKey("/Resources", apRes);

    QPDFObjectHandle apContainer = QPDFObjectHandle::newDictionary();
    apContainer.replaceKey("/N", apStream);
    annot.replaceKey("/AP", apContainer);
}

void convertMarkupQuadsToPdf(const PdfTextMarkup& m, const PdfPageTransform& tf,
                             std::vector<std::array<double, 4>>& outPdfRects, QPDFObjectHandle& outQuadArr,
                             double& outRx1, double& outRy1, double& outRx2, double& outRy2) {
    outPdfRects.clear();
    outQuadArr = QPDFObjectHandle::newArray();
    outRx1 = 1e30;
    outRy1 = 1e30;
    outRx2 = -1e30;
    outRy2 = -1e30;

    for (const auto& q: m.quads) {
        const auto p1 = tf.toPdf(q.x1, q.y1);
        const auto p2 = tf.toPdf(q.x2, q.y2);
        const double x1 = std::min(p1.first, p2.first);
        const double y1 = std::min(p1.second, p2.second);
        const double x2 = std::max(p1.first, p2.first);
        const double y2 = std::max(p1.second, p2.second);
        if (x2 - x1 < 0.2 || y2 - y1 < 0.2) {
            continue;
        }
        outPdfRects.push_back({x1, y1, x2, y2});
        outRx1 = std::min(outRx1, x1);
        outRy1 = std::min(outRy1, y1);
        outRx2 = std::max(outRx2, x2);
        outRy2 = std::max(outRy2, y2);
        // PDF 1.7 /QuadPoints order: top-left, top-right, bottom-left, bottom-right
        outQuadArr.appendItem(QPDFObjectHandle::newReal(x1, 3));
        outQuadArr.appendItem(QPDFObjectHandle::newReal(y2, 3));
        outQuadArr.appendItem(QPDFObjectHandle::newReal(x2, 3));
        outQuadArr.appendItem(QPDFObjectHandle::newReal(y2, 3));
        outQuadArr.appendItem(QPDFObjectHandle::newReal(x1, 3));
        outQuadArr.appendItem(QPDFObjectHandle::newReal(y1, 3));
        outQuadArr.appendItem(QPDFObjectHandle::newReal(x2, 3));
        outQuadArr.appendItem(QPDFObjectHandle::newReal(y1, 3));
    }

    if (!outPdfRects.empty()) {
        const double pad = (m.kind == PdfMarkupKind::Highlight) ? 1.0 : 1.5;
        outRx1 -= pad;
        outRy1 -= pad;
        outRx2 += pad;
        outRy2 += pad;
    }
}

QPDFObjectHandle createTextMarkupAnnot(QPDF& pdf, QPDFObjectHandle pageDict, const PdfTextMarkup& m,
                                       const PdfPageTransform& tf, const std::string& modDate) {
    if (m.quads.empty()) {
        return QPDFObjectHandle::newNull();
    }
    std::vector<std::array<double, 4>> pdfRects;
    QPDFObjectHandle quadArr;
    double rx1 = 0.0, ry1 = 0.0, rx2 = 0.0, ry2 = 0.0;
    convertMarkupQuadsToPdf(m, tf, pdfRects, quadArr, rx1, ry1, rx2, ry2);
    if (pdfRects.empty()) {
        return QPDFObjectHandle::newNull();
    }

    const char* subtype = (m.kind == PdfMarkupKind::Highlight) ? "/Highlight"
                          : (m.kind == PdfMarkupKind::Underline) ? "/Underline"
                                                                 : "/StrikeOut";

    QPDFObjectHandle annot = pdf.makeIndirectObject(QPDFObjectHandle::newDictionary());
    annot.replaceKey("/Type", QPDFObjectHandle::newName("/Annot"));
    annot.replaceKey("/Subtype", QPDFObjectHandle::newName(subtype));
    annot.replaceKey("/P", pageDict);
    annot.replaceKey(KEY_NOTE_TAG, QPDFObjectHandle::newBool(true));
    annot.replaceKey("/F", QPDFObjectHandle::newInteger(4));
    annot.replaceKey("/NM", QPDFObjectHandle::newString(m.id.empty() ? "xopp-markup" : m.id));
    if (!modDate.empty()) {
        annot.replaceKey("/M", QPDFObjectHandle::newString(modDate));
    }
    annot.replaceKey("/Rect", QPDFObjectHandle::newArray(std::vector<QPDFObjectHandle>{
                                      QPDFObjectHandle::newReal(rx1, 2), QPDFObjectHandle::newReal(ry1, 2),
                                      QPDFObjectHandle::newReal(rx2, 2), QPDFObjectHandle::newReal(ry2, 2)}));
    annot.replaceKey("/QuadPoints", quadArr);
    annot.replaceKey("/C", QPDFObjectHandle::newArray(std::vector<QPDFObjectHandle>{
                                   QPDFObjectHandle::newReal(m.color.red / 255.0, 4),
                                   QPDFObjectHandle::newReal(m.color.green / 255.0, 4),
                                   QPDFObjectHandle::newReal(m.color.blue / 255.0, 4)}));
    annot.replaceKey("/CA", QPDFObjectHandle::newReal(std::clamp(m.opacity, 0.18, 1.0), 3));
    if (!m.noteText.empty()) {
        annot.replaceKey("/Contents", QPDFObjectHandle::newString(encodePdfUtf16BeBom(m.noteText)));
    }
    if (!m.author.empty()) {
        annot.replaceKey("/T", QPDFObjectHandle::newString(encodePdfUtf16BeBom(m.author)));
    }
    if (!m.quoteText.empty()) {
        annot.replaceKey(KEY_NOTE_QUOTE, QPDFObjectHandle::newString(encodePdfUtf16BeBom(m.quoteText)));
    }

    buildMarkupAppearanceStream(pdf, annot, m, pdfRects, rx1, ry1, rx2, ry2);
    return annot;
}

/// Copies an unmodified external annotation dictionary + /AP + optional /Popup from origPdf
/// while severing /P before copyForeignObject so QPDF never recursively drags in the old page tree.
QPDFObjectHandle copyExternalAnnotCleanly(QPDF& targetPdf, QPDFObjectHandle pageDict, QPDFObjectHandle origAnnot,
                                          std::vector<QPDFObjectHandle>& outAnnotsList) {
    if (!origAnnot.isDictionary()) {
        return QPDFObjectHandle::newNull();
    }
    QPDFObjectHandle savedPopup = origAnnot.hasKey("/Popup") ? origAnnot.getKey("/Popup") : QPDFObjectHandle::newNull();
    QPDFObjectHandle savedP = origAnnot.hasKey("/P") ? origAnnot.getKey("/P") : QPDFObjectHandle::newNull();

    // Temporarily sever /P and /Popup on the in-memory original helper object
    if (!savedP.isNull()) {
        origAnnot.removeKey("/P");
    }
    if (!savedPopup.isNull()) {
        origAnnot.removeKey("/Popup");
    }

    QPDFObjectHandle copied = targetPdf.copyForeignObject(origAnnot);
    if (!copied.isIndirect()) {
        copied = targetPdf.makeIndirectObject(copied);
    }
    copied.replaceKey("/P", pageDict);
    if (!savedP.isNull()) {
        origAnnot.replaceKey("/P", savedP);
    }
    outAnnotsList.push_back(copied);

    if (!savedPopup.isNull() && savedPopup.isDictionary()) {
        QPDFObjectHandle savedPopParent =
                savedPopup.hasKey("/Parent") ? savedPopup.getKey("/Parent") : QPDFObjectHandle::newNull();
        QPDFObjectHandle savedPopP = savedPopup.hasKey("/P") ? savedPopup.getKey("/P") : QPDFObjectHandle::newNull();
        if (!savedPopParent.isNull()) {
            savedPopup.removeKey("/Parent");
        }
        if (!savedPopP.isNull()) {
            savedPopup.removeKey("/P");
        }
        QPDFObjectHandle copiedPopup = targetPdf.copyForeignObject(savedPopup);
        if (!copiedPopup.isIndirect()) {
            copiedPopup = targetPdf.makeIndirectObject(copiedPopup);
        }
        copiedPopup.replaceKey("/Parent", copied);
        copiedPopup.replaceKey("/P", pageDict);
        copied.replaceKey("/Popup", copiedPopup);
        if (!savedPopParent.isNull()) {
            savedPopup.replaceKey("/Parent", savedPopParent);
        }
        if (!savedPopP.isNull()) {
            savedPopup.replaceKey("/P", savedPopP);
        }
        origAnnot.replaceKey("/Popup", savedPopup);
        outAnnotsList.push_back(copiedPopup);
    } else if (!savedPopup.isNull()) {
        origAnnot.replaceKey("/Popup", savedPopup);
    }
    return copied;
}

/// Computes a standards-compliant /Popup /Rect in the rotated visual display space
/// and transforms it back to PDF coordinates so 0/90/180/270-degree pages stay upright & clamped.
std::vector<QPDFObjectHandle> computeClampedPopupRect(double noteX, double noteY, double iconSize,
                                                      const PdfPageTransform& tf) {
    const double cropW = std::max(1.0, tf.urx - tf.llx);
    const double cropH = std::max(1.0, tf.ury - tf.lly);
    const double dispW = (tf.rot == 90 || tf.rot == 270) ? cropH : cropW;
    const double dispH = (tf.rot == 90 || tf.rot == 270) ? cropW : cropH;
    const double sx = std::max(1e-6, tf.sx);
    const double sy = std::max(1e-6, tf.sy);

    const double marginX = (dispW > 48.0) ? 12.0 : 0.0;
    const double marginY = (dispH > 48.0) ? 12.0 : 0.0;
    const double safeMinX = marginX;
    const double safeMaxX = dispW - marginX;
    const double safeMinY = marginY;
    const double safeMaxY = dispH - marginY;
    const double popW = std::min(260.0, std::max(140.0, safeMaxX - safeMinX));
    const double popH = std::min(180.0, std::max(100.0, safeMaxY - safeMinY));

    const double dx1 = noteX * sx;
    const double dy1 = noteY * sy;
    const double dx2 = (noteX + iconSize) * sx;

    double px1 = dx2 + 8.0;
    double px2 = px1 + popW;
    if (px2 > safeMaxX) {
        px2 = dx1 - 8.0;
        px1 = px2 - popW;
    }
    if (px1 < safeMinX) {
        px1 = safeMinX;
        px2 = std::min(safeMaxX, px1 + popW);
    }
    if (px2 > safeMaxX) {
        px2 = safeMaxX;
        px1 = std::max(safeMinX, px2 - popW);
    }

    double py1 = dy1 - 12.0;
    double py2 = py1 + popH;
    if (py1 < safeMinY) {
        py1 = safeMinY;
        py2 = std::min(safeMaxY, py1 + popH);
    }
    if (py2 > safeMaxY) {
        py2 = safeMaxY;
        py1 = std::max(safeMinY, py2 - popH);
    }

    const auto c1 = tf.toPdf(px1 / sx, py1 / sy);
    const auto c2 = tf.toPdf(px2 / sx, py2 / sy);
    return {
            QPDFObjectHandle::newReal(std::min(c1.first, c2.first), 2),
            QPDFObjectHandle::newReal(std::min(c1.second, c2.second), 2),
            QPDFObjectHandle::newReal(std::max(c1.first, c2.first), 2),
            QPDFObjectHandle::newReal(std::max(c1.second, c2.second), 2),
    };
}

bool isAiStickyNoteModel(const PdfStickyNote& n) {
    return !n.isTranslationNote && n.author.find("AI") != std::string::npos;
}

Color chooseExternalNoteColor(const PdfStickyNote& n, bool isAi) {
    // Use a brighter sky-blue tint in external PDF popups so Acrobat/Edge/WPS dark title text stays readable
    if (isAi && uint32_t(n.color) == 0xFF295FCFU) {
        return Color(0xFF61ADFFU);
    }
    return n.color;
}

Color parseAnnotColor(QPDFObjectHandle dict);

void applyUniversalNoteFields(QPDFObjectHandle annot, const PdfStickyNote& n, const std::string& modDate) {
    const bool isAi = isAiStickyNoteModel(n);
    const std::string headerSnap = UniversalPdfNoteFormat::buildCompactQuoteHeader(n.quoteText);
    const std::string plainLf = UniversalPdfNoteFormat::formatUniversalPdfStickyNote(n.noteText, n.quoteText, isAi);
    const std::string plainCrLf = UniversalPdfNoteFormat::toPdfCrLf(plainLf);
    const Color extCol = chooseExternalNoteColor(n, isAi);

    const std::string prevPlainLf =
            annot.hasKey("/Contents") ? UniversalPdfNoteFormat::normalizePdfLf(decodePdfStringUtf8(annot.getKey("/Contents")))
                                      : "";
    const bool contentChanged = !annot.hasKey("/Contents") || (prevPlainLf != plainLf);
    const Color prevCol = annot.hasKey("/C") ? parseAnnotColor(annot) : extCol;
    const bool colorChanged = !annot.hasKey("/C") || prevCol.red != extCol.red || prevCol.green != extCol.green ||
                              prevCol.blue != extCol.blue;
    const bool iconChanged = !annot.hasKey("/Name") || !annot.getKey("/Name").isName() ||
                             annot.getKey("/Name").getName() != "/Comment";

    if (contentChanged && annot.hasKey("/RC")) {
        annot.removeKey("/RC");
    }
    if ((colorChanged || iconChanged) && annot.hasKey("/AP")) {
        annot.removeKey("/AP");
    }

    const char* subjText = isAi ? "AI 批注" : (n.isTranslationNote ? "译注便签" : "批注便签");
    annot.replaceKey("/Name", QPDFObjectHandle::newName("/Comment"));
    annot.replaceKey("/F", QPDFObjectHandle::newInteger(28));  // Print (4) | NoZoom (8) | NoRotate (16)
    annot.replaceKey("/Subj", QPDFObjectHandle::newString(encodePdfUtf16BeBom(subjText)));
    annot.replaceKey("/C", QPDFObjectHandle::newArray({
                                   QPDFObjectHandle::newReal(extCol.red / 255.0, 3),
                                   QPDFObjectHandle::newReal(extCol.green / 255.0, 3),
                                   QPDFObjectHandle::newReal(extCol.blue / 255.0, 3),
                           }));
    annot.replaceKey("/Contents", QPDFObjectHandle::newString(encodePdfUtf16BeBom(plainCrLf)));
    annot.replaceKey("/T",
                     QPDFObjectHandle::newString(encodePdfUtf16BeBom(n.author.empty() ? "Xournal++ Studio" : n.author)));
    annot.replaceKey(KEY_NOTE_TAG, QPDFObjectHandle::newBool(true));
    annot.replaceKey(KEY_NOTE_RAW_TEXT, QPDFObjectHandle::newString(encodePdfUtf16BeBom(n.noteText)));
    annot.replaceKey(KEY_NOTE_PLAIN_SNAP, QPDFObjectHandle::newString(encodePdfUtf16BeBom(plainLf)));
    if (!headerSnap.empty()) {
        annot.replaceKey(KEY_NOTE_HEADER_SNAP, QPDFObjectHandle::newString(encodePdfUtf16BeBom(headerSnap)));
    } else if (annot.hasKey(KEY_NOTE_HEADER_SNAP)) {
        annot.removeKey(KEY_NOTE_HEADER_SNAP);
    }
    annot.replaceKey(KEY_NOTE_ORIG_COLOR,
                     QPDFObjectHandle::newInteger(static_cast<long long>(uint32_t(n.color) & 0x00FFFFFFU)));
    annot.replaceKey(KEY_NOTE_EXPORT_COLOR,
                     QPDFObjectHandle::newInteger(static_cast<long long>(uint32_t(extCol) & 0x00FFFFFFU)));
    if (!n.quoteText.empty()) {
        annot.replaceKey(KEY_NOTE_QUOTE, QPDFObjectHandle::newString(encodePdfUtf16BeBom(n.quoteText)));
    } else if (annot.hasKey(KEY_NOTE_QUOTE)) {
        annot.removeKey(KEY_NOTE_QUOTE);
    }
    if (!modDate.empty()) {
        annot.replaceKey("/M", QPDFObjectHandle::newString(modDate));
    }
}

QPDFObjectHandle createTextNoteAnnot(QPDF& pdf, QPDFObjectHandle pageDict, const PdfStickyNote& n,
                                     const PdfPageTransform& tf, const std::string& modDate) {
    const auto p1 = tf.toPdf(n.x, n.y);
    const auto p2 = tf.toPdf(n.x + STICKY_NOTE_ICON_SIZE, n.y + STICKY_NOTE_ICON_SIZE);
    const double rx1 = std::min(p1.first, p2.first);
    const double ry1 = std::min(p1.second, p2.second);
    const double rx2 = std::max(p1.first, p2.first);
    const double ry2 = std::max(p1.second, p2.second);

    QPDFObjectHandle annot = pdf.makeIndirectObject(QPDFObjectHandle::newDictionary());
    annot.replaceKey("/Type", QPDFObjectHandle::newName("/Annot"));
    annot.replaceKey("/Subtype", QPDFObjectHandle::newName("/Text"));
    annot.replaceKey("/P", pageDict);
    annot.replaceKey("/Open", QPDFObjectHandle::newBool(false));
    annot.replaceKey("/NM", QPDFObjectHandle::newString(n.id.empty() ? "xopp-note" : n.id));
    if (!modDate.empty()) {
        annot.replaceKey("/CreationDate", QPDFObjectHandle::newString(modDate));
    }

    std::vector<QPDFObjectHandle> rectArr = {
            QPDFObjectHandle::newReal(rx1, 2),
            QPDFObjectHandle::newReal(ry1, 2),
            QPDFObjectHandle::newReal(rx2, 2),
            QPDFObjectHandle::newReal(ry2, 2),
    };
    annot.replaceKey("/Rect", QPDFObjectHandle::newArray(rectArr));
    applyUniversalNoteFields(annot, n, modDate);

    // Paired /Subtype /Popup dictionary clamped inside rotated visual page bounds
    QPDFObjectHandle popup = pdf.makeIndirectObject(QPDFObjectHandle::newDictionary());
    popup.replaceKey("/Type", QPDFObjectHandle::newName("/Annot"));
    popup.replaceKey("/Subtype", QPDFObjectHandle::newName("/Popup"));
    popup.replaceKey("/P", pageDict);
    popup.replaceKey(KEY_NOTE_TAG, QPDFObjectHandle::newBool(true));
    popup.replaceKey("/Parent", annot);
    popup.replaceKey("/Open", QPDFObjectHandle::newBool(false));
    popup.replaceKey("/Rect",
                     QPDFObjectHandle::newArray(computeClampedPopupRect(n.x, n.y, STICKY_NOTE_ICON_SIZE, tf)));
    annot.replaceKey("/Popup", popup);

    return annot;
}

bool tryParseXoppSeq(const std::string& nm, size_t& outSeq) {
    const std::string prefix(INK_NM_PREFIX);
    if (nm.rfind(prefix, 0) != 0 || nm.size() <= prefix.size()) {
        return false;
    }
    try {
        size_t pos = 0;
        const std::string numPart = nm.substr(prefix.size());
        unsigned long long val = std::stoull(numPart, &pos);
        if (pos == numPart.size()) {
            outSeq = static_cast<size_t>(val);
            return true;
        }
    } catch (...) {
    }
    return false;
}

Color parseAnnotColor(QPDFObjectHandle dict) {
    if (!dict.hasKey("/C")) {
        return Colors::black;
    }
    QPDFObjectHandle c = dict.getKey("/C");
    if (!c.isArray()) {
        return Colors::black;
    }
    const int n = c.getArrayNItems();
    auto toByte = [](double v) -> uint8_t {
        return static_cast<uint8_t>(std::clamp(std::lround(v * 255.0), 0L, 255L));
    };
    if (n >= 3 && c.getArrayItem(0).isNumber() && c.getArrayItem(1).isNumber() && c.getArrayItem(2).isNumber()) {
        return Color(toByte(c.getArrayItem(0).getNumericValue()), toByte(c.getArrayItem(1).getNumericValue()),
                     toByte(c.getArrayItem(2).getNumericValue()), 0xffU);
    }
    if (n == 1 && c.getArrayItem(0).isNumber()) {
        const uint8_t g = toByte(c.getArrayItem(0).getNumericValue());
        return Color(g, g, g, 0xffU);
    }
    return Colors::black;
}

bool extractInkSubpaths(QPDFObjectHandle dict, std::vector<std::vector<std::pair<double, double>>>& outPaths) {
    outPaths.clear();
    if (!dict.hasKey("/InkList")) {
        return false;
    }
    QPDFObjectHandle inkList = dict.getKey("/InkList");
    if (!inkList.isArray()) {
        return false;
    }
    const int pathCount = inkList.getArrayNItems();
    for (int i = 0; i < pathCount; i++) {
        QPDFObjectHandle sub = inkList.getArrayItem(i);
        if (!sub.isArray()) {
            continue;
        }
        const int coordCount = sub.getArrayNItems();
        if (coordCount < 2) {
            continue;
        }
        std::vector<std::pair<double, double>> pts;
        pts.reserve(static_cast<size_t>(coordCount / 2));
        for (int j = 0; j + 1 < coordCount; j += 2) {
            QPDFObjectHandle xObj = sub.getArrayItem(j);
            QPDFObjectHandle yObj = sub.getArrayItem(j + 1);
            if (xObj.isNumber() && yObj.isNumber()) {
                pts.emplace_back(xObj.getNumericValue(), yObj.getNumericValue());
            }
        }
        if (!pts.empty()) {
            outPaths.push_back(std::move(pts));
        }
    }
    return !outPaths.empty();
}

void inspectAndStripPdfArtifacts(QPDF& qpdf, bool stripOverlaysAndInsertedPages,
                                 std::vector<PageInkSnapshot>& outPageInks, std::unordered_set<size_t>& outBakedSeqs,
                                 bool& outHasAnyInk, bool& outHasAnyNotes, bool& outHasAnyMarkups,
                                 bool& outHasRemainingPages) {
    outPageInks.clear();
    outBakedSeqs.clear();
    outHasAnyInk = false;
    outHasAnyNotes = false;
    outHasAnyMarkups = false;

    if (qpdf.getRoot().hasKey(KEY_BAKED_INK_SEQS) && qpdf.getRoot().getKey(KEY_BAKED_INK_SEQS).isArray()) {
        QPDFObjectHandle bakedArr = qpdf.getRoot().getKey(KEY_BAKED_INK_SEQS);
        const int count = bakedArr.getArrayNItems();
        for (int bi = 0; bi < count; ++bi) {
            QPDFObjectHandle item = bakedArr.getArrayItem(bi);
            if (item.isInteger()) {
                const long long v = item.getIntValue();
                if (v >= 0) {
                    outBakedSeqs.insert(static_cast<size_t>(v));
                }
            }
        }
    }

    if (stripOverlaysAndInsertedPages) {
        if (qpdf.getRoot().hasKey(KEY_PROJECT_STREAM)) {
            qpdf.getRoot().removeKey(KEY_PROJECT_STREAM);
        }
        if (qpdf.getRoot().hasKey(KEY_NATIVE_INK_VER)) {
            qpdf.getRoot().removeKey(KEY_NATIVE_INK_VER);
        }
        if (qpdf.getRoot().hasKey(KEY_BAKED_INK_SEQS)) {
            qpdf.getRoot().removeKey(KEY_BAKED_INK_SEQS);
        }
    }

    QPDFPageDocumentHelper pageHelper(qpdf);
    auto allPages = pageHelper.getAllPages();
    size_t cleanBgCounter = 0;
    size_t diskIdx = 0;
    for (auto& page: allPages) {
        QPDFObjectHandle dict = page.getObjectHandle();
        const bool isInserted = isBoolTrue(dict, KEY_INSERTED_PAGE_TAG);

        PageInkSnapshot snap;
        snap.wasInsertedNotePage = isInserted;
        snap.diskPageIdx = diskIdx++;
        snap.cleanPdfBgIdx = isInserted ? npos : cleanBgCounter++;
        // Record raw crop/rotate geometry; Xournal++ page dimensions are applied during sync
        snap.transform = PdfPageTransform::fromPage(page, 1.0, 1.0);
        // Keep unscaled cropbox/rot; we recompute exact sx/sy once Document pages are known
        snap.transform.sx = 1.0;
        snap.transform.sy = 1.0;

        if (dict.hasKey(KEY_EXPORTED_NOTE_IDS) && dict.getKey(KEY_EXPORTED_NOTE_IDS).isArray()) {
            QPDFObjectHandle expArr = dict.getKey(KEY_EXPORTED_NOTE_IDS);
            const int expCount = expArr.getArrayNItems();
            for (int ei = 0; ei < expCount; ++ei) {
                QPDFObjectHandle item = expArr.getArrayItem(ei);
                if (item.isString()) {
                    const std::string expId = decodePdfStringUtf8(item);
                    if (!expId.empty()) {
                        snap.exportedNoteIds.insert(expId);
                    }
                }
            }
        }
        if (stripOverlaysAndInsertedPages && dict.hasKey(KEY_EXPORTED_NOTE_IDS)) {
            dict.removeKey(KEY_EXPORTED_NOTE_IDS);
        }

        if (dict.hasKey("/Annots") && dict.getKey("/Annots").isArray()) {
            QPDFObjectHandle annots = dict.getKey("/Annots");
            const int n = annots.getArrayNItems();
            std::vector<QPDFObjectHandle> kept;
            kept.reserve(static_cast<size_t>(n));
            bool modified = false;

            for (int i = 0; i < n; i++) {
                QPDFObjectHandle item = annots.getArrayItem(i);
                if (!item.isDictionary()) {
                    kept.push_back(item);
                    continue;
                }
                const bool hasSubtypeName = item.hasKey("/Subtype") && item.getKey("/Subtype").isName();
                const std::string subtype = hasSubtypeName ? item.getKey("/Subtype").getName() : "";

                // Strip /Subtype /Text & paired /Popup from clean base PDF so Poppler never draws duplicate icons.
                // Always import even when /Contents is empty so empty external notes survive round-trip.
                if (subtype == "/Text") {
                    ExtractedStickyNote extNote;
                    extNote.id = (item.hasKey("/NM") && item.getKey("/NM").isString())
                                         ? item.getKey("/NM").getUTF8Value()
                                         : ("ext-note-p" + std::to_string(snap.diskPageIdx) + "-" + std::to_string(i));
                    const std::string diskPlainLf =
                            item.hasKey("/Contents") ? UniversalPdfNoteFormat::normalizePdfLf(
                                                               decodePdfStringUtf8(item.getKey("/Contents")))
                                                     : "";
                    extNote.diskPlainLf = diskPlainLf;
                    extNote.author = item.hasKey("/T") ? decodePdfStringUtf8(item.getKey("/T")) : "";
                    extNote.quoteText =
                            item.hasKey(KEY_NOTE_QUOTE) ? decodePdfStringUtf8(item.getKey(KEY_NOTE_QUOTE)) : "";
                    extNote.headerSnap =
                            item.hasKey(KEY_NOTE_HEADER_SNAP) ? decodePdfStringUtf8(item.getKey(KEY_NOTE_HEADER_SNAP))
                                                              : "";
                    if (item.hasKey(KEY_NOTE_RAW_TEXT) && item.hasKey(KEY_NOTE_PLAIN_SNAP)) {
                        extNote.hasPrivateSnapshot = true;
                        const std::string rawText = decodePdfStringUtf8(item.getKey(KEY_NOTE_RAW_TEXT));
                        const std::string plainSnapLf = UniversalPdfNoteFormat::normalizePdfLf(
                                decodePdfStringUtf8(item.getKey(KEY_NOTE_PLAIN_SNAP)));
                        if (diskPlainLf == plainSnapLf) {
                            extNote.noteText = rawText;
                            extNote.hasExternalTextEdit = false;
                        } else {
                            extNote.noteText = UniversalPdfNoteFormat::stripAutoQuoteHeaderIfPresent(
                                    diskPlainLf, extNote.quoteText, extNote.headerSnap);
                            extNote.hasExternalTextEdit = true;
                        }
                    } else {
                        extNote.hasPrivateSnapshot = false;
                        extNote.noteText = diskPlainLf;
                        extNote.hasExternalTextEdit = false;
                    }
                    extNote.diskColor = parseAnnotColor(item);
                    const uint32_t diskRgb = uint32_t(extNote.diskColor) & 0x00FFFFFFU;
                    extNote.color = extNote.diskColor;
                    if (item.hasKey(KEY_NOTE_EXPORT_COLOR) && item.getKey(KEY_NOTE_EXPORT_COLOR).isInteger()) {
                        extNote.hasExportColor = true;
                        extNote.exportRgb = static_cast<uint32_t>(
                                item.getKey(KEY_NOTE_EXPORT_COLOR).getIntValue() & 0x00FFFFFFLL);
                    }
                    if (item.hasKey(KEY_NOTE_ORIG_COLOR) && item.getKey(KEY_NOTE_ORIG_COLOR).isInteger()) {
                        extNote.hasOrigColor = true;
                        const uint32_t origRgb = static_cast<uint32_t>(
                                item.getKey(KEY_NOTE_ORIG_COLOR).getIntValue() & 0x00FFFFFFLL);
                        if (extNote.hasExportColor) {
                            if (diskRgb == extNote.exportRgb) {
                                extNote.color = Color(0xFF000000U | origRgb);
                                extNote.hasExternalColorEdit = false;
                            } else {
                                extNote.color = extNote.diskColor;
                                extNote.hasExternalColorEdit = true;
                            }
                        } else {
                            // Legacy file without /XoppExportColor: keep original only when disk color still matches
                            // default AI tint or original RGB; otherwise honor external recolor.
                            if (diskRgb == origRgb || (origRgb == 0x295FCFU && diskRgb == 0x61ADFFU)) {
                                extNote.color = Color(0xFF000000U | origRgb);
                                extNote.hasExternalColorEdit = false;
                            } else {
                                extNote.color = extNote.diskColor;
                                extNote.hasExternalColorEdit = true;
                            }
                        }
                    }
                    extNote.isXoppTagged = isBoolTrue(item, KEY_NOTE_TAG);
                    extNote.fromExternalPdf = !extNote.isXoppTagged;
                    const bool looksAiAuthor = extNote.author.find("AI") != std::string::npos;
                    extNote.isTranslationNote =
                            !looksAiAuthor && (extNote.isXoppTagged || item.hasKey(KEY_NOTE_QUOTE));
                    extNote.origPdfKey = makeObjKey(item);
                    if (item.hasKey("/Rect") && item.getKey("/Rect").isArray() &&
                        item.getKey("/Rect").getArrayNItems() == 4) {
                        QPDFObjectHandle r = item.getKey("/Rect");
                        extNote.hasRect = true;
                        extNote.rectX1 = r.getArrayItem(0).getNumericValue();
                        extNote.rectY1 = r.getArrayItem(1).getNumericValue();
                        extNote.rectX2 = r.getArrayItem(2).getNumericValue();
                        extNote.rectY2 = r.getArrayItem(3).getNumericValue();
                    }
                    snap.notes.push_back(std::move(extNote));
                    outHasAnyNotes = true;
                    modified = true;
                    continue;
                }

                // Strip /Highlight, /Underline, /StrikeOut into editable PdfTextMarkup model
                if (subtype == "/Highlight" || subtype == "/Underline" || subtype == "/StrikeOut") {
                    ExtractedTextMarkup em;
                    em.id = (item.hasKey("/NM") && item.getKey("/NM").isString())
                                    ? item.getKey("/NM").getUTF8Value()
                                    : ("ext-mk-p" + std::to_string(snap.diskPageIdx) + "-" + std::to_string(i));
                    em.kind = (subtype == "/Highlight") ? PdfMarkupKind::Highlight
                              : (subtype == "/Underline") ? PdfMarkupKind::Underline
                                                          : PdfMarkupKind::StrikeOut;
                    em.color = parseAnnotColor(item);
                    em.opacity = (item.hasKey("/CA") && item.getKey("/CA").isNumber())
                                         ? std::clamp(item.getKey("/CA").getNumericValue(), 0.15, 1.0)
                                         : (em.kind == PdfMarkupKind::Highlight ? 0.42 : 0.94);
                    em.noteText = item.hasKey("/Contents") ? decodePdfStringUtf8(item.getKey("/Contents")) : "";
                    em.author = item.hasKey("/T") ? decodePdfStringUtf8(item.getKey("/T")) : "";
                    em.quoteText = item.hasKey(KEY_NOTE_QUOTE) ? decodePdfStringUtf8(item.getKey(KEY_NOTE_QUOTE)) : "";
                    em.fromExternalPdf = !isBoolTrue(item, KEY_NOTE_TAG);
                    em.origPdfKey = makeObjKey(item);
                    if (item.hasKey("/QuadPoints") && item.getKey("/QuadPoints").isArray()) {
                        QPDFObjectHandle qp = item.getKey("/QuadPoints");
                        const int cnt = qp.getArrayNItems();
                        for (int q = 0; q + 7 < cnt; q += 8) {
                            double qminX = 1e30, qminY = 1e30, qmaxX = -1e30, qmaxY = -1e30;
                            for (int k = 0; k < 4; ++k) {
                                const double px = qp.getArrayItem(q + k * 2).getNumericValue();
                                const double py = qp.getArrayItem(q + k * 2 + 1).getNumericValue();
                                qminX = std::min(qminX, px);
                                qminY = std::min(qminY, py);
                                qmaxX = std::max(qmaxX, px);
                                qmaxY = std::max(qmaxY, py);
                            }
                            em.pdfRects.push_back({qminX, qminY, qmaxX, qmaxY});
                        }
                    } else if (item.hasKey("/Rect") && item.getKey("/Rect").isArray() &&
                               item.getKey("/Rect").getArrayNItems() == 4) {
                        QPDFObjectHandle r = item.getKey("/Rect");
                        em.pdfRects.push_back({std::min(r.getArrayItem(0).getNumericValue(),
                                                        r.getArrayItem(2).getNumericValue()),
                                               std::min(r.getArrayItem(1).getNumericValue(),
                                                        r.getArrayItem(3).getNumericValue()),
                                               std::max(r.getArrayItem(0).getNumericValue(),
                                                        r.getArrayItem(2).getNumericValue()),
                                               std::max(r.getArrayItem(1).getNumericValue(),
                                                        r.getArrayItem(3).getNumericValue())});
                    }
                    if (!em.pdfRects.empty()) {
                        snap.markups.push_back(std::move(em));
                        outHasAnyMarkups = true;
                        modified = true;
                        continue;
                    }
                }

                if (isBoolTrue(item, KEY_NOTE_TAG)) {
                    modified = true;
                    continue;
                }
                if (subtype == "/Popup" && item.hasKey("/Parent")) {
                    QPDFObjectHandle parent = item.getKey("/Parent");
                    if (parent.isDictionary() && parent.hasKey("/Subtype") && parent.getKey("/Subtype").isName()) {
                        const std::string pSub = parent.getKey("/Subtype").getName();
                        if (pSub == "/Text" || pSub == "/Highlight" || pSub == "/Underline" || pSub == "/StrikeOut") {
                            modified = true;
                            continue;
                        }
                    }
                }

                size_t parsedSeq = 0;
                const bool hasValidSeq = (item.hasKey("/NM") && item.getKey("/NM").isString()) ?
                                                 tryParseXoppSeq(item.getKey("/NM").getUTF8Value(), parsedSeq) :
                                                 false;
                const bool isXopp = isBoolTrue(item, KEY_ANNOT_TAG) || hasValidSeq;
                const bool isInkSubtype = (subtype == "/Ink");

                std::vector<std::vector<std::pair<double, double>>> subpaths;
                const bool hasInkList = isInkSubtype && extractInkSubpaths(item, subpaths);

                if (isXopp || hasInkList) {
                    ExtractedInkAnnot ext;
                    ext.isXoppAnnot = isXopp;
                    ext.hasValidSeq = hasValidSeq;
                    ext.xoppSeq = parsedSeq;
                    ext.pdfSubpaths = std::move(subpaths);
                    ext.color = parseAnnotColor(item);
                    if (item.hasKey("/CA") && item.getKey("/CA").isNumber()) {
                        ext.alpha = std::clamp(item.getKey("/CA").getNumericValue(), 0.0, 1.0);
                    }
                    if (item.hasKey("/BS") && item.getKey("/BS").isDictionary()) {
                        QPDFObjectHandle bs = item.getKey("/BS");
                        if (bs.hasKey("/W") && bs.getKey("/W").isNumber()) {
                            ext.lineWidth = std::max(0.2, bs.getKey("/W").getNumericValue());
                        }
                    } else if (item.hasKey("/Border") && item.getKey("/Border").isArray() &&
                               item.getKey("/Border").getArrayNItems() >= 3 &&
                               item.getKey("/Border").getArrayItem(2).isNumber()) {
                        const double w = item.getKey("/Border").getArrayItem(2).getNumericValue();
                        if (w > 0.0) {
                            ext.lineWidth = w;
                        }
                    }
                    if (item.hasKey(KEY_ANNOT_PTS) && item.getKey(KEY_ANNOT_PTS).isInteger()) {
                        ext.recordedPts = static_cast<size_t>(std::max<long long>(0, item.getKey(KEY_ANNOT_PTS).getIntValue()));
                    }
                    if (item.hasKey("/AP") && item.getKey("/AP").isDictionary()) {
                        QPDFObjectHandle ap = item.getKey("/AP");
                        if (ap.hasKey("/N") && ap.getKey("/N").isStream()) {
                            try {
                                auto buf = ap.getKey("/N").getStreamData();
                                if (buf && buf->getSize() > 0 && buf->getSize() <= 65536) {
                                    std::string streamStr(reinterpret_cast<const char*>(buf->getBuffer()), buf->getSize());
                                    if (streamStr.find("0 J") != std::string::npos) {
                                        ext.lineCap = 0;
                                    } else if (streamStr.find("2 J") != std::string::npos) {
                                        ext.lineCap = 2;
                                    } else if (streamStr.find("1 J") != std::string::npos) {
                                        ext.lineCap = 1;
                                    }
                                }
                            } catch (...) {
                            }
                        }
                    }
                    snap.annots.push_back(std::move(ext));
                    outHasAnyInk = true;
                    modified = true;
                } else {
                    kept.push_back(item);
                }
            }

            if (!(stripOverlaysAndInsertedPages && isInserted) && modified) {
                if (kept.empty()) {
                    dict.removeKey("/Annots");
                } else {
                    dict.replaceKey("/Annots", QPDFObjectHandle::newArray(kept));
                }
            }
        }

        outPageInks.push_back(std::move(snap));

        if (stripOverlaysAndInsertedPages && isInserted) {
            pageHelper.removePage(page);
            continue;
        }

        if (stripOverlaysAndInsertedPages) {
            // Remove tagged overlay content streams from original PDF pages
            if (dict.hasKey("/Contents")) {
                QPDFObjectHandle contents = dict.getKey("/Contents");
                if (contents.isArray()) {
                    std::vector<QPDFObjectHandle> kept;
                    const int n = contents.getArrayNItems();
                    for (int i = 0; i < n; i++) {
                        QPDFObjectHandle item = contents.getArrayItem(i);
                        if (!hasOverlayTag(item)) {
                            kept.push_back(item);
                        }
                    }
                    if (kept.size() != static_cast<size_t>(n)) {
                        dict.replaceKey("/Contents", QPDFObjectHandle::newArray(kept));
                    }
                } else if (hasOverlayTag(contents)) {
                    dict.removeKey("/Contents");
                }
            }

            // Clean /XoppFx* form XObjects added by previous saves
            QPDFObjectHandle resources = page.getAttribute("/Resources", false);
            if (resources.isDictionary() && resources.hasKey("/XObject")) {
                QPDFObjectHandle xobjs = resources.getKey("/XObject");
                if (xobjs.isDictionary()) {
                    std::vector<std::string> toRemove;
                    for (const auto& key: xobjs.getKeys()) {
                        if (key.rfind("/XoppFx", 0) == 0) {
                            toRemove.push_back(key);
                        }
                    }
                    for (const auto& key: toRemove) {
                        xobjs.removeKey(key);
                    }
                }
            }
        }
    }

    outHasRemainingPages = !pageHelper.getAllPages().empty();
}

PdfPageTransform finalizeTransformForPage(const PdfPageTransform& rawTf, double xojPageW, double xojPageH) {
    PdfPageTransform tf = rawTf;
    const double cropW = std::max(1.0, tf.urx - tf.llx);
    const double cropH = std::max(1.0, tf.ury - tf.lly);
    const double dispW = (tf.rot == 90 || tf.rot == 270) ? cropH : cropW;
    const double dispH = (tf.rot == 90 || tf.rot == 270) ? cropW : cropH;
    tf.sx = dispW / std::max(1.0, xojPageW);
    tf.sy = dispH / std::max(1.0, xojPageH);
    return tf;
}

std::vector<Point> convertPdfSubpathToPoints(const std::vector<std::pair<double, double>>& subpath,
                                             const PdfPageTransform& tf) {
    std::vector<Point> pts;
    pts.reserve(subpath.size() + 1);
    for (const auto& [px, py]: subpath) {
        const auto [x, y] = tf.toXoj(px, py);
        pts.emplace_back(x, y);
    }
    if (pts.size() == 1) {
        pts.emplace_back(pts.front().x + 0.02, pts.front().y);
    }
    return pts;
}

std::unique_ptr<Stroke> createStrokeFromExternalInk(const ExtractedInkAnnot& ext,
                                                    const std::vector<std::pair<double, double>>& subpath,
                                                    const PdfPageTransform& tf) {
    auto s = std::make_unique<Stroke>();
    Color c = ext.color;
    const bool isHl = ext.alpha < 0.85;
    if (isHl) {
        c.alpha = static_cast<uint8_t>(std::clamp<int>(static_cast<int>(std::lround(ext.alpha * 255.0)), 1, 254));
    } else {
        c.alpha = 0xFFU;
    }
    s->setColor(c);
    const double wScale = std::max(0.01, tf.widthScale());
    s->setWidth(std::max(0.3, ext.lineWidth / wScale));
    s->setToolType(isHl ? StrokeTool::HIGHLIGHTER : StrokeTool::PEN);
    if (ext.lineCap == 0) {
        s->setStrokeCapStyle(StrokeCapStyle::BUTT);
    } else if (ext.lineCap == 2) {
        s->setStrokeCapStyle(StrokeCapStyle::SQUARE);
    } else {
        s->setStrokeCapStyle(StrokeCapStyle::ROUND);
    }
    s->setPointVector(convertPdfSubpathToPoints(subpath, tf));
    return s;
}

Layer* getOrCreateTopVisibleLayer(PageRef page) {
    Layer* fallback = nullptr;
    for (Layer* layer: page->getLayers()) {
        fallback = layer;
    }
    for (auto it = page->getLayers().rbegin(); it != page->getLayers().rend(); ++it) {
        if ((*it)->isVisible()) {
            return *it;
        }
    }
    if (fallback) {
        return fallback;
    }
    return page->getSelectedLayer();
}

std::vector<const PageInkSnapshot*> mapDocumentPagesToInkSnapshots(Document* doc,
                                                                   const std::vector<PageInkSnapshot>& pageInks) {
    std::vector<const PageInkSnapshot*> cleanBgSnaps;
    std::vector<const PageInkSnapshot*> insertedSnaps;
    cleanBgSnaps.reserve(pageInks.size());
    insertedSnaps.reserve(pageInks.size());

    for (const auto& snap: pageInks) {
        if (snap.wasInsertedNotePage) {
            insertedSnaps.push_back(&snap);
        } else {
            cleanBgSnaps.push_back(&snap);
        }
    }

    std::vector<const PageInkSnapshot*> result(doc->getPageCount(), nullptr);
    size_t insertedOrd = 0;
    for (size_t i = 0; i < doc->getPageCount(); i++) {
        const size_t bgNo = doc->getPage(i)->getPdfPageNr();
        if (bgNo != npos) {
            if (bgNo < cleanBgSnaps.size()) {
                result[i] = cleanBgSnaps[bgNo];
            } else if (insertedSnaps.empty() && doc->getPageCount() == pageInks.size()) {
                result[i] = &pageInks[i];
            }
        } else {
            if (insertedOrd < insertedSnaps.size()) {
                result[i] = insertedSnaps[insertedOrd++];
            } else if (insertedSnaps.empty() && doc->getPageCount() == pageInks.size()) {
                // Fallback when an external tool stripped /XournalppInsertedPage while keeping all pages
                result[i] = &pageInks[i];
            }
        }
    }
    return result;
}

void syncNativeInkIntoDocument(Document* doc, const std::vector<PageInkSnapshot>& pageInks,
                               const std::unordered_set<size_t>& bakedSeqs, bool isNativeInkDoc) {
    if (!doc) {
        return;
    }

    const auto pageSnapMap = mapDocumentPagesToInkSnapshots(doc, pageInks);

    if (isNativeInkDoc) {
        std::unordered_map<size_t, ExtractedInkAnnot> survivingBySeq;
        for (const auto& snap: pageInks) {
            for (const auto& ext: snap.annots) {
                if (ext.isXoppAnnot && ext.hasValidSeq) {
                    survivingBySeq[ext.xoppSeq] = ext;
                }
            }
        }

        // Match Xournal++ strokes in the exact same traversal order used during save (including hidden layers).
        // First pass: validate that surviving external xopp-ink-* seqs align cleanly with unbaked visible strokes.
        std::unordered_set<size_t> visibleUnbakedSeqs;
        size_t totalDocStrokes = 0;
        for (size_t i = 0; i < doc->getPageCount(); i++) {
            PageRef p = doc->getPage(i);
            for (const Layer* layer: p->getLayersView()) {
                const bool visible = layer->isVisible();
                for (const auto& elemPtr: layer->getElementsView()) {
                    if (elemPtr->getType() != ELEMENT_STROKE) {
                        continue;
                    }
                    const auto* stroke = static_cast<const Stroke*>(elemPtr);
                    if (stroke->getPointCount() < 2) {
                        continue;
                    }
                    const size_t mySeq = totalDocStrokes++;
                    if (visible && bakedSeqs.count(mySeq) == 0) {
                        visibleUnbakedSeqs.insert(mySeq);
                    }
                }
            }
        }

        bool canInferDeletion = true;
        for (const auto& [extSeq, _]: survivingBySeq) {
            if (visibleUnbakedSeqs.count(extSeq) == 0) {
                // Sequence drifted onto a hidden/baked stroke or out of bounds (e.g. legacy file without layer visible flag).
                g_warning("InplacePdfPersistence: Detected Ink seq mismatch (seq=%zu, totalStrokes=%zu, visibleUnbaked=%zu); skipping deletion inference.",
                          extSeq, totalDocStrokes, visibleUnbakedSeqs.size());
                canInferDeletion = false;
                break;
            }
        }
        if (canInferDeletion && survivingBySeq.size() > visibleUnbakedSeqs.size()) {
            canInferDeletion = false;
        }

        size_t seq = 0;
        for (size_t i = 0; i < doc->getPageCount(); i++) {
            PageRef p = doc->getPage(i);
            const PageInkSnapshot* snap = pageSnapMap[i];
            const bool hasTf = (snap != nullptr);
            const PdfPageTransform tf = hasTf ?
                                                finalizeTransformForPage(snap->transform, p->getWidth(),
                                                                         p->getHeight()) :
                                                PdfPageTransform{};

            for (Layer* layer: p->getLayers()) {
                const bool layerVisible = layer->isVisible();
                std::vector<const Element*> toRemove;
                std::vector<std::unique_ptr<Stroke>> toAdd;

                for (const auto& elemPtr: layer->getElements()) {
                    if (elemPtr->getType() != ELEMENT_STROKE) {
                        continue;
                    }
                    auto* stroke = static_cast<Stroke*>(elemPtr.get());
                    if (stroke->getPointCount() < 2) {
                        continue;
                    }

                    const size_t mySeq = seq++;
                    if (!layerVisible || bakedSeqs.count(mySeq) != 0) {
                        // Hidden layer or intentionally baked into /XoppFx* for Z-order / opacity / blend fidelity.
                        continue;
                    }
                    auto it = survivingBySeq.find(mySeq);
                    if (it == survivingBySeq.end()) {
                        if (canInferDeletion) {
                            // Deleted in an external PDF reader!
                            toRemove.push_back(stroke);
                        }
                        continue;
                    }

                    const ExtractedInkAnnot& ext = it->second;
                    // Color edited externally
                    if (ext.color.red != stroke->getColor().red || ext.color.green != stroke->getColor().green ||
                        ext.color.blue != stroke->getColor().blue) {
                        Color updated = ext.color;
                        updated.alpha = stroke->getColor().alpha;
                        stroke->setColor(updated);
                    }

                    // Path edited or split in an external PDF reader
                    if (hasTf && !ext.pdfSubpaths.empty()) {
                        const auto& firstPath = ext.pdfSubpaths[0];
                        bool pathChanged = (ext.pdfSubpaths.size() != 1) ||
                                           (firstPath.size() != stroke->getPointCount());
                        if (!pathChanged && stroke->getPointCount() > 0 && !firstPath.empty()) {
                            const auto [fx, fy] = tf.toXoj(firstPath.front().first, firstPath.front().second);
                            const auto [lx, ly] = tf.toXoj(firstPath.back().first, firstPath.back().second);
                            const Point origFirst = stroke->getPoint(0);
                            const Point origLast = stroke->getPoint(stroke->getPointCount() - 1);
                            if (std::hypot(fx - origFirst.x, fy - origFirst.y) > 0.6 ||
                                std::hypot(lx - origLast.x, ly - origLast.y) > 0.6) {
                                pathChanged = true;
                            }
                        }
                        if (pathChanged) {
                            stroke->setPointVector(convertPdfSubpathToPoints(firstPath, tf));
                            for (size_t sIdx = 1; sIdx < ext.pdfSubpaths.size(); sIdx++) {
                                auto extra = stroke->cloneStroke();
                                extra->setPointVector(convertPdfSubpathToPoints(ext.pdfSubpaths[sIdx], tf));
                                toAdd.push_back(std::move(extra));
                            }
                        }
                    }
                }

                for (const Element* rem: toRemove) {
                    layer->removeElement(rem);
                }
                for (auto& added: toAdd) {
                    layer->addElement(std::move(added));
                }
            }
        }
    }

    // Import newly added external /Subtype /Ink annotations (either from another reader or plain external PDF)
    for (size_t i = 0; i < doc->getPageCount(); i++) {
        PageRef p = doc->getPage(i);
        const PageInkSnapshot* snap = pageSnapMap[i];
        if (!snap) {
            continue;
        }
        const PdfPageTransform tf = finalizeTransformForPage(snap->transform, p->getWidth(), p->getHeight());

        Layer* targetLayer = nullptr;
        for (const auto& ext: snap->annots) {
            if (isNativeInkDoc && ext.isXoppAnnot) {
                continue;
            }
            for (const auto& subpath: ext.pdfSubpaths) {
                if (subpath.empty()) {
                    continue;
                }
                if (!targetLayer) {
                    targetLayer = getOrCreateTopVisibleLayer(p);
                }
                targetLayer->addElement(createStrokeFromExternalInk(ext, subpath, tf));
            }
        }
    }
}

void syncStickyNotesIntoDocument(Document* doc, const std::vector<PageInkSnapshot>& pageInks) {
    if (!doc) {
        return;
    }
    const auto pageSnapMap = mapDocumentPagesToInkSnapshots(doc, pageInks);
    std::unique_lock<Document> lock(*doc);
    for (size_t i = 0; i < doc->getPageCount(); i++) {
        const PageInkSnapshot* snap = pageSnapMap[i];
        if (!snap) {
            continue;
        }
        PageRef p = doc->getPage(i);
        const PdfPageTransform tf = finalizeTransformForPage(snap->transform, p->getWidth(), p->getHeight());

        std::unordered_set<std::string> presentIds;
        presentIds.reserve(snap->notes.size());
        for (const auto& ext: snap->notes) {
            presentIds.insert(ext.id);
        }

        // Remove sticky notes that were previously exported on this PDF page but deleted externally.
        // Notes never exported to this PDF (absent from exportedNoteIds) are preserved.
        if (!snap->exportedNoteIds.empty()) {
            std::vector<std::string> deletedIds;
            for (const auto& existing: p->getStickyNotes()) {
                if (snap->exportedNoteIds.count(existing.id) != 0 && presentIds.count(existing.id) == 0) {
                    deletedIds.push_back(existing.id);
                }
            }
            for (const auto& delId: deletedIds) {
                p->removeStickyNote(delId);
            }
        }

        for (const auto& ext: snap->notes) {
            if (const auto* existing = p->findStickyNoteById(ext.id); existing != nullptr) {
                PdfStickyNote updated = *existing;
                bool changed = false;
                if (updated.origPdfKey != ext.origPdfKey && !ext.origPdfKey.empty()) {
                    updated.origPdfKey = ext.origPdfKey;
                }

                // 1) Text sync: use private snapshot when available; otherwise compare against regenerated plain text.
                if (ext.hasPrivateSnapshot) {
                    if (ext.hasExternalTextEdit && ext.noteText != existing->noteText) {
                        updated.noteText = ext.noteText;
                        changed = true;
                    }
                } else {
                    const bool isAi = isAiStickyNoteModel(*existing);
                    const std::string expectedPlain =
                            UniversalPdfNoteFormat::formatUniversalPdfStickyNote(existing->noteText,
                                                                                 existing->quoteText, isAi);
                    const std::string rawNorm = UniversalPdfNoteFormat::normalizePdfLf(existing->noteText);
                    if (ext.diskPlainLf != expectedPlain && ext.diskPlainLf != rawNorm) {
                        const std::string stripped = UniversalPdfNoteFormat::stripAutoQuoteHeaderIfPresent(
                                ext.diskPlainLf, existing->quoteText, ext.headerSnap);
                        if (stripped != existing->noteText) {
                            updated.noteText = stripped;
                            changed = true;
                        }
                    }
                }

                // 2) Color sync: honor external recolor instead of blindly reverting to /XoppOrigColor.
                const bool diskRgbDiffersFromExisting =
                        ext.color.red != existing->color.red || ext.color.green != existing->color.green ||
                        ext.color.blue != existing->color.blue;
                if (ext.hasExternalColorEdit && diskRgbDiffersFromExisting) {
                    updated.color = ext.color;
                    changed = true;
                } else if (!ext.hasOrigColor && !ext.hasExportColor) {
                    const bool isAi = isAiStickyNoteModel(*existing);
                    const Color expectedExt = chooseExternalNoteColor(*existing, isAi);
                    const bool diskMatchesExpected =
                            ext.diskColor.red == expectedExt.red && ext.diskColor.green == expectedExt.green &&
                            ext.diskColor.blue == expectedExt.blue;
                    if (!diskMatchesExpected && diskRgbDiffersFromExisting) {
                        updated.color = ext.diskColor;
                        changed = true;
                    }
                }

                // 3) Position sync when moved in an external reader.
                if (ext.hasRect) {
                    const auto p1 = tf.toXoj(ext.rectX1, ext.rectY2);
                    const auto p2 = tf.toXoj(ext.rectX2, ext.rectY1);
                    const double nx =
                            std::clamp(std::min(p1.first, p2.first), 0.0,
                                       std::max(0.0, p->getWidth() - STICKY_NOTE_ICON_SIZE));
                    const double ny =
                            std::clamp(std::min(p1.second, p2.second), 0.0,
                                       std::max(0.0, p->getHeight() - STICKY_NOTE_ICON_SIZE));
                    if (std::hypot(nx - existing->x, ny - existing->y) > 0.5) {
                        updated.x = nx;
                        updated.y = ny;
                        changed = true;
                    }
                }

                // 4) Author sync when non-empty and changed externally.
                if (!ext.author.empty() && ext.author != existing->author) {
                    updated.author = ext.author;
                    changed = true;
                }

                if (changed) {
                    updated.dirty = true;
                    p->addOrUpdateStickyNote(updated);
                } else if (updated.origPdfKey != existing->origPdfKey) {
                    p->addOrUpdateStickyNote(updated);
                }
                continue;
            }
            PdfStickyNote note;
            note.id = ext.id;
            note.noteText = ext.noteText;
            note.author = ext.author;
            note.quoteText = ext.quoteText;
            note.color = ext.color;
            note.fromExternalPdf = ext.fromExternalPdf;
            note.isTranslationNote = ext.isTranslationNote;
            note.origPdfKey = ext.origPdfKey;
            note.dirty = false;
            if (ext.hasRect) {
                const auto p1 = tf.toXoj(ext.rectX1, ext.rectY2);
                const auto p2 = tf.toXoj(ext.rectX2, ext.rectY1);
                note.x = std::clamp(std::min(p1.first, p2.first), 0.0,
                                    std::max(0.0, p->getWidth() - STICKY_NOTE_ICON_SIZE));
                note.y = std::clamp(std::min(p1.second, p2.second), 0.0,
                                    std::max(0.0, p->getHeight() - STICKY_NOTE_ICON_SIZE));
            }
            p->addOrUpdateStickyNote(note);
        }
    }
}

void syncTextMarkupsIntoDocument(Document* doc, const std::vector<PageInkSnapshot>& pageInks) {
    if (!doc) {
        return;
    }
    const auto pageSnapMap = mapDocumentPagesToInkSnapshots(doc, pageInks);
    std::unique_lock<Document> lock(*doc);
    for (size_t i = 0; i < doc->getPageCount(); i++) {
        const PageInkSnapshot* snap = pageSnapMap[i];
        if (!snap || snap->markups.empty()) {
            continue;
        }
        PageRef p = doc->getPage(i);
        const PdfPageTransform tf = finalizeTransformForPage(snap->transform, p->getWidth(), p->getHeight());

        std::vector<XojPdfPage::GlyphLayoutItem> layout;
        bool loadedLayout = false;
        auto loadLayoutOnce = [&]() {
            if (loadedLayout) {
                return;
            }
            loadedLayout = true;
            if (p->getPdfPageNr() != npos) {
                if (auto pdfPg = doc->getPdfPage(p->getPdfPageNr())) {
                    layout = pdfPg->getTextLayout();
                }
            }
        };

        for (const auto& ext: snap->markups) {
            if (p->findTextMarkupById(ext.id) != nullptr) {
                continue;
            }
            PdfTextMarkup mk;
            mk.id = ext.id;
            mk.kind = ext.kind;
            mk.color = ext.color;
            mk.opacity = ext.opacity;
            mk.noteText = ext.noteText;
            mk.author = ext.author;
            mk.quoteText = ext.quoteText;
            mk.fromExternalPdf = ext.fromExternalPdf;
            mk.origPdfKey = ext.origPdfKey;
            mk.dirty = false;
            mk.quads.reserve(ext.pdfRects.size());
            for (const auto& r: ext.pdfRects) {
                const auto p1 = tf.toXoj(r[0], r[3]);
                const auto p2 = tf.toXoj(r[2], r[1]);
                mk.quads.push_back({std::min(p1.first, p2.first), std::min(p1.second, p2.second),
                                    std::max(p1.first, p2.first), std::max(p1.second, p2.second)});
            }

            if (mk.quoteText.empty() && !mk.quads.empty()) {
                loadLayoutOnce();
                if (!layout.empty()) {
                    std::string extracted;
                    for (const auto& g: layout) {
                        const double cx = (g.rect.x1 + g.rect.x2) * 0.5;
                        const double cy = (g.rect.y1 + g.rect.y2) * 0.5;
                        bool inside = false;
                        for (const auto& q: mk.quads) {
                            if (cx >= q.x1 - 1.5 && cx <= q.x2 + 1.5 && cy >= q.y1 - 1.5 && cy <= q.y2 + 1.5) {
                                inside = true;
                                break;
                            }
                        }
                        if (inside) {
                            extracted += g.utf8;
                        }
                    }
                    // Collapse trailing whitespace
                    while (!extracted.empty() && (extracted.back() == ' ' || extracted.back() == '\n')) {
                        extracted.pop_back();
                    }
                    mk.quoteText = std::move(extracted);
                }
            }
            p->addOrUpdateTextMarkup(mk);
        }
    }
}

struct PageOverlayPlan {
    bool hasNonStroke = false;
    bool hasBlendModeLayer = false;
    std::unordered_set<const Stroke*> bakedStrokes;
    std::vector<size_t> bakedSeqs;
    std::vector<size_t> hiddenSeqs;
};

bool rectsIntersectPadded(const xoj::util::Rectangle<double>& a, const xoj::util::Rectangle<double>& b,
                          double pad = 0.5) {
    return (a.x - pad) < (b.x + b.width + pad) && (a.x + a.width + pad) > (b.x - pad) &&
           (a.y - pad) < (b.y + b.height + pad) && (a.y + a.height + pad) > (b.y - pad);
}

PageOverlayPlan computePageOverlayPlan(ConstPageRef p, size_t& ioGlobalSeq) {
    struct OrderedElem {
        size_t order = 0;
        const Stroke* stroke = nullptr;
        size_t seq = npos;
        xoj::util::Rectangle<double> bbox{};
        bool baked = false;
    };

    PageOverlayPlan plan;
    std::vector<OrderedElem> elems;
    std::vector<size_t> nonStrokeIndices;
    std::vector<size_t> strokeIndices;

    size_t order = 0;
    for (const Layer* layer: p->getLayersView()) {
        const bool visible = layer->isVisible();
        const bool forceBakeLayer =
                visible && (layer->getOpacity() < 0.999 || layer->getBlendMode() != Layer::BlendMode::Normal);
        if (visible && layer->getBlendMode() != Layer::BlendMode::Normal) {
            plan.hasBlendModeLayer = true;
        }
        for (const auto& elem: layer->getElementsView()) {
            if (elem->getType() == ELEMENT_STROKE) {
                const auto* s = static_cast<const Stroke*>(elem);
                if (s->getPointCount() < 2) {
                    continue;
                }
                const size_t mySeq = ioGlobalSeq++;
                if (!visible) {
                    // Hidden layers keep global seq alignment without entering the overlay or /Annots.
                    plan.hiddenSeqs.push_back(mySeq);
                    continue;
                }
                OrderedElem rec;
                rec.order = order++;
                rec.bbox = elem->getBoundingBox();
                rec.stroke = s;
                rec.seq = mySeq;
                rec.baked = forceBakeLayer;
                strokeIndices.push_back(elems.size());
                elems.push_back(rec);
            } else {
                if (!visible) {
                    continue;
                }
                OrderedElem rec;
                rec.order = order++;
                rec.bbox = elem->getBoundingBox();
                plan.hasNonStroke = true;
                nonStrokeIndices.push_back(elems.size());
                elems.push_back(rec);
            }
        }
    }

    if (strokeIndices.empty()) {
        return plan;
    }

    // Seed: strokes below an overlapping non-stroke element, or already force-baked by translucent/blend layers.
    bool changed = false;
    for (size_t si: strokeIndices) {
        auto& sRec = elems[si];
        if (sRec.baked) {
            changed = true;
            continue;
        }
        for (size_t ni: nonStrokeIndices) {
            const auto& nRec = elems[ni];
            if (nRec.order > sRec.order && rectsIntersectPadded(sRec.bbox, nRec.bbox)) {
                sRec.baked = true;
                changed = true;
                break;
            }
        }
    }

    // Transitive closure to fixed point: strokes below a baked stroke whose bboxes intersect
    // must also be baked so /Annots never renders above content already baked into /XoppFx*.
    while (changed) {
        changed = false;
        for (size_t si: strokeIndices) {
            auto& sRec = elems[si];
            if (sRec.baked) {
                continue;
            }
            for (size_t bi: strokeIndices) {
                const auto& bRec = elems[bi];
                if (bRec.baked && bRec.order > sRec.order && rectsIntersectPadded(sRec.bbox, bRec.bbox)) {
                    sRec.baked = true;
                    changed = true;
                    break;
                }
            }
        }
    }

    for (size_t si: strokeIndices) {
        const auto& sRec = elems[si];
        if (sRec.baked) {
            plan.bakedStrokes.insert(sRec.stroke);
            plan.bakedSeqs.push_back(sRec.seq);
        }
    }
    return plan;
}

bool pageNeedsOverlay(ConstPageRef p, const PageOverlayPlan& plan) {
    const size_t bgNo = p->getPdfPageNr();
    if (bgNo == npos) {
        return true;
    }
    const PageTypeFormat fmt = p->getBackgroundType().format;
    if (fmt != PageTypeFormat::Pdf && fmt != PageTypeFormat::Plain) {
        return true;
    }
    return plan.hasNonStroke || !plan.bakedStrokes.empty();
}

struct PageRenderEntry {
    bool hasOverlay = false;
    size_t pdfBgPageNr = npos;
};

struct OverlaySliceMeta {
    size_t docPageIdx = 0;
    size_t pdfBgPageNr = npos;
    Layer::BlendMode blendMode = Layer::BlendMode::Normal;
    double opacity = 1.0;  // Applied via ExtGState /ca /CA when blendMode != Normal
};

static cairo_status_t writeToStringStream(void* closure, const unsigned char* data, unsigned int length) {
    auto* ss = static_cast<std::stringstream*>(closure);
    ss->write(reinterpret_cast<const char*>(data), length);
    return CAIRO_STATUS_SUCCESS;
}

class MemoryCairoPdfExport: public XojCairoPdfExport {
public:
    MemoryCairoPdfExport(const Document* doc, ProgressListener* progressListener):
            XojCairoPdfExport(doc, progressListener) {}

    bool renderNonStrokeOverlayStream(std::stringstream& outStream, std::vector<OverlaySliceMeta>& outSlices,
                                      std::unordered_set<size_t>& outBakedSeqs) {
        this->surface = cairo_pdf_surface_create_for_stream(writeToStringStream, &outStream, 0, 0);
        this->cr = cairo_create(this->surface);
        configureCairoFontOptions();
        if (cairo_surface_status(this->surface) != CAIRO_STATUS_SUCCESS) {
            this->lastError = _("Failed to initialize Cairo PDF overlay surface");
            return false;
        }

        const size_t pageCount = doc->getPageCount();
        outSlices.clear();
        outSlices.reserve(pageCount);
        outBakedSeqs.clear();
        bool renderedAny = false;
        size_t globalSeq = 0;

        for (size_t i = 0; i < pageCount; i++) {
            PageRef p = doc->getPage(i);
            const size_t bgNo = p->getPdfPageNr();
            const PageOverlayPlan plan = computePageOverlayPlan(p, globalSeq);
            for (size_t seq: plan.bakedSeqs) {
                outBakedSeqs.insert(seq);
            }
            for (size_t seq: plan.hiddenSeqs) {
                // Hidden strokes are omitted from /Annots, so mark them as non-exported to prevent deletion inference.
                outBakedSeqs.insert(seq);
            }
            if (!pageNeedsOverlay(p, plan)) {
                continue;
            }
            if (bgNo != npos && plan.hasBlendModeLayer) {
                // Preserve exact painter's order across Normal and Multiply/Screen layers over the base PDF.
                exportSplitSlicesForPdfBgPage(i, bgNo, p, plan, outSlices);
            } else {
                exportNonStrokePage(p, plan, bgNo == npos);
                outSlices.push_back({i, bgNo, Layer::BlendMode::Normal, 1.0});
            }
            renderedAny = true;
        }

        if (!endPdf()) {
            return false;
        }
        if (!renderedAny) {
            outStream.str({});
            outStream.clear();
        }
        return true;
    }

private:
    static std::vector<const Element*> collectLayerDrawList(const Layer* layer, const PageOverlayPlan& plan) {
        std::vector<const Element*> toDraw;
        for (const auto& elem: layer->getElementsView()) {
            if (elem->getType() != ELEMENT_STROKE) {
                toDraw.push_back(elem);
            } else {
                const auto* s = static_cast<const Stroke*>(elem);
                if (plan.bakedStrokes.count(s) != 0) {
                    toDraw.push_back(elem);
                }
            }
        }
        return toDraw;
    }

    static cairo_operator_t toCairoOperator(Layer::BlendMode mode) {
        if (mode == Layer::BlendMode::Multiply) {
            return CAIRO_OPERATOR_MULTIPLY;
        }
        if (mode == Layer::BlendMode::Screen) {
            return CAIRO_OPERATOR_SCREEN;
        }
        return CAIRO_OPERATOR_OVER;
    }

    void drawLayerSlice(const Layer* layer, const std::vector<const Element*>& toDraw, xoj::view::Context& ctx,
                        bool applyBlendAndOpacity) {
        const double layerOpacity = std::clamp(layer->getOpacity(), 0.05, 1.0);
        const Layer::BlendMode blendMode = layer->getBlendMode();
        const bool useLayerGroup =
                applyBlendAndOpacity && (layerOpacity < 0.999 || blendMode != Layer::BlendMode::Normal);
        if (useLayerGroup) {
            cairo_save(this->cr);
            cairo_push_group(this->cr);
        }
        for (const Element* elem: toDraw) {
            auto elemView = xoj::view::ElementView::createFromElement(elem);
            if (elemView) {
                elemView->draw(ctx);
            }
        }
        if (useLayerGroup) {
            cairo_pop_group_to_source(this->cr);
            cairo_set_operator(this->cr, toCairoOperator(blendMode));
            cairo_paint_with_alpha(this->cr, layerOpacity);
            cairo_restore(this->cr);
        }
    }

    void exportSplitSlicesForPdfBgPage(size_t docPageIdx, size_t bgNo, ConstPageRef p, const PageOverlayPlan& plan,
                                       std::vector<OverlaySliceMeta>& outSlices) {
        auto flushNormalBatch = [&](const std::vector<std::pair<const Layer*, std::vector<const Element*>>>& batch,
                                    bool includeBg) {
            if (batch.empty() && !includeBg) {
                return;
            }
            cairo_pdf_surface_set_size(this->surface, p->getWidth(), p->getHeight());
            DocumentView view;
            cairo_save(this->cr);
            view.initDrawing(p, this->cr, true);
            if (includeBg) {
                xoj::view::BackgroundFlags flags;
                flags.showPDF = xoj::view::HIDE_PDF_BACKGROUND;
                flags.showImage = xoj::view::SHOW_IMAGE_BACKGROUND;
                flags.showRuling = xoj::view::SHOW_RULING_BACKGROUND;
                flags.forceBackgroundColor = xoj::view::DONT_FORCE_BACKGROUND_COLOR;
                view.drawBackground(flags);
            }
            xoj::view::Context ctx{this->cr, xoj::view::NORMAL_NON_AUDIO, xoj::view::HIDE_CURRENT_EDITING,
                                   xoj::view::NORMAL_COLOR, p->getHighlighterOperator()};
            for (const auto& [layer, toDraw]: batch) {
                drawLayerSlice(layer, toDraw, ctx, true);
            }
            view.finializeDrawing();
            cairo_show_page(this->cr);
            cairo_restore(this->cr);
            outSlices.push_back({docPageIdx, bgNo, Layer::BlendMode::Normal, 1.0});
        };

        std::vector<std::pair<const Layer*, std::vector<const Element*>>> pendingNormal;
        const PageTypeFormat fmt = p->getBackgroundType().format;
        bool needBg = (fmt != PageTypeFormat::Pdf && fmt != PageTypeFormat::Plain);

        for (const Layer* layer: p->getLayersView()) {
            if (!layer->isVisible()) {
                continue;
            }
            auto toDraw = collectLayerDrawList(layer, plan);
            if (toDraw.empty()) {
                continue;
            }
            const Layer::BlendMode mode = layer->getBlendMode();
            if (mode == Layer::BlendMode::Normal) {
                pendingNormal.emplace_back(layer, std::move(toDraw));
                continue;
            }
            flushNormalBatch(pendingNormal, needBg);
            pendingNormal.clear();
            needBg = false;

            // Emit blend-mode layer into its own Isolated Form XObject; outer /ExtGState applies /BM and /ca /CA.
            cairo_pdf_surface_set_size(this->surface, p->getWidth(), p->getHeight());
            DocumentView view;
            cairo_save(this->cr);
            view.initDrawing(p, this->cr, true);
            xoj::view::Context ctx{this->cr, xoj::view::NORMAL_NON_AUDIO, xoj::view::HIDE_CURRENT_EDITING,
                                   xoj::view::NORMAL_COLOR, p->getHighlighterOperator()};
            drawLayerSlice(layer, toDraw, ctx, false);
            view.finializeDrawing();
            cairo_show_page(this->cr);
            cairo_restore(this->cr);
            outSlices.push_back({docPageIdx, bgNo, mode, std::clamp(layer->getOpacity(), 0.05, 1.0)});
        }

        flushNormalBatch(pendingNormal, needBg);
    }

    void exportNonStrokePage(ConstPageRef p, const PageOverlayPlan& plan, bool forcePaperColor) {
        cairo_pdf_surface_set_size(this->surface, p->getWidth(), p->getHeight());

        DocumentView view;
        cairo_save(this->cr);
        view.initDrawing(p, this->cr, true);

        xoj::view::BackgroundFlags flags;
        flags.showPDF = xoj::view::HIDE_PDF_BACKGROUND;
        flags.showImage = xoj::view::SHOW_IMAGE_BACKGROUND;
        flags.showRuling = xoj::view::SHOW_RULING_BACKGROUND;
        flags.forceBackgroundColor = forcePaperColor ? xoj::view::FORCE_AT_LEAST_BACKGROUND_COLOR :
                                                       xoj::view::DONT_FORCE_BACKGROUND_COLOR;
        view.drawBackground(flags);

        xoj::view::Context ctx{this->cr, xoj::view::NORMAL_NON_AUDIO, xoj::view::HIDE_CURRENT_EDITING,
                               xoj::view::NORMAL_COLOR, p->getHighlighterOperator()};
        if (plan.hasNonStroke || !plan.bakedStrokes.empty()) {
            for (const Layer* layer: p->getLayersView()) {
                if (!layer->isVisible()) {
                    continue;
                }
                auto toDraw = collectLayerDrawList(layer, plan);
                if (toDraw.empty()) {
                    continue;
                }
                drawLayerSlice(layer, toDraw, ctx, true);
            }
        }

        view.finializeDrawing();
        cairo_show_page(this->cr);
        cairo_restore(this->cr);
    }
};

void appendCairoFlatPathAsPdf(std::ostringstream& out, cairo_t* cr, const PdfPageTransform& tf, double& minX,
                              double& minY, double& maxX, double& maxY) {
    cairo_path_t* path = cairo_copy_path_flat(cr);
    if (!path) {
        return;
    }
    for (int i = 0; i < path->num_data; i += path->data[i].header.length) {
        const cairo_path_data_t* data = &path->data[i];
        switch (data->header.type) {
            case CAIRO_PATH_MOVE_TO: {
                const auto [px, py] = tf.toPdf(data[1].point.x, data[1].point.y);
                minX = std::min(minX, px);
                minY = std::min(minY, py);
                maxX = std::max(maxX, px);
                maxY = std::max(maxY, py);
                out << px << " " << py << " m ";
                break;
            }
            case CAIRO_PATH_LINE_TO: {
                const auto [px, py] = tf.toPdf(data[1].point.x, data[1].point.y);
                minX = std::min(minX, px);
                minY = std::min(minY, py);
                maxX = std::max(maxX, px);
                maxY = std::max(maxY, py);
                out << px << " " << py << " l ";
                break;
            }
            case CAIRO_PATH_CLOSE_PATH:
                out << "h ";
                break;
            default:
                break;
        }
    }
    cairo_path_destroy(path);
}

QPDFObjectHandle createInkAnnotForStroke(QPDF& pdf, const Stroke* s, size_t seq, const PdfPageTransform& tf,
                                         const std::string& modDate, double layerOpacity) {
    const auto& pts = s->getPointVector();
    if (pts.size() < 2) {
        return QPDFObjectHandle::newNull();
    }

    std::vector<std::pair<double, double>> pdfPts;
    pdfPts.reserve(pts.size());
    double minX = 1e30;
    double minY = 1e30;
    double maxX = -1e30;
    double maxY = -1e30;
    double maxWidth = s->getWidth();

    for (const auto& pt: pts) {
        const auto [px, py] = tf.toPdf(pt.x, pt.y);
        pdfPts.emplace_back(px, py);
        minX = std::min(minX, px);
        minY = std::min(minY, py);
        maxX = std::max(maxX, px);
        maxY = std::max(maxY, py);
        if (pt.z != Point::NO_PRESSURE && pt.z > 0.0) {
            maxWidth = std::max(maxWidth, pt.z);
        }
    }

    // Ensure near-zero-length dot strokes remain visible and erasable across all readers
    if (pdfPts.size() == 2 &&
        std::hypot(pdfPts[1].first - pdfPts[0].first, pdfPts[1].second - pdfPts[0].second) < 0.01) {
        pdfPts[1].first += 0.02;
        maxX = std::max(maxX, pdfPts[1].first);
    }

    const double wScale = std::max(0.01, tf.widthScale());
    const double scaledDefaultW = std::max(0.25, s->getWidth() * wScale);
    const double scaledMaxW = std::max(scaledDefaultW, maxWidth * wScale);

    const Color col = s->getColor();
    const double cr = col.red / 255.0;
    const double cg = col.green / 255.0;
    const double cb = col.blue / 255.0;

    const bool isHighlighter = (s->getToolType() == StrokeTool::HIGHLIGHTER);
    const bool hasFill = (s->getFill() != -1);
    const bool hasDashes = s->getLineStyle().hasDashes();
    const bool isFlatChisel =
            isHighlighter && s->getStrokeCapStyle() == StrokeCapStyle::BUTT && !hasDashes;
    const double clampedLayerOp = std::clamp(layerOpacity, 0.05, 1.0);
    const double strokeAlpha =
            (isHighlighter ? xoj::view::StrokeView::getEffectiveHighlighterAlpha(s) : 1.0) * clampedLayerOp;
    const double fillAlpha = (hasFill ? (s->getFill() / 255.0) : strokeAlpha) * (hasFill ? clampedLayerOp : 1.0);

    int capCode = 1;  // Round
    if (s->getStrokeCapStyle() == StrokeCapStyle::BUTT) {
        capCode = 0;
    } else if (s->getStrokeCapStyle() == StrokeCapStyle::SQUARE) {
        capCode = 2;
    }

    auto buildStrokeGeomStream = [&](std::ostringstream& out) {
        out << cr << " " << cg << " " << cb << " RG " << cr << " " << cg << " " << cb << " rg\n";
        out << capCode << " J 1 j\n";
        if (hasDashes) {
            out << "[ ";
            for (double d: s->getLineStyle().getDashes()) {
                out << (d * wScale) << " ";
            }
            out << "] 0 d\n";
        }
        if (isFlatChisel) {
            cairo_surface_t* rec = cairo_recording_surface_create(CAIRO_CONTENT_ALPHA, nullptr);
            cairo_t* rcr = cairo_create(rec);
            xoj::view::StrokeViewHelper::addFlatNibRibbonToCairo(rcr, pts, s->getWidth());
            appendCairoFlatPathAsPdf(out, rcr, tf, minX, minY, maxX, maxY);
            out << "f\n";
            cairo_destroy(rcr);
            cairo_surface_destroy(rec);
        } else if (s->hasPressure() && !isHighlighter) {
            cairo_surface_t* rec = cairo_recording_surface_create(CAIRO_CONTENT_ALPHA, nullptr);
            cairo_t* rcr = cairo_create(rec);
            if (hasDashes) {
                xoj::view::StrokeContourDashes(pts, s->getLineStyle().getDashes()).addToCairo(rcr, 0.0);
            } else {
                xoj::view::StrokeContour(pts).addToCairo(rcr);
            }
            appendCairoFlatPathAsPdf(out, rcr, tf, minX, minY, maxX, maxY);
            out << "f\n";
            cairo_destroy(rcr);
            cairo_surface_destroy(rec);
        } else {
            out << scaledDefaultW << " w " << pdfPts[0].first << " " << pdfPts[0].second << " m ";
            for (size_t k = 1; k < pdfPts.size(); k++) {
                out << pdfPts[k].first << " " << pdfPts[k].second << " l ";
            }
            out << "S\n";
        }
    };

    auto buildFillGeomStream = [&](std::ostringstream& out) {
        out << cr << " " << cg << " " << cb << " rg\n";
        out << pdfPts[0].first << " " << pdfPts[0].second << " m ";
        for (size_t k = 1; k < pdfPts.size(); k++) {
            out << pdfPts[k].first << " " << pdfPts[k].second << " l ";
        }
        out << "h f\n";
    };

    // Build inner geometry stream(s) before computing final padded /BBox & /Rect
    const bool useTransparencyGroup = isHighlighter || hasFill || strokeAlpha < 0.999 || fillAlpha < 0.999;
    std::ostringstream fillGeom;
    fillGeom.imbue(std::locale::classic());
    fillGeom << std::fixed << std::setprecision(2);
    if (hasFill) {
        buildFillGeomStream(fillGeom);
    }

    std::ostringstream strokeGeom;
    strokeGeom.imbue(std::locale::classic());
    strokeGeom << std::fixed << std::setprecision(2);
    buildStrokeGeomStream(strokeGeom);

    const double pad = scaledMaxW * 0.6 + 2.0;
    const double rllx = minX - pad;
    const double rlly = minY - pad;
    const double rurx = maxX + pad;
    const double rury = maxY + pad;

    auto makeRectArray = [&]() {
        QPDFObjectHandle arr = QPDFObjectHandle::newArray();
        arr.appendItem(QPDFObjectHandle::newReal(rllx, 2));
        arr.appendItem(QPDFObjectHandle::newReal(rlly, 2));
        arr.appendItem(QPDFObjectHandle::newReal(rurx, 2));
        arr.appendItem(QPDFObjectHandle::newReal(rury, 2));
        return arr;
    };

    auto makeInnerFormGroup = [&](const std::string& contentStr) {
        QPDFObjectHandle groupDict = QPDFObjectHandle::newDictionary();
        groupDict.replaceKey("/Type", QPDFObjectHandle::newName("/Group"));
        groupDict.replaceKey("/S", QPDFObjectHandle::newName("/Transparency"));
        groupDict.replaceKey("/CS", QPDFObjectHandle::newName("/DeviceRGB"));

        QPDFObjectHandle fm = pdf.newStream(contentStr);
        QPDFObjectHandle fmDict = fm.getDict();
        fmDict.replaceKey("/Type", QPDFObjectHandle::newName("/XObject"));
        fmDict.replaceKey("/Subtype", QPDFObjectHandle::newName("/Form"));
        fmDict.replaceKey("/BBox", makeRectArray());
        fmDict.replaceKey("/Group", groupDict);
        fmDict.replaceKey("/Resources", QPDFObjectHandle::newDictionary());
        return pdf.makeIndirectObject(fm);
    };

    QPDFObjectHandle gsDict = QPDFObjectHandle::newDictionary();
    gsDict.replaceKey("/Type", QPDFObjectHandle::newName("/ExtGState"));
    gsDict.replaceKey("/CA", QPDFObjectHandle::newReal(strokeAlpha, 3));
    gsDict.replaceKey("/ca", QPDFObjectHandle::newReal(strokeAlpha, 3));
    gsDict.replaceKey("/BM", QPDFObjectHandle::newName(isHighlighter ? "/Multiply" : "/Normal"));

    QPDFObjectHandle gsMap = QPDFObjectHandle::newDictionary();
    gsMap.replaceKey("/GS0", gsDict);

    QPDFObjectHandle apResources = QPDFObjectHandle::newDictionary();
    apResources.replaceKey("/ExtGState", gsMap);

    std::ostringstream ap;
    ap.imbue(std::locale::classic());
    ap << std::fixed << std::setprecision(2);
    if (useTransparencyGroup) {
        QPDFObjectHandle xobjMap = QPDFObjectHandle::newDictionary();
        if (hasFill && std::abs(fillAlpha - strokeAlpha) > 0.005) {
            QPDFObjectHandle gsFill = QPDFObjectHandle::newDictionary();
            gsFill.replaceKey("/Type", QPDFObjectHandle::newName("/ExtGState"));
            gsFill.replaceKey("/CA", QPDFObjectHandle::newReal(fillAlpha, 3));
            gsFill.replaceKey("/ca", QPDFObjectHandle::newReal(fillAlpha, 3));
            gsFill.replaceKey("/BM", QPDFObjectHandle::newName(isHighlighter ? "/Multiply" : "/Normal"));
            gsMap.replaceKey("/GS1", gsFill);

            xobjMap.replaceKey("/FmFill", makeInnerFormGroup(fillGeom.str()));
            xobjMap.replaceKey("/Fm0", makeInnerFormGroup(strokeGeom.str()));
            ap << "q\n/GS1 gs /FmFill Do\nQ\nq\n/GS0 gs /Fm0 Do\nQ\n";
        } else {
            const std::string combined = hasFill ? (fillGeom.str() + strokeGeom.str()) : strokeGeom.str();
            xobjMap.replaceKey("/Fm0", makeInnerFormGroup(combined));
            ap << "q\n/GS0 gs /Fm0 Do\nQ\n";
        }
        apResources.replaceKey("/XObject", xobjMap);
    } else {
        ap << "q\n/GS0 gs\n" << strokeGeom.str() << "Q\n";
    }

    QPDFObjectHandle apStream = pdf.newStream(ap.str());
    QPDFObjectHandle apDict = apStream.getDict();
    apDict.replaceKey("/Type", QPDFObjectHandle::newName("/XObject"));
    apDict.replaceKey("/Subtype", QPDFObjectHandle::newName("/Form"));
    apDict.replaceKey("/BBox", makeRectArray());
    apDict.replaceKey("/Resources", apResources);

    QPDFObjectHandle apContainer = QPDFObjectHandle::newDictionary();
    apContainer.replaceKey("/N", apStream);

    // /InkList [ [x0 y0 x1 y1 ...] ]
    QPDFObjectHandle pathArr = QPDFObjectHandle::newArray();
    for (const auto& [px, py]: pdfPts) {
        pathArr.appendItem(QPDFObjectHandle::newReal(px, 2));
        pathArr.appendItem(QPDFObjectHandle::newReal(py, 2));
    }
    QPDFObjectHandle inkList = QPDFObjectHandle::newArray();
    inkList.appendItem(pathArr);

    // /C [r g b]
    QPDFObjectHandle colorArr = QPDFObjectHandle::newArray();
    colorArr.appendItem(QPDFObjectHandle::newReal(cr, 4));
    colorArr.appendItem(QPDFObjectHandle::newReal(cg, 4));
    colorArr.appendItem(QPDFObjectHandle::newReal(cb, 4));

    // /BS border style
    QPDFObjectHandle bs = QPDFObjectHandle::newDictionary();
    bs.replaceKey("/Type", QPDFObjectHandle::newName("/Border"));
    bs.replaceKey("/W", QPDFObjectHandle::newReal(scaledDefaultW, 2));
    if (hasDashes) {
        bs.replaceKey("/S", QPDFObjectHandle::newName("/D"));
        QPDFObjectHandle dashArr = QPDFObjectHandle::newArray();
        for (double d: s->getLineStyle().getDashes()) {
            dashArr.appendItem(QPDFObjectHandle::newReal(d * wScale, 2));
        }
        bs.replaceKey("/D", dashArr);
    } else {
        bs.replaceKey("/S", QPDFObjectHandle::newName("/S"));
    }

    QPDFObjectHandle annot = QPDFObjectHandle::newDictionary();
    annot.replaceKey("/Type", QPDFObjectHandle::newName("/Annot"));
    annot.replaceKey("/Subtype", QPDFObjectHandle::newName("/Ink"));
    annot.replaceKey("/F", QPDFObjectHandle::newInteger(4));  // Print flag
    annot.replaceKey("/Rect", makeRectArray());
    annot.replaceKey("/InkList", inkList);
    annot.replaceKey("/C", colorArr);
    annot.replaceKey("/CA", QPDFObjectHandle::newReal(strokeAlpha, 3));
    annot.replaceKey("/ca", QPDFObjectHandle::newReal(fillAlpha, 3));
    annot.replaceKey("/BS", bs);
    annot.replaceKey("/NM", QPDFObjectHandle::newString(std::string(INK_NM_PREFIX) + std::to_string(seq)));
    if (!modDate.empty()) {
        annot.replaceKey("/M", QPDFObjectHandle::newString(modDate));
    }
    annot.replaceKey(KEY_ANNOT_TAG, QPDFObjectHandle::newBool(true));
    annot.replaceKey(KEY_ANNOT_PTS, QPDFObjectHandle::newInteger(static_cast<long long>(pdfPts.size())));
    annot.replaceKey("/AP", apContainer);

    return pdf.makeIndirectObject(annot);
}

void reorderOrBuildBackgroundPages(QPDF& background, const std::vector<PageRenderEntry>& entries) {
    QPDFPageDocumentHelper pageHelper(background);
    auto origPages = pageHelper.getAllPages();
    const size_t bgCount = origPages.size();

    std::vector<size_t> remaining(bgCount, 0);
    for (const auto& e: entries) {
        if (e.pdfBgPageNr != npos && e.pdfBgPageNr < bgCount) {
            remaining[e.pdfBgPageNr]++;
        }
    }

    // Reorder background pages in place so inherited /Pages attributes stay intact
    size_t nbValidPages = 0;
    for (const auto& e: entries) {
        const size_t n = e.pdfBgPageNr;
        if (n == npos || n >= bgCount) {
            continue;
        }
        if (const auto& ps = background.getAllPages(); !ps[nbValidPages].isSameObjectAs(origPages[n].getObjectHandle())) {
            if (nbValidPages > 0) {
                auto prevPage = ps[nbValidPages - 1];
                pageHelper.removePage(origPages[n]);
                pageHelper.addPageAt(origPages[n], false, prevPage);
            } else {
                pageHelper.removePage(origPages[n]);
                pageHelper.addPage(origPages[n], true);
            }
        }
        if (remaining[n] >= 2) {
            origPages[n].getObjectHandle().makeResourcesIndirect(background);
            origPages[n] = origPages[n].shallowCopyPage();
            pageHelper.addPage(origPages[n], false);
        }
        nbValidPages++;
        remaining[n]--;
    }

    auto pages = pageHelper.getAllPages();
    for (auto it = std::next(pages.begin(), static_cast<std::ptrdiff_t>(nbValidPages)); it != pages.end(); ++it) {
        pageHelper.removePage(*it);
    }
}
#endif

}  // namespace

namespace InplacePdfPersistence {

bool readFileBytes(const fs::path& path, std::string& outBytes, std::string& outError) {
    try {
        std::ifstream ifs(path, std::ios::binary | std::ios::ate);
        if (!ifs.is_open()) {
            outError = std::string("Cannot open PDF file for reading: ") + char_cast(path.u8string().c_str());
            return false;
        }
        const std::streamsize size = ifs.tellg();
        if (size < 0) {
            outError = std::string("Failed to query PDF file size: ") + char_cast(path.u8string().c_str());
            return false;
        }
        outBytes.resize(static_cast<size_t>(size));
        ifs.seekg(0, std::ios::beg);
        if (size > 0 && !ifs.read(outBytes.data(), size)) {
            outError = std::string("Failed to read PDF file contents: ") + char_cast(path.u8string().c_str());
            return false;
        }
        return true;
    } catch (const std::exception& e) {
        outError = e.what();
        return false;
    }
}

bool atomicWriteFileBytes(const fs::path& targetPath, const char* data, size_t size, std::string& outError) {
    static std::atomic<uint64_t> tmpSeq{0};
#ifdef _WIN32
    const unsigned long pid = static_cast<unsigned long>(GetCurrentProcessId());
#else
    const unsigned long pid = static_cast<unsigned long>(::getpid());
#endif
    const uint64_t seq = tmpSeq.fetch_add(1, std::memory_order_relaxed);
    fs::path tmpPath = targetPath;
    tmpPath += ".xopptmp." + std::to_string(pid) + "." + std::to_string(seq);
    try {
        std::ofstream ofs(tmpPath, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            outError = std::string("Cannot open temporary file for writing: ") + char_cast(tmpPath.u8string().c_str());
            return false;
        }
        if (size > 0) {
            ofs.write(data, static_cast<std::streamsize>(size));
        }
        ofs.flush();
        if (!ofs.good()) {
            ofs.close();
            std::error_code ec;
            fs::remove(tmpPath, ec);
            outError = "Failed while flushing temporary PDF file to disk.";
            return false;
        }
        ofs.close();
        if (ofs.fail()) {
            std::error_code ec;
            fs::remove(tmpPath, ec);
            outError = "Failed while closing temporary PDF file.";
            return false;
        }

#ifdef _WIN32
        if (!MoveFileExW(tmpPath.wstring().c_str(), targetPath.wstring().c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            const DWORD errCode = GetLastError();
            std::error_code ec;
            fs::remove(tmpPath, ec);
            outError = "Failed to replace target PDF (Win32 error " + std::to_string(errCode) +
                       "). Close any external PDF viewer holding the file and retry.";
            return false;
        }
#else
        fs::rename(tmpPath, targetPath);
#endif
        return true;
    } catch (const std::exception& e) {
        std::error_code ec;
        fs::remove(tmpPath, ec);
        outError = e.what();
        return false;
    }
}

bool openEditablePdf(Control* control, const fs::path& pdfPath, std::unique_ptr<Document>& outDoc,
                     std::string& outError) {
    std::string rawBytes;
    if (!readFileBytes(pdfPath, rawBytes, outError)) {
        return false;
    }

#ifdef ENABLE_QPDF
    try {
        QPDF qpdf;
        qpdf.processMemoryFile("input-pdf", rawBytes.data(), rawBytes.size());

        if (qpdf.getRoot().hasKey(KEY_PROJECT_STREAM)) {
            QPDFObjectHandle projObj = qpdf.getRoot().getKey(KEY_PROJECT_STREAM);
            if (projObj.isStream()) {
                std::shared_ptr<Buffer> xmlBuf = projObj.getStreamData(qpdf_dl_generalized);
                if (xmlBuf && xmlBuf->getSize() > 0) {
                    std::string xmlStr(reinterpret_cast<const char*>(xmlBuf->getBuffer()), xmlBuf->getSize());
                    const bool isNativeInkDoc = qpdf.getRoot().hasKey(KEY_NATIVE_INK_VER);

                    std::vector<PageInkSnapshot> pageInks;
                    std::unordered_set<size_t> bakedSeqs;
                    bool hasAnyInk = false;
                    bool hasAnyNotes = false;
                    bool hasAnyMarkups = false;
                    bool hasCleanPages = false;
                    inspectAndStripPdfArtifacts(qpdf, true, pageInks, bakedSeqs, hasAnyInk, hasAnyNotes, hasAnyMarkups,
                                                hasCleanPages);

                    std::string cleanBytes;
                    if (hasCleanPages) {
                        cleanBytes = writeQpdfToMemory(qpdf);
                    }

                    LoadHandler loader;
                    outDoc = loader.loadDocumentFromXmlBuffer(
                            std::move(xmlStr), pdfPath,
                            cleanBytes.empty() ? nullptr : std::make_unique<std::string>(cleanBytes));
                    outDoc->setCleanBasePdfData(std::move(cleanBytes));
                    outDoc->setOriginalPdfData(rawBytes);
                    outDoc->setFilepath(pdfPath);
                    outDoc->setCreateBackupOnSave(false);

                    // Two-way sync with external PDF reader erasures, edits, notes & text markups
                    syncNativeInkIntoDocument(outDoc.get(), pageInks, bakedSeqs, isNativeInkDoc);
                    syncStickyNotesIntoDocument(outDoc.get(), pageInks);
                    syncTextMarkupsIntoDocument(outDoc.get(), pageInks);
                    return true;
                }
            }
        }

        // Plain external PDF: import any existing /Ink, /Text, /Highlight, /Underline, /StrikeOut cleanly
        std::vector<PageInkSnapshot> pageInks;
        std::unordered_set<size_t> bakedSeqs;
        bool hasAnyInk = false;
        bool hasAnyNotes = false;
        bool hasAnyMarkups = false;
        bool hasCleanPages = false;
        inspectAndStripPdfArtifacts(qpdf, false, pageInks, bakedSeqs, hasAnyInk, hasAnyNotes, hasAnyMarkups,
                                    hasCleanPages);
        if ((hasAnyInk || hasAnyNotes || hasAnyMarkups) && hasCleanPages) {
            std::string strippedBytes = writeQpdfToMemory(qpdf);
            if (!strippedBytes.empty()) {
                auto doc = std::make_unique<Document>(control);
                if (!doc->readPdf(pdfPath, /*initPages=*/true, /*attachToDocument=*/false,
                                  std::make_unique<std::string>(strippedBytes))) {
                    outError = doc->getLastErrorMsg();
                    return false;
                }
                doc->setCleanBasePdfData(std::move(strippedBytes));
                doc->setOriginalPdfData(rawBytes);
                doc->setFilepath(pdfPath);
                doc->setCreateBackupOnSave(false);
                syncNativeInkIntoDocument(doc.get(), pageInks, bakedSeqs, false);
                syncStickyNotesIntoDocument(doc.get(), pageInks);
                syncTextMarkupsIntoDocument(doc.get(), pageInks);
                outDoc = std::move(doc);
                return true;
            }
        }
    } catch (const std::exception& e) {
        g_warning("InplacePdfPersistence: Failed inspecting embedded project stream / Ink annotations (%s), opening as "
                  "plain PDF.",
                  e.what());
    }
#endif

    // Standard external PDF: share one immutable copy between cleanBasePdfData & originalPdfData
    auto doc = std::make_unique<Document>(control);
    auto sharedRaw = std::make_shared<const std::string>(std::move(rawBytes));
    if (!doc->readPdf(pdfPath, /*initPages=*/true, /*attachToDocument=*/false,
                      std::make_unique<std::string>(*sharedRaw))) {
        outError = doc->getLastErrorMsg();
        return false;
    }
    doc->setOriginalPdfDataShared(sharedRaw);
    doc->setCleanBasePdfDataShared(std::move(sharedRaw));
    doc->setFilepath(pdfPath);
    doc->setCreateBackupOnSave(false);
    outDoc = std::move(doc);
    return true;
}

bool restoreEditablePdfFromAutosave(Control* control, const fs::path& pdfPath, const fs::path& autosaveXoppPath,
                                    std::unique_ptr<Document>& outDoc, std::string& outError,
                                    std::vector<std::string>* outLoadWarnings, bool* outProtectedLoad) {
    if (outProtectedLoad) {
        *outProtectedLoad = false;
    }
    std::string rawBytes;
    if (!readFileBytes(pdfPath, rawBytes, outError)) {
        return false;
    }

    std::string cleanBytes;
#ifdef ENABLE_QPDF
    try {
        QPDF qpdf;
        qpdf.processMemoryFile("input-pdf", rawBytes.data(), rawBytes.size());

        std::vector<PageInkSnapshot> pageInks;
        std::unordered_set<size_t> bakedSeqs;
        bool hasAnyInk = false;
        bool hasAnyNotes = false;
        bool hasAnyMarkups = false;
        bool hasCleanPages = false;
        inspectAndStripPdfArtifacts(qpdf, true, pageInks, bakedSeqs, hasAnyInk, hasAnyNotes, hasAnyMarkups,
                                    hasCleanPages);
        if (hasCleanPages) {
            cleanBytes = writeQpdfToMemory(qpdf);
        }
    } catch (const std::exception& e) {
        g_warning("InplacePdfPersistence: Failed stripping PDF baseline during autosave restore (%s); falling back to raw bytes.",
                  e.what());
        cleanBytes.clear();
    }
#endif

    const fs::path companionBgPdf = fs::path{autosaveXoppPath} += ".bg.pdf";
    try {
        std::vector<std::string> loadWarnings;
        LoadHandler loader(&loadWarnings);
        auto restored = loader.loadDocument(autosaveXoppPath);
        if (!restored) {
            outError = "Failed to load autosave document.";
            return false;
        }
        const bool isProtectedLoad = !loadWarnings.empty() || loader.getFileVersion() == 1 ||
                                     restored->getFilepath().empty() || loader.isAttachedPdfMissing() ||
                                     loader.isAttachedPdfLoadFailed() || !loader.getMissingPdfFilename().empty();
        if (!loadWarnings.empty() && outLoadWarnings) {
            *outLoadWarnings = loadWarnings;
        }
        if (outProtectedLoad) {
            *outProtectedLoad = isProtectedLoad;
        }

        // Rely strictly on the autosave XML's own attachment declaration rather than blindly trusting stale files
        // or falling back when a declared attached .bg.pdf is corrupted.
        const bool xmlUsesAttachedPdf = loader.isXmlDeclaredAttachedPdf() || restored->isAttachPdf();
        if (xmlUsesAttachedPdf) {
            std::string companionCleanBytes;
            std::error_code companionEc;
            std::string readErr;
            const bool fileOk = fs::is_regular_file(companionBgPdf, companionEc) && !companionEc &&
                                readFileBytes(companionBgPdf, companionCleanBytes, readErr) &&
                                !companionCleanBytes.empty();
            const size_t bgCount = restored->getPdfPageCount();
            if (loader.isAttachedPdfMissing() || loader.isAttachedPdfLoadFailed() || !fileOk || bgCount == 0) {
                outError = "Autosave companion baseline PDF (.bg.pdf) is missing or corrupted.";
                return false;
            }
            for (size_t i = 0; i < restored->getPageCount(); ++i) {
                PageRef p = restored->getPage(i);
                if (p->getBackgroundType().isPdfPage()) {
                    const size_t bgNo = p->getPdfPageNr();
                    if (bgNo == npos || bgNo >= bgCount) {
                        outError = "Autosave PDF page reference is out of range for companion baseline PDF.";
                        return false;
                    }
                }
            }
            restored->setPdfAttributes(pdfPath, false);
            restored->setCleanBasePdfData(std::move(companionCleanBytes));
            restored->setOriginalPdfData(std::move(rawBytes));
            // Disk PDF may diverge from the restored full baseline until the user explicitly saves.
            restored->setOrigToDiskPdfPageMap(std::vector<size_t>(bgCount, npos));
            restored->setFilepath(isProtectedLoad ? fs::path{} : pdfPath);
            restored->setCreateBackupOnSave(false);
            (void)control;
            outDoc = std::move(restored);
            return true;
        }

        const std::string& baseBytes = cleanBytes.empty() ? rawBytes : cleanBytes;
        if (baseBytes.empty()) {
            outError = "External PDF baseline is empty or corrupted; aborting autosave restore.";
            return false;
        }
        if (!restored->readPdf(pdfPath, /*initPages=*/false, /*attachToDocument=*/false,
                               std::make_unique<std::string>(baseBytes))) {
            outError = restored->getLastErrorMsg().empty() ? "Failed to parse external PDF baseline."
                                                           : restored->getLastErrorMsg();
            return false;
        }
        const size_t bgCount = restored->getPdfPageCount();
        if (bgCount == 0) {
            outError = "External PDF baseline contains zero pages.";
            return false;
        }
        for (size_t i = 0; i < restored->getPageCount(); ++i) {
            PageRef p = restored->getPage(i);
            if (p->getBackgroundType().isPdfPage()) {
                const size_t bgNo = p->getPdfPageNr();
                if (bgNo == npos || bgNo >= bgCount) {
                    outError = "Autosave PDF page reference is out of range for disk PDF baseline.";
                    return false;
                }
            }
        }

        // Never delete companion .bg.pdf during restore before the user explicitly saves.
        restored->setCleanBasePdfData(std::move(cleanBytes));
        restored->setOriginalPdfData(std::move(rawBytes));
        restored->setFilepath(isProtectedLoad ? fs::path{} : pdfPath);
        restored->setCreateBackupOnSave(false);
        (void)control;
        outDoc = std::move(restored);
        return true;
    } catch (const std::exception& e) {
        outError = e.what();
        return false;
    }
}

bool saveEditablePdf(Control* control, const fs::path& targetPdfPath, std::string& outError) {
#ifndef ENABLE_QPDF
    (void)control;
    (void)targetPdfPath;
    outError = "QPDF support is required for in-place editable PDF saving.";
    return false;
#else
    Document* doc = control->getDocument();

    try {
        // Step 1: Borrow read-only base PDF bytes (no multi-hundred-MB copy) and render only non-Stroke/occluded overlays
        std::string diskBaseBytes;
        std::shared_ptr<const std::string> cachedBaseShared;
        const std::string* baseBytesPtr = nullptr;
        std::string xmlStr;
        std::stringstream overlayStream;
        std::vector<OverlaySliceMeta> overlaySlices;
        std::vector<PageRenderEntry> entries;
        std::vector<size_t> origEntryBgNrs;
        std::unordered_set<size_t> bakedSeqs;
        bool hasAnyPdfBgPage = false;
        bool pagesReorderedOrFiltered = false;
        size_t origPdfPageCount = 0;

        size_t pageCount = 0;
        {
            std::shared_lock<Document> readLock(*doc);
            pageCount = doc->getPageCount();
            origPdfPageCount = doc->getPdfPageCount();
            entries.reserve(pageCount);
            origEntryBgNrs.reserve(pageCount);
            for (size_t i = 0; i < pageCount; i++) {
                const size_t bgNo = doc->getPage(i)->getPdfPageNr();
                entries.push_back({false, bgNo});
                origEntryBgNrs.push_back(bgNo);
                if (bgNo != npos) {
                    hasAnyPdfBgPage = true;
                }
            }

            if (hasAnyPdfBgPage) {
                cachedBaseShared = doc->getCleanBasePdfDataShared();
                if (cachedBaseShared && !cachedBaseShared->empty()) {
                    baseBytesPtr = cachedBaseShared.get();
                } else {
                    fs::path srcPdf = doc->getPdfFilepath();
                    if (srcPdf.empty() || !fs::exists(srcPdf)) {
                        outError = "Source background PDF file is missing and no cached baseline is available.";
                        return false;
                    }
                    if (!readFileBytes(srcPdf, diskBaseBytes, outError) || diskBaseBytes.empty()) {
                        if (outError.empty()) {
                            outError = "Failed to read source background PDF file.";
                        }
                        return false;
                    }
                    baseBytesPtr = &diskBaseBytes;
                }
            }

            if (hasAnyPdfBgPage && baseBytesPtr && !baseBytesPtr->empty()) {
                size_t expected = 0;
                for (size_t i = 0; i < pageCount; i++) {
                    const size_t bgNo = doc->getPage(i)->getPdfPageNr();
                    if (bgNo != npos) {
                        if (bgNo != expected) {
                            pagesReorderedOrFiltered = true;
                            break;
                        }
                        expected++;
                    }
                }
                if (!pagesReorderedOrFiltered && expected != doc->getPdfPageCount()) {
                    pagesReorderedOrFiltered = true;
                }
            }

            MemoryCairoPdfExport exporter(doc, control->getProgressListener());
            if (!exporter.renderNonStrokeOverlayStream(overlayStream, overlaySlices, bakedSeqs)) {
                outError = exporter.getLastError();
                return false;
            }
        }

        // Step 2: Build clean aligned base QPDF in memory WITHOUT mutating the live Document before disk replace.
        auto backgroundHolder = std::make_unique<QPDF>();
        std::string updatedCleanBaseBytes;
        std::vector<size_t> tempPdfPageMap;
        if (hasAnyPdfBgPage && baseBytesPtr && !baseBytesPtr->empty()) {
            backgroundHolder->processMemoryFile("base-pdf", baseBytesPtr->data(), baseBytesPtr->size());
            if (pagesReorderedOrFiltered) {
                reorderOrBuildBackgroundPages(*backgroundHolder, entries);
                updatedCleanBaseBytes = writeQpdfToMemory(*backgroundHolder);
                if (updatedCleanBaseBytes.empty()) {
                    outError = "Failed to serialize reordered base PDF in memory.";
                    return false;
                }

                // Validate that the reordered PDF baseline parses cleanly before proceeding.
                GError* verifyErr = nullptr;
                XojPdfDocument verifyDoc;
                if (!verifyDoc.load(std::make_unique<std::string>(updatedCleanBaseBytes), "", &verifyErr)) {
                    outError = verifyErr ? std::string("Reordered base PDF failed validation: ") + verifyErr->message :
                                           "Reordered base PDF failed validation.";
                    if (verifyErr) {
                        g_error_free(verifyErr);
                    }
                    return false;
                }

                // Detach QPDF from old cachedBase buffer so it references our local updatedCleanBaseBytes.
                backgroundHolder = std::make_unique<QPDF>();
                backgroundHolder->processMemoryFile("reordered-base-pdf", updatedCleanBaseBytes.data(),
                                                    updatedCleanBaseBytes.size());

                tempPdfPageMap.assign(entries.size(), npos);
                size_t newIdx = 0;
                for (size_t i = 0; i < entries.size(); i++) {
                    if (entries[i].pdfBgPageNr != npos) {
                        tempPdfPageMap[i] = newIdx;
                        entries[i].pdfBgPageNr = newIdx;
                        newIdx++;
                    }
                }
            }
        } else {
            backgroundHolder->emptyPDF();
        }
        QPDF& background = *backgroundHolder;

        // Always build an explicit page-number map for this save (including identity when un-reordered)
        // so embedded XML never accidentally inherits a stale Document::origToDiskPdfPageMap.
        if (tempPdfPageMap.empty()) {
            tempPdfPageMap.assign(entries.size(), npos);
            for (size_t i = 0; i < entries.size(); i++) {
                tempPdfPageMap[i] = entries[i].pdfBgPageNr;
            }
        }

        // Serialize XML project state using explicit page index overrides (live Document stays untouched on failure).
        SaveHandler saver;
        {
            std::shared_lock<Document> xmlLock(*doc);
            saver.setIgnoreDocDiskPdfPageMap(true);
            saver.setPdfPageNrOverrides(&tempPdfPageMap);
            saver.prepareSave(doc, targetPdfPath);
            MemoryOutputStream memOut(xmlStr);
            saver.saveTo(&memOut, targetPdfPath, nullptr);
        }

        if (!saver.getErrorMessage().empty()) {
            outError = saver.getErrorMessage();
            return false;
        }

        // Step 3: Merge tagged non-Stroke overlays & inserted pages into background QPDF.
        // Keep `overlay` alive until after writeQpdfToMemory(background), and enable immediate stream copy.
        const std::string overlayData = overlayStream.str();
        QPDF overlay;
        if (!overlayData.empty()) {
            overlay.processMemoryFile("overlay-pdf", overlayData.data(), overlayData.size());
            overlay.setImmediateCopyFrom(true);

            auto overlayPages = QPDFPageDocumentHelper(overlay).getAllPages();
            std::vector<QPDFObjectHandle> overlayXObjects;
            overlayXObjects.reserve(overlayPages.size());
            for (auto& p: overlayPages) {
                auto xobj = p.getFormXObjectForPage();
                QPDFObjectHandle xobjDict = xobj.getDict();
                // Use an Isolated Transparency Group so translucent layers/highlighters composite cleanly over PDF content.
                QPDFObjectHandle groupDict = QPDFObjectHandle::newDictionary();
                groupDict.replaceKey("/S", QPDFObjectHandle::newName("/Transparency"));
                groupDict.replaceKey("/I", QPDFObjectHandle::newBool(true));
                groupDict.replaceKey("/CS", QPDFObjectHandle::newName("/DeviceRGB"));
                xobjDict.replaceKey("/Group", groupDict);
                overlayXObjects.push_back(xobj);
            }

            // Track original PDF page indices before any inserted blank pages shift getAllPages().
            const auto basePdfPages = background.getAllPages();
            std::vector<QPDFObjectHandle> docPageTargets(pageCount, QPDFObjectHandle::newNull());
            {
                size_t bgCursor = 0;
                for (size_t i = 0; i < pageCount; ++i) {
                    if (entries[i].pdfBgPageNr != npos && bgCursor < basePdfPages.size()) {
                        docPageTargets[i] = basePdfPages[bgCursor++];
                    }
                }
            }

            QPDFPageDocumentHelper bgHelper(background);
            std::vector<QPDFObjectHandle> finalDocPages(pageCount, QPDFObjectHandle::newNull());
            for (size_t i = 0; i < pageCount; ++i) {
                finalDocPages[i] = docPageTargets[i];
            }

            // First pass: insert any new non-PDF pages in document order.
            for (size_t sliceIdx = 0; sliceIdx < overlaySlices.size() && sliceIdx < overlayXObjects.size(); ++sliceIdx) {
                const auto& slice = overlaySlices[sliceIdx];
                if (slice.pdfBgPageNr != npos) {
                    continue;
                }
                const size_t n = slice.docPageIdx;
                QPDFPageObjectHelper inserted = overlayPages[sliceIdx];
                inserted.getObjectHandle().replaceKey(KEY_INSERTED_PAGE_TAG, QPDFObjectHandle::newBool(true));
                if (n == 0) {
                    bgHelper.addPage(inserted, true);
                } else {
                    QPDFObjectHandle prevObj = QPDFObjectHandle::newNull();
                    for (size_t prev = n; prev > 0; --prev) {
                        if (!finalDocPages[prev - 1].isNull()) {
                            prevObj = finalDocPages[prev - 1];
                            break;
                        }
                    }
                    if (!prevObj.isNull()) {
                        bgHelper.addPageAt(inserted, false, QPDFPageObjectHelper(prevObj));
                    } else {
                        bgHelper.addPage(inserted, true);
                    }
                }
                finalDocPages[n] = inserted.getObjectHandle();
            }

            // Second pass: overlay Normal and BlendMode Form XObjects onto their PDF background pages in exact order.
            std::unordered_set<size_t> wrappedPreStreamPages;
            for (size_t sliceIdx = 0; sliceIdx < overlaySlices.size() && sliceIdx < overlayXObjects.size(); ++sliceIdx) {
                const auto& slice = overlaySlices[sliceIdx];
                if (slice.pdfBgPageNr == npos) {
                    continue;
                }
                const size_t n = slice.docPageIdx;
                if (n >= finalDocPages.size() || finalDocPages[n].isNull()) {
                    continue;
                }
                QPDFPageObjectHelper page(finalDocPages[n]);
                QPDFObjectHandle resources = page.getAttribute("/Resources", true);
                int minSuffix = 1;
                std::string xobjName = resources.getUniqueResourceName("/XoppFx", minSuffix);
                auto localXObj = background.copyForeignObject(overlayXObjects[sliceIdx]);

                QPDFMatrix m;
                std::string content =
                        page.placeFormXObject(localXObj, xobjName, page.getCropBox().getArrayAsRectangle(), m);
                if (content.empty()) {
                    continue;
                }

                resources.mergeResources("<< /XObject << >> >>"_qpdf);
                resources.getKey("/XObject").replaceKey(xobjName, localXObj);

                if (slice.blendMode != Layer::BlendMode::Normal) {
                    resources.mergeResources("<< /ExtGState << >> >>"_qpdf);
                    int gsSuffix = 1;
                    std::string gsName = resources.getUniqueResourceName("/XoppGS", gsSuffix);
                    QPDFObjectHandle gsDict = QPDFObjectHandle::newDictionary();
                    gsDict.replaceKey("/Type", QPDFObjectHandle::newName("/ExtGState"));
                    gsDict.replaceKey("/BM", QPDFObjectHandle::newName(
                                                     slice.blendMode == Layer::BlendMode::Multiply ? "/Multiply" :
                                                                                                     "/Screen"));
                    gsDict.replaceKey("/ca", QPDFObjectHandle::newReal(slice.opacity, 3));
                    gsDict.replaceKey("/CA", QPDFObjectHandle::newReal(slice.opacity, 3));
                    resources.getKey("/ExtGState").replaceKey(gsName, gsDict);
                    content = "q\n" + gsName + " gs\n" + content + "\nQ\n";
                }

                if (wrappedPreStreamPages.insert(n).second) {
                    QPDFObjectHandle preStream = background.newStream("q\n");
                    preStream.getDict().replaceKey(KEY_OVERLAY_TAG, QPDFObjectHandle::newBool(true));
                    QPDFObjectHandle postStream = background.newStream("\nQ\n" + content);
                    postStream.getDict().replaceKey(KEY_OVERLAY_TAG, QPDFObjectHandle::newBool(true));
                    page.addPageContents(preStream, true);
                    page.addPageContents(postStream, false);
                } else {
                    QPDFObjectHandle postStream = background.newStream("\n" + content);
                    postStream.getDict().replaceKey(KEY_OVERLAY_TAG, QPDFObjectHandle::newBool(true));
                    page.addPageContents(postStream, false);
                }
            }
        }

        // Guard against corrupting digitally signed PDFs
        if (background.getRoot().hasKey("/AcroForm")) {
            QPDFObjectHandle acro = background.getRoot().getKey("/AcroForm");
            if (acro.isDictionary() && acro.hasKey("/SigFlags") && acro.getKey("/SigFlags").isInteger() &&
                (acro.getKey("/SigFlags").getIntValue() & 1LL) != 0) {
                outError = "此 PDF 包含数字签名，原地覆盖会破坏签章完整性，请使用「另存为」导出副本。";
                return false;
            }
        }

        // Step 3.5: Emit /Ink strokes, lossless external annotations, native text markups & sticky notes
        const std::string modDate = createPdfModDateNow();
        struct OrigAnnotEntry {
            QPDFObjectHandle obj;
            size_t origPageIdx = 0;
            std::string subtype;
            std::string nm;
        };
        QPDF origPdf;
        bool hasOrigPdf = false;
        std::unordered_map<std::string, OrigAnnotEntry> origAnnotByObjKey;
        std::unordered_map<std::string, OrigAnnotEntry> origAnnotByPageNm;
        std::shared_ptr<const std::string> origBytesPtr;
        {
            std::shared_lock<Document> origLock(*doc);
            origBytesPtr = doc->getOriginalPdfDataShared();
        }
        {
            if (origBytesPtr && !origBytesPtr->empty()) {
                try {
                    origPdf.processMemoryFile("orig-pdf", origBytesPtr->data(), origBytesPtr->size());
                    origPdf.setImmediateCopyFrom(true);
                    hasOrigPdf = true;
                    auto origPages = origPdf.getAllPages();
                    for (size_t opIdx = 0; opIdx < origPages.size(); ++opIdx) {
                        auto& op = origPages[opIdx];
                        if (op.hasKey("/Annots") && op.getKey("/Annots").isArray()) {
                            QPDFObjectHandle oa = op.getKey("/Annots");
                            const int n = oa.getArrayNItems();
                            for (int k = 0; k < n; ++k) {
                                QPDFObjectHandle item = oa.getArrayItem(k);
                                if (!item.isDictionary()) {
                                    continue;
                                }
                                const std::string subtype =
                                        (item.hasKey("/Subtype") && item.getKey("/Subtype").isName())
                                                ? item.getKey("/Subtype").getName()
                                                : "";
                                const std::string nm =
                                        (item.hasKey("/NM") && item.getKey("/NM").isString())
                                                ? item.getKey("/NM").getUTF8Value()
                                                : "";
                                OrigAnnotEntry entry{item, opIdx, subtype, nm};
                                const std::string key = makeObjKey(item);
                                if (!key.empty()) {
                                    origAnnotByObjKey[key] = entry;
                                }
                                if (!subtype.empty() && !nm.empty()) {
                                    origAnnotByPageNm[makePageSubtypeNmKey(opIdx, subtype, nm)] = entry;
                                }
                            }
                        }
                    }
                } catch (...) {
                    hasOrigPdf = false;
                    origAnnotByObjKey.clear();
                    origAnnotByPageNm.clear();
                }
            }
        }
        auto findOrigAnnot = [&](const std::string& origPdfKey, const std::string& expectedSubtype,
                                 const std::string& expectedNm, size_t pageIdxFallback) -> QPDFObjectHandle {
            if (!hasOrigPdf) {
                return QPDFObjectHandle::newNull();
            }
            if (!origPdfKey.empty()) {
                if (auto it = origAnnotByObjKey.find(origPdfKey); it != origAnnotByObjKey.end()) {
                    const auto& e = it->second;
                    if (e.subtype == expectedSubtype &&
                        (expectedNm.empty() || e.nm.empty() || e.nm == expectedNm)) {
                        return e.obj;
                    }
                }
                if (auto it = origAnnotByPageNm.find(origPdfKey); it != origAnnotByPageNm.end()) {
                    if (it->second.subtype == expectedSubtype) {
                        return it->second.obj;
                    }
                }
            }
            if (!expectedNm.empty()) {
                // Page-scoped lookup prevents cross-page /NM collisions permitted by ISO 32000-1.
                if (auto it = origAnnotByPageNm.find(
                            makePageSubtypeNmKey(pageIdxFallback, expectedSubtype, expectedNm));
                    it != origAnnotByPageNm.end()) {
                    return it->second.obj;
                }
            }
            return QPDFObjectHandle::newNull();
        };
        {
            std::shared_lock<Document> annotLock(*doc);
            auto finalPages = background.getAllPages();
            size_t seq = 0;
            const size_t totalPages = std::min(doc->getPageCount(), finalPages.size());
            for (size_t i = 0; i < totalPages; i++) {
                PageRef p = doc->getPage(i);
                QPDFPageObjectHelper pageHelperObj(finalPages[i]);
                QPDFObjectHandle pageDict = finalPages[i];
                const PdfPageTransform tf =
                        PdfPageTransform::fromPage(pageHelperObj, p->getWidth(), p->getHeight());

                std::vector<QPDFObjectHandle> annotsList;
                if (pageDict.hasKey("/Annots") && pageDict.getKey("/Annots").isArray()) {
                    QPDFObjectHandle existing = pageDict.getKey("/Annots");
                    const int count = existing.getArrayNItems();
                    annotsList.reserve(static_cast<size_t>(count));
                    for (int a = 0; a < count; a++) {
                        QPDFObjectHandle item = existing.getArrayItem(a);
                        const bool isXoppInk = isBoolTrue(item, KEY_ANNOT_TAG);
                        const bool isXoppNote = isBoolTrue(item, KEY_NOTE_TAG);
                        bool isStrippedType = false;
                        if (item.isDictionary() && item.hasKey("/Subtype") && item.getKey("/Subtype").isName()) {
                            const std::string sub = item.getKey("/Subtype").getName();
                            isStrippedType = (sub == "/Text" || sub == "/Highlight" || sub == "/Underline" ||
                                              sub == "/StrikeOut");
                        }
                        if (!isXoppInk && !isXoppNote && !isStrippedType) {
                            annotsList.push_back(item);
                        }
                    }
                }

                bool addedAny = false;
                for (const Layer* layer: p->getLayersView()) {
                    const bool layerVisible = layer->isVisible();
                    for (const auto& elem: layer->getElementsView()) {
                        if (elem->getType() != ELEMENT_STROKE) {
                            continue;
                        }
                        const auto* stroke = static_cast<const Stroke*>(elem);
                        if (stroke->getPointCount() < 2) {
                            continue;
                        }
                        const size_t mySeq = seq++;
                        if (!layerVisible || bakedSeqs.count(mySeq) != 0) {
                            continue;
                        }
                        QPDFObjectHandle annotRef =
                                createInkAnnotForStroke(background, stroke, mySeq, tf, modDate, layer->getOpacity());
                        if (!annotRef.isNull()) {
                            annotsList.push_back(annotRef);
                            addedAny = true;
                        }
                    }
                }

                // Emit native PDF text markups (/Highlight, /Underline, /StrikeOut)
                for (const auto& mk: p->getTextMarkups()) {
                    const std::string mkSubtype = (mk.kind == PdfMarkupKind::Highlight) ? "/Highlight"
                                                  : (mk.kind == PdfMarkupKind::Underline) ? "/Underline"
                                                                                          : "/StrikeOut";
                    QPDFObjectHandle origObj = (hasOrigPdf && (mk.fromExternalPdf || !mk.origPdfKey.empty()))
                                                       ? findOrigAnnot(mk.origPdfKey, mkSubtype, mk.id, i)
                                                       : QPDFObjectHandle::newNull();
                    if (!origObj.isNull()) {
                        QPDFObjectHandle copied =
                                copyExternalAnnotCleanly(background, pageDict, origObj, annotsList);
                        if (!copied.isNull()) {
                            if (mk.dirty) {
                                copied.replaceKey("/C",
                                                  QPDFObjectHandle::newArray(std::vector<QPDFObjectHandle>{
                                                          QPDFObjectHandle::newReal(mk.color.red / 255.0, 4),
                                                          QPDFObjectHandle::newReal(mk.color.green / 255.0, 4),
                                                          QPDFObjectHandle::newReal(mk.color.blue / 255.0, 4)}));
                                copied.replaceKey("/CA", QPDFObjectHandle::newReal(std::clamp(mk.opacity, 0.18, 1.0), 3));
                                const std::string prevPlain =
                                        copied.hasKey("/Contents") ? decodePdfStringUtf8(copied.getKey("/Contents")) : "";
                                if (prevPlain != mk.noteText && copied.hasKey("/RC")) {
                                    copied.removeKey("/RC");
                                }
                                if (!mk.noteText.empty()) {
                                    copied.replaceKey("/Contents",
                                                      QPDFObjectHandle::newString(encodePdfUtf16BeBom(mk.noteText)));
                                } else if (copied.hasKey("/Contents")) {
                                    copied.removeKey("/Contents");
                                }
                                if (!modDate.empty()) {
                                    copied.replaceKey("/M", QPDFObjectHandle::newString(modDate));
                                }
                                std::vector<std::array<double, 4>> pdfRects;
                                QPDFObjectHandle quadArr;
                                double rx1 = 0.0, ry1 = 0.0, rx2 = 0.0, ry2 = 0.0;
                                convertMarkupQuadsToPdf(mk, tf, pdfRects, quadArr, rx1, ry1, rx2, ry2);
                                if (!pdfRects.empty()) {
                                    copied.replaceKey("/Rect",
                                                      QPDFObjectHandle::newArray(std::vector<QPDFObjectHandle>{
                                                              QPDFObjectHandle::newReal(rx1, 2),
                                                              QPDFObjectHandle::newReal(ry1, 2),
                                                              QPDFObjectHandle::newReal(rx2, 2),
                                                              QPDFObjectHandle::newReal(ry2, 2)}));
                                    copied.replaceKey("/QuadPoints", quadArr);
                                    buildMarkupAppearanceStream(background, copied, mk, pdfRects, rx1, ry1, rx2, ry2);
                                } else if (copied.hasKey("/AP")) {
                                    copied.removeKey("/AP");
                                }
                            }
                            addedAny = true;
                            continue;
                        }
                    }
                    QPDFObjectHandle mkRef = createTextMarkupAnnot(background, pageDict, mk, tf, modDate);
                    if (!mkRef.isNull()) {
                        annotsList.push_back(mkRef);
                        addedAny = true;
                    }
                }

                // Emit sticky & translation notes (/Subtype /Text) preserving untouched external dicts verbatim
                std::vector<std::string> exportedIdsThisPage;
                for (const auto& note: p->getStickyNotes()) {
                    QPDFObjectHandle origObj = (hasOrigPdf && (note.fromExternalPdf || !note.origPdfKey.empty()))
                                                       ? findOrigAnnot(note.origPdfKey, "/Text", note.id, i)
                                                       : QPDFObjectHandle::newNull();
                    if (!origObj.isNull()) {
                        QPDFObjectHandle copied =
                                copyExternalAnnotCleanly(background, pageDict, origObj, annotsList);
                        if (!copied.isNull()) {
                            const bool isXoppNote = isBoolTrue(copied, KEY_NOTE_TAG);
                            if (note.dirty) {
                                const auto p1 = tf.toPdf(note.x, note.y);
                                const auto p2 = tf.toPdf(note.x + STICKY_NOTE_ICON_SIZE, note.y + STICKY_NOTE_ICON_SIZE);
                                const double rx1 = std::min(p1.first, p2.first);
                                const double ry1 = std::min(p1.second, p2.second);
                                const double rx2 = std::max(p1.first, p2.first);
                                const double ry2 = std::max(p1.second, p2.second);
                                copied.replaceKey("/Rect",
                                                  QPDFObjectHandle::newArray(std::vector<QPDFObjectHandle>{
                                                          QPDFObjectHandle::newReal(rx1, 2),
                                                          QPDFObjectHandle::newReal(ry1, 2),
                                                          QPDFObjectHandle::newReal(rx2, 2),
                                                          QPDFObjectHandle::newReal(ry2, 2)}));
                                if (copied.hasKey("/Popup") && copied.getKey("/Popup").isDictionary()) {
                                    QPDFObjectHandle popup = copied.getKey("/Popup");
                                    popup.replaceKey("/P", pageDict);
                                    popup.replaceKey("/Rect",
                                                     QPDFObjectHandle::newArray(computeClampedPopupRect(
                                                             note.x, note.y, STICKY_NOTE_ICON_SIZE, tf)));
                                }
                                if (isXoppNote) {
                                    applyUniversalNoteFields(copied, note, modDate);
                                } else {
                                    const std::string prevPlainLf =
                                            copied.hasKey("/Contents")
                                                    ? UniversalPdfNoteFormat::normalizePdfLf(
                                                              decodePdfStringUtf8(copied.getKey("/Contents")))
                                                    : "";
                                    const std::string noteNormLf = UniversalPdfNoteFormat::normalizePdfLf(note.noteText);
                                    const bool contentChanged = prevPlainLf != noteNormLf;
                                    const Color prevCol = copied.hasKey("/C") ? parseAnnotColor(copied) : note.color;
                                    const bool colorChanged =
                                            !copied.hasKey("/C") || prevCol.red != note.color.red ||
                                            prevCol.green != note.color.green || prevCol.blue != note.color.blue;
                                    if (contentChanged) {
                                        if (copied.hasKey("/RC")) {
                                            copied.removeKey("/RC");
                                        }
                                        const std::string plainCrLf = UniversalPdfNoteFormat::toPdfCrLf(noteNormLf);
                                        copied.replaceKey("/Contents",
                                                          QPDFObjectHandle::newString(encodePdfUtf16BeBom(plainCrLf)));
                                    }
                                    if (colorChanged) {
                                        if (copied.hasKey("/AP")) {
                                            copied.removeKey("/AP");
                                        }
                                        copied.replaceKey("/C",
                                                          QPDFObjectHandle::newArray(std::vector<QPDFObjectHandle>{
                                                                  QPDFObjectHandle::newReal(note.color.red / 255.0, 3),
                                                                  QPDFObjectHandle::newReal(note.color.green / 255.0, 3),
                                                                  QPDFObjectHandle::newReal(note.color.blue / 255.0, 3)}));
                                    }
                                    if (!modDate.empty()) {
                                        copied.replaceKey("/M", QPDFObjectHandle::newString(modDate));
                                    }
                                }
                            }
                            if (!note.id.empty()) {
                                exportedIdsThisPage.push_back(note.id);
                            }
                            addedAny = true;
                            continue;
                        }
                    }
                    QPDFObjectHandle noteRef = createTextNoteAnnot(background, pageDict, note, tf, modDate);
                    if (!noteRef.isNull()) {
                        annotsList.push_back(noteRef);
                        if (noteRef.hasKey("/Popup")) {
                            annotsList.push_back(noteRef.getKey("/Popup"));
                        }
                        if (!note.id.empty()) {
                            exportedIdsThisPage.push_back(note.id);
                        }
                        addedAny = true;
                    }
                }

                if (!exportedIdsThisPage.empty()) {
                    QPDFObjectHandle expArr = QPDFObjectHandle::newArray();
                    for (const auto& eid: exportedIdsThisPage) {
                        expArr.appendItem(QPDFObjectHandle::newString(encodePdfUtf16BeBom(eid)));
                    }
                    pageDict.replaceKey(KEY_EXPORTED_NOTE_IDS, expArr);
                } else if (pageDict.hasKey(KEY_EXPORTED_NOTE_IDS)) {
                    pageDict.removeKey(KEY_EXPORTED_NOTE_IDS);
                }

                if (addedAny || !annotsList.empty()) {
                    pageDict.replaceKey("/Annots", QPDFObjectHandle::newArray(annotsList));
                }
            }
        }

        // Step 4: Embed XML project stream & native Ink marker inside PDF Catalog for lossless re-editing
        QPDFObjectHandle projStream = background.newStream(xmlStr);
        projStream.getDict().replaceKey("/Type", QPDFObjectHandle::newName("/XournalppProject"));
        background.getRoot().replaceKey(KEY_PROJECT_STREAM, projStream);
        background.getRoot().replaceKey(KEY_NATIVE_INK_VER, QPDFObjectHandle::newInteger(1));
        if (!bakedSeqs.empty()) {
            std::vector<size_t> sortedSeqs(bakedSeqs.begin(), bakedSeqs.end());
            std::sort(sortedSeqs.begin(), sortedSeqs.end());
            QPDFObjectHandle bakedArr = QPDFObjectHandle::newArray();
            for (size_t sIdx: sortedSeqs) {
                bakedArr.appendItem(QPDFObjectHandle::newInteger(static_cast<long long>(sIdx)));
            }
            background.getRoot().replaceKey(KEY_BAKED_INK_SEQS, bakedArr);
        } else if (background.getRoot().hasKey(KEY_BAKED_INK_SEQS)) {
            background.getRoot().removeKey(KEY_BAKED_INK_SEQS);
        }

        // Update PDF metadata
        QPDFObjectHandle trailer = background.getTrailer();
        QPDFObjectHandle info;
        if (trailer.hasKey("/Info")) {
            info = trailer.getKey("/Info");
        } else {
            info = background.makeIndirectObject(QPDFObjectHandle::newDictionary());
            trailer.replaceKey("/Info", info);
        }
        auto setInfo = [&](const char* key, const std::string& val) {
            if (!val.empty()) {
                QPDFObjectHandle s = info.newString(val);
                s.makeDirect();
                info.replaceKey(key, s);
            }
        };
        setInfo("/Producer", std::string(PROJECT_STRING) + " + QPDF " + QPDF_VERSION);
        setInfo("/ModDate", modDate);

        // Step 5: Write to memory buffer and atomically replace target PDF on disk
        const std::string outputBytes = writeQpdfToMemory(background);
        if (outputBytes.empty()) {
            outError = "Failed to serialize final editable PDF in memory.";
            return false;
        }
        if (!atomicWriteFileBytes(targetPdfPath, outputBytes.data(), outputBytes.size(), outError)) {
            return false;
        }

        // Step 6: Disk replacement succeeded — commit document metadata without mutating live page order/baseline.
        // Keeping the full original baseline in memory avoids non-recursive lock reentry, cross-thread GTK signals,
        // and broken pdfPageNr references if the user undoes a deleted page after saving.
        {
            std::unique_lock<Document> commitLock(*doc);
            if (doc->getCleanBasePdfData().empty() && !diskBaseBytes.empty()) {
                doc->setCleanBasePdfData(std::move(diskBaseBytes));
            }
            saver.updateDocumentInfo(doc);
            doc->setOriginalPdfData(outputBytes);
            for (size_t pi = 0; pi < doc->getPageCount(); ++pi) {
                PageRef pg = doc->getPage(pi);
                for (auto& mk: pg->getTextMarkupsMutable()) {
                    if (!mk.id.empty()) {
                        const std::string mkSubtype = (mk.kind == PdfMarkupKind::Highlight) ? "/Highlight"
                                                      : (mk.kind == PdfMarkupKind::Underline) ? "/Underline"
                                                                                              : "/StrikeOut";
                        mk.fromExternalPdf = true;
                        mk.dirty = false;
                        mk.origPdfKey = makePageSubtypeNmKey(pi, mkSubtype, mk.id);
                    }
                }
                for (auto& nt: pg->getStickyNotesMutable()) {
                    if (!nt.id.empty()) {
                        nt.fromExternalPdf = true;
                        nt.dirty = false;
                        nt.origPdfKey = makePageSubtypeNmKey(pi, "/Text", nt.id);
                    }
                }
            }
            doc->setFilepath(targetPdfPath);
            doc->setCreateBackupOnSave(false);
            if (hasAnyPdfBgPage) {
                doc->setPdfAttributes(targetPdfPath, false);
                if (!pagesReorderedOrFiltered) {
                    doc->clearOrigToDiskPdfPageMap();
                } else {
                    std::vector<size_t> diskMap(origPdfPageCount, npos);
                    for (size_t i = 0; i < origEntryBgNrs.size() && i < tempPdfPageMap.size(); ++i) {
                        const size_t origNr = origEntryBgNrs[i];
                        const size_t diskNr = tempPdfPageMap[i];
                        if (origNr != npos && origNr < origPdfPageCount && diskNr != npos &&
                            diskMap[origNr] == npos) {
                            diskMap[origNr] = diskNr;
                        }
                    }
                    doc->setOrigToDiskPdfPageMap(std::move(diskMap));
                }
            } else {
                doc->clearOrigToDiskPdfPageMap();
            }
        }
        return true;
    } catch (const std::exception& e) {
        outError = std::string(_("Error saving editable PDF:\n")) + e.what();
        return false;
    }
#endif
}

}  // namespace InplacePdfPersistence
