#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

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
    std::function<void(const std::string& delta)> onDelta;
    std::function<void(const std::string& fullText, bool usedContext)> onDone;
    std::function<void(const std::string& errorMsg, bool needsConfig)> onError;
};

struct HttpCancelToken {
    std::mutex mu;
    void* handle = nullptr;  // HINTERNET (void* keeps header Windows-free)
};

/// Asynchronous, cancellable, multi-backend translation engine using Windows WinHTTP.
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

private:
    struct SharedState {
        std::atomic<uint64_t> activeGen{0};
        std::mutex handleMu;
        std::shared_ptr<HttpCancelToken> activeHttpToken;

        std::mutex uiMu;
        bool idleScheduled = false;
        std::string pendingDelta;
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

    static void scheduleFlushOnMain(const std::shared_ptr<SharedState>& st, uint64_t gen);
    static void emitDelta(const std::shared_ptr<SharedState>& st, uint64_t gen, const std::string& utf8Delta);
    static void emitDone(const std::shared_ptr<SharedState>& st, uint64_t gen, const std::string& full, bool usedCtx,
                         const std::string& sourceBadge = {});
    static void emitError(const std::shared_ptr<SharedState>& st, uint64_t gen, const std::string& err, bool needsCfg);
};

}  // namespace AcademicTranslate
