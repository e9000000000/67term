#pragma once
#include <windows.h>
#include <functional>
#include <string>
#include <vector>

namespace schedule {
enum ControlId { List = 101, Name, Command, Directory, Repeat, Date, Time, Enabled,
                 New, Save, Delete, Run, Close };
struct Job {
    std::wstring name, command, directory;
    bool daily = false;
    bool enabled = true;
    unsigned long long next = 0; // Local wall-clock FILETIME, minute precision.
};
unsigned long long Stamp(const SYSTEMTIME& time);
SYSTEMTIME LocalNow();
void Advance(Job& job, unsigned long long now);
std::string Serialize(const std::vector<Job>& jobs);
bool Parse(const std::string& data, std::vector<Job>& jobs);
std::wstring ShellCommand(const std::wstring& command);

class Manager {
public:
    ~Manager();
    void init(HWND owner, std::function<void(const Job&)> run, const std::wstring& storagePath = {});
    void show(bool visible = true);
    HWND hwnd() const { return hwnd_; }
    void tick();
    bool message(MSG& message);
private:
    static LRESULT CALLBACK Proc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
    LRESULT handle(UINT message, WPARAM wParam, LPARAM lParam);
    bool load();
    bool save();
    void refresh(int selected = -1);
    void edit(int selected);
    bool readEditor(Job& job);
    void createControls();
    HWND owner_ = nullptr, hwnd_ = nullptr;
    HANDLE mutex_ = nullptr;
    HFONT font_ = nullptr;
    HBRUSH brush_ = nullptr, inputBrush_ = nullptr;
    std::vector<Job> jobs_;
    int selected_ = -1;
    std::string editorSnapshot_;
    std::wstring path_;
    bool loadErrorShown_ = false;
    std::function<void(const Job&)> run_;
};
} // namespace schedule
