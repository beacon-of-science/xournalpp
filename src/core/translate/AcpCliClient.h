#pragma once

#include <functional>
#include <string>
#include <vector>

namespace AcademicTranslate {

struct AcpModelInfo {
    std::string id;
    std::string name;
    std::vector<std::string> supportedEfforts;
    bool isDefault = false;
};

struct AcpCliStatus {
    bool binaryFound = false;
    bool loggedIn = false;
    std::string binaryPath;
    std::string versionText;
    std::string statusMessage;
    std::vector<AcpModelInfo> models;
    std::string resolvedFastModel;
    std::string resolvedProModel;
    std::string resolvedVisionModel;
};

enum class AcpRouteTier {
    FastText,
    ProReasoning,
    VisionFast,
    VisionDeep,
};

struct AcpPromptRequest {
    std::string customCliCommand;
    std::string explicitModel;
    std::string desiredEffort;
    AcpRouteTier tier = AcpRouteTier::ProReasoning;
    std::string systemPrompt;
    std::string userPrompt;
    std::string imageBase64;
    int timeoutMs = 120000;
};

struct AcpStreamCallbacks {
    std::function<void(const std::string& badge)> onModelResolved;
    std::function<void(const std::string& thoughtDelta)> onReasoningDelta;
    std::function<void(const std::string& textDelta)> onTextDelta;
};

class AcpCliClient {
public:
    static AcpCliClient& instance();
    AcpCliStatus probeStatus(const std::string& customCliCommand, bool queryModels = true);
    std::vector<AcpModelInfo> getCachedModels() const;
    static bool launchInteractiveLogin(const std::string& customCliCommand, std::string& errOut);
    bool runPrompt(const AcpPromptRequest& req,
                   const AcpStreamCallbacks& cbs,
                   const std::function<bool()>& isCancelled,
                   const std::function<void(std::function<void()>)>& registerCancelFn,
                   std::string& outFullText,
                   std::string& outResolvedModelLabel,
                   std::string& outError,
                   bool& outNeedsConfig);
    void shutdown();

private:
    AcpCliClient() = default;
    ~AcpCliClient() = default;
    AcpCliClient(const AcpCliClient&) = delete;
    AcpCliClient& operator=(const AcpCliClient&) = delete;
};

}  // namespace AcademicTranslate
