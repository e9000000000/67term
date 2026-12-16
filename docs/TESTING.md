# 67t — Testing

## Headless

```powershell
.\build.bat
powershell -NoProfile -ExecutionPolicy Bypass -File tests\run-selftest.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File tests\run-bench.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File tests\run-startup.ps1
```

The self-test creates no visible window. It writes `build\selftest.log` and exits
non-zero on a failure. Current check count with OpenConsole installed: **157** (`summary passed=157 failed=0`).

Coverage:

- CLI option parsing and unknown-option errors
- UTF-8 encode/decode, wide and combining character widths
- emoji (astral) cells, VS16 promotion, modifiers, zero-width marks on wide lead cells
- explicit symbol/CJK font fallback coverage for tofu-prone code points
- interface-font changes grow the tab bar and menu chrome instead of clipping
- screen print, CR/LF, CUP, erase, SGR indexed/truecolor/attributes, wide cells
- OSC title, OSC 7 directory, device attributes, cursor position report
- bracketed paste, application cursor keys, mouse modes, alternate screen
- scrollback growth/limit/offset, resize, split CSI sequences, invalid UTF-8
- minimized/empty layouts preserve tab dimensions; narrowing preserves scrollback text and wide cells
- DECALN, save/restore cursor, REP, tab stops, scroll region
- key encoding (arrows, modifiers, function keys, Shift+Tab), Win32 input records
- SGR/legacy mouse encoding and paste newline normalization
- real ConPTY: spawn, output, `TERM` environment, resize, child exit
- process current directory read from a live shell's PEB
- PowerShell OSC 7 integration: initial directory and following `cd`
- scrollback search (case-insensitive and case-sensitive) and absolute buffer rows
- live PowerShell: Win32 input mode, Ctrl+Backspace, emoji input and the
  replacement-glyph follow-up Backspace
- hidden chrome construction timing

The PTY checks start `cmd.exe` inside a real pseudo console; no shell output is
scraped from a redirected console.

## Benchmarks

`--bench [lines]` builds colored, wide-character output and feeds it to the VT
engine, then measures a resize cycle and process RSS.

`--bench-startup` creates a hidden host window plus the burger/tab strip and
terminal view, and reports construction time and RSS.

Reference numbers (this machine, release build):

| Metric | Value |
|---|---|
| EXE | 566,784 bytes |
| 10,000 lines parse + store | 18.5 ms |
| Resize cycle (100x30 → 140x45 → 120x40) | 5.9 ms |
| RSS with 10k scrollback lines | ~50 MB |
| Hidden chrome construction | < 1 ms |

## Manual smoke

- Launch: prompt appears in under a second; title and tab show the shell.
- Type `echo hello`, arrows, backspace, `Ctrl+C`, `Ctrl+Backspace`, `Ctrl+Delete`;
  run `git status` for color.
- Run a long command (`dir -Recurse C:\Windows`) and wheel/Shift+PageUp.
- Select text, `Ctrl+Shift+C`, paste into another app, `Ctrl+Shift+V` back.
- Select text, then wheel/Shift+PageUp: the highlight must stay on the same
  lines, not move with the viewport.
- `Ctrl+Shift+F`, type a word that exists in scrollback: all matches highlight,
  Enter/Shift+Enter jump between them, Esc returns focus to the shell.
- `Ctrl+Shift+T` twice, switch with `Ctrl+Tab`, drag tabs, middle-click/close.
- Type `exit`: the tab closes automatically; other tabs stay open. Exiting the
  last tab closes the window. A shell startup failure stays visible for diagnosis
  and `Ctrl+Shift+R` retries it.
- Quake Mode: with 67t running, press Win+backtick from another application.
  The current 67t window slides down into the top half of the mouse's monitor,
  with a left tab sidebar. Press again while focused to hide it; press again
  to restore the same session. With another app focused, the shortcut summons
  67t instead of hiding it. Check a second monitor and mixed DPI, minimize/hide,
  tray restore, disabled Windows animations, and display disconnection. F11
  restores the original window size, position, maximized state and tabs. Normal
  window placement must survive closing in Quake Mode. View > Quake Mode also
  toggles the mode; the terminal context menu also offers it.
  If Windows Terminal owns Win+backtick, this menu action explains the conflict;
  close the conflicting app and retry. Closing the final tab still exits 67t.
  Repeat with English and Russian keyboard layouts. Win+the physical grave key
  must not type text into the shell; holding it must toggle only once, and plain
  grave without Win must still type normally. With a global shortcut conflict,
  the shortcut still works locally inside the focused 67t window.
  Drag the bottom and side edges to resize the dropdown; it stays anchored at
  the top and centers horizontally after resizing. Drag the divider to the right
  of the tab sidebar to change its width. Hide/show and restart 67t: both sizes
  must persist independently of normal window placement. Show and hide each take
  200 ms; rapidly toggling midway reverses the animation without typing into
  the shell. Disabled Windows animations switch instantly. Check tab selection,
  close buttons, scrolling long tab lists and vertical drag reordering. The
  burger sits at the top left and plus at the top right of the sidebar, on the
  same row. No native light frame or caption should appear, including after
  focus changes, OSC title updates, resizing, or dropdown animations.
- Resize the window and run `mode con` / `$Host.UI.RawUI.WindowSize`; check the
  reported size.
- File > Start with Windows: enabling checks the item and writes a quoted path
  to the current EXE at HKCU\Software\Microsoft\Windows\CurrentVersion\Run\67t.
  Reopening 67t preserves the check; signing in starts it. Disabling removes
  only that value and clears the check. Test a path with spaces. No elevation
  is required, and the feature is off until explicitly enabled.
- File > Scheduled Commands: a separate dark native window opens. Add a named
  multiline PowerShell command, optional working directory, Once or Every day,
  a date/start date and local HH:mm. Save, reopen, edit, disable and delete it.
  Run now opens a new named tab immediately; the command's output and standard
  PowerShell prompt stay available afterward, including after command errors.
  Schedule a one-time command for the next minute, and verify exactly one tab
  opens and the job becomes disabled. Repeat with a daily command and verify it
  advances to tomorrow. Keep two terminal windows open: the job must run once.
  Sleep past a due time, resume, and check one catch-up run. Close/restart 67t
  after a due time: one overdue run should happen. The editor explains that
  schedules require 67t to be running. Test Unicode, quotes, multiline scripts,
  paths with spaces, conflicting editors, and both normal and dropdown windows.
  Headless coverage exercises the real editor against an isolated temporary
  file, duplicate-run prevention, time advancement, persistence and a real
  ConPTY command followed by interactive PowerShell input.
- Run a mouse-aware program if available (`more`, `vim`), verify clicks/wheel.
- DPI 125/150/200%: font and grid stay aligned; F11 toggles full screen.
- `View > Interface Font...` (`Ctrl+Shift+U`): pick a larger font and confirm the
  tab strip and popup menus grow, stay readable, and persist across restarts.
  The terminal font and grid must be unchanged.
- Drop a folder on the window: a new tab opens there.
- Close the app and relaunch: size/position and settings restore.
- Close a tab while a long-running process is active; no orphan child remains.
- With a window open, launch `67t.exe` again: it exits and adds a tab to the
  running window. `67t.exe --cwd C:\Windows` opens the tab there, and
  `--shell cmd.exe` starts cmd in that tab. `--new-window` creates a second
  window instead. Close every window and launch again: a fresh primary starts.
- In a tab, `cd C:\Windows`, then use the plus button, `Ctrl+Shift+T`, and
  Duplicate Tab: each new tab must start in `C:\Windows` (this works without
  OSC 7 shell integration).
- Print or paste emoji (`🚀`, `✅`, `❤️`) and press Backspace: the emoji must
  render as one wide glyph, not two, and must disappear without leaving a
  replacement square.
- Default terminal: burger menu → **Make 67t the Default Terminal**, then launch
  `cmd.exe` from the Run dialog. It must open in a 67t tab (title `cmd`), show the
  prompt, echo typed commands, and close without leaving a 67t process behind.
- While that tab is open, confirm `Get-CimInstance Win32_Process` shows
  `OpenConsole.exe -Embedding` and `conhost.exe` under the client, and that
  `67t.exe -Embedding` has the terminal window.
- Burger menu → **Restore Previous Default Terminal** (or
  `67t.exe --restore-default-terminal --log build\restore.log`); verify
  `HKCU\Console\%%Startup` returns to the previous values.
- If Windows Terminal is not installed, **Make 67t the Default Terminal** must
  show a clear error instead of leaving the setting half-applied.

Mouse selection and TUI colors: restart Codex, then press once and drag across
output to select it. Moving the mouse without a button held must not extend the
selection. Double-click selects a word. Hold Shift to force terminal selection
in mouse-reporting apps. Compare muted output and the input box with Windows
Terminal. With Windows Terminal installed, normal tabs use its OpenConsole host
so foreground/background queries reach 67t; the headless suite tests a live
query and response through the host, not just the parser.

Resize/minimize regression: open several tabs, print long lines (including CJK),
then minimize and restore the window repeatedly while a background tab produces
output. Switch through every tab: the full-size screen must remain usable.
Scroll up, narrow the window and widen it again: the right side of stored history
must return intact. An empty/minimized layout must not resize the shell to a tiny
grid. Previously truncated history cannot be reconstructed by this fix.
# Minimize to tray

- Enable **View > Minimize to Tray** in the burger menu, then minimize the window.
  The taskbar button disappears and a 67t notification-area icon appears; shells keep running.
- Click the icon to restore the window. Repeat from a maximized window and check it restores maximized.
- Right-click the icon and check **Restore** and **Exit**. Exit must close the shells and remove the icon.
- While hidden, launch 67t again: the window restores with the new tab.
- Restart Explorer while hidden: the tray icon returns and can restore the window.
- Restart 67t and check the option is remembered. Disable it and check normal taskbar minimization.
