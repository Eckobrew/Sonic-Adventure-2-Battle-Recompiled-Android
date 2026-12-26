#pragma once
#include <string>
#include <vector>

namespace rt::android_ui {

struct Config {
    bool widescreen = true;
    bool fixed60 = false;
    int volume = 100;
    bool fastDisc = false;
    int touchMode = 0;  // 0 = Auto, 1 = On, 2 = Off

    void load(const std::string& path);
    void save(const std::string& path) const;
};

// Runs the authentic SA2B disc-art launcher inside the live Aurora/Dawn Vulkan surface.
// Unpacks the bundled disc with the SA2B Setup progress screen if needed, loads
// alphaTitle_e.prs / newMenu_e.prs / efmsgfont_ascii24S.bin from the disc, and shows
// Main / Settings / Co-op screens. Returns true when user starts the game.
bool runLauncher(const std::string& dataDir,
                 std::string& outIsoPath,
                 Config& outCfg,
                 std::vector<std::string>& outCoopArgs);

// Draws one SA2B-styled loading frame during game module initialization.
void drawLoadingFrame(const char* message);

// Updates and renders the authentic SA2B in-game pause/settings overlay when toggled
// via the MENU pill or Android Back button. Safe to call every frame in the render loop.
void drawInGameMenu(const std::string& dataDir,
                    bool& widescreen,
                    int& touchMode,
                    int& volume,
                    bool& quitRequested);

}  // namespace rt::android_ui
