#include "startup.h"

#include <windows.h>
#include <vector>

#include "util.h"

namespace startup {
namespace {
constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kValue[] = L"67t";
}

bool Enabled() {
    DWORD bytes = 0;
    return RegGetValueW(HKEY_CURRENT_USER, kRunKey, kValue, RRF_RT_REG_SZ,
                        nullptr, nullptr, &bytes) == ERROR_SUCCESS && bytes > sizeof(wchar_t);
}

bool SetEnabled(bool enabled, std::wstring& error) {
    LSTATUS status = ERROR_SUCCESS;
    if (enabled) {
        std::vector<wchar_t> path(32768);
        const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (!length || length >= path.size()) {
            error = GetErrorText(L"Cannot determine the 67t executable path for Windows startup",
                                  length ? ERROR_INSUFFICIENT_BUFFER : GetLastError());
            return false;
        }
        const std::wstring command = L"\"" + std::wstring(path.data(), length) + L"\"";
        // Windows limits Run commands to 260 characters.
        if (command.size() > 260) {
            error = GetErrorText(L"Cannot start " + command + L" at sign-in", ERROR_FILENAME_EXCED_RANGE);
            return false;
        }
        HKEY key = nullptr;
        status = RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0,
                                 KEY_SET_VALUE, nullptr, &key, nullptr);
        if (status == ERROR_SUCCESS) {
            status = RegSetValueExW(key, kValue, 0, REG_SZ,
                reinterpret_cast<const BYTE*>(command.c_str()),
                static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
            RegCloseKey(key);
        }
    } else {
        status = RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kValue);
        if (status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND) status = ERROR_SUCCESS;
    }
    if (status != ERROR_SUCCESS) {
        error = GetErrorText(std::wstring(L"Cannot update HKCU\\") + kRunKey + L"\\" + kValue, status);
        return false;
    }
    return true;
}
}  // namespace startup
