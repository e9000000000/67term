#pragma once

#include <windows.h>

#include <memory>
#include <string>
#include <vector>

#include "cli.h"
#include "menubar.h"
#include "settings.h"
#include "scheduler.h"
#include "tabbar.h"
#include "view.h"

struct TermTab {
    std::unique_ptr<TerminalView> view;
    bool activity = false;
    bool exited = false;
    std::wstring lastTitle;
};

class App {
public:
    explicit App(HINSTANCE instance);
    ~App();

    bool create(const LaunchOptions& options,
                std::unique_ptr<PtyHandoff> handoff = nullptr);
    int run();
    HWND hwnd() const { return hwnd_; }

    // Opens a tab for a launch forwarded by a second instance of 67t.
    void openTabFromRequest(const std::wstring& workingDirectory, const std::wstring& shell);

    // Opens tabs for console sessions handed to 67t by Windows (default
    // terminal delegation).
    void attachPendingHandoffs();

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
    LRESULT handleMessage(UINT message, WPARAM wParam, LPARAM lParam);

    void createAccelerators();
    MenuState currentMenuState();
    void showBurgerMenu(int section);
    void onCommand(UINT id);

    void layout();
    void updateTabBar();
    void updateTitle();

    TermTab* activeTab();
    int activeIndex() const { return active_; }
    int indexOfView(HWND view) const;
    TermTab& addTab(const std::wstring& workingDirectory,
                    std::unique_ptr<PtyHandoff> handoff = nullptr,
                    const std::wstring& shellOverride = {}, const std::wstring& titleHint = {});
    void closeTab(int index);
    void closeOtherTabs(int keep);
    void closeAllTabs();
    void selectTab(int index);
    void cycleTab(int direction);
    void newWindow();

    std::wstring defaultWorkingDirectory();
    std::wstring chooseShell() const;
    std::wstring shellDisplayName() const;

    void toggleFullscreen();
    void toggleQuake();
    void summonQuake();
    void placeQuake();
    void hideQuake();
    void registerQuakeHotkeys();
    void animateQuake(bool show);
    void stepQuakeAnimation();
    void finishQuakeAnimation();
    void saveQuakeSize();
    void applyFontSize(int size);
    void applyScrollback(int lines);
    void applyCursorBlink(bool enabled);
    void applySettingsToAllViews();

    void saveWindowPlacement();
    bool addTrayIcon();
    void removeTrayIcon();
    void restoreFromTray();
    void showAbout();
    void showFontDialog();
    void showUiFontDialog();
    void applyUiFont();
    void openSettingsFolder();
    void showViewContextMenu(HWND view, POINT screenPoint);
    void showTabContextMenu(int index, POINT screenPoint);
    void handleDropFiles(WPARAM wParam);

    HINSTANCE instance_ = nullptr;
    HWND hwnd_ = nullptr;
    HACCEL accel_ = nullptr;
    HBRUSH backgroundBrush_ = nullptr;
    UINT dpi_ = 96;

    MenuBar menuBar_;
    TabBar tabBar_;

    std::vector<std::unique_ptr<TermTab>> tabs_;
    int active_ = -1;
    Settings settings_;
    schedule::Manager schedules_;
    LaunchOptions options_;
    std::wstring shellCommand_;

    bool closing_ = false;
    bool trayIcon_ = false;
    bool fullscreen_ = false;
    bool quake_ = false;
    bool quakeHotkey_ = false;
    std::vector<UINT> quakeKeys_;
    WINDOWPLACEMENT quakePlacement_{sizeof(WINDOWPLACEMENT)};
    LONG_PTR quakeStyle_ = 0;
    RECT quakeRect_{};
    RECT quakeDivider_{};
    bool quakeDividerDrag_ = false;
    bool quakeAnimating_ = false;
    bool quakeShowing_ = false;
    ULONGLONG quakeAnimationStart_ = 0;
    double quakeAnimationFrom_ = 0;
    double quakeVisible_ = 0;
    bool sessionReady_ = false;
    LONG_PTR savedStyle_ = 0;
    RECT savedRect_{};
    bool savedMaximized_ = false;
};
