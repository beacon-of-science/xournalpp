#pragma once

#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <gtk/gtk.h>

namespace AcademicTranslate {

class InkPromptPad {
public:
    explicit InkPromptPad(GtkWidget* refWindow);
    ~InkPromptPad();

    InkPromptPad(const InkPromptPad&) = delete;
    InkPromptPad& operator=(const InkPromptPad&) = delete;

    GtkWidget* getWidget() const noexcept;

    void setVisible(bool visible);
    bool isVisible() const noexcept;

    void setDarkMode(bool dark);
    bool hasInk() const noexcept;
    size_t getStrokeCount() const noexcept;

    void clear();
    void undoLastStroke();

    /// Headless-safe programmatic stroke injection for automated tests and synthetic input.
    void addSimulatedStroke(const std::vector<std::pair<double, double>>& points, double pressure = 0.55);

    void setOnInkChanged(std::function<void(bool hasInkNow)> cb);
    void setOnSubmitRequested(std::function<void()> cb);
    void setOnCloseRequested(std::function<void()> cb);
    void setOnToolModeChanged(std::function<void(bool isEraser)> cb);
    void setEraserMode(bool eraser);
    bool isEraserMode() const noexcept;
    void toggleEraserMode();
    void grabCanvasFocus();
    void resetHeightTier();

    std::string renderTightHandwritingBase64(int* outWidthPx = nullptr, int* outHeightPx = nullptr) const;

    std::string renderCompositeWithContextBase64(const std::string& contextImageBase64,
                                                 int* outWidthPx = nullptr,
                                                 int* outHeightPx = nullptr) const;

    static bool tryToggleWindowsTouchKeyboard();

    static std::string extractEchoedQuestionFirstLine(const std::string& assistantReply);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

}  // namespace AcademicTranslate
