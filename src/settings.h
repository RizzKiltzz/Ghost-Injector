#pragma once

#include "injector.h"

enum class ScramblePreset {
    None = 0,
    Basic,
    Standard,
    Extreme,
    Custom,
};

struct ScrambleOptions {
    bool scrambleHeaders = false;
    bool removeUselessData = false;
    bool insertExtraSections = false;
    bool shiftSectionData = false;
    bool modifyAssemblyCode = false;
    bool renameSections = false;
    bool shiftSectionMemory = false;
    bool stripSectionCharacteristics = false;
    bool createNewEntrypoint = false;
    bool modifyImportTable = false;
    bool removeDebugData = false;
    bool moveRelocationTable = false;
    bool createFakeDebugDirectory = false;

    bool any() const {
        return scrambleHeaders || removeUselessData || insertExtraSections || shiftSectionData || renameSections ||
               stripSectionCharacteristics || modifyImportTable || removeDebugData;
    }
};

inline ScrambleOptions ScrambleOptionsForPreset(ScramblePreset preset) {
    ScrambleOptions options;
    if (preset == ScramblePreset::Basic || preset == ScramblePreset::Standard || preset == ScramblePreset::Extreme) {
        options.scrambleHeaders = true;
        options.removeDebugData = true;
    }
    if (preset == ScramblePreset::Standard || preset == ScramblePreset::Extreme) {
        options.removeUselessData = true;
        options.renameSections = true;
        options.stripSectionCharacteristics = true;
        options.modifyImportTable = true;
    }
    if (preset == ScramblePreset::Extreme) {
        options.insertExtraSections = true;
        options.shiftSectionData = true;
    }
    return options;
}

inline const wchar_t* ScramblePresetName(ScramblePreset preset) {
    switch (preset) {
        case ScramblePreset::Basic: return L"Basic";
        case ScramblePreset::Standard: return L"Standard";
        case ScramblePreset::Extreme: return L"Extreme";
        case ScramblePreset::Custom: return L"Custom";
        default: return L"None";
    }
}

constexpr int kInjectDelayMaxMs = 60000;

struct Settings {
    Method method = Method::CreateRemoteThread;
    bool hideThreadFromDebugger = false;
    bool disableExceptionSupport = false;
    bool disableSehValidation = false;

    ScramblePreset scramblePreset = ScramblePreset::None;
    ScrambleOptions scramble;

    bool autoInject = false;
    bool closeOnInject = false;
    bool stealthInject = false;
    int injectDelayMs = 0;
    int delayBetweenMs = 0;

    bool erasePe = false;
    bool hideModule = false;

    COLORREF textColor = RGB(24, 26, 32);
    COLORREF backgroundColor1 = RGB(255, 255, 255);
    COLORREF backgroundColor2 = RGB(255, 255, 255);
};
