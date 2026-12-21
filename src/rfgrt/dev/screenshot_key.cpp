#include "dev/screenshot_key.h"

#include <windows.h>

#include <cwchar>
#include <string>
#include <vector>

#include "core/config.h"
#include "core/log.h"
#include "core/session.h"
#include "harness/screenshot.h"

namespace screenshot_key {
namespace {

int g_key = 0;
std::wstring g_folder;
std::vector<double> g_test_at;
size_t g_test_next = 0;
bool g_was_down = false;

bool focused() {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

// The folder, with its parents as needed.
bool make_folder(const std::wstring& dir) {
    if (dir.empty()) return false;
    const DWORD a = GetFileAttributesW(dir.c_str());
    if (a != INVALID_FILE_ATTRIBUTES) return (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
    const size_t cut = dir.find_last_of(L"\\/");
    if (cut != std::wstring::npos && cut > 0 && dir[cut - 1] != L':') make_folder(dir.substr(0, cut));
    return CreateDirectoryW(dir.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS;
}

// The next presented frame, into the folder (harness/screenshot.h request_full: the log names the file once written).
void take() {
    if (!make_folder(g_folder)) {
        LOG("screenshot key: the folder %ls cannot be made: no picture", g_folder.c_str());
        return;
    }
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t name[64];
    swprintf(name, 64, L"\\rfg_%04u-%02u-%02u_%02u-%02u-%02u-%03u.png", unsigned(t.wYear), unsigned(t.wMonth),
             unsigned(t.wDay), unsigned(t.wHour), unsigned(t.wMinute), unsigned(t.wSecond), unsigned(t.wMilliseconds));
    screenshot::request_full(g_folder + name);
}

// At the end of every frame (the simulation thread), on any screen.
void on_frame(int) {
    const bool down = g_key && focused() && (GetAsyncKeyState(g_key) & 0x8000) != 0;
    if (down && !g_was_down) take();
    g_was_down = down;
    if (g_test_next < g_test_at.size()) {
        const double t = session::gameplay_seconds();
        if (t >= 0 && t >= g_test_at[g_test_next]) {
            ++g_test_next;
            LOG("screenshot key test at %.1f s of gameplay: as if the key were pressed", t);
            take();
        }
    }
}

}  // namespace

bool install(const Config& cfg) {
    if (cfg.screenshot_key <= 0 && cfg.test_screenshot_key_at.empty()) return true;
    g_key = cfg.screenshot_key;
    g_test_at = cfg.test_screenshot_key_at;
    if (!cfg.screenshot_folder.empty()) {
        g_folder = cfg.screenshot_folder;
    } else if (!g_test_at.empty()) {
        g_folder = session::run_dir() + L"\\screenshots";
    } else {
        wchar_t exe[MAX_PATH];
        const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
        const std::wstring path(exe, n);
        g_folder = path.substr(0, path.find_last_of(L"\\/")) + L"\\screenshots";
    }
    while (g_folder.size() > 3 && (g_folder.back() == L'\\' || g_folder.back() == L'/')) g_folder.pop_back();
    if (!screenshot::install()) return false;
    session::add_frame_callback(&on_frame);
    LOG("screenshot key: virtual key %d saves the frame on screen, full size, into %ls", g_key, g_folder.c_str());
    return true;
}

}  // namespace screenshot_key
