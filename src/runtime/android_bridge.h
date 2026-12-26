#pragma once
#include "runtime/ctx.h"
#include <string>

namespace rt {

struct AndroidTouchPad {
    u16 buttons = 0;
    s8 stickX = 0;
    s8 stickY = 0;
    s8 substickX = 0;
    s8 substickY = 0;
    u8 triggerL = 0;
    u8 triggerR = 0;
};

struct AndroidDiscProgress {
    int percent = -1;
    std::string message;
};

std::string androidGetExternalFilesPath();
std::string androidPrepareBundledDisc();
void androidSetBundledDiscProgress(int percent, const char* msg);
AndroidDiscProgress androidReadDiscProgress();
void androidSetTouchOverlayState(bool gameplayActive, int touchMode);
AndroidTouchPad androidReadTouchPad();
bool androidConsumeBackPressed();
bool androidConsumeMenuToggle();

}  // namespace rt
