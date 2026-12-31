#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "translate/TranslationEngine.h"

struct sqlite3;

namespace AcademicTranslate {

struct AiSavedThreadSummary {
    int64_t id = 0;
    std::string docKey;
    std::string docName;
    int pageNum1Based = 0;
    std::string title;
    std::string providerBadge;
    std::string previewSnippet;
    int64_t updatedAtEpochSec = 0;
    size_t turnCount = 0;
};

struct AiSavedThreadRecord {
    AiSavedThreadSummary meta;
    std::vector<AiChatTurn> turns;
};

struct DomainGlossaryPreset {
    const char* id;
    const char* displayName;
};

struct DictionaryEntry {
    std::string term;
    std::string phonetic;
    std::string pos;
    std::string meaning;
    std::string domainNote;
    bool fromDomainGlossary = false;
};

/// Built-in domain glossary selector options (eeg_bci, cs_ai, math_phys, general, off).
const std::vector<DomainGlossaryPreset>& getDomainGlossaryPresets();
const char* getDomainGlossaryDisplayName(const std::string& domainId);

/// Local SQLite translation cache + persistent user glossary + built-in academic dictionary & domain termbase.
class LocalAcademicStore {
public:
    static LocalAcademicStore& instance();
    void shutdownForExit();

    LocalAcademicStore(const LocalAcademicStore&) = delete;
    LocalAcademicStore& operator=(const LocalAcademicStore&) = delete;

    // --- SQLite translation cache ---
    std::optional<std::string> lookupCache(const std::string& cacheKey, std::string* outProviderTag = nullptr);
    void putCache(const std::string& cacheKey, const std::string& sourceText, const std::string& targetLang,
                  const std::string& providerTag, const std::string& domainTag, const std::string& resultText);

    // --- Persistent user-pinned terminology ---
    void pinPersistentTerm(const std::string& domain, const std::string& term, const std::string& translation);
    std::vector<std::pair<std::string, std::string>> getPersistentTerms(const std::string& domain);
    uint64_t getGlossaryRevision();

    // --- Per-file workspace mode memory (Reading vs Handwriting) ---
    std::optional<int> lookupFileWorkspaceMode(const std::string& rawPath);
    void saveFileWorkspaceMode(const std::string& rawPath, int mode);

    // --- Persistent AI conversation history (SQLite, image base64 excluded) ---
    static constexpr size_t MAX_SAVED_AI_THREADS = 120;
    void setDatabasePathForTest(const std::string& dbPath);
    int64_t upsertAiThread(int64_t existingId, const std::string& docKey, const std::string& docName,
                           int pageNum1Based, const std::string& title, const std::string& providerBadge,
                           const std::vector<AiChatTurn>& turns);
    std::vector<AiSavedThreadSummary> listAiThreads(const std::string& docKeyFilter = {}, size_t limit = 50);
    std::optional<AiSavedThreadRecord> loadAiThread(int64_t threadId);
    bool deleteAiThread(int64_t threadId);
    void clearAiThreads(const std::string& docKeyFilter = {});

    // --- Built-in & external TSV dictionary / domain term matching ---
    static std::string stripOuterPunct(const std::string& raw);
    std::optional<DictionaryEntry> lookupDictionaryEntry(const std::string& wordOrPhrase, const std::string& domain);
    std::optional<DictionaryEntry> lookupChineseEntry(const std::string& zhWordOrPhrase, const std::string& domain);
    std::string extractCleanTermMeaning(const std::string& wordOrPhrase, const std::string& domain,
                                        const std::string& fallbackRenderedText);
    std::vector<std::pair<std::string, std::string>> matchDomainTermsInText(
            const std::string& text, const std::string& domain,
            const std::vector<std::pair<std::string, std::string>>& sessionGlossary = {});

    /// Builds a clean offline fallback readout when network is unavailable and no offline NMT worker is installed.
    std::string buildOfflineFallbackText(const std::string& text, const std::string& domain,
                                         const std::vector<std::pair<std::string, std::string>>& sessionGlossary = {});

    /// Builds deterministic SHA-256 cache key.
    static std::string makeCacheKey(const std::string& cleanedText, const std::string& targetLang,
                                    const std::string& providerId, const std::string& domainId,
                                    bool includeContext, const std::string& sessionGlossarySig,
                                    const std::string& extraContextSig = {});

private:
    LocalAcademicStore() = default;
    ~LocalAcademicStore();

    void ensureInitializedLocked();
    void ensureExternalDictLoadedLocked();
    void ensureReverseZhIndexLocked();
    void loadExternalTsvLocked();
    void buildReverseZhIndexLocked();
    std::optional<DictionaryEntry> lookupBuiltinEntryNoExternal(const std::string& wordOrPhrase,
                                                                  const std::string& domain);

    std::mutex mu;
    bool initialized = false;
    bool shuttingDown = false;
    std::string dbPathOverride;
    uint64_t glossaryRev = 1;
    uint32_t cachePutCounter = 0;
    sqlite3* db = nullptr;

    // Dedicated mutex keeps 150k-row TSV parsing completely off SQLite key-value paths.
    std::mutex dictMu;
    bool externalDictLoaded = false;
    bool reverseZhIndexBuilt = false;
    std::vector<DictionaryEntry> externalDictEntries;
    std::unordered_map<std::string, size_t> externalDictIndex;
    std::unordered_map<std::string, std::string> zhToEnIndex;
};

/// On-demand offline MT worker process manager (auto-terminates after 120s idle to return 100% RAM to Windows).
/// Ready for Bergamot (~50MB) or Hy-MT1.5-1.8B STQ1_0 / Q4_K_M worker binaries placed in share/xournalpp/models/.
class OfflineWorkerManager {
public:
    static OfflineWorkerManager& instance();

    /// Returns true if `share/xournalpp/models/xopp-mt-worker.exe` (or custom path) is present on disk.
    bool isWorkerAvailable() const;
    std::string getWorkerPath() const;

    /// Records activity timestamp and ensures idle reaper timer is armed (120s TTL).
    void touchActivity();

    /// Releases worker process if idle duration >= 120 seconds.
    void releaseIfIdle();

    /// Immediately terminates any running worker process.
    void shutdownNow();

    static constexpr int IDLE_RELEASE_SECONDS = 120;

private:
    OfflineWorkerManager() = default;
    ~OfflineWorkerManager();

    mutable std::mutex mu;
    void* processHandle = nullptr;  // Win32 HANDLE
    std::chrono::steady_clock::time_point lastUsed{};
    std::atomic<bool> running{false};
};

}  // namespace AcademicTranslate
