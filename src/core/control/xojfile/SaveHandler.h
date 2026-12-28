/*
 * Xournal++
 *
 * Saves a document
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <cstdint>  // for int64_t
#include <memory>   // for unique_ptr
#include <optional>
#include <string>       // for string
#include <string_view>  // for string_view
#include <unordered_map>
#include <vector>  // for vector

#include "control/xml/XmlNode.h"    // for XmlNode
#include "model/BackgroundImage.h"  // for BackgroundImage
#include "model/PageRef.h"          // for PageRef
#include "util/Color.h"             // for Color

#include "filesystem.h"  // for path

class XmlPointNode;
class XmlImageNode;
class ProgressListener;
class AudioContent;
class Document;
class Image;
class Layer;
class OutputStream;
class Stroke;

class SaveHandler {
public:
    struct StagedAttachment {
        fs::path finalPath;
        fs::path stagedTempPath;
        fs::path backupPath;
        bool hadExisting = false;
        bool backupMoved = false;
        bool committed = false;
    };

    SaveHandler();
    virtual ~SaveHandler() = default;

public:
    void setAutosaveMetadata(const fs::path& sourcePath, size_t sourcePageCount, int64_t sourceMtimeSec);
    /// Optionally override exported PDF background page numbers (0-based) without mutating the live Document.
    void setPdfPageNrOverrides(const std::vector<size_t>* overrides);
    /// Defer writing attached PDF/image background files so SaveJob/AutosaveJob can commit atomically.
    void setDeferAttachments(bool defer);
    /// Allow skipping rewrite of an existing attached bg.pdf (only safe when saving back to the same target file).
    void setAllowSkipExistingAttachedPdf(bool allowSkip);
    /// Ignore Document::origToDiskPdfPageMap (used by in-place PDF saving, which always provides explicit overrides).
    void setIgnoreDocDiskPdfPageMap(bool ignore);
    /// Inform stageAttachments() that caller already holds doc's shared read lock (prevents recursive shared_lock UB).
    void setCallerHoldsDocReadLock(bool held);
    /// Number of pages actually visited by prepareSave().
    size_t getVisitedPageCount() const;
    /// True if prepareSave() serialized PDF background pages as domain="attach" filename="bg.pdf".
    bool isUsingAttachedPdf() const;
    /// Stage deferred attachments (attached PDF and attached background PNGs) into same-directory temp files.
    bool stageAttachments(Document* doc, const fs::path& target, const std::string& tmpSuffix,
                          std::vector<StagedAttachment>& outStaged);
    /// Zero-gap atomic save transaction for main XML file + all staged attachments + obsolete attachment cleanup.
    bool commitAtomicSaveTransaction(Document* doc, const fs::path& target, ProgressListener* listener,
                                     std::string& outError);
    /// Replay and finalize an interrupted save transaction journal (<target>.xopptx), preserving any backup that fails to restore.
    static bool recoverPendingTransaction(const fs::path& target, std::string* outError = nullptr);
    /// Strictly match generated companion background PNG names: <archiveFilename>.bg_<positiveDigits>.png.
    static bool isAttachedBgPngFilename(std::string_view candidateFilename, std::string_view archiveFilename);
    /// Strictly match generated transaction temp/backup names:
    /// <allowedFinalName>.xopptmp.<digits>.<digits>[.bak[.restoretmp]].
    static bool isOwnedTempFilename(std::string_view candidateFilename, std::string_view archiveFilename);
    /// Remove an archive and its companion .bg.pdf / .bg_<digits>.png files ONLY after transaction replay succeeds
    /// and the main archive file itself has been removed.
    static bool removeArchiveWithCompanions(const fs::path& archivePath, std::error_code* outMainErr = nullptr);
    /// Prepare an XML tree corresponding to the document - Needs read-only access to the Document
    void prepareSave(const Document* doc, const fs::path& target);
    /// Writes the XML to the given path. Does not access the Document instance
    void saveTo(const fs::path& filepath, ProgressListener* listener = nullptr);
    /**
     * Writes the XML to the given stream. Does not access the Document instance with the following exception:
     * attached background images are written to disk. This is safe as long as we do not modify the background images
     * anywhere
     */
    void saveTo(OutputStream* out, const fs::path& filepath, ProgressListener* listener = nullptr);
    /// Update document information. Requires write access to the Document.
    void updateDocumentInfo(Document* doc);

    const std::string& getErrorMessage();

protected:
    static std::string getColorStr(Color c, unsigned char alpha = 0xff);

    virtual void visitPage(XmlNode* root, ConstPageRef p, const Document* doc, int id, const fs::path& target);
    virtual void visitPageAnnotations(XmlNode* page, ConstPageRef p);
    virtual void visitLayer(XmlNode* page, const Layer* l);
    virtual void visitImage(XmlImageNode* image, const Image* i);
    virtual void visitStroke(XmlPointNode* stroke, const Stroke* s);

    /**
     * Export the fill attributes
     */
    virtual void visitStrokeExtended(XmlPointNode* stroke, const Stroke* s);

    virtual void writeHeader();
    virtual void writeSolidBackground(XmlNode* background, ConstPageRef p);
    virtual void writeAudio(XmlNode* node, const AudioContent& audio);
    virtual void writeBackgroundName(XmlNode* background, ConstPageRef p);

protected:
    std::unique_ptr<XmlNode> root{};
    bool firstPdfPageVisited;
    int attachBgId;

    std::string errorMessage;

    bool hasAutosaveMeta = false;
    fs::path autosaveSourcePath;
    size_t autosaveSourcePages = 0;
    int64_t autosaveSourceMtime = 0;
    const std::vector<size_t>* pdfPageNrOverrides = nullptr;
    std::vector<size_t> autoPdfPageNrOverrides;
    bool forceAttachFullBasePdf = false;
    bool deferAttachments = false;
    bool allowSkipExistingAttachedPdf = false;
    bool ignoreDocDiskPdfPageMap = false;
    bool callerHoldsDocReadLock = false;
    size_t visitedPageCount = 0;
    bool usedAttachedPdfInXml = false;
    bool needWriteAttachedPdf = false;
    std::string pendingAttachedPdfBytes;

    struct ImageInfo {
        BackgroundImage image;  ///< This is a wrapped shared pointer
        std::optional<fs::path> newPath;
        int newId;
    };
    std::vector<ImageInfo> backgroundImages{};
    std::unordered_map<const void*, int> bgCloneIds{};
};
