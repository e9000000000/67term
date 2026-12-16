#include <windows.h>
#include <commctrl.h>
#include <psapi.h>

#include <algorithm>
#include <chrono>
#include <string>
#include <vector>

#include "headless.h"

#include "cli.h"
#include "accel.h"
#include "defterm.h"
#include "input.h"
#include "menubar.h"
#include "pty.h"
#include "shellintegration.h"
#include "tabbar.h"
#include "terminal.h"
#include "theme.h"
#include "util.h"
#include "view.h"
#include "windowrect.h"
#include "scheduler.h"

namespace {

class Harness {
public:
    void check(bool ok, const std::wstring& name, const std::wstring& detail = L"") {
        if (ok) {
            ++passed;
            text += L"[ok] " + name + L"\r\n";
        } else {
            ++failed;
            text += L"[FAIL] " + name;
            if (!detail.empty()) {
                text += L" :: " + detail;
            }
            text += L"\r\n";
        }
    }

    void line(const std::wstring& value) { text += value + L"\r\n"; }

    void summary() {
        text += L"\r\nsummary passed=" + std::to_wstring(passed) + L" failed=" +
                std::to_wstring(failed) + L"\r\n";
    }

    std::wstring text;
    int passed = 0;
    int failed = 0;
};

std::wstring DefaultLogPath(const wchar_t* name) {
    wchar_t temp[MAX_PATH * 2]{};
    const DWORD length = GetTempPathW(static_cast<DWORD>(std::size(temp)), temp);
    std::wstring path = length ? std::wstring(temp, length) : L".\\";
    path += name;
    return path;
}

void WriteLog(const std::wstring& path, const std::wstring& text) {
    const std::wstring target = path.empty() ? DefaultLogPath(L"67t-headless.log") : path;
    EnsureDirectory(DirectoryOf(target));
    std::wstring error;
    WriteTextFileAtomic(target, WideToUtf8(text), error);
}

std::wstring CellText(const vt::Terminal& terminal, int x, int y) {
    const vt::Cell& cell = terminal.viewCell(x, y);
    return std::wstring(cell.text);
}

std::wstring ScreenText(const vt::Terminal& terminal) {
    std::wstring text;
    for (int y = 0; y < terminal.rows(); ++y) {
        std::wstring row;
        for (int x = 0; x < terminal.columns(); ++x) {
            const vt::Cell& cell = terminal.viewCell(x, y);
            if (cell.width == 0) {
                continue;
            }
            if (cell.text[0] == 0) {
                row.push_back(L' ');
            } else {
                row.append(cell.text);
            }
        }
        while (!row.empty() && row.back() == L' ') {
            row.pop_back();
        }
        text.append(row);
        text.push_back(L'\n');
    }
    return text;
}

size_t ProcessRssBytes() {
    PROCESS_MEMORY_COUNTERS counters{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters))) {
        return counters.WorkingSetSize;
    }
    return 0;
}

void TestCli(Harness& h) {
    LaunchOptions options = ParseOptions({L"--shell", L"cmd.exe", L"--cwd", ExeDirectory()});
    h.check(options.shell == L"cmd.exe", L"cli: --shell value");
    h.check(!options.cwd.empty(), L"cli: --cwd directory accepted");
    h.check(options.error.empty(), L"cli: no error for valid options");

    options = ParseOptions({L"--bench", L"500"});
    h.check(options.bench && options.benchLines == 500, L"cli: --bench line count");

    options = ParseOptions({L"--selftest"});
    h.check(options.selfTest, L"cli: --selftest flag");

    options = ParseOptions({L"--not-an-option"});
    h.check(!options.error.empty(), L"cli: unknown option reports error");
}

void TestUnicode(Harness& h) {
    h.check(vt::encodeUtf8(0x41) == "A", L"utf8: ASCII");
    h.check(vt::encodeUtf8(0x20AC) == "\xE2\x82\xAC", L"utf8: euro encode");
    size_t offset = 0;
    h.check(vt::decodeUtf8("\xE2\x82\xAC", offset) == 0x20AC && offset == 3,
            L"utf8: euro decode");
    offset = 0;
    h.check(vt::decodeUtf8("\xF0\x9F\x98\x80", offset) == 0x1F600 && offset == 4,
            L"utf8: emoji decode");
    h.check(vt::codePointWidth(0x41) == 1, L"width: ASCII");
    h.check(vt::codePointWidth(0x4E16) == 2, L"width: CJK wide");
    h.check(vt::codePointWidth(0x0301) == 0, L"width: combining");
    h.check(vt::codePointWidth(0x1F680) == 2, L"width: rocket emoji wide");
    h.check(vt::codePointWidth(0x2705) == 2, L"width: check mark emoji wide");
    h.check(vt::codePointWidth(0x2764) == 1, L"width: heart narrow without VS16");
}

void TestScreen(Harness& h) {
    vt::Terminal terminal(10, 4, 100);
    terminal.feed("hello");
    h.check(CellText(terminal, 0, 0) == L"h", L"screen: print cell");
    h.check(terminal.cursorX() == 5 && terminal.cursorY() == 0, L"screen: cursor after print");

    terminal.feed("\r\nworld");
    h.check(terminal.cursorY() == 1 && terminal.cursorX() == 5, L"screen: CRLF");

    terminal.feed("\x1b[2;3HX");
    h.check(CellText(terminal, 2, 1) == L"X", L"screen: CUP");
    h.check(terminal.cursorX() == 3, L"screen: cursor after CUP print");

    terminal.feed("\x1b[2J");
    h.check(CellText(terminal, 2, 1).empty(), L"screen: erase display");

    terminal.feed("\x1b[1;1H\x1b[31mR\x1b[1;4mB\x1b[38;2;10;20;30mT");
    const vt::Cell& red = terminal.viewCell(0, 0);
    h.check(red.fg.kind == vt::Color::Indexed && red.fg.index == 1, L"screen: SGR indexed fg");
    const vt::Cell& bold = terminal.viewCell(1, 0);
    h.check((bold.attrs & vt::AttrBold) != 0 && (bold.attrs & vt::AttrUnderline) != 0,
            L"screen: SGR bold+underline");

    const vt::Cell& rgb = terminal.viewCell(2, 0);
    h.check(rgb.fg.kind == vt::Color::Rgb && rgb.fg.r == 10 && rgb.fg.g == 20 &&
                rgb.fg.b == 30,
            L"screen: SGR truecolor");

    terminal.feed("\x1b[0m\x1b[44m\x1b[2J");
    h.check(terminal.viewCell(0, 0).bg.kind == vt::Color::Indexed &&
                terminal.viewCell(0, 0).bg.index == 4,
            L"screen: SGR background + ED uses pen");

    vt::Terminal wide(10, 2, 10);
    wide.feed("\xE4\xB8\x96X");
    h.check(wide.viewCell(0, 0).width == 2, L"screen: wide lead");
    h.check(wide.viewCell(1, 0).width == 0, L"screen: wide continuation");
    h.check(CellText(wide, 2, 0) == L"X", L"screen: wide advances two cells");

    vt::Terminal emoji(10, 2, 10);
    emoji.feed("\xF0\x9F\x9A\x80");  // U+1F680 rocket
    h.check(emoji.viewCell(0, 0).width == 2 && emoji.viewCell(1, 0).width == 0,
            L"screen: emoji is one wide cell");
    h.check(emoji.viewCell(0, 0).text[0] == 0xD83D && emoji.viewCell(0, 0).text[1] == 0xDE80,
            L"screen: emoji stored as a surrogate pair");
    h.check(emoji.cursorX() == 2, L"screen: emoji advances two cells");

    emoji.feed("\xEF\xB8\x8F");  // VS16
    const std::wstring lead = CellText(emoji, 0, 0);
    h.check(lead.size() == 3 && lead[0] == 0xD83D && lead[1] == 0xDE80 && lead[2] == 0xFE0F,
            L"screen: VS16 attaches to the emoji lead cell");
    h.check(CellText(emoji, 1, 0).empty() && emoji.viewCell(1, 0).width == 0,
            L"screen: VS16 leaves the continuation cell empty");
    h.check(emoji.cursorX() == 2, L"screen: VS16 keeps the wide advance");

    vt::Terminal heart(10, 2, 10);
    heart.feed("\xE2\x9D\xA4\xEF\xB8\x8F");  // U+2764 heart + VS16
    h.check(heart.viewCell(0, 0).width == 2 && heart.viewCell(1, 0).width == 0,
            L"screen: VS16 widens a text-style emoji");
    h.check(heart.cursorX() == 2, L"screen: widened emoji advances two cells");

    vt::Terminal tinted(10, 2, 10);
    tinted.feed("\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD");  // thumb + skin tone
    h.check(tinted.viewCell(0, 0).width == 2 && tinted.viewCell(1, 0).width == 0 &&
                tinted.cursorX() == 2,
            L"screen: emoji modifier does not take a cell");

    vt::Terminal title(10, 2, 10);
    title.feed("\x1b]0;My Title\x07");
    h.check(title.title() == L"My Title", L"screen: OSC title");

    title.feed("\x1b]7;file:///C:/Temp\x07");
    h.check(title.workingDirectory() == L"C:\\Temp", L"screen: OSC 7 directory");

    std::string responses;
    title.setResponseCallback([&](std::string value) { responses += value; });
    title.feed("\x1b[c");
    h.check(responses.find("\x1b[?62") != std::string::npos, L"screen: DA response");
    responses.clear();
    title.feed("\x1b[2;3H\x1b[6n");
    h.check(responses == "\x1b[2;3R", L"screen: DSR cursor report");

    responses.clear();
    title.feed("\x1b]10;?\x07\x1b]11;?\x1b\\");
    h.check(responses == "\x1b]10;rgb:cccc/cccc/cccc\x1b\\"
                         "\x1b]11;rgb:0909/0909/0909\x1b\\",
            L"screen: default color queries");

    vt::Terminal modes(20, 5, 10);
    modes.feed("\x1b[?2004h");
    h.check(modes.bracketedPaste(), L"screen: bracketed paste on");
    modes.feed("\x1b[?2004l");
    h.check(!modes.bracketedPaste(), L"screen: bracketed paste off");
    modes.feed("\x1b[?1h");
    h.check(modes.applicationCursorKeys(), L"screen: application cursor keys");
    modes.feed("\x1b[?1002h\x1b[?1006h");
    h.check(modes.mouseTracking() && modes.mouseTrackingMode() == 1002 && modes.sgrMouse(),
            L"screen: mouse modes");
    modes.feed("\x1b[?9001h");
    h.check(modes.win32InputMode(), L"screen: win32 input mode on");
    modes.feed("\x1b[?9001l");
    h.check(!modes.win32InputMode(), L"screen: win32 input mode off");

    modes.feed("\x1b[?1049h");
    h.check(modes.altScreen(), L"screen: alt screen enter");
    modes.feed("\x1b[?1049l");
    h.check(!modes.altScreen(), L"screen: alt screen exit");

    vt::Terminal alt(10, 3, 10);
    alt.feed("main");
    alt.feed("\x1b[?1049h");
    alt.feed("alternate");
    h.check(CellText(alt, 0, 0) == L"a", L"screen: alt content");
    alt.feed("\x1b[?1049l");
    h.check(CellText(alt, 0, 0) == L"m", L"screen: main content restored");

    vt::Terminal scroll(10, 3, 100);
    scroll.feed("1\r\n2\r\n3\r\n4\r\n5");
    h.check(scroll.maxScrollOffset() >= 2, L"screen: scrollback grows");
    scroll.setScrollOffset(1);
    h.check(scroll.scrollOffset() == 1, L"screen: scroll offset set");
    scroll.setScrollOffset(0);
    h.check(scroll.scrollOffset() == 0, L"screen: scroll to bottom");

    vt::Terminal limited(10, 3, 2);
    limited.feed("1\r\n2\r\n3\r\n4\r\n5\r\n6\r\n7\r\n8");
    h.check(limited.maxScrollOffset() <= 2, L"screen: scrollback limit");

    vt::Terminal resize(10, 3, 10);
    resize.feed("abcdef");
    resize.resize(4, 2);
    h.check(resize.columns() == 4 && resize.rows() == 2, L"screen: resize dimensions");
    h.check(resize.cursorX() <= 3 && resize.cursorY() <= 1, L"screen: resize clamps cursor");

    vt::Terminal history(80, 2, 10);
    history.feed("12345678901\xe4\xb8\x96 keep-right-edge\r\nsecond\r\nthird");
    history.resize(12, 2);
    h.check(history.findText(L"keep-right-edge", true).size() == 1,
            L"resize: narrowing preserves scrollback text");
    history.resize(80, 2);
    history.setScrollOffset(history.maxScrollOffset());
    h.check(history.viewCell(11, 0).text[0] == L'\x4e16' &&
                history.viewCell(11, 0).width == 2 && history.viewCell(12, 0).width == 0,
            L"resize: restoring width preserves wide scrollback cells");

    vt::Terminal split(10, 2, 0);
    split.feed("\x1b[3");
    split.feed("1mX");
    h.check(split.viewCell(0, 0).fg.kind == vt::Color::Indexed &&
                split.viewCell(0, 0).fg.index == 1,
            L"parser: split CSI across feeds");

    vt::Terminal utf(10, 2, 0);
    utf.feed("\xC3");
    utf.feed("\x28");
    h.check(CellText(utf, 0, 0) == L"\uFFFD", L"parser: invalid UTF-8 replacement");

    vt::Terminal decaln(5, 2, 0);
    decaln.feed("\x1b#8");
    h.check(CellText(decaln, 4, 1) == L"E", L"screen: DECALN");

    vt::Terminal save(10, 3, 0);
    save.feed("\x1b[3;4H\x1b" "7\x1b[1;1H\x1b" "8X");
    h.check(CellText(save, 3, 2) == L"X", L"screen: save/restore cursor");

    vt::Terminal repeat(10, 2, 0);
    repeat.feed("A\x1b[3b");
    h.check(CellText(repeat, 3, 0) == L"A", L"screen: REP");

    vt::Terminal tabs(30, 2, 0);
    tabs.feed("\tX");
    h.check(CellText(tabs, 8, 0) == L"X", L"screen: tab stop");

    vt::Terminal region(10, 6, 0);
    region.feed("\x1b[2;4r");
    region.feed("\x1b[4;1H\x1bM");
    h.check(region.scrollTop() == 1 && region.scrollBottom() == 3, L"screen: scroll region set");
}

void TestInput(Harness& h) {
    QuakeKeyFilter quake;
    bool summon = false;
    const LPARAM grave = 0x29LL << 16;
    h.check(!quake.consume(WM_KEYDOWN, grave, false, false, summon),
            L"quake: plain grave remains terminal input");
    h.check(quake.consume(WM_KEYDOWN, grave, true, false, summon) && summon,
            L"quake: Win+physical grave consumed before text translation");
    h.check(quake.consume(WM_KEYDOWN, grave | (1LL << 30), true, false, summon) && !summon,
            L"quake: held shortcut does not toggle repeatedly");
    h.check(quake.consume(WM_KEYUP, grave, false, false, summon) && !summon,
            L"quake: release consumed even after Win is released");
    h.check(!quake.consume(WM_KEYDOWN, grave, true, true, summon),
            L"quake: additional modifiers preserve other shortcuts");
    input::KeyEvent event;
    event.key = VK_UP;
    std::string sequence;
    h.check(input::EncodeKey(event, sequence) && sequence == "\x1b[A", L"input: up");
    event.applicationCursor = true;
    h.check(input::EncodeKey(event, sequence) && sequence == "\x1bOA", L"input: app cursor up");
    event.applicationCursor = false;
    event.shift = true;
    h.check(input::EncodeKey(event, sequence) && sequence == "\x1b[1;2A", L"input: shift up");
    event.shift = false;
    event.ctrl = true;
    event.key = VK_RIGHT;
    h.check(input::EncodeKey(event, sequence) && sequence == "\x1b[1;5C", L"input: ctrl right");
    event.ctrl = false;
    event.key = VK_F5;
    h.check(input::EncodeKey(event, sequence) && sequence == "\x1b[15~", L"input: F5");
    event.ctrl = true;
    h.check(input::EncodeKey(event, sequence) && sequence == "\x1b[15;5~", L"input: ctrl F5");
    event.ctrl = false;
    event.key = VK_TAB;
    event.shift = true;
    h.check(input::EncodeKey(event, sequence) && sequence == "\x1b[Z", L"input: shift tab");

    h.check(input::EncodeMouse(0, 4, 2, false, false, true, 0) == "\x1b[<0;5;3M",
            L"input: SGR mouse press");
    h.check(input::EncodeMouse(0, 4, 2, true, false, true, 0) == "\x1b[<0;5;3m",
            L"input: SGR mouse release");
    h.check(input::EncodeMouse(0, 4, 2, false, true, true, 0) == "\x1b[<32;5;3M",
            L"input: SGR mouse motion");
    h.check(input::EncodeMouse(3, 4, 2, false, true, true, 0) == "\x1b[<35;5;3M",
            L"input: SGR hover has no pressed button");
    const std::string legacy = input::EncodeMouse(0, 0, 0, true, false, false, 0);
    h.check(legacy.size() == 6 && legacy[3] == static_cast<char>(32 + 3), L"input: legacy release");

    h.check(input::EncodeWin32Key(89, 21, 25, true, 8, 1) == "\x1b[89;21;25;1;8;1_",
            L"input: win32 key record");
    h.check(input::EncodeWin32Key(8, 14, 0, false, 8, 1) == "\x1b[8;14;0;0;8;1_",
            L"input: win32 key release");

    h.check(input::NormalizePaste(L"a\r\nb\rc\nd") == L"a\rb\rc\nd", L"input: paste newlines");
}

void TestSchedules(Harness& h) {
    SYSTEMTIME time{}; time.wYear = 2028; time.wMonth = 2; time.wDay = 28; time.wHour = 14; time.wMinute = 35;
    schedule::Job job{L"Backup \u4e16\u754c", L"Write-Output 'hello'\nWrite-Output \"\u2713\"", L"C:\\folder with spaces", true, true, schedule::Stamp(time)};
    const std::string serialized = schedule::Serialize({job});
    std::vector<schedule::Job> loaded;
    h.check(schedule::Parse(serialized, loaded) && loaded.size() == 1 &&
        loaded[0].name == job.name && loaded[0].command == job.command &&
        loaded[0].directory == job.directory && loaded[0].next == job.next && loaded[0].daily,
        L"schedule: Unicode multiline commands and times survive serialization");
    h.check(!schedule::Parse("67t-schedules-v1\n1 1 4 broken ff -\n", loaded) && loaded.size() == 1,
        L"schedule: malformed state is rejected without replacing jobs");
    time.wDay = 29; time.wHour = 18;
    const auto now = schedule::Stamp(time);
    schedule::Advance(job, now);
    time.wMonth = 3; time.wDay = 1; time.wHour = 14;
    h.check(job.next == schedule::Stamp(time) && job.enabled,
        L"schedule: overdue daily job advances once across leap day");
    job.daily = false; schedule::Advance(job, now);
    h.check(!job.enabled, L"schedule: one-time command disables after dispatch");
    h.check(schedule::Parse(schedule::Serialize({job}), loaded) && !loaded[0].enabled,
        L"schedule: one-time completion survives restart");
    job.daily = true; job.enabled = true; job.next = schedule::Stamp(time);
    schedule::Advance(job, job.next);
    time.wDay = 2;
    h.check(job.next == schedule::Stamp(time), L"schedule: exact-time daily run cannot repeat that day");

    PtySession session; std::wstring error;
    const bool started = session.start(schedule::ShellCommand(L"Write-Output 'SCHEDULE_DONE_\u4e16\u754c'"),
        ExeDirectory(), 100, 30, nullptr, error);
    h.check(started, L"schedule: PowerShell command starts in ConPTY", error);
    if (!started) return;
    vt::Terminal terminal(100, 30, 200);
    terminal.setResponseCallback([&](std::string reply) { session.write(reply); });
    const auto waitFor = [&](const std::wstring& needle) {
        const auto deadline = GetTickCount64() + 10000;
        while (GetTickCount64() < deadline) {
            std::string data;
            while (session.drain(data)) terminal.feed(data);
            if (ScreenText(terminal).find(needle) != std::wstring::npos) return true;
            if (session.exited()) break;
            Sleep(15);
        }
        return false;
    };
    h.check(waitFor(L"SCHEDULE_DONE_\u4e16\u754c"), L"schedule: encoded Unicode command produces output");
    h.check(waitFor(L"PS ") && session.running(), L"schedule: completed command leaves an interactive prompt");
    // Generate records just like live input when ConPTY selects Win32 input mode.
    const std::wstring followup = L"Write-Output ('FOLLOW'+'UP_OK')\r";
    if (terminal.win32InputMode()) {
        for (wchar_t ch : followup) {
            const WORD vk = ch == L'\r' ? VK_RETURN : static_cast<WORD>(VkKeyScanW(ch) & 0xff);
            const WORD scan = static_cast<WORD>(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
            session.write(input::EncodeWin32Key(vk, scan, ch, true, 0, 1));
            session.write(input::EncodeWin32Key(vk, scan, 0, false, 0, 1));
        }
    } else session.write(WideToUtf8(followup));
    h.check(waitFor(L"FOLLOWUP_OK"), L"schedule: prompt accepts another command after completion");
    session.close();
}

void TestPty(Harness& h) {
    h.check(PtySession::available(), L"pty: ConPTY available");
    if (!PtySession::available()) {
        return;
    }

    const auto runCommand = [&](const std::wstring& command, std::string& output,
                                std::wstring& error, bool answerColors = false) {
        PtySession session;
        if (!session.start(command, ExeDirectory(), 60, 20, nullptr, error)) {
            return false;
        }
        vt::Terminal terminal(60, 20);
        terminal.setResponseCallback([&](std::string reply) { session.write(reply); });
        const ULONGLONG deadline = GetTickCount64() + 12000;
        while (GetTickCount64() < deadline) {
            std::string data;
            if (session.drain(data)) {
                output += data;
                if (answerColors) terminal.feed(data);
            }
            if (session.exited()) {
                std::string tail;
                if (session.drain(tail)) {
                    output += tail;
                }
                break;
            }
            Sleep(15);
        }
        const bool exited = session.exited();
        session.close();
        return exited;
    };

    std::string output;
    std::wstring error;
    const bool exited = runCommand(L"cmd.exe /d /c \"echo conpty-ok\"", output, error);
    h.check(exited, L"pty: child exits", error);
    h.check(output.find("conpty-ok") != std::string::npos, L"pty: output received",
            Utf8ToWide(output.substr(0, 160)));

    output.clear();
    error.clear();
    runCommand(L"cmd.exe /d /c \"echo TERM=%TERM%\"", output, error);
    h.check(output.find("xterm-256color") != std::string::npos, L"pty: TERM environment",
            Utf8ToWide(output.substr(0, 160)));

    if (!defterm::OpenConsolePath().empty()) {
        output.clear();
        error.clear();
        const bool colors = runCommand(
            LR"cmd(powershell.exe -NoProfile -Command "$e=[char]27; [Console]::Write($e+']11;?'+[char]7); $s=''; do { $c=[Console]::ReadKey($true).KeyChar; $s+=$c } while ($c -ne '\'); [Console]::Write('REPLY='+$s.Substring(1))")cmd",
            output, error, true);
        h.check(colors && output.find("REPLY=]11;rgb:0909/0909/0909") != std::string::npos,
                L"pty: live color query reaches renderer and reply reaches client", error);
    } else {
        h.line(L"[skip] live color query: Windows Terminal OpenConsole is not installed");
    }

    PtySession resize;
    if (resize.start(L"cmd.exe /d /c \"ping -n 2 127.0.0.1 >nul & echo resized-ok\"", ExeDirectory(),
                     50, 15, nullptr, error)) {
        resize.resize(70, 25);
        h.check(resize.columns() == 70 && resize.rows() == 25, L"pty: resize bookkeeping");
        output.clear();
        const ULONGLONG deadline = GetTickCount64() + 12000;
        while (GetTickCount64() < deadline && !resize.exited()) {
            std::string data;
            if (resize.drain(data)) {
                output += data;
            }
            Sleep(15);
        }
        std::string tail;
        if (resize.drain(tail)) {
            output += tail;
        }
        h.check(output.find("resized-ok") != std::string::npos, L"pty: output after resize");
        resize.close();
    } else {
        h.check(false, L"pty: resize session start", error);
    }

    PtySession cwdSession;
    error.clear();
    if (cwdSession.start(L"cmd.exe /d /k", ExeDirectory(), 60, 20, nullptr, error)) {
        std::wstring directory;
        const ULONGLONG cwdDeadline = GetTickCount64() + 3000;
        while (GetTickCount64() < cwdDeadline && directory.empty()) {
            directory = ProcessCurrentDirectory(cwdSession.processId());
            if (directory.empty()) {
                Sleep(20);
            }
        }
        h.check(!directory.empty() && PathsEqual(directory, ExeDirectory()),
                L"pty: process current directory", directory);
        cwdSession.close();
    } else {
        h.check(false, L"pty: cwd session start", error);
    }
}

std::wstring RowText(const vt::Terminal& terminal, int y) {
    std::wstring row;
    for (int x = 0; x < terminal.columns(); ++x) {
        const vt::Cell& cell = terminal.viewCell(x, y);
        if (cell.width == 0) {
            continue;
        }
        if (cell.text[0] == 0) {
            row.push_back(L' ');
        } else {
            row.append(cell.text);
        }
    }
    while (!row.empty() && row.back() == L' ') {
        row.pop_back();
    }
    return row;
}

void TestWin32Input(Harness& h) {
    if (!PtySession::available()) {
        return;
    }
    PtySession session;
    std::wstring error;
    if (!session.start(L"powershell.exe -NoLogo -NoProfile", ExeDirectory(), 100, 30, nullptr,
                       error)) {
        h.check(false, L"win32 input: session start", error);
        return;
    }

    vt::Terminal terminal(100, 30, 1000);
    const auto pump = [&]() {
        std::string data;
        if (session.drain(data)) {
            terminal.feed(data);
        }
    };

    const ULONGLONG readyDeadline = GetTickCount64() + 15000;
    while (GetTickCount64() < readyDeadline) {
        pump();
        if (terminal.win32InputMode() && ScreenText(terminal).find(L"PS ") != std::wstring::npos) {
            break;
        }
        Sleep(20);
    }
    h.check(terminal.win32InputMode(), L"win32 input: ConPTY enabled the mode");

    const auto key = [&](int vk, int ch, bool ctrl) {
        const int scan = static_cast<int>(MapVirtualKeyW(static_cast<UINT>(vk), MAPVK_VK_TO_VSC));
        const int state = ctrl ? 0x0008 : 0;
        session.write(input::EncodeWin32Key(vk, scan, ch, true, state, 1));
        session.write(input::EncodeWin32Key(vk, scan, 0, false, state, 1));
        Sleep(25);
    };

    for (const wchar_t ch : std::wstring(L"echo abc def")) {
        if (ch == L' ') {
            key(VK_SPACE, L' ', false);
        } else if (ch >= L'a' && ch <= L'z') {
            key(ch - L'a' + L'A', ch, false);
        } else if (ch >= L'0' && ch <= L'9') {
            key(ch, ch, false);
        }
    }
    key(VK_BACK, 8, true);
    key(VK_RETURN, 13, false);

    const ULONGLONG resultDeadline = GetTickCount64() + 8000;
    std::wstring screen;
    while (GetTickCount64() < resultDeadline) {
        pump();
        screen = ScreenText(terminal);
        if (screen.find(L"echo abc") != std::wstring::npos &&
            screen.find(L"abc") != std::wstring::npos) {
            break;
        }
        Sleep(30);
    }
    screen = ScreenText(terminal);
    h.check(screen.find(L"echo abc") != std::wstring::npos,
            L"win32 input: Ctrl+Backspace edited the command line",
            screen.substr(0, 240));
    h.check(screen.find(L"def") == std::wstring::npos,
            L"win32 input: deleted word is gone");

    // Without a WM_CHAR character, the key-up flush still carries VK_BACK + Ctrl.
    for (const wchar_t ch : std::wstring(L"echo one two")) {
        if (ch == L' ') {
            key(VK_SPACE, L' ', false);
        } else if (ch >= L'a' && ch <= L'z') {
            key(ch - L'a' + L'A', ch, false);
        }
    }
    {
        const int scan = static_cast<int>(MapVirtualKeyW(VK_BACK, MAPVK_VK_TO_VSC));
        session.write(input::EncodeWin32Key(VK_BACK, scan, 0, true, 0x0008, 1));
        session.write(input::EncodeWin32Key(VK_BACK, scan, 0, false, 0x0008, 1));
    }
    key(VK_RETURN, 13, false);

    const ULONGLONG secondDeadline = GetTickCount64() + 8000;
    while (GetTickCount64() < secondDeadline) {
        pump();
        screen = ScreenText(terminal);
        if (screen.find(L"echo one") != std::wstring::npos &&
            screen.find(L"one") != std::wstring::npos) {
            break;
        }
        Sleep(30);
    }
    screen = ScreenText(terminal);
    h.check(screen.find(L"echo one") != std::wstring::npos,
            L"win32 input: Ctrl+Backspace works with an empty Unicode field",
            screen.substr(0, 240));
    h.check(screen.find(L"two") == std::wstring::npos, L"win32 input: second word is gone");

    const auto describe = [](const std::wstring& value) {
        std::wstring out;
        for (const wchar_t ch : value) {
            if (ch >= 0x20 && ch < 0x7F) {
                out += ch;
            } else {
                wchar_t buffer[16]{};
                swprintf_s(buffer, L"<%04X>", static_cast<unsigned>(static_cast<unsigned short>(ch)));
                out += buffer;
            }
        }
        return out;
    };

    // Astral characters are sent as UTF-8 text (the WM_CHAR path does this).
    key(VK_ESCAPE, 27, false);
    Sleep(200);
    session.write("\xF0\x9F\x9A\x80");  // rocket
    Sleep(500);
    pump();
    std::wstring row = RowText(terminal, terminal.cursorY());
    h.check(row.find(L"\xD83D\xDE80") != std::wstring::npos,
            L"win32 input: emoji reaches the shell", describe(row));

    // Windows PowerShell 5.1 removes one UTF-16 unit, leaving U+FFFD. The view
    // detects that and sends a follow-up Backspace; check the same sequence.
    const int backScan = static_cast<int>(MapVirtualKeyW(VK_BACK, MAPVK_VK_TO_VSC));
    session.write(input::EncodeWin32Key(VK_BACK, backScan, 8, true, 0, 1));
    session.write(input::EncodeWin32Key(VK_BACK, backScan, 0, false, 0, 1));
    Sleep(600);
    pump();
    row = RowText(terminal, terminal.cursorY());
    h.check(row.find(L"\xD83D") == std::wstring::npos,
            L"win32 input: Backspace removes the emoji code unit", describe(row));
    if (row.find(L"\xFFFD") != std::wstring::npos) {
        session.write("\x7F");
        Sleep(600);
        pump();
        row = RowText(terminal, terminal.cursorY());
        h.check(row.find(L"\xFFFD") == std::wstring::npos,
                L"win32 input: follow-up Backspace clears the replacement glyph",
                describe(row));
    }

    session.close();
}

void TestSearch(Harness& h) {
    vt::Terminal terminal(20, 5, 100);
    terminal.feed("alpha\r\nBeta alpha\r\ngamma ALPHA\r\n");
    const auto matches = terminal.findText(L"alpha");
    h.check(matches.size() == 3, L"search: case-insensitive count",
            std::to_wstring(matches.size()));
    if (matches.size() == 3) {
        h.check(matches[0].line == 0 && matches[0].first == 0 && matches[0].last == 4,
                L"search: first match");
        h.check(matches[1].line == 1 && matches[1].first == 5 && matches[1].last == 9,
                L"search: second match");
        h.check(matches[2].line == 2 && matches[2].first == 6 && matches[2].last == 10,
                L"search: third match");
    }
    h.check(terminal.findText(L"ALPHA", true).size() == 1, L"search: case-sensitive");
    h.check(terminal.findText(L"").empty(), L"search: empty query");

    // Absolute buffer coordinates: scrolling must not move what a row means.
    vt::Terminal scrolled(10, 3, 100);
    scrolled.feed("l0\r\nl1\r\nl2\r\nl3\r\nl4\r\n");
    const int sb = scrolled.scrollbackSize();
    h.check(sb >= 2, L"scroll: scrollback grew");
    scrolled.setScrollOffset(1);
    h.check(scrolled.bufferRow(0) == sb - 1, L"scroll: buffer base follows offset");
    h.check(scrolled.bufferLine(scrolled.bufferRow(0)) == scrolled.viewLine(0),
            L"scroll: absolute and viewport rows agree");
    const auto old = scrolled.findText(L"l0");
    h.check(!old.empty() && old.front().line < sb, L"search: scrollback line found");
}

void TestShellIntegration(Harness& h) {
    const std::wstring command = shellint::Prepare(L"powershell.exe -NoLogo");
    h.check(command.find(L"-Command") != std::wstring::npos,
            L"shell integration: PowerShell command prepared");
    h.check(shellint::Prepare(L"cmd.exe /d") == L"cmd.exe /d",
            L"shell integration: other shells untouched");
    if (!PtySession::available()) {
        return;
    }

    PtySession session;
    std::wstring error;
    if (!session.start(command, ExeDirectory(), 100, 30, nullptr, error)) {
        h.check(false, L"shell integration: session start", error);
        return;
    }
    vt::Terminal terminal(100, 30, 1000);
    terminal.setResponseCallback([&](std::string text) { session.write(text); });
    const auto pump = [&]() {
        std::string data;
        while (session.drain(data)) {
            terminal.feed(data);
        }
    };

    ULONGLONG deadline = GetTickCount64() + 8000;
    while (GetTickCount64() < deadline && terminal.workingDirectory().empty()) {
        pump();
        Sleep(20);
    }
    h.check(!terminal.workingDirectory().empty(), L"shell integration: initial OSC 7",
            terminal.workingDirectory());

    session.write("cd C:\\Windows\r");
    deadline = GetTickCount64() + 6000;
    while (GetTickCount64() < deadline &&
           !PathsEqual(terminal.workingDirectory(), L"C:\\Windows")) {
        pump();
        Sleep(20);
    }
    h.check(PathsEqual(terminal.workingDirectory(), L"C:\\Windows"),
            L"shell integration: OSC 7 follows cd", terminal.workingDirectory());
    session.close();
}

LRESULT CALLBACK HiddenHostProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message >= tabbar_events::kSelect && message <= tabbar_events::kMenu) {
        SetPropW(hwnd, L"67tTestEvent", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(message)));
        SetPropW(hwnd, L"67tTestIndex", reinterpret_cast<HANDLE>(wParam + 1));
        SetPropW(hwnd, L"67tTestTarget", reinterpret_cast<HANDLE>(lParam + 1));
        return 0;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

void TestStartupComponents(Harness& h) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = HiddenHostProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"67tHeadlessHost";
    RegisterClassExW(&wc);
    HWND host = CreateWindowExW(0, L"67tHeadlessHost", L"", WS_POPUP | WS_CLIPCHILDREN, 0, 0, 1200,
                                780, nullptr, nullptr, wc.hInstance, nullptr);
    h.check(host != nullptr, L"startup: hidden host window");
    if (host) {
        const ULONGLONG start = GetTickCount64();
        MenuBar menu;
        TabBar tabs;
        TerminalView view;
        const bool chrome = menu.create(host, wc.hInstance) && tabs.create(host, wc.hInstance);
        const bool viewCreated = view.create(host, wc.hInstance);
        h.check(chrome, L"startup: chrome creates");
        h.check(viewCreated, L"startup: terminal view creates");
        tabs.setFont(L"Segoe UI", 20);
        menu.setFont(L"Segoe UI", 20);
        h.check(tabs.preferredHeight(host) >= theme::Scale(20 + 19, DpiOfWindow(host)),
                L"startup: tab bar grows with interface font");
        h.check(menu.preferredHeight(host) >= theme::Scale(20 + 19, DpiOfWindow(host)),
                L"startup: menu grows with interface font");
        menu.layout(0, 0, 1200, 28);
        tabs.layout(0, 0, 1200, 28);
        view.layout(0, 28, 1200, 724);
        view.setAppearance(L"Hack", 12, true, 10000);
        h.check(view.hasRenderableGlyph(0x25A0), L"startup: black square glyph");
        h.check(view.hasRenderableGlyph(0x2B1D), L"startup: small black square fallback");
        h.check(view.hasRenderableGlyph(0x4E16), L"startup: CJK fallback");
        const ULONGLONG elapsed = GetTickCount64() - start;
        h.check(elapsed < 500, L"startup: chrome construction under 500 ms",
                std::to_wstring(elapsed) + L" ms");
        h.line(L"startup ms=" + std::to_wstring(elapsed));
        // Exercise the real editor and dispatch logic against an isolated file,
        // with both windows hidden and without touching the user's schedules.
        wchar_t temporaryDirectory[MAX_PATH]{}, schedulePath[MAX_PATH]{};
        GetTempPathW(MAX_PATH, temporaryDirectory);
        if (GetTempFileNameW(temporaryDirectory, L"67q", 0, schedulePath)) {
            std::wstring saveError;
            const bool initialized = WriteTextFileAtomic(schedulePath, schedule::Serialize({}), saveError);
            h.check(initialized, L"schedule: isolated schedule store", saveError);
            if (initialized) {
                int executions = 0;
                schedule::Manager manager, second;
                manager.init(host, [&](const schedule::Job&) { ++executions; }, schedulePath);
                second.init(host, [&](const schedule::Job&) { ++executions; }, schedulePath);
                manager.show(false);
                HWND editor = manager.hwnd();
                h.check(editor && !IsWindowVisible(editor) &&
                    GetDlgItem(editor, schedule::Date) && GetDlgItem(editor, schedule::Time),
                    L"schedule: separate native editor and date/time controls create headlessly");
                if (editor) {
                    SetDlgItemTextW(editor, schedule::Name, L"test once");
                    SetDlgItemTextW(editor, schedule::Command, L"Write-Output 'test'\r\nGet-Date");
                    SYSTEMTIME due = schedule::LocalNow(); due.wSecond = 0; due.wMilliseconds = 0;
                    SendDlgItemMessageW(editor, schedule::Date, DTM_SETSYSTEMTIME, GDT_VALID, reinterpret_cast<LPARAM>(&due));
                    SendDlgItemMessageW(editor, schedule::Time, DTM_SETSYSTEMTIME, GDT_VALID, reinterpret_cast<LPARAM>(&due));
                    SendMessageW(editor, WM_COMMAND, schedule::Save, 0);
                    std::string saved; std::vector<schedule::Job> records;
                    h.check(ReadTextFile(schedulePath, saved) && schedule::Parse(saved, records) &&
                        records.size() == 1 && records[0].enabled && records[0].command.find(L"Get-Date") != std::wstring::npos,
                        L"schedule: editor saves a multiline one-time command");
                    manager.tick(); second.tick(); manager.tick();
                    h.check(executions == 1, L"schedule: multiple terminal windows dispatch due job only once");
                    h.check(ReadTextFile(schedulePath, saved) && schedule::Parse(saved, records) && !records[0].enabled,
                        L"schedule: dispatch persists one-time completion before execution");
                    SendMessageW(editor, WM_COMMAND, schedule::Run, 0);
                    h.check(executions == 2, L"schedule: Run now dispatches editor command without waiting");
                    SendDlgItemMessageW(editor, schedule::List, LB_SETCURSEL, 0, 0);
                    SendMessageW(editor, WM_COMMAND, MAKEWPARAM(schedule::List, LBN_SELCHANGE), 0);
                    SendMessageW(editor, WM_COMMAND, schedule::Delete, 0);
                    h.check(ReadTextFile(schedulePath, saved) && schedule::Parse(saved, records) && records.empty(),
                        L"schedule: editor deletes saved command");
                }
            }
            DeleteFileW(schedulePath);
        } else h.check(false, L"schedule: temporary store path");
        const RECT work{-1920, -100, 0, 980};
        RECT dropdown = windowrect::Quake(work, 1000, 400, 144);
        h.check(dropdown.left == -1710 && dropdown.top == -100 &&
                dropdown.right - dropdown.left == 1500 && dropdown.bottom - dropdown.top == 600,
                L"quake: saved DIP size scales and stays centered on negative monitor");
        dropdown = windowrect::Quake(work, 4000, 4000, 192);
        h.check(EqualRect(&dropdown, &work), L"quake: saved size clamps to smaller monitor");
        dropdown = windowrect::Quake(work, 0, 0, 96);
        h.check(dropdown.left == work.left && dropdown.right == work.right && dropdown.bottom == 440,
                L"quake: default size is top half of work area");

        tabs.setFont(L"Segoe UI", 9);
        tabs.setVertical(true);
        const int row = tabs.preferredHeight(host);
        const int sidebarWidth = theme::Scale(180, DpiOfWindow(host));
        const int sidebarHeight = row * 8;
        tabs.layout(0, 0, sidebarWidth, sidebarHeight);
        std::vector<TabVisual> sidebarTabs(20);
        for (auto& tab : sidebarTabs) tab.title = L"test shell";
        tabs.setTabs(sidebarTabs, 0);
        const auto click = [&](int x, int y) {
            SendMessageW(tabs.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
            SendMessageW(tabs.hwnd(), WM_LBUTTONUP, 0, MAKELPARAM(x, y));
        };
        const auto eventIs = [&](UINT event, int index) {
            return reinterpret_cast<UINT_PTR>(GetPropW(host, L"67tTestEvent")) == event &&
                reinterpret_cast<UINT_PTR>(GetPropW(host, L"67tTestIndex")) == static_cast<UINT_PTR>(index + 1);
        };
        click(sidebarWidth / 2, row * 2 + row / 2);
        h.check(eventIs(tabbar_events::kSelect, 1), L"quake: vertical tabs select by row");
        click(sidebarWidth - theme::Scale(15, DpiOfWindow(host)), row + row / 2);
        h.check(eventIs(tabbar_events::kClose, 0), L"quake: vertical tab close button");
        tabs.layout(0, 0, sidebarWidth + 50, sidebarHeight);
        click(sidebarWidth + 50 - theme::Scale(15, DpiOfWindow(host)), row + row / 2);
        h.check(eventIs(tabbar_events::kClose, 0), L"quake: sidebar resizing moves close hit area");
        tabs.layout(0, 0, sidebarWidth, sidebarHeight);
        SendMessageW(tabs.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(sidebarWidth / 2, row + row / 2));
        SendMessageW(tabs.hwnd(), WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(sidebarWidth / 2, row * 3 + row / 2));
        SendMessageW(tabs.hwnd(), WM_LBUTTONUP, 0, MAKELPARAM(sidebarWidth / 2, row * 3 + row / 2));
        h.check(eventIs(tabbar_events::kReorder, 0) &&
                reinterpret_cast<UINT_PTR>(GetPropW(host, L"67tTestTarget")) == 3,
                L"quake: vertical drag reorders by row");
        click(sidebarWidth - theme::Scale(17, DpiOfWindow(host)), row / 2);
        h.check(eventIs(tabbar_events::kNew, 0), L"quake: sidebar plus stays at top right");
        click(theme::Scale(16, DpiOfWindow(host)), row / 2);
        h.check(eventIs(tabbar_events::kMenu, 0), L"quake: sidebar burger stays at top left");
        tabs.setTabs(sidebarTabs, 19);
        click(sidebarWidth / 2, sidebarHeight - row / 2);
        h.check(eventIs(tabbar_events::kSelect, 19), L"quake: sidebar scrolls active tab into view");
        tabs.setVertical(false);
        tabs.layout(0, 0, 1200, row);
        tabs.setTabs(std::vector<TabVisual>(2), 0);
        click(theme::Scale(60, DpiOfWindow(host)), row / 2);
        h.check(eventIs(tabbar_events::kSelect, 0), L"quake: leaving sidebar restores horizontal tabs");
        RemovePropW(host, L"67tTestEvent");
        RemovePropW(host, L"67tTestIndex");
        RemovePropW(host, L"67tTestTarget");
        const int columns = view.columns();
        const int rows = view.rows();
        // Model the transient minimized rectangle without showing a window.
        const LONG_PTR style = GetWindowLongPtrW(host, GWL_STYLE);
        SetWindowLongPtrW(host, GWL_STYLE, style | WS_MINIMIZE);
        view.layout(0, 28, 160, 1);
        h.check(view.columns() == columns && view.rows() == rows,
                L"view: minimized parent keeps terminal dimensions");
        SetWindowLongPtrW(host, GWL_STYLE, style);
        view.layout(0, 28, 1200, 724);
        view.layout(0, 28, 0, 0);
        h.check(view.columns() == columns && view.rows() == rows,
                L"view: empty layout keeps terminal dimensions");
        view.layout(0, 28, 1200, 724);
        // A single press and drag must start a native selection.
        const int px = 20;
        const int py = 20;
        SendMessageW(view.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(px, py));
        SendMessageW(view.hwnd(), WM_MOUSEMOVE, MK_LBUTTON,
                     MAKELPARAM(px + view.cellWidth() * 5, py));
        SendMessageW(view.hwnd(), WM_LBUTTONUP, 0,
                     MAKELPARAM(px + view.cellWidth() * 5, py));
        h.check(view.hasSelection(), L"view: single press drag selects text");
        DestroyWindow(host);
    }
}

}  // namespace

int RunSelfTest(const std::wstring& logPath) {
    Harness harness;
    harness.line(L"67t self-test");
    harness.line(L"ConPTY: " + std::wstring(PtySession::available() ? L"yes" : L"no"));

    TestCli(harness);
    TestUnicode(harness);
    TestScreen(harness);
    TestInput(harness);
    TestSchedules(harness);
    TestPty(harness);
    TestWin32Input(harness);
    TestSearch(harness);
    TestShellIntegration(harness);
    TestStartupComponents(harness);

    harness.summary();
    WriteLog(logPath, harness.text);
    OutputDebugStringW(harness.text.c_str());
    return harness.failed == 0 ? 0 : 1;
}

int RunBench(int lines, const std::wstring& logPath) {
    Harness output;
    lines = std::max(1, lines);
    vt::Terminal terminal(120, 40, 10000);

    std::string data;
    data.reserve(static_cast<size_t>(lines) * 96);
    for (int i = 0; i < lines; ++i) {
        data += "\x1b[38;5;" + std::to_string(16 + (i % 200)) + "m" + std::to_string(i) +
                " \x1b[1mbold\x1b[0m \xE4\xB8\x96\xE7\x95\x8C caf\xC3\xA9\r\n";
    }

    const auto feedStart = std::chrono::steady_clock::now();
    terminal.feed(data);
    const auto feedEnd = std::chrono::steady_clock::now();
    const double feedMs = std::chrono::duration<double, std::milli>(feedEnd - feedStart).count();

    const auto resizeStart = std::chrono::steady_clock::now();
    terminal.resize(100, 30);
    terminal.resize(140, 45);
    terminal.resize(120, 40);
    const auto resizeEnd = std::chrono::steady_clock::now();
    const double resizeMs = std::chrono::duration<double, std::milli>(resizeEnd - resizeStart).count();

    output.line(L"67t bench");
    output.line(L"lines=" + std::to_wstring(lines));
    output.line(L"bytes=" + std::to_wstring(data.size()));
    output.line(L"feed_ms=" + std::to_wstring(feedMs));
    output.line(L"ms_per_1k_lines=" + std::to_wstring(feedMs * 1000.0 / lines));
    output.line(L"resize_ms=" + std::to_wstring(resizeMs));
    output.line(L"scrollback=" + std::to_wstring(terminal.maxScrollOffset()));
    output.line(L"rss_bytes=" + std::to_wstring(ProcessRssBytes()));
    output.line(L"summary bench lines=" + std::to_wstring(lines));
    WriteLog(logPath, output.text);
    OutputDebugStringW(output.text.c_str());
    return 0;
}

int RunStartupBench(const std::wstring& logPath) {
    Harness output;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = HiddenHostProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"67tStartupHost";
    RegisterClassExW(&wc);

    const ULONGLONG start = GetTickCount64();
    HWND host = CreateWindowExW(0, L"67tStartupHost", L"", WS_POPUP | WS_CLIPCHILDREN, 0, 0, 1200,
                                780, nullptr, nullptr, wc.hInstance, nullptr);
    MenuBar menu;
    TabBar tabs;
    TerminalView view;
    const bool ok = host && menu.create(host, wc.hInstance) && tabs.create(host, wc.hInstance) &&
                    view.create(host, wc.hInstance);
    menu.layout(0, 0, 1200, 28);
    tabs.layout(0, 0, 1200, 28);
    view.layout(0, 28, 1200, 724);
    const ULONGLONG elapsed = GetTickCount64() - start;

    output.line(L"67t startup bench");
    output.line(L"ok=" + std::wstring(ok ? L"1" : L"0"));
    output.line(L"startup_ms=" + std::to_wstring(elapsed));
    output.line(L"rss_bytes=" + std::to_wstring(ProcessRssBytes()));
    output.line(L"summary startup");
    WriteLog(logPath, output.text);
    if (host) {
        DestroyWindow(host);
    }
    return ok ? 0 : 1;
}
