#include "app.h"

#include <commdlg.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "accel.h"
#include "commands.h"
#include "defterm.h"
#include "handoff.h"
#include "shellintegration.h"
#include "startup.h"
#include "theme.h"
#include "util.h"
#include "windowrect.h"

namespace {

constexpr wchar_t kMainClass[] = L"67tMainWindow";
constexpr wchar_t kAppName[] = L"67t";
constexpr int kDefaultFontSize = 16;
constexpr UINT kTrayMessage = WM_APP + 100;
constexpr int kQuakeHotkey = 1;
constexpr UINT_PTR kQuakeAnimationTimer = 0x67;
constexpr UINT_PTR kScheduleTimer = 0x68;
const UINT kTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

void EnableDarkTitleBar(HWND hwnd) {
    BOOL dark = TRUE;
    if (FAILED(DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark)))) {
        DwmSetWindowAttribute(hwnd, 19, &dark, sizeof(dark));
    }
}

std::wstring ShellNameFromCommand(const std::wstring& commandLine) {
    std::wstring path = commandLine;
    if (!path.empty() && path.front() == L'"') {
        const size_t end = path.find(L'"', 1);
        if (end != std::wstring::npos) {
            path = path.substr(1, end - 1);
        }
    } else {
        const size_t space = path.find(L' ');
        if (space != std::wstring::npos) {
            path = path.substr(0, space);
        }
    }
    const size_t slash = path.find_last_of(L"\\/");
    std::wstring name = slash == std::wstring::npos ? path : path.substr(slash + 1);
    if (name.size() > 4 && _wcsicmp(name.c_str() + name.size() - 4, L".exe") == 0) {
        name.resize(name.size() - 4);
    }
    return name.empty() ? L"shell" : name;
}

std::wstring FriendlyTabTitle(const std::wstring& title) {
    if (title.size() >= 3 && title[1] == L':' &&
        (title[2] == L'\\' || title[2] == L'/')) {
        std::wstring name = FileNameOf(title);
        if (name.size() > 4 && _wcsicmp(name.c_str() + name.size() - 4, L".exe") == 0) {
            name.resize(name.size() - 4);
        }
        if (!name.empty()) {
            return name;
        }
    }
    if (title.rfind(L"\\\\", 0) == 0) {
        std::wstring name = FileNameOf(title);
        if (!name.empty()) {
            return name;
        }
    }
    return title;
}

bool IsDirectory(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
}

void CenterWindow(HWND hwnd, int width, int height) {
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    const int workWidth = work.right - work.left;
    const int workHeight = work.bottom - work.top;
    width = std::min(width, std::max(640, workWidth - 60));
    height = std::min(height, std::max(400, workHeight - 60));
    const int x = work.left + (workWidth - width) / 2;
    const int y = work.top + (workHeight - height) / 2;
    SetWindowPos(hwnd, nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
}

MenuItem MakeMenuItem(UINT id, const wchar_t* label, const wchar_t* shortcut, bool enabled,
                      bool checked = false) {
    MenuItem item;
    item.id = id;
    item.label = label;
    item.shortcut = shortcut;
    item.enabled = enabled;
    item.checked = checked;
    return item;
}

MenuItem MakeSeparator() {
    MenuItem item;
    item.separator = true;
    return item;
}

}  // namespace

App::App(HINSTANCE instance) : instance_(instance) {}

App::~App() {
    if (backgroundBrush_) {
        DeleteObject(backgroundBrush_);
    }
}

bool App::create(const LaunchOptions& options, std::unique_ptr<PtyHandoff> handoff) {
    options_ = options;
    EnsureDirectory(DataDirectory());
    LoadSettings(settings_);
    shellCommand_ = shellint::Prepare(chooseShell());

    backgroundBrush_ = CreateSolidBrush(theme::kBg);
    if (!backgroundBrush_) {
        return false;
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = instance_;
    wc.hIcon = LoadIconW(instance_, MAKEINTRESOURCEW(1));
    wc.hIconSm = LoadIconW(instance_, MAKEINTRESOURCEW(1));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = backgroundBrush_;
    wc.lpszClassName = kMainClass;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }

    hwnd_ = CreateWindowExW(WS_EX_ACCEPTFILES, kMainClass, kAppName,
                            (WS_OVERLAPPEDWINDOW & ~WS_CAPTION) | WS_CLIPCHILDREN,
                            CW_USEDEFAULT, CW_USEDEFAULT, 1200, 780, nullptr, nullptr, instance_,
                            this);
    if (!hwnd_) {
        return false;
    }

    dpi_ = DpiOfWindow(hwnd_);
    EnableDarkTitleBar(hwnd_);
    AllowDarkModeForWindow(hwnd_);
    createAccelerators();

    if (!menuBar_.create(hwnd_, instance_)) {
        return false;
    }
    ShowWindow(menuBar_.hwnd(), SW_HIDE);
    if (!tabBar_.create(hwnd_, instance_)) {
        return false;
    }
    applyUiFont();

    bool placed = false;
    if (settings_.hasWindow) {
        RECT work{};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
        const HMONITOR monitor = MonitorFromRect(&settings_.window, MONITOR_DEFAULTTONEAREST);
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        if (monitor && GetMonitorInfoW(monitor, &info)) {
            work = info.rcWork;
        }
        const RECT clamped = windowrect::ClampToWork(settings_.window, work);
        const int width = clamped.right - clamped.left;
        const int height = clamped.bottom - clamped.top;
        if (width >= 400 && height >= 260) {
            SetWindowPos(hwnd_, nullptr, clamped.left, clamped.top, width, height,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            placed = true;
        }
    }
    if (!placed) {
        CenterWindow(hwnd_, theme::Scale(1200, dpi_), theme::Scale(780, dpi_));
    }

    ShowWindow(hwnd_, SW_SHOW);
    UpdateWindow(hwnd_);
    layout();
    addTab(options_.cwd, std::move(handoff));
    if (settings_.maximized) {
        ShowWindow(hwnd_, SW_MAXIMIZE);
    }
    if (TermTab* tab = activeTab()) {
        tab->view->focus();
    }
    sessionReady_ = true;
    registerQuakeHotkeys();
    schedules_.init(hwnd_, [this](const schedule::Job& job) {
        if (!job.directory.empty() && !IsDirectory(job.directory)) {
            ShowError(hwnd_, GetErrorText(L"Cannot run scheduled command in " + job.directory, ERROR_PATH_NOT_FOUND));
            return;
        }
        std::wstring directory = job.directory;
        if (directory.empty()) {
            wchar_t profile[32768]{};
            const DWORD count = GetEnvironmentVariableW(L"USERPROFILE", profile, static_cast<DWORD>(std::size(profile)));
            directory = count && count < std::size(profile) ? profile : ExeDirectory();
        }
        const HWND previousFocus = GetFocus();
        const bool foreground = GetForegroundWindow() == hwnd_;
        addTab(directory, nullptr, schedule::ShellCommand(job.command), job.name);
        if (!foreground && previousFocus && IsWindowVisible(previousFocus)) SetFocus(previousFocus);
        // Do not steal focus or interrupt the user's other windows.
        if (IsIconic(hwnd_) || !IsWindowVisible(hwnd_)) {
            FLASHWINFO flash{sizeof(flash), hwnd_, FLASHW_TRAY, 3, 0};
            FlashWindowEx(&flash);
        }
    });
    SetTimer(hwnd_, kScheduleTimer, 60000, nullptr);
    PostMessageW(hwnd_, WM_TIMER, kScheduleTimer, 0);
    return true;
}

int App::run() {
    MSG message{};
    QuakeKeyFilter quakeKeys;
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        // Handle the physical grave key before TranslateMessage can turn it into
        // shell text, even when another app owns the global shortcut.
        const bool win = (GetKeyState(VK_LWIN) & 0x8000) != 0 ||
                         (GetKeyState(VK_RWIN) & 0x8000) != 0;
        const bool otherModifiers = (GetKeyState(VK_CONTROL) & 0x8000) ||
                                    (GetKeyState(VK_MENU) & 0x8000) ||
                                    (GetKeyState(VK_SHIFT) & 0x8000);
        bool summon = false;
        if (quakeKeys.consume(message.message, message.lParam, win, otherModifiers, summon)) {
            if (summon) {
                PostMessageW(hwnd_, WM_HOTKEY, kQuakeHotkey, 0);
            }
            continue;
        }
        if (message.message == WM_INPUTLANGCHANGE) registerQuakeHotkeys();
        if (schedules_.message(message)) continue;
        if (accel_ && TranslateAcceleratorW(hwnd_, accel_, &message)) {
            continue;
        }
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return static_cast<int>(message.wParam);
}

std::wstring App::chooseShell() const {
    if (!options_.shell.empty()) {
        return options_.shell;
    }
    if (!settings_.shell.empty()) {
        return settings_.shell;
    }
    return PtySession::defaultShell();
}

std::wstring App::shellDisplayName() const {
    return ShellNameFromCommand(shellCommand_);
}

std::wstring App::defaultWorkingDirectory() {
    if (TermTab* tab = activeTab()) {
        const std::wstring& cwd = tab->view->workingDirectory();
        if (!cwd.empty() && IsDirectory(cwd)) {
            return cwd;
        }
    }
    if (!options_.cwd.empty() && IsDirectory(options_.cwd)) {
        return options_.cwd;
    }
    wchar_t buffer[MAX_PATH * 2]{};
    const DWORD length = GetEnvironmentVariableW(L"USERPROFILE", buffer,
                                                 static_cast<DWORD>(std::size(buffer)));
    if (length > 0 && length < std::size(buffer) && IsDirectory(buffer)) {
        return buffer;
    }
    const DWORD cwdLength = GetCurrentDirectoryW(static_cast<DWORD>(std::size(buffer)), buffer);
    if (cwdLength > 0 && cwdLength < std::size(buffer)) {
        return buffer;
    }
    return L".";
}

void App::createAccelerators() {
    accel_ = CreateAppAccelerators();
}

TermTab* App::activeTab() {
    if (active_ < 0 || active_ >= static_cast<int>(tabs_.size())) {
        return nullptr;
    }
    return tabs_[static_cast<size_t>(active_)].get();
}

int App::indexOfView(HWND view) const {
    for (size_t i = 0; i < tabs_.size(); ++i) {
        if (tabs_[i]->view->hwnd() == view) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

TermTab& App::addTab(const std::wstring& workingDirectory, std::unique_ptr<PtyHandoff> handoff,
                     const std::wstring& shellOverride, const std::wstring& titleHint) {
    const std::wstring shell =
        shellint::Prepare(shellOverride.empty() ? shellCommand_ : shellOverride);
    auto tab = std::make_unique<TermTab>();
    tab->view = std::make_unique<TerminalView>();
    const bool created = tab->view->create(hwnd_, instance_);
    if (!created) {
        tab->view.reset();
        tab->activity = true;
        tab->exited = true;
        tab->lastTitle = L"Failed to create terminal";
        tabs_.push_back(std::move(tab));
        active_ = static_cast<int>(tabs_.size()) - 1;
        updateTabBar();
        return *tabs_.back();
    }
    tab->view->setAppearance(settings_.fontFamily, settings_.fontSize, settings_.cursorBlink,
                             settings_.scrollback);
    const std::wstring hint = !titleHint.empty() ? titleHint :
        handoff ? (handoff->title.empty() ? handoff->clientName : handoff->title)
                : ShellNameFromCommand(shell);
    tab->lastTitle = hint.empty() ? L"Terminal" : hint;
    tabs_.push_back(std::move(tab));
    active_ = static_cast<int>(tabs_.size()) - 1;
    layout();
    updateTabBar();
    TermTab& added = *tabs_.back();
    if (handoff) {
        if (!added.view->attach(std::move(handoff), hint)) {
            added.exited = true;
        }
    } else {
        const std::wstring cwd =
            workingDirectory.empty() ? defaultWorkingDirectory() : workingDirectory;
        if (!added.view->start(shell, cwd, hint)) {
            added.exited = true;
        }
    }
    updateTabBar();
    updateTitle();
    added.view->focus();
    return added;
}

void App::openTabFromRequest(const std::wstring& workingDirectory, const std::wstring& shell) {
    std::wstring cwd = workingDirectory;
    if (cwd.empty() || !IsDirectory(cwd)) {
        cwd = defaultWorkingDirectory();
    }
    addTab(cwd, nullptr, shell);
    if (quake_) {
        summonQuake();
        return;
    }
    if (IsIconic(hwnd_)) {
        ShowWindow(hwnd_, SW_RESTORE);
    }
    SetForegroundWindow(hwnd_);
    if (TermTab* tab = activeTab()) {
        tab->view->focus();
    }
}

void App::attachPendingHandoffs() {
    bool added = false;
    while (auto handoff = handoff::TakePending()) {
        addTab(defaultWorkingDirectory(), std::move(handoff));
        added = true;
    }
    if (added) {
        if (IsIconic(hwnd_)) {
            ShowWindow(hwnd_, SW_RESTORE);
        }
        SetForegroundWindow(hwnd_);
    }
}

void App::selectTab(int index) {
    if (index < 0 || index >= static_cast<int>(tabs_.size())) {
        return;
    }
    if (active_ == index) {
        if (TermTab* tab = activeTab()) {
            tab->view->focus();
        }
        return;
    }
    active_ = index;
    if (TermTab* tab = activeTab()) {
        tab->activity = false;
    }
    layout();
    updateTabBar();
    updateTitle();
    if (TermTab* tab = activeTab()) {
        tab->view->focus();
    }
}

void App::cycleTab(int direction) {
    if (tabs_.empty()) {
        return;
    }
    const int count = static_cast<int>(tabs_.size());
    selectTab((active_ + direction + count) % count);
}

void App::closeTab(int index) {
    if (index < 0 || index >= static_cast<int>(tabs_.size())) {
        return;
    }
    if (tabs_.size() == 1) {
        PostMessageW(hwnd_, WM_CLOSE, 0, 0);
        return;
    }
    TermTab& tab = *tabs_[static_cast<size_t>(index)];
    if (tab.view && tab.view->hwnd()) {
        DestroyWindow(tab.view->hwnd());
    }
    tabs_.erase(tabs_.begin() + index);
    if (active_ >= static_cast<int>(tabs_.size())) {
        active_ = static_cast<int>(tabs_.size()) - 1;
    } else if (active_ > index) {
        --active_;
    }
    if (active_ < 0 && !tabs_.empty()) {
        active_ = 0;
    }
    layout();
    updateTabBar();
    updateTitle();
    if (TermTab* current = activeTab()) {
        current->view->focus();
    }
}

void App::closeOtherTabs(int keep) {
    if (keep < 0 || keep >= static_cast<int>(tabs_.size())) {
        return;
    }
    // Destroy every other view before erasing so no window outlives its owner.
    for (size_t i = 0; i < tabs_.size(); ++i) {
        if (static_cast<int>(i) != keep && tabs_[i]->view && tabs_[i]->view->hwnd()) {
            DestroyWindow(tabs_[i]->view->hwnd());
        }
    }
    std::unique_ptr<TermTab> kept = std::move(tabs_[static_cast<size_t>(keep)]);
    tabs_.clear();
    tabs_.push_back(std::move(kept));
    active_ = 0;
    layout();
    updateTabBar();
    updateTitle();
    if (TermTab* tab = activeTab()) {
        tab->view->focus();
    }
}

void App::closeAllTabs() {
    for (auto& tab : tabs_) {
        if (tab->view && tab->view->hwnd()) {
            DestroyWindow(tab->view->hwnd());
        }
    }
    tabs_.clear();
    active_ = -1;
}

void App::newWindow() {
    wchar_t exe[MAX_PATH * 2]{};
    const DWORD length = GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
    if (length == 0 || length >= std::size(exe)) {
        return;
    }
    std::wstring command = L"\"" + std::wstring(exe, length) + L"\" --new-window";
    std::wstring cwd;
    if (TermTab* tab = activeTab()) {
        cwd = tab->view->workingDirectory();
        if (!cwd.empty()) {
            command += L" --cwd \"" + cwd + L"\"";
        }
    }
    std::vector<wchar_t> buffer(command.begin(), command.end());
    buffer.push_back(0);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (CreateProcessW(nullptr, buffer.data(), nullptr, nullptr, FALSE, 0, nullptr,
                       cwd.empty() ? nullptr : cwd.c_str(), &startup, &process)) {
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
}

MenuState App::currentMenuState() {
    MenuState state;
    TermTab* tab = activeTab();
    state.hasTab = tab != nullptr;
    if (tab && tab->view) {
        state.running = tab->view->sessionRunning();
        state.exited = tab->view->exited();
        state.hasSelection = tab->view->hasSelection();
    }
    state.cursorBlink = settings_.cursorBlink;
    state.fullscreen = fullscreen_;
    state.fontSize = settings_.fontSize;
    state.scrollback = settings_.scrollback;
    state.shell = shellDisplayName();
    return state;
}

void App::showBurgerMenu(int section) {
    const MenuState state = currentMenuState();
    const bool has = state.hasTab;
    std::vector<MenuItem> items;
    const auto add = [&](UINT id, const wchar_t* label, const wchar_t* shortcut = L"",
                         bool enabled = true, bool checked = false) {
        items.push_back(MakeMenuItem(id, label, shortcut, enabled, checked));
    };
    const auto separator = [&]() { items.push_back(MakeSeparator()); };

    switch (section) {
    case -1:
        add(kCmdMenuFile, L"File");
        add(kCmdMenuEdit, L"Edit");
        add(kCmdMenuView, L"View");
        add(kCmdMenuHelp, L"Help");
        break;
    case 0:
        add(kCmdNewTab, L"New Tab", L"Ctrl+Shift+T");
        add(kCmdNewWindow, L"New Window", L"Ctrl+Shift+N");
        add(kCmdDuplicateTab, L"Duplicate Tab", L"", has);
        add(kCmdRestartShell, L"Restart Shell", L"Ctrl+Shift+R", has);
        separator();
        add(kCmdCloseTab, L"Close Tab", L"Ctrl+Shift+W", has);
        add(kCmdCloseOthers, L"Close Other Tabs", L"", tabs_.size() > 1);
        add(kCmdCloseAll, L"Close All Tabs", L"", !tabs_.empty());
        separator();
        add(kCmdSetDefaultTerminal, L"Make 67t the Default Terminal", L"", true,
            defterm::IsDefault());
        add(kCmdRestoreDefaultTerminal, L"Restore Previous Default Terminal", L"",
            defterm::CanRestore());
        add(kCmdToggleStartup, L"Start with Windows", L"", true, startup::Enabled());
        add(kCmdScheduledCommands, L"Scheduled Commands...", L"", true);
        separator();
        add(kCmdExit, L"Exit", L"Alt+F4");
        break;
    case 1:
        add(kCmdCopy, L"Copy", L"Ctrl+Shift+C", state.hasSelection);
        add(kCmdPaste, L"Paste", L"Ctrl+Shift+V", state.running);
        add(kCmdSelectAll, L"Select All", L"Ctrl+Shift+A", has);
        add(kCmdClearSelection, L"Clear Selection", L"", state.hasSelection);
        add(kCmdFind, L"Find...", L"Ctrl+Shift+F", has);
        separator();
        add(kCmdScrollTop, L"Scroll to Top", L"Ctrl+Shift+Home", has);
        add(kCmdScrollBottom, L"Scroll to Bottom", L"Ctrl+Shift+End", has);
        add(kCmdClearScrollback, L"Clear Scrollback", L"Ctrl+Shift+K", has);
        break;
    case 2:
        add(kCmdZoomIn, L"Zoom In", L"Ctrl++", has);
        add(kCmdZoomOut, L"Zoom Out", L"Ctrl+-", has);
        add(kCmdZoomReset, L"Reset Zoom", L"Ctrl+0", has);
        add(kCmdFont, L"Font...", L"", true);
        add(kCmdUiFont, L"Interface Font...", L"Ctrl+Shift+U", true);
        separator();
        add(kCmdToggleFullscreen, L"Full Screen", L"F11", true, state.fullscreen);
        add(kCmdToggleQuake, L"Quake Mode", L"Win+`", true, quake_);
        add(kCmdToggleMinimizeToTray, L"Minimize to Tray", L"", true,
            settings_.minimizeToTray);
        add(kCmdToggleCursorBlink, L"Blinking Cursor", L"", true, state.cursorBlink);
        separator();
        add(kCmdScrollback1k, L"Scrollback: 1,000 lines", L"", true,
            state.scrollback == 1000);
        add(kCmdScrollback10k, L"Scrollback: 10,000 lines", L"", true,
            state.scrollback == 10000);
        add(kCmdScrollback50k, L"Scrollback: 50,000 lines", L"", true,
            state.scrollback == 50000);
        break;
    case 3:
        add(kCmdOpenSettings, L"Open Settings Folder");
        add(kCmdAbout, L"About 67t");
        break;
    default:
        return;
    }

    POINT anchor{theme::Scale(2, dpi_), tabBar_.preferredHeight(hwnd_)};
    ClientToScreen(hwnd_, &anchor);
    menuBar_.showContextMenu(anchor, std::move(items));
}

void App::onCommand(UINT id) {
    TermTab* tab = activeTab();
    if (id >= kCmdTabBase && id < kCmdTabBase + 9) {
        selectTab(static_cast<int>(id - kCmdTabBase));
        return;
    }
    switch (id) {
    case kCmdNewTab:
        addTab(defaultWorkingDirectory());
        break;
    case kCmdNewWindow:
        newWindow();
        break;
    case kCmdDuplicateTab:
        if (tab) {
            addTab(tab->view->workingDirectory());
        }
        break;
    case kCmdCloseTab:
        closeTab(active_);
        break;
    case kCmdCloseOthers:
        closeOtherTabs(active_);
        break;
    case kCmdCloseAll:
        PostMessageW(hwnd_, WM_CLOSE, 0, 0);
        break;
    case kCmdRestartShell:
        if (tab) {
            tab->activity = false;
            tab->exited = false;
            tab->view->restart();
            updateTabBar();
        }
        break;
    case kCmdExit:
        PostMessageW(hwnd_, WM_CLOSE, 0, 0);
        break;
    case kCmdCopy:
        if (tab) {
            tab->view->copySelection();
        }
        break;
    case kCmdPaste:
        if (tab) {
            tab->view->pasteClipboard();
        }
        break;
    case kCmdSelectAll:
        if (tab) {
            tab->view->selectAll();
        }
        break;
    case kCmdClearSelection:
        if (tab) {
            tab->view->clearSelection();
        }
        break;
    case kCmdFind:
        if (tab) {
            tab->view->openSearch();
        }
        break;
    case kCmdClearScrollback:
        if (tab) {
            tab->view->clearScrollback();
        }
        break;
    case kCmdScrollTop:
        if (tab) {
            tab->view->scrollLines(1 << 24);
        }
        break;
    case kCmdScrollBottom:
        if (tab) {
            tab->view->scrollToBottom();
        }
        break;
    case kCmdPageUp:
        if (tab) {
            tab->view->scrollLines(std::max(1, tab->view->rows() / 2));
        }
        break;
    case kCmdPageDown:
        if (tab) {
            tab->view->scrollLines(-std::max(1, tab->view->rows() / 2));
        }
        break;
    case kCmdZoomIn:
        applyFontSize(settings_.fontSize + 1);
        break;
    case kCmdZoomOut:
        applyFontSize(settings_.fontSize - 1);
        break;
    case kCmdZoomReset:
        applyFontSize(kDefaultFontSize);
        break;
    case kCmdToggleFullscreen:
        if (quake_) {
            toggleQuake();
            break;
        }
        toggleFullscreen();
        break;
    case kCmdToggleQuake:
        if (!quakeHotkey_) {
            registerQuakeHotkeys();
            if (!quakeHotkey_) {
                MessageBoxW(hwnd_, L"Win+` is already registered by another application. "
                    L"Disable Windows Terminal's Quake shortcut or close the application "
                    L"using it, then try again.", L"67t - Quake Mode", MB_OK | MB_ICONWARNING);
                break;
            }
        }
        toggleQuake();
        break;
    case kCmdToggleCursorBlink:
        applyCursorBlink(!settings_.cursorBlink);
        break;
    case kCmdToggleMinimizeToTray:
        settings_.minimizeToTray = !settings_.minimizeToTray;
        SaveSettings(settings_);
        break;
    case kCmdScrollback1k:
        applyScrollback(1000);
        break;
    case kCmdScrollback10k:
        applyScrollback(10000);
        break;
    case kCmdScrollback50k:
        applyScrollback(50000);
        break;
    case kCmdNextTab:
        cycleTab(1);
        break;
    case kCmdPrevTab:
        cycleTab(-1);
        break;
    case kCmdAbout:
        showAbout();
        break;
    case kCmdOpenSettings:
        openSettingsFolder();
        break;
    case kCmdMenuFile:
        showBurgerMenu(0);
        break;
    case kCmdMenuEdit:
        showBurgerMenu(1);
        break;
    case kCmdMenuView:
        showBurgerMenu(2);
        break;
    case kCmdMenuHelp:
        showBurgerMenu(3);
        break;
    case kCmdFont:
        showFontDialog();
        break;
    case kCmdUiFont:
        showUiFontDialog();
        break;
    case kCmdScheduledCommands:
        schedules_.show();
        break;
    case kCmdToggleStartup: {
        std::wstring error;
        if (!startup::SetEnabled(!startup::Enabled(), error)) ShowError(hwnd_, error);
        break;
    }
    case kCmdSetDefaultTerminal: {
        if (defterm::IsDefault()) {
            MessageBoxW(hwnd_, L"67t is already the default terminal.",
                        L"Default Terminal", MB_OK | MB_ICONINFORMATION);
            break;
        }
        std::wstring error;
        if (defterm::SetAsDefault(error)) {
            MessageBoxW(hwnd_,
                        L"67t is now the default terminal.\n\n"
                        L"New console windows will open in 67t. Existing console windows are "
                        L"unchanged.\n\n"
                        L"If a console app still opens the old console, close it completely "
                        L"and launch it again.",
                        L"Default Terminal", MB_OK | MB_ICONINFORMATION);
        } else {
            MessageBoxW(hwnd_, error.c_str(), L"Default Terminal", MB_OK | MB_ICONERROR);
        }
        break;
    }
    case kCmdRestoreDefaultTerminal: {
        std::wstring error;
        if (defterm::RestorePrevious(error)) {
            MessageBoxW(hwnd_,
                        L"The previous default terminal setting was restored.\n\n"
                        L"New console windows will use it.",
                        L"Default Terminal", MB_OK | MB_ICONINFORMATION);
        } else {
            MessageBoxW(hwnd_, error.c_str(), L"Default Terminal", MB_OK | MB_ICONERROR);
        }
        break;
    }
    default:
        break;
    }
}

void App::applySettingsToAllViews() {
    for (auto& tab : tabs_) {
        tab->view->setAppearance(settings_.fontFamily, settings_.fontSize, settings_.cursorBlink,
                                 settings_.scrollback);
    }
}

void App::applyFontSize(int size) {
    const int clamped = std::clamp(size, 6, 72);
    if (clamped == settings_.fontSize) {
        return;
    }
    settings_.fontSize = clamped;
    applySettingsToAllViews();
    SaveSettings(settings_);
    layout();
}

void App::applyScrollback(int lines) {
    settings_.scrollback = std::clamp(lines, 0, 100000);
    for (auto& tab : tabs_) {
        tab->view->setScrollbackLimit(settings_.scrollback);
    }
    SaveSettings(settings_);
}

void App::applyCursorBlink(bool enabled) {
    settings_.cursorBlink = enabled;
    applySettingsToAllViews();
    SaveSettings(settings_);
}

void App::registerQuakeHotkeys() {
    for (UINT key : quakeKeys_) UnregisterHotKey(hwnd_, kQuakeHotkey + static_cast<int>(key));
    quakeKeys_.clear();
    std::vector<UINT> keys{VK_OEM_3};
    const int count = GetKeyboardLayoutList(0, nullptr);
    std::vector<HKL> layouts(static_cast<size_t>(std::max(0, count)));
    const int loaded = count > 0 ? GetKeyboardLayoutList(count, layouts.data()) : 0;
    for (int i = 0; i < loaded; ++i) {
        const UINT key = MapVirtualKeyExW(0x29, MAPVK_VSC_TO_VK_EX, layouts[static_cast<size_t>(i)]);
        if (key && std::find(keys.begin(), keys.end(), key) == keys.end()) keys.push_back(key);
    }
    for (UINT key : keys) {
        if (RegisterHotKey(hwnd_, kQuakeHotkey + static_cast<int>(key),
                            MOD_WIN | MOD_NOREPEAT, key)) quakeKeys_.push_back(key);
    }
    quakeHotkey_ = !quakeKeys_.empty();
}

void App::placeQuake() {
    POINT cursor{};
    GetCursorPos(&cursor);
    MONITORINFO info{sizeof(info)};
    if (GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST), &info)) {
        const RECT& work = info.rcWork;
        quakeRect_ = windowrect::Quake(work, settings_.quakeWidth, settings_.quakeHeight, DpiOfWindow(hwnd_));
        SetWindowPos(hwnd_, HWND_TOP, quakeRect_.left, quakeRect_.top,
                     quakeRect_.right - quakeRect_.left, quakeRect_.bottom - quakeRect_.top,
                     SWP_FRAMECHANGED | SWP_NOACTIVATE);
    }
}

void App::toggleQuake() {
    if (quake_) {
        finishQuakeAnimation();
        saveQuakeSize();
        quake_ = false;
        tabBar_.setVertical(false);
        ShowWindow(hwnd_, SW_HIDE);
        const DWMNCRENDERINGPOLICY policy = DWMNCRP_USEWINDOWSTYLE;
        DwmSetWindowAttribute(hwnd_, DWMWA_NCRENDERING_POLICY, &policy, sizeof(policy));
        SetWindowLongPtrW(hwnd_, GWL_STYLE, quakeStyle_);
        SetWindowPlacement(hwnd_, &quakePlacement_);
        SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
        ShowWindow(tabBar_.hwnd(), SW_SHOW);
        ShowWindow(hwnd_, quakePlacement_.showCmd == SW_SHOWMAXIMIZED ? SW_MAXIMIZE : SW_SHOW);
        removeTrayIcon();
        layout();
        SetForegroundWindow(hwnd_);
        return;
    }
    if (fullscreen_) toggleFullscreen();
    quakePlacement_.length = sizeof(quakePlacement_);
    GetWindowPlacement(hwnd_, &quakePlacement_);
    quakeStyle_ = GetWindowLongPtrW(hwnd_, GWL_STYLE);
    saveWindowPlacement();
    ShowWindow(hwnd_, SW_HIDE);
    ShowWindow(hwnd_, SW_RESTORE);
    ShowWindow(hwnd_, SW_HIDE);
    quake_ = true;
    // Keep native edge sizing, but draw the entire dropdown ourselves. Otherwise
    // activation and title changes can paint a classic frame over the client.
    const DWMNCRENDERINGPOLICY policy = DWMNCRP_DISABLED;
    DwmSetWindowAttribute(hwnd_, DWMWA_NCRENDERING_POLICY, &policy, sizeof(policy));
    SetWindowLongPtrW(hwnd_, GWL_STYLE,
                      (quakeStyle_ & ~WS_OVERLAPPEDWINDOW & ~WS_VISIBLE) | WS_POPUP | WS_THICKFRAME);
    tabBar_.setVertical(true);
    ShowWindow(tabBar_.hwnd(), SW_SHOW);
    summonQuake();
}

void App::summonQuake() {
    const bool visible = IsWindowVisible(hwnd_) && !IsIconic(hwnd_);
    if (IsIconic(hwnd_)) ShowWindow(hwnd_, SW_RESTORE);
    if (!quakeAnimating_) placeQuake();
    layout();
    if (!visible || quakeAnimating_) animateQuake(true);
    removeTrayIcon();
    SetForegroundWindow(hwnd_);
    if (TermTab* tab = activeTab()) tab->view->focus();
}

void App::hideQuake() {
    animateQuake(false);
}

void App::animateQuake(bool show) {
    if (!quakeAnimating_) quakeVisible_ = IsWindowVisible(hwnd_) ? 1.0 : 0.0;
    quakeShowing_ = show;
    quakeAnimationFrom_ = quakeVisible_;
    quakeAnimationStart_ = GetTickCount64();
    quakeAnimating_ = true;
    BOOL animations = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animations, 0);
    if (!animations || !SetTimer(hwnd_, kQuakeAnimationTimer, 10, nullptr)) {
        finishQuakeAnimation();
        return;
    }
    stepQuakeAnimation();
    if (show) ShowWindow(hwnd_, SW_SHOW);
}

void App::stepQuakeAnimation() {
    if (!quakeAnimating_) return;
    const double progress = std::min(1.0, static_cast<double>(GetTickCount64() - quakeAnimationStart_) /
                                         theme::kQuakeAnimationMs);
    const double eased = 1.0 - (1.0 - progress) * (1.0 - progress);
    quakeVisible_ = quakeAnimationFrom_ + ((quakeShowing_ ? 1.0 : 0.0) - quakeAnimationFrom_) * eased;
    const int height = quakeRect_.bottom - quakeRect_.top;
    const int hidden = static_cast<int>(height * (1.0 - quakeVisible_));
    // Clip to this monitor's top so the slide never spills onto a monitor above it.
    HRGN region = CreateRectRgn(0, hidden, quakeRect_.right - quakeRect_.left, height);
    if (region && !SetWindowRgn(hwnd_, region, FALSE)) DeleteObject(region);
    SetWindowPos(hwnd_, nullptr, quakeRect_.left, quakeRect_.top - hidden, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    if (progress >= 1.0) finishQuakeAnimation();
}

void App::finishQuakeAnimation() {
    if (!quakeAnimating_) return;
    KillTimer(hwnd_, kQuakeAnimationTimer);
    quakeAnimating_ = false;
    quakeVisible_ = quakeShowing_ ? 1.0 : 0.0;
    if (!quakeShowing_) ShowWindow(hwnd_, SW_HIDE);
    SetWindowRgn(hwnd_, nullptr, TRUE);
    SetWindowPos(hwnd_, nullptr, quakeRect_.left, quakeRect_.top, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    if (quakeShowing_) ShowWindow(hwnd_, SW_SHOW);
    else addTrayIcon();
}

void App::saveQuakeSize() {
    if (!quake_ || quakeAnimating_ || IsIconic(hwnd_)) return;
    RECT rect{};
    GetWindowRect(hwnd_, &rect);
    settings_.quakeWidth = MulDiv(rect.right - rect.left, 96, static_cast<int>(dpi_));
    settings_.quakeHeight = MulDiv(rect.bottom - rect.top, 96, static_cast<int>(dpi_));
    SaveSettings(settings_);
}

void App::toggleFullscreen() {
    if (!fullscreen_) {
        savedStyle_ = GetWindowLongPtrW(hwnd_, GWL_STYLE);
        savedMaximized_ = IsZoomed(hwnd_) != FALSE;
        RECT rect{};
        GetWindowRect(hwnd_, &rect);
        savedRect_ = rect;
        const HMONITOR monitor = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        if (monitor && GetMonitorInfoW(monitor, &info)) {
            SetWindowLongPtrW(hwnd_, GWL_STYLE,
                              (savedStyle_ & ~WS_OVERLAPPEDWINDOW) | WS_POPUP | WS_VISIBLE);
            SetWindowPos(hwnd_, HWND_TOP, info.rcMonitor.left, info.rcMonitor.top,
                         info.rcMonitor.right - info.rcMonitor.left,
                         info.rcMonitor.bottom - info.rcMonitor.top,
                         SWP_FRAMECHANGED | SWP_NOOWNERZORDER);
            fullscreen_ = true;
        }
    } else {
        SetWindowLongPtrW(hwnd_, GWL_STYLE, savedStyle_);
        SetWindowPos(hwnd_, nullptr, savedRect_.left, savedRect_.top, savedRect_.right - savedRect_.left,
                     savedRect_.bottom - savedRect_.top,
                     SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE);
        if (savedMaximized_) {
            ShowWindow(hwnd_, SW_MAXIMIZE);
        }
        fullscreen_ = false;
    }
    layout();
}

bool App::addTrayIcon() {
    NOTIFYICONDATAW icon{};
    icon.cbSize = sizeof(icon);
    icon.hWnd = hwnd_;
    icon.uID = 1;
    icon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    icon.uCallbackMessage = kTrayMessage;
    icon.hIcon = LoadIconW(instance_, MAKEINTRESOURCEW(1));
    lstrcpynW(icon.szTip, kAppName, static_cast<int>(std::size(icon.szTip)));
    trayIcon_ = Shell_NotifyIconW(NIM_ADD, &icon) != FALSE;
    return trayIcon_;
}

void App::removeTrayIcon() {
    if (!trayIcon_) {
        return;
    }
    NOTIFYICONDATAW icon{};
    icon.cbSize = sizeof(icon);
    icon.hWnd = hwnd_;
    icon.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &icon);
    trayIcon_ = false;
}

void App::restoreFromTray() {
    if (quake_) {
        summonQuake();
        return;
    }
    ShowWindow(hwnd_, SW_RESTORE);
    SetForegroundWindow(hwnd_);
}

void App::saveWindowPlacement() {
    if (quake_) return;
    WINDOWPLACEMENT placement{};
    placement.length = sizeof(placement);
    if (GetWindowPlacement(hwnd_, &placement)) {
        settings_.window = placement.rcNormalPosition;
        settings_.hasWindow = true;
        settings_.maximized = placement.showCmd == SW_SHOWMAXIMIZED ||
            (placement.showCmd == SW_SHOWMINIMIZED && (placement.flags & WPF_RESTORETOMAXIMIZED));
    }
    SaveSettings(settings_);
}

void App::showFontDialog() {
    LOGFONTW logFont{};
    logFont.lfHeight = -MulDiv(std::max(6, settings_.fontSize), static_cast<int>(dpi_), 72);
    logFont.lfWeight = FW_NORMAL;
    logFont.lfCharSet = DEFAULT_CHARSET;
    lstrcpynW(logFont.lfFaceName, settings_.fontFamily.c_str(), LF_FACESIZE);

    CHOOSEFONTW choose{};
    choose.lStructSize = sizeof(choose);
    choose.hwndOwner = hwnd_;
    choose.lpLogFont = &logFont;
    choose.iPointSize = settings_.fontSize * 10;
    choose.Flags = CF_SCREENFONTS | CF_INITTOLOGFONTSTRUCT | CF_FORCEFONTEXIST |
                   CF_FIXEDPITCHONLY | CF_NOVERTFONTS;
    if (!ChooseFontW(&choose)) {
        return;
    }

    int size = choose.iPointSize / 10;
    if (size <= 0) {
        size = MulDiv(-logFont.lfHeight, 72, static_cast<int>(dpi_));
    }
    settings_.fontSize = std::clamp(size, 6, 72);
    if (logFont.lfFaceName[0] != L'\0') {
        settings_.fontFamily = logFont.lfFaceName;
    }
    applySettingsToAllViews();
    layout();
    SaveSettings(settings_);
}

void App::showUiFontDialog() {
    LOGFONTW logFont{};
    logFont.lfHeight = -MulDiv(std::max(6, settings_.uiFontSize), static_cast<int>(dpi_), 72);
    logFont.lfWeight = FW_NORMAL;
    logFont.lfCharSet = DEFAULT_CHARSET;
    logFont.lfQuality = CLEARTYPE_QUALITY;
    logFont.lfPitchAndFamily = DEFAULT_PITCH | FF_DONTCARE;
    lstrcpynW(logFont.lfFaceName, settings_.uiFontFamily.c_str(), LF_FACESIZE);

    CHOOSEFONTW choose{};
    choose.lStructSize = sizeof(choose);
    choose.hwndOwner = hwnd_;
    choose.lpLogFont = &logFont;
    choose.iPointSize = settings_.uiFontSize * 10;
    choose.Flags = CF_SCREENFONTS | CF_INITTOLOGFONTSTRUCT | CF_NOVERTFONTS;
    if (!ChooseFontW(&choose)) {
        return;
    }

    int size = choose.iPointSize / 10;
    if (size <= 0) {
        size = MulDiv(-logFont.lfHeight, 72, static_cast<int>(dpi_));
    }
    settings_.uiFontSize = std::clamp(size, 6, 36);
    if (logFont.lfFaceName[0] != L'\0') {
        settings_.uiFontFamily = logFont.lfFaceName;
    }
    applyUiFont();
    SaveSettings(settings_);
}

void App::applyUiFont() {
    tabBar_.setFont(settings_.uiFontFamily, settings_.uiFontSize);
    menuBar_.setFont(settings_.uiFontFamily, settings_.uiFontSize);
    layout();
}

void App::showAbout() {
    const std::wstring message =
        L"67t 0.1\n"
        L"A native Windows terminal\n\n"
        L"Win32 + ConPTY + GDI, one small executable.\n"
        L"Shell: " +
        shellCommand_ +
        L"\n\n"
        L"Ctrl+Shift+T  new tab\n"
        L"Ctrl+Shift+W  close tab\n"
        L"Ctrl+Shift+C/V  copy / paste\n"
        L"Ctrl+Shift+R  restart shell\n"
        L"Win+`  show / hide Quake Mode\n"
        L"F11  full screen / leave Quake Mode";
    MessageBoxW(hwnd_, message.c_str(), L"About 67t", MB_OK | MB_ICONINFORMATION);
}

void App::openSettingsFolder() {
    EnsureDirectory(DataDirectory());
    ShellExecuteW(hwnd_, L"open", DataDirectory().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void App::showViewContextMenu(HWND view, POINT screenPoint) {
    TermTab* target = nullptr;
    for (auto& tab : tabs_) {
        if (tab->view->hwnd() == view) {
            target = tab.get();
            break;
        }
    }
    if (!target) {
        return;
    }
    std::vector<MenuItem> items;
    items.push_back(MakeMenuItem(kCmdCopy, L"Copy", L"Ctrl+Shift+C",
                                 target->view->hasSelection()));
    items.push_back(MakeMenuItem(kCmdPaste, L"Paste", L"Ctrl+Shift+V",
                                 target->view->sessionRunning()));
    items.push_back(MakeMenuItem(kCmdSelectAll, L"Select All", L"Ctrl+Shift+A", true));
    items.push_back(MakeMenuItem(kCmdClearSelection, L"Clear Selection", L"",
                                 target->view->hasSelection()));
    items.push_back(MakeMenuItem(kCmdFind, L"Find...", L"Ctrl+Shift+F", true));
    items.push_back(MakeSeparator());
    items.push_back(MakeMenuItem(kCmdClearScrollback, L"Clear Scrollback", L"Ctrl+Shift+K",
                                 true));
    items.push_back(MakeMenuItem(kCmdToggleQuake, L"Quake Mode", L"Win+`", true, quake_));
    items.push_back(MakeSeparator());
    items.push_back(MakeMenuItem(kCmdNewTab, L"New Tab", L"Ctrl+Shift+T", true));
    items.push_back(MakeMenuItem(kCmdCloseTab, L"Close Tab", L"Ctrl+Shift+W", true));
    menuBar_.showContextMenu(screenPoint, std::move(items));
}

void App::showTabContextMenu(int index, POINT screenPoint) {
    if (index < 0 || index >= static_cast<int>(tabs_.size())) {
        return;
    }
    std::vector<MenuItem> items;
    items.push_back(MakeMenuItem(kCmdNewTab, L"New Tab", L"Ctrl+Shift+T", true));
    items.push_back(MakeMenuItem(kCmdDuplicateTab, L"Duplicate Tab", L"", true));
    items.push_back(MakeMenuItem(kCmdRestartShell, L"Restart Shell", L"Ctrl+Shift+R", true));
    items.push_back(MakeSeparator());
    items.push_back(MakeMenuItem(kCmdCloseTab, L"Close", L"Ctrl+Shift+W", true));
    items.push_back(MakeMenuItem(kCmdCloseOthers, L"Close Others", L"", tabs_.size() > 1));
    items.push_back(MakeMenuItem(kCmdCloseAll, L"Close All", L"", true));
    menuBar_.showContextMenu(screenPoint, std::move(items));
}

void App::handleDropFiles(WPARAM wParam) {
    HDROP drop = reinterpret_cast<HDROP>(wParam);
    const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
    for (UINT i = 0; i < count; ++i) {
        const UINT length = DragQueryFileW(drop, i, nullptr, 0);
        if (length == 0) {
            continue;
        }
        std::wstring path(length + 1, L'\0');
        DragQueryFileW(drop, i, path.data(), length + 1);
        path.resize(length);
        if (IsDirectory(path)) {
            addTab(path);
        } else {
            std::wstring quoted = L"\"" + path + L"\"";
            if (TermTab* tab = activeTab(); tab && tab->view->sessionRunning()) {
                tab->view->pasteText(quoted);
            } else {
                addTab(DirectoryOf(path));
            }
        }
    }
    DragFinish(drop);
}

void App::layout() {
    if (!hwnd_ || IsIconic(hwnd_)) {
        return;
    }
    RECT client{};
    GetClientRect(hwnd_, &client);
    const int width = client.right - client.left;
    const int height = client.bottom - client.top;
    if (width <= 0 || height <= 0) {
        return;
    }
    dpi_ = DpiOfWindow(hwnd_);
    const int tabHeight = quake_ ? 0 : tabBar_.preferredHeight(hwnd_);
    const int border = quake_ ? theme::Scale(theme::kQuakeResizeBorder, dpi_) : 0;
    const int contentTop = tabHeight + border;
    const int contentHeight = std::max(0, height - contentTop - border);
    const int sidebar = quake_ ? std::clamp(theme::Scale(settings_.quakeSidebarWidth, dpi_),
        theme::Scale(theme::kQuakeSidebarMin, dpi_),
        std::max(theme::Scale(theme::kQuakeSidebarMin, dpi_),
                 width - theme::Scale(theme::kQuakeTerminalMin, dpi_) - border * 2)) : 0;
    const int divider = quake_ ? theme::Scale(theme::kQuakeSplitter, dpi_) : 0;
    const int contentLeft = border + sidebar + divider;
    quakeDivider_ = {border + sidebar, border, contentLeft, height - border};

    if (quake_) tabBar_.layout(border, border, sidebar, contentHeight);
    else tabBar_.layout(0, 0, width, tabHeight);
    menuBar_.layout(0, 0, 0, 0);

    for (size_t i = 0; i < tabs_.size(); ++i) {
        TermTab& tab = *tabs_[i];
        if (!tab.view->hwnd()) {
            continue;
        }
        tab.view->layout(contentLeft, contentTop, std::max(0, width - contentLeft - border), contentHeight);
        tab.view->show(static_cast<int>(i) == active_);
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void App::updateTabBar() {
    if (!tabBar_.hwnd()) {
        return;
    }
    std::vector<TabVisual> visuals;
    visuals.reserve(tabs_.size());
    for (const auto& tab : tabs_) {
        std::wstring title = tab->view ? tab->view->title() : L"";
        if (title.empty()) {
            title = L"Terminal";
        }
        title = FriendlyTabTitle(title);
        if (tab->exited) {
            title += L" (exited)";
        }
        visuals.push_back(TabVisual{title, tab->activity});
    }
    tabBar_.setTabs(std::move(visuals), active_);
}

void App::updateTitle() {
    if (!hwnd_) {
        return;
    }
    TermTab* tab = activeTab();
    std::wstring title = (tab && tab->view) ? tab->view->title() : L"";
    if (title.empty()) {
        title = kAppName;
    } else {
        if (tab && tab->exited) {
            title += L" [exited]";
        }
        title += L" - ";
        title += kAppName;
    }
    SetWindowTextW(hwnd_, title.c_str());
}

LRESULT CALLBACK App::WndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    App* self = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<App*>(create->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        if (self) {
            self->hwnd_ = hwnd;
        }
    }
    if (self) {
        return self->handleMessage(message, wParam, lParam);
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT App::handleMessage(UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == kTaskbarCreated && trayIcon_) {
        trayIcon_ = false;
        if (!addTrayIcon()) {
            restoreFromTray();
        }
        return 0;
    }
    if (message >= kViewTitleChanged && message <= kViewContextMenu) {
        switch (message) {
        case kViewTitleChanged:
            if (const int index = indexOfView(reinterpret_cast<HWND>(wParam)); index >= 0) {
                tabs_[static_cast<size_t>(index)]->lastTitle =
                    tabs_[static_cast<size_t>(index)]->view->title();
                updateTabBar();
                if (index == active_) {
                    updateTitle();
                }
            }
            return 0;
        case kViewStateChanged:
            return 0;
        case kViewExited:
            if (const int index = indexOfView(reinterpret_cast<HWND>(wParam)); index >= 0) {
                if (lParam != 0 && tabs_[static_cast<size_t>(index)]->view->exited()) {
                    closeTab(index);
                    return 0;
                }
                TermTab& tab = *tabs_[static_cast<size_t>(index)];
                tab.exited = true;
                tab.activity = true;
                updateTabBar();
                if (index == active_) {
                    updateTitle();
                }
                FLASHWINFO flash{sizeof(flash), hwnd_, FLASHW_TRAY | FLASHW_TIMERNOFG, 3, 0};
                FlashWindowEx(&flash);
            }
            return 0;
        case kViewBell:
            if (const int index = indexOfView(reinterpret_cast<HWND>(wParam)); index >= 0) {
                tabs_[static_cast<size_t>(index)]->activity = true;
                updateTabBar();
                FLASHWINFO flash{sizeof(flash), hwnd_, FLASHW_TRAY | FLASHW_TIMERNOFG, 2, 0};
                FlashWindowEx(&flash);
            }
            return 0;
        case kViewContextMenu:
            if (const int index = indexOfView(reinterpret_cast<HWND>(wParam)); index >= 0) {
                if (index != active_) {
                    selectTab(index);
                }
                POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                showViewContextMenu(reinterpret_cast<HWND>(wParam), point);
            }
            return 0;
        default:
            break;
        }
    }

    switch (message) {
    case WM_HOTKEY:
        if (wParam == kQuakeHotkey ||
            std::any_of(quakeKeys_.begin(), quakeKeys_.end(), [wParam](UINT key) {
                return wParam == kQuakeHotkey + key;
            })) {
            if (!quake_) toggleQuake();
            else if (quakeAnimating_) {
                if (quakeShowing_) hideQuake();
                else summonQuake();
            }
            else if (IsWindowVisible(hwnd_) && !IsIconic(hwnd_) && GetForegroundWindow() == hwnd_)
                hideQuake();
            else summonQuake();
            return 0;
        }
        break;
    case WM_TIMER:
        if (wParam == kScheduleTimer) {
            schedules_.tick();
            const SYSTEMTIME now = schedule::LocalNow();
            SetTimer(hwnd_, kScheduleTimer, 60000 - now.wSecond * 1000 - now.wMilliseconds, nullptr);
            return 0;
        }
        if (wParam == kQuakeAnimationTimer) {
            stepQuakeAnimation();
            return 0;
        }
        break;
    case WM_TIMECHANGE:
        PostMessageW(hwnd_, WM_TIMER, kScheduleTimer, 0);
        return 0;
    case WM_POWERBROADCAST:
        if (wParam == PBT_APMRESUMEAUTOMATIC || wParam == PBT_APMRESUMESUSPEND)
            PostMessageW(hwnd_, WM_TIMER, kScheduleTimer, 0);
        return TRUE;
    case WM_SETCURSOR:
        if (quake_ && LOWORD(lParam) == HTCLIENT) {
            POINT point{};
            GetCursorPos(&point);
            ScreenToClient(hwnd_, &point);
            if (PtInRect(&quakeDivider_, point)) {
                SetCursor(LoadCursorW(nullptr, IDC_SIZEWE));
                return TRUE;
            }
        }
        break;
    case WM_LBUTTONDOWN:
        if (quake_) {
            POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            if (PtInRect(&quakeDivider_, point)) {
                quakeDividerDrag_ = true;
                SetCapture(hwnd_);
                return 0;
            }
        }
        break;
    case WM_MOUSEMOVE:
        if (quakeDividerDrag_) {
            settings_.quakeSidebarWidth = std::clamp(
                MulDiv(GET_X_LPARAM(lParam), 96, static_cast<int>(dpi_)) - theme::kQuakeResizeBorder,
                theme::kQuakeSidebarMin, theme::kQuakeSidebarMax);
            layout();
            return 0;
        }
        break;
    case WM_LBUTTONUP:
        if (quakeDividerDrag_) {
            quakeDividerDrag_ = false;
            ReleaseCapture();
            SaveSettings(settings_);
            return 0;
        }
        break;
    case WM_CAPTURECHANGED:
        if (quakeDividerDrag_) {
            quakeDividerDrag_ = false;
            SaveSettings(settings_);
        }
        break;
    case WM_ENTERSIZEMOVE:
        if (quake_) finishQuakeAnimation();
        break;
    case WM_SIZING:
        if (quake_) {
            auto* rect = reinterpret_cast<RECT*>(lParam);
            rect->top = quakeRect_.top;
            return TRUE;
        }
        break;
    case kTrayMessage:
        if (lParam == WM_LBUTTONUP || lParam == WM_LBUTTONDBLCLK) {
            restoreFromTray();
        } else if (lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU) {
            POINT point{};
            GetCursorPos(&point);
            HMENU menu = CreatePopupMenu();
            AppendMenuW(menu, MF_STRING, 1, L"Restore");
            AppendMenuW(menu, MF_STRING, 2, L"Exit");
            SetForegroundWindow(hwnd_);
            const UINT command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                                                point.x, point.y, 0, hwnd_, nullptr);
            DestroyMenu(menu);
            PostMessageW(hwnd_, WM_NULL, 0, 0);
            if (command == 1) {
                restoreFromTray();
            } else if (command == 2) {
                PostMessageW(hwnd_, WM_CLOSE, 0, 0);
            }
        }
        return 0;
    case WM_COMMAND:
        onCommand(LOWORD(wParam));
        return 0;
    case WM_NCCALCSIZE:
        if (quake_) return 0;
        if (wParam) {
            auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lParam);
            const UINT dpi = DpiOfWindow(hwnd_);
            const int frameX = GetSystemMetricsForDpi(SM_CXSIZEFRAME, dpi) +
                               GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
            const int frameY = GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) +
                               GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
            params->rgrc[0].left += frameX;
            params->rgrc[0].right -= frameX;
            params->rgrc[0].top += frameY;
            params->rgrc[0].bottom -= frameY;
            return 0;
        }
        break;
    case WM_NCPAINT:
        if (quake_) return 0;
        break;
    case WM_SETTEXT:
    case WM_SETICON:
        if (quake_) {
            // DefWindowProc can draw the legacy caption directly on title/icon
            // updates, bypassing WM_NCPAINT. Keep metadata without that paint.
            const LONG_PTR style = GetWindowLongPtrW(hwnd_, GWL_STYLE);
            SetWindowLongPtrW(hwnd_, GWL_STYLE, style & ~WS_VISIBLE);
            const LRESULT result = DefWindowProcW(hwnd_, message, wParam, lParam);
            SetWindowLongPtrW(hwnd_, GWL_STYLE, style);
            return result;
        }
        break;
    case WM_NCACTIVATE:
        if (quake_) return TRUE;
        break;
    case WM_NCHITTEST: {
        if (quake_) {
            RECT rect{};
            GetWindowRect(hwnd_, &rect);
            const int edge = theme::Scale(theme::kQuakeResizeBorder, dpi_);
            const int x = GET_X_LPARAM(lParam);
            const int y = GET_Y_LPARAM(lParam);
            const bool left = x < rect.left + edge;
            const bool right = x >= rect.right - edge;
            const bool bottom = y >= rect.bottom - edge;
            if (bottom && left) return HTBOTTOMLEFT;
            if (bottom && right) return HTBOTTOMRIGHT;
            if (bottom) return HTBOTTOM;
            if (left) return HTLEFT;
            if (right) return HTRIGHT;
            return HTCLIENT;
        }
        POINT client{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        ScreenToClient(hwnd_, &client);
        const int titleBottom = tabBar_.preferredHeight(hwnd_);
        if (client.x >= 0 && client.y >= 0 && client.y < titleBottom) {
            return HTCAPTION;
        }
        break;
    }
    case WM_SIZE:
        if (wParam == SIZE_MINIMIZED) {
            if (quake_) {
                ShowWindow(hwnd_, SW_HIDE);
                addTrayIcon();
                return 0;
            }
            if (settings_.minimizeToTray && !trayIcon_ && addTrayIcon()) {
                ShowWindow(hwnd_, SW_HIDE);
            }
        } else {
            removeTrayIcon();
            layout();
        }
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(hwnd_, &ps);
        RECT client{};
        GetClientRect(hwnd_, &client);
        FillRect(dc, &client, backgroundBrush_);
        EndPaint(hwnd_, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_SETFOCUS:
        if (TermTab* tab = activeTab()) {
            tab->view->focus();
        }
        return 0;
    case WM_ACTIVATE:
        if (LOWORD(wParam) != WA_INACTIVE) {
            if (TermTab* tab = activeTab()) {
                if (tab->activity) {
                    tab->activity = false;
                    updateTabBar();
                }
            }
        }
        return 0;
    case WM_EXITSIZEMOVE:
        if (quake_) {
            saveQuakeSize();
            placeQuake();
        } else if (!fullscreen_) {
            saveWindowPlacement();
        }
        return 0;
    case WM_DISPLAYCHANGE:
        if (quake_) {
            finishQuakeAnimation();
            placeQuake();
        }
        return 0;
    case WM_GETMINMAXINFO: {
        auto* info = reinterpret_cast<MINMAXINFO*>(lParam);
        info->ptMinTrackSize.x = theme::Scale(theme::kQuakeMinWidth, dpi_);
        info->ptMinTrackSize.y = theme::Scale(quake_ ? theme::kQuakeMinHeight : 340, dpi_);
        return 0;
    }
    case WM_DPICHANGED: {
        dpi_ = HIWORD(wParam);
        auto* suggested = reinterpret_cast<RECT*>(lParam);
        SetWindowPos(hwnd_, nullptr, suggested->left, suggested->top,
                     suggested->right - suggested->left, suggested->bottom - suggested->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        for (auto& tab : tabs_) {
            tab->view->applyDpi(dpi_);
        }
        if (quake_) placeQuake();
        layout();
        return 0;
    }
    case WM_DROPFILES:
        handleDropFiles(wParam);
        return 0;
    case tabbar_events::kSelect:
        selectTab(static_cast<int>(wParam));
        return 0;
    case tabbar_events::kClose:
        closeTab(static_cast<int>(wParam));
        return 0;
    case tabbar_events::kNew:
        addTab(defaultWorkingDirectory());
        return 0;
    case tabbar_events::kMenu:
        showBurgerMenu(-1);
        return 0;
    case tabbar_events::kReorder: {
        const int from = static_cast<int>(wParam);
        const int to = static_cast<int>(lParam);
        if (from >= 0 && to >= 0 && from < static_cast<int>(tabs_.size()) &&
            to < static_cast<int>(tabs_.size()) && from != to) {
            TermTab* current = activeTab();
            auto moved = std::move(tabs_[static_cast<size_t>(from)]);
            tabs_.erase(tabs_.begin() + from);
            tabs_.insert(tabs_.begin() + to, std::move(moved));
            active_ = current ? indexOfView(current->view->hwnd()) : -1;
            if (active_ < 0 && !tabs_.empty()) {
                active_ = 0;
            }
            updateTabBar();
            layout();
        }
        return 0;
    }
    case tabbar_events::kContext: {
        const int index = static_cast<int>(wParam);
        if (index < 0 || index >= static_cast<int>(tabs_.size())) {
            return 0;
        }
        if (active_ != index) {
            selectTab(index);
        }
        POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        ClientToScreen(tabBar_.hwnd(), &point);
        showTabContextMenu(index, point);
        return 0;
    }
    case WM_CLOSE:
        if (closing_) {
            return 0;
        }
        if (quake_) {
            finishQuakeAnimation();
            saveQuakeSize();
        }
        if (!fullscreen_) {
            saveWindowPlacement();
        } else {
            SaveSettings(settings_);
        }
        closing_ = true;
        DestroyWindow(hwnd_);
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd_, kQuakeAnimationTimer);
        KillTimer(hwnd_, kScheduleTimer);
        for (UINT key : quakeKeys_) UnregisterHotKey(hwnd_, kQuakeHotkey + static_cast<int>(key));
        removeTrayIcon();
        closeAllTabs();
        if (accel_) {
            DestroyAcceleratorTable(accel_);
            accel_ = nullptr;
        }
        hwnd_ = nullptr;
        PostQuitMessage(0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd_, message, wParam, lParam);
}
