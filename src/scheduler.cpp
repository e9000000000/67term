#include "scheduler.h"
#include <commctrl.h>
#include <algorithm>
#include <sstream>
#include "shellintegration.h"
#include "theme.h"
#include "util.h"

namespace schedule {
namespace {
constexpr unsigned long long kMinute = 600000000ULL, kDay = 864000000000ULL;
constexpr size_t kMaxJobs = 256;
std::string Hex(const std::wstring& value) {
    const auto bytes = WideToUtf8(value);
    std::string result;
    for (unsigned char c : bytes) { result += "0123456789abcdef"[c >> 4]; result += "0123456789abcdef"[c & 15]; }
    return result.empty() ? "-" : result;
}
bool Unhex(const std::string& text, std::wstring& value) {
    if (text == "-") { value.clear(); return true; }
    if (text.size() % 2 || text.size() > 65536) return false;
    const auto digit = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
    std::string bytes;
    for (size_t i = 0; i < text.size(); i += 2) {
        const int a = digit(text[i]), b = digit(text[i + 1]);
        if (a < 0 || b < 0) return false;
        bytes += static_cast<char>((a << 4) | b);
    }
    if (bytes.find('\0') != std::string::npos) return false;
    value = Utf8ToWide(bytes);
    return !value.empty() && WideToUtf8(value) == bytes;
}
std::wstring Text(HWND hwnd, int id) {
    HWND control = GetDlgItem(hwnd, id);
    std::wstring text(static_cast<size_t>(GetWindowTextLengthW(control)) + 1, L'\0');
    text.resize(static_cast<size_t>(GetWindowTextW(control, text.data(), static_cast<int>(text.size()))));
    return text;
}
std::wstring When(const Job& job) {
    ULARGE_INTEGER value{}; value.QuadPart = job.next;
    FILETIME ft{value.LowPart, value.HighPart}; SYSTEMTIME time{};
    FileTimeToSystemTime(&ft, &time);
    wchar_t buffer[96]{};
    if (job.daily) swprintf_s(buffer, L"Daily %02u:%02u", time.wHour, time.wMinute);
    else swprintf_s(buffer, L"%04u-%02u-%02u %02u:%02u", time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute);
    return buffer;
}
struct Lock {
    HANDLE handle; bool held;
    explicit Lock(HANDLE mutex) : handle(mutex), held(false) {
        const DWORD status = mutex ? WaitForSingleObject(mutex, 0) : WAIT_FAILED;
        held = status == WAIT_OBJECT_0 || status == WAIT_ABANDONED;
    }
    ~Lock() { if (held) ReleaseMutex(handle); }
};
}

unsigned long long Stamp(const SYSTEMTIME& time) {
    FILETIME ft{};
    if (!SystemTimeToFileTime(&time, &ft)) return 0;
    ULARGE_INTEGER value{}; value.LowPart = ft.dwLowDateTime; value.HighPart = ft.dwHighDateTime;
    return value.QuadPart;
}
SYSTEMTIME LocalNow() { SYSTEMTIME time{}; GetLocalTime(&time); return time; }
void Advance(Job& job, unsigned long long now) {
    if (!job.daily) { job.enabled = false; return; }
    const auto timeOfDay = job.next % kDay;
    job.next = now - now % kDay + timeOfDay;
    if (job.next <= now) job.next += kDay;
}
std::string Serialize(const std::vector<Job>& jobs) {
    std::ostringstream data; data << "67t-schedules-v1\n";
    for (const auto& job : jobs)
        data << job.enabled << ' ' << job.daily << ' ' << job.next << ' ' << Hex(job.name) << ' '
             << Hex(job.command) << ' ' << Hex(job.directory) << '\n';
    return data.str();
}
bool Parse(const std::string& data, std::vector<Job>& jobs) {
    if (data.size() > 16 * 1024 * 1024) return false;
    std::istringstream input(data); std::string line;
    if (!std::getline(input, line) || line != "67t-schedules-v1") return false;
    std::vector<Job> parsed;
    while (std::getline(input, line)) {
        if (line.empty()) continue;
        std::istringstream row(line); Job job; int enabled = 0, daily = 0;
        std::string name, command, directory, extra;
        if (!(row >> enabled >> daily >> job.next >> name >> command >> directory) || (row >> extra) ||
            enabled < 0 || enabled > 1 || daily < 0 || daily > 1 || !job.next ||
            !Unhex(name, job.name) || !Unhex(command, job.command) || !Unhex(directory, job.directory) ||
            job.name.empty() || Trim(job.command).empty() || job.name.size() > 120 || job.command.size() > 8192 ||
            job.directory.size() > 2048 || parsed.size() >= kMaxJobs) return false;
        ULARGE_INTEGER stamp{}; stamp.QuadPart = job.next;
        FILETIME ft{stamp.LowPart, stamp.HighPart}; SYSTEMTIME time{};
        if (!FileTimeToSystemTime(&ft, &time) || time.wYear > 9998) return false;
        job.enabled = enabled != 0; job.daily = daily != 0;
        parsed.push_back(std::move(job));
    }
    jobs = std::move(parsed); return true;
}
std::wstring ShellCommand(const std::wstring& command) {
    // UTF-16LE -EncodedCommand avoids quoting and code-page changes. -NoExit
    // keeps the interactive shell and its prompt after the script completes.
    const std::wstring script = std::wstring(shellint::PowerShellScript()) + L"\n& {\n" + command + L"\n}\n";
    const auto* bytes = reinterpret_cast<const unsigned char*>(script.data());
    const size_t count = script.size() * sizeof(wchar_t);
    constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::wstring encoded;
    for (size_t i = 0; i < count; i += 3) {
        const unsigned int bits = (bytes[i] << 16) | (i + 1 < count ? bytes[i + 1] << 8 : 0) |
                                  (i + 2 < count ? bytes[i + 2] : 0);
        encoded += alphabet[(bits >> 18) & 63]; encoded += alphabet[(bits >> 12) & 63];
        encoded += i + 1 < count ? alphabet[(bits >> 6) & 63] : '=';
        encoded += i + 2 < count ? alphabet[bits & 63] : '=';
    }
    wchar_t system[MAX_PATH]{}; GetSystemDirectoryW(system, MAX_PATH);
    return L"\"" + std::wstring(system) + L"\\WindowsPowerShell\\v1.0\\powershell.exe\" -NoLogo -NoExit -EncodedCommand " + encoded;
}

Manager::~Manager() {
    if (hwnd_) DestroyWindow(hwnd_);
    if (mutex_) CloseHandle(mutex_);
    if (font_) DeleteObject(font_);
    if (brush_) DeleteObject(brush_);
    if (inputBrush_) DeleteObject(inputBrush_);
}
void Manager::init(HWND owner, std::function<void(const Job&)> run, const std::wstring& storagePath) {
    owner_ = owner; run_ = std::move(run);
    path_ = storagePath.empty() ? DataDirectory() + L"\\scheduled-commands.txt" : storagePath;
    // Per-user data directory also makes the mutex distinct across Windows users.
    std::wstring name = L"Local\\67tSchedules-" + path_;
    std::replace(name.begin() + 6, name.end(), L'\\', L'_');
    mutex_ = CreateMutexW(nullptr, FALSE, name.c_str());
}
bool Manager::load() {
    const DWORD attributes = GetFileAttributesW(path_.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        const DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
            jobs_.clear(); loadErrorShown_ = false; return true;
        }
        if (!loadErrorShown_) {
            loadErrorShown_ = true;
            ShowError(hwnd_ ? hwnd_ : owner_, GetErrorText(L"Cannot read scheduled commands: " + path_, error));
        }
        return false;
    }
    std::string data;
    const bool read = ReadTextFile(path_, data);
    const DWORD readError = read ? ERROR_SUCCESS : GetLastError();
    if (!read || !Parse(data, jobs_)) {
        if (!loadErrorShown_) {
            loadErrorShown_ = true;
            ShowError(hwnd_ ? hwnd_ : owner_, read ? L"Invalid scheduled command file: " + path_ :
                GetErrorText(L"Cannot read scheduled commands: " + path_, readError));
        }
        return false;
    }
    loadErrorShown_ = false;
    return true;
}
bool Manager::save() {
    std::wstring error;
    if (WriteTextFileAtomic(path_, Serialize(jobs_), error)) return true;
    ShowError(hwnd_ ? hwnd_ : owner_, path_ + L"\n" + error); return false;
}
void Manager::tick() {
    std::vector<Job> due;
    {
        Lock lock(mutex_); if (!lock.held) return;
        // Reload under the same lock used by editors in all 67t windows.
        if (!load()) return;
        const auto now = Stamp(LocalNow());
        for (auto& job : jobs_) {
            if (job.enabled && job.next <= now) {
                due.push_back(job); Advance(job, now);
            }
        }
        // Persist before launching so a second window cannot run the same job.
        if (!due.empty() && !save()) return;
    }
    if (!due.empty() && hwnd_) refresh(selected_);
    for (const auto& job : due) run_(job);
}
bool Manager::message(MSG& message) {
    return hwnd_ && (message.hwnd == hwnd_ || IsChild(hwnd_, message.hwnd)) &&
           IsDialogMessageW(hwnd_, &message);
}
void Manager::show(bool visible) {
    if (hwnd_) { ShowWindow(hwnd_, SW_RESTORE); SetForegroundWindow(hwnd_); return; }
    Lock lock(mutex_);
    if (!lock.held) { ShowError(owner_, L"Scheduled commands are busy in another 67t window. Try again."); return; }
    if (!load()) return;
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_DATE_CLASSES};
    InitCommonControlsEx(&controls);
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = Proc; wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW); wc.lpszClassName = L"67tScheduledCommands";
    RegisterClassExW(&wc);
    const UINT dpi = DpiOfWindow(owner_);
    const int width = theme::Scale(860, dpi), height = theme::Scale(550, dpi);
    RECT rect{}; GetWindowRect(owner_, &rect);
    hwnd_ = CreateWindowExW(WS_EX_CONTROLPARENT, wc.lpszClassName, L"Scheduled Commands - 67t",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        rect.left + 20, rect.top + 20, width, height, owner_, nullptr, wc.hInstance, this);
    if (!hwnd_) { ShowError(owner_, GetErrorText(L"Cannot create Scheduled Commands window", GetLastError())); return; }
    if (visible) { ShowWindow(hwnd_, SW_SHOW); SetForegroundWindow(hwnd_); }
}
void Manager::createControls() {
    const UINT dpi = DpiOfWindow(hwnd_);
    font_ = CreateFontW(-MulDiv(9, static_cast<int>(dpi), 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    brush_ = CreateSolidBrush(theme::kPanel); inputBrush_ = CreateSolidBrush(theme::kInput);
    const auto add = [&](const wchar_t* type, const wchar_t* text, DWORD style, int id, int x, int y, int w, int h) {
        HWND child = CreateWindowExW(0, type, text, WS_CHILD | WS_VISIBLE | style,
            theme::Scale(x, dpi), theme::Scale(y, dpi), theme::Scale(w, dpi), theme::Scale(h, dpi),
            hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
        SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE); return child;
    };
    add(L"STATIC", L"Saved commands", 0, 0, 12, 12, 240, 20);
    add(L"LISTBOX", L"", WS_BORDER | WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
        List, 12, 36, 245, 405);
    add(L"BUTTON", L"New", WS_TABSTOP, New, 12, 450, 76, 28);
    add(L"BUTTON", L"Delete", WS_TABSTOP, Delete, 96, 450, 76, 28);
    add(L"STATIC", L"Name", 0, 0, 276, 12, 540, 20);
    HWND name = add(L"EDIT", L"", WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL, Name, 276, 36, 550, 24);
    SendMessageW(name, EM_SETLIMITTEXT, 120, 0);
    add(L"STATIC", L"PowerShell command", 0, 0, 276, 68, 540, 20);
    HWND command = add(L"EDIT", L"", WS_BORDER | WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN,
        Command, 276, 92, 550, 135);
    SendMessageW(command, EM_SETLIMITTEXT, 8192, 0);
    add(L"STATIC", L"Working directory (optional)", 0, 0, 276, 237, 540, 20);
    HWND directory = add(L"EDIT", L"", WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL, Directory, 276, 261, 550, 24);
    SendMessageW(directory, EM_SETLIMITTEXT, 2048, 0);
    add(L"STATIC", L"Repeat", 0, 0, 276, 299, 150, 20);
    HWND repeat = add(L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST, Repeat, 276, 323, 150, 100);
    SendMessageW(repeat, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Once"));
    SendMessageW(repeat, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Every day"));
    add(L"STATIC", L"Date / start date", 0, 0, 442, 299, 180, 20);
    add(DATETIMEPICK_CLASSW, L"", WS_TABSTOP | DTS_SHORTDATEFORMAT, Date, 442, 323, 185, 26);
    add(L"STATIC", L"Time (local)", 0, 0, 643, 299, 180, 20);
    HWND time = add(DATETIMEPICK_CLASSW, L"", WS_TABSTOP | DTS_TIMEFORMAT | DTS_UPDOWN, Time, 643, 323, 183, 26);
    SendMessageW(time, DTM_SETFORMATW, 0, reinterpret_cast<LPARAM>(L"HH:mm"));
    add(L"BUTTON", L"Enabled", WS_TABSTOP | BS_AUTOCHECKBOX, Enabled, 276, 363, 150, 24);
    add(L"STATIC", L"Runs while 67t is open. Missed runs execute once when it resumes.\nEach command opens a new tab; PowerShell stays open afterward.",
        0, 0, 276, 397, 550, 42);
    add(L"BUTTON", L"Save", WS_TABSTOP, Save, 500, 450, 96, 28);
    add(L"BUTTON", L"Run now", WS_TABSTOP, Run, 608, 450, 102, 28);
    add(L"BUTTON", L"Close", WS_TABSTOP, Close, 722, 450, 104, 28);
    ApplyDarkDialogTheme(hwnd_);
    refresh(); edit(-1);
}
void Manager::refresh(int selected) {
    if (!hwnd_) return;
    HWND list = GetDlgItem(hwnd_, List); SendMessageW(list, LB_RESETCONTENT, 0, 0);
    for (const auto& job : jobs_) {
        const auto label = (job.enabled ? L"" : L"[Off] ") + job.name + L" - " + When(job);
        SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
    }
    SendMessageW(list, LB_SETCURSEL, static_cast<WPARAM>(selected), 0);
}
void Manager::edit(int selected) {
    selected_ = selected;
    editorSnapshot_ = Serialize(jobs_);
    Job job;
    SYSTEMTIME time = LocalNow(); time.wSecond = 0; time.wMilliseconds = 0;
    job.next = Stamp(time) + kMinute;
    if (selected >= 0 && selected < static_cast<int>(jobs_.size())) job = jobs_[static_cast<size_t>(selected)];
    SetDlgItemTextW(hwnd_, Name, job.name.c_str()); SetDlgItemTextW(hwnd_, Command, job.command.c_str());
    SetDlgItemTextW(hwnd_, Directory, job.directory.c_str());
    SendDlgItemMessageW(hwnd_, Repeat, CB_SETCURSEL, job.daily ? 1 : 0, 0);
    SendDlgItemMessageW(hwnd_, Enabled, BM_SETCHECK, job.enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    ULARGE_INTEGER value{}; value.QuadPart = job.next;
    FILETIME ft{value.LowPart, value.HighPart}; FileTimeToSystemTime(&ft, &time);
    SendDlgItemMessageW(hwnd_, Date, DTM_SETSYSTEMTIME, GDT_VALID, reinterpret_cast<LPARAM>(&time));
    SendDlgItemMessageW(hwnd_, Time, DTM_SETSYSTEMTIME, GDT_VALID, reinterpret_cast<LPARAM>(&time));
}
bool Manager::readEditor(Job& job) {
    job.name = Trim(Text(hwnd_, Name)); job.command = Text(hwnd_, Command); job.directory = Trim(Text(hwnd_, Directory));
    if (job.name.empty() || Trim(job.command).empty()) { ShowError(hwnd_, L"Enter a name and a PowerShell command."); return false; }
    if (!job.directory.empty()) {
        const DWORD attributes = GetFileAttributesW(job.directory.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY)) {
            ShowError(hwnd_, GetErrorText(L"Cannot use working directory " + job.directory,
                attributes == INVALID_FILE_ATTRIBUTES ? GetLastError() : ERROR_DIRECTORY)); return false;
        }
        job.directory = FullPath(job.directory);
    }
    SYSTEMTIME date{}, time{};
    if (SendDlgItemMessageW(hwnd_, Date, DTM_GETSYSTEMTIME, 0, reinterpret_cast<LPARAM>(&date)) != GDT_VALID ||
        SendDlgItemMessageW(hwnd_, Time, DTM_GETSYSTEMTIME, 0, reinterpret_cast<LPARAM>(&time)) != GDT_VALID) return false;
    date.wHour = time.wHour; date.wMinute = time.wMinute; date.wSecond = 0; date.wMilliseconds = 0;
    job.next = Stamp(date); job.daily = SendDlgItemMessageW(hwnd_, Repeat, CB_GETCURSEL, 0, 0) == 1;
    job.enabled = SendDlgItemMessageW(hwnd_, Enabled, BM_GETCHECK, 0, 0) == BST_CHECKED;
    if (!job.next) { ShowError(hwnd_, L"Choose a valid date and time."); return false; }
    return true;
}
LRESULT CALLBACK Manager::Proc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<Manager*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        self = static_cast<Manager*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
        self->hwnd_ = hwnd; SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (message == WM_NCDESTROY) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
    return self ? self->handle(message, wParam, lParam) : DefWindowProcW(hwnd, message, wParam, lParam);
}
LRESULT Manager::handle(UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_CREATE: createControls(); return 0;
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX: {
        const HDC dc = reinterpret_cast<HDC>(wParam);
        const bool input = message == WM_CTLCOLOREDIT || message == WM_CTLCOLORLISTBOX;
        SetTextColor(dc, theme::kText); SetBkColor(dc, input ? theme::kInput : theme::kPanel);
        return reinterpret_cast<LRESULT>(input ? inputBrush_ : brush_);
    }
    case WM_ERASEBKGND: { RECT rect{}; GetClientRect(hwnd_, &rect); FillRect(reinterpret_cast<HDC>(wParam), &rect, brush_); return 1; }
    case WM_COMMAND: {
        const int id = LOWORD(wParam);
        if (id == List && HIWORD(wParam) == LBN_SELCHANGE) {
            edit(static_cast<int>(SendDlgItemMessageW(hwnd_, List, LB_GETCURSEL, 0, 0))); return 0;
        }
        if (id == New) { SendDlgItemMessageW(hwnd_, List, LB_SETCURSEL, static_cast<WPARAM>(-1), 0); edit(-1); return 0; }
        if (id == Close || id == IDCANCEL) { DestroyWindow(hwnd_); return 0; }
        if (id == Run) { Job job; if (readEditor(job)) run_(job); return 0; }
        if (id == Save || id == Delete) {
            Job job; if (id == Save && !readEditor(job)) return 0;
            Lock lock(mutex_); if (!lock.held) { ShowError(hwnd_, L"Scheduled commands are busy. Try again."); return 0; }
            const auto previous = editorSnapshot_;
            const int index = selected_;
            if (!load()) return 0;
            // Refuse to overwrite edits made in another open scheduler window.
            if (Serialize(jobs_) != previous) { refresh(); edit(-1); ShowError(hwnd_, L"Schedules changed in another window. Select the command again."); return 0; }
            const auto backup = jobs_;
            if (id == Delete) {
                if (index < 0 || index >= static_cast<int>(jobs_.size())) return 0;
                jobs_.erase(jobs_.begin() + index);
            } else if (index >= 0 && index < static_cast<int>(jobs_.size())) jobs_[static_cast<size_t>(index)] = job;
            else {
                if (jobs_.size() >= kMaxJobs) { ShowError(hwnd_, L"You can save up to 256 scheduled commands."); return 0; }
                jobs_.push_back(job);
            }
            if (!save()) { jobs_ = backup; return 0; }
            const int next = id == Delete ? -1 : index >= 0 ? index : static_cast<int>(jobs_.size()) - 1;
            refresh(next); edit(next); return 0;
        }
        break;
    }
    case WM_DESTROY:
        hwnd_ = nullptr;
        if (font_) { DeleteObject(font_); font_ = nullptr; }
        if (brush_) { DeleteObject(brush_); brush_ = nullptr; }
        if (inputBrush_) { DeleteObject(inputBrush_); inputBrush_ = nullptr; }
        return 0;
    }
    return DefWindowProcW(hwnd_, message, wParam, lParam);
}
} // namespace schedule
