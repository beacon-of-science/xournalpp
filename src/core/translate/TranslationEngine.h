#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "AcademicTextCleaner.h"
#include "DocumentContextExtractor.h"
#include "control/settings/Settings.h"

namespace AcademicTranslate {

struct ProviderPreset {
    const char* id;
    const char* displayName;
    const char* defaultBaseUrl;
    const char* defaultTextModel;
    const char* defaultVisionModel;
    bool isTraditionalMt;
    bool supportsVision;
    bool requiresKey;
};

/// Returns all built-in provider presets (DeepSeek, Qwen, SiliconFlow, Baidu, Youdao, Ollama, Custom).
const std::vector<ProviderPreset>& getProviderPresets();
const ProviderPreset& findProviderPreset(const std::string& providerId);

struct AiProviderPreset {
    const char* id;
    const char* displayName;
    const char* shortLabel;
    const char* defaultBaseUrl;
    const char* defaultTextModel;
    const char* defaultVisionModel;
    bool supportsVision;
    bool requiresKey;
};

/// Returns all built-in OpenAI-compatible AI Assistant presets.
const std::vector<AiProviderPreset>& getAiProviderPresets();
const AiProviderPreset& findAiProviderPreset(const std::string& providerId);

enum class AiTaskKind {
    SelectionExplain,
    VisionAsk,
    VisionOcr,
    PageSummary,
    DocSummary,
    DocDeepSummary,
    SymbolGenealogy,
    ScannedDocVisionSummary,
    FreeChat,
    ConnectionTest,
};

struct AiChatTurn {
    std::string role;            // "user" | "assistant"
    std::string text;            // Full payload sent to the model API (may include document digest/context)
    std::string displayText;     // Optional concise text shown in UI transcript bubble (falls back to `text`)
    std::string imagePngBase64;  // Optional PNG base64 (PDF + handwriting overlay)
    bool hadImageAttachment = false;  // True when turn originally had a vision snapshot (persisted without base64 bloat)
};

struct AiChatRequest {
    Settings::TranslateConfig config;
    AiTaskKind taskKind = AiTaskKind::FreeChat;
    std::string paperOverview;
    std::string contextSnippet;
    std::vector<AiChatTurn> history;
    std::vector<DocSectionChunk> deepChunks;
    size_t docTotalPages = 0;
    size_t docAnalyzedPages = 0;
};

struct TranslationRequest {
    Settings::TranslateConfig config;
    std::string text;
    std::string rawText;
    SelectionGranularity granularity = SelectionGranularity::SentenceOrParagraph;
    DocumentContextSnapshot context;
    std::string visionPngBase64;  // Optional PNG bytes (base64) for Alt+drag formula/figure capture
    bool bypassCache = false;
    bool fetchOnlineDictExtra = false;
};

struct TranslationCallbackBundle {
    std::function<void(const std::string& sourceBadge)> onSourceInfo;
    std::function<void(const std::string& reasoningDelta)> onReasoningDelta;
    std::function<void(const std::string& delta)> onDelta;
    std::function<void(const std::string& fullText, bool usedContext)> onDone;
    std::function<void(const std::string& errorMsg, bool needsConfig)> onError;
};

struct HttpCancelToken {
    std::mutex mu;
    std::function<void()> cancelFn;
    bool closed = false;
};

/// Asynchronous, cancellable, multi-backend translation engine (WinHTTP & local ACP CLI).
class TranslationEngine {
public:
    TranslationEngine();
    ~TranslationEngine();

    TranslationEngine(const TranslationEngine&) = delete;
    TranslationEngine& operator=(const TranslationEngine&) = delete;

    /// Cancels any active HTTP request immediately (closing WinHTTP handle) and invalidates pending UI callbacks.
    void cancel();

    /// Starts a translation request on a background thread. All callbacks run strictly on the GTK main thread.
    void start(TranslationRequest req, TranslationCallbackBundle callbacks);

    /// Starts a multi-turn multimodal OpenAI-compatible AI assistant chat/summary/test request on a background thread.
    void startAiChat(AiChatRequest req, TranslationCallbackBundle callbacks);

private:
    struct SharedState {
        std::atomic<uint64_t> activeGen{0};
        std::mutex handleMu;
        std::shared_ptr<HttpCancelToken> activeHttpToken;

        std::mutex uiMu;
        bool idleScheduled = false;
        std::string pendingReasoningDelta;
        std::string pendingDelta;
        bool hasSourceInfo = false;
        std::string pendingSourceBadge;
        bool hasFinal = false;
        std::string finalText;
        bool finalUsedContext = false;
        std::string finalSourceBadge;
        bool hasError = false;
        std::string errorMsg;
        bool errorNeedsConfig = false;
        uint64_t pendingGen = 0;

        TranslationCallbackBundle callbacks;
    };

    std::shared_ptr<SharedState> state;

    struct WorkerSlot {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> finished;
        std::shared_ptr<std::mutex> doneMu;
        std::shared_ptr<std::condition_variable> doneCv;
    };
    std::mutex workersMu;
    std::vector<WorkerSlot> workers;

    void reapFinishedWorkers();
    void spawnWorker(std::function<void()> fn);

    static void scheduleFlushOnMain(const std::shared_ptr<SharedState>& st, uint64_t gen);
    static void emitSourceInfo(const std::shared_ptr<SharedState>& st, uint64_t gen, const std::string& sourceBadge);
    static void emitReasoningDelta(const std::shared_ptr<SharedState>& st, uint64_t gen, const std::string& utf8Delta);
    static void emitDelta(const std::shared_ptr<SharedState>& st, uint64_t gen, const std::string& utf8Delta);
    static void emitDone(const std::shared_ptr<SharedState>& st, uint64_t gen, const std::string& full, bool usedCtx,
                         const std::string& sourceBadge = {});
    static void emitError(const std::shared_ptr<SharedState>& st, uint64_t gen, const std::string& err, bool needsCfg);
};

}  // namespace AcademicTranslate
