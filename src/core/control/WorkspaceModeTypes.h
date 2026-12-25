#pragma once

enum class WorkspaceMode : int {
    Reading = 0,
    Handwriting = 1
};

enum class InputIntent : int {
    Idle = 0,
    TextSelection = 1,
    Writing = 2,
    Erasing = 3,
    Panning = 4,
    LinkInteraction = 5,
    AnnotationInteraction = 6
};

enum class ReaderPenBehavior : int {
    SmartInk = 0,             // Default: write directly in Reading mode with mini ink pill
    SwitchToHandwriting = 1,  // Expand full handwriting toolbar on pen-down
    ReadOnly = 2              // Stylus strictly selects text and clicks links/notes
};
