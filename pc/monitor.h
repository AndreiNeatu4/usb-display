// Switches the virtual monitor on and off, so no window can be stranded on it while the tablet is away. Needs no admin rights.
#pragma once
#include <windows.h>
#include <string>
#include <mutex>
#include <algorithm>
#include <vector>
#include <cstdio>
namespace vmon {
#ifdef DEV
static const wchar_t KEY[] = L"Software\\USB Display Dev";
#else
static const wchar_t KEY[] = L"Software\\USB Display";
#endif
static std::mutex lock; static bool closing = false, hidden = false;
struct Dev { std::wstring name; bool on = false; };
inline Dev find() {
    Dev best; int score = 0; DISPLAY_DEVICEW d{ sizeof d };
    for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &d, 0); i++) { if (!wcsstr(d.DeviceString, L"Virtual Display Driver")) continue; bool on = d.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP; DISPLAY_DEVICEW m{ sizeof m }; int s = on ? 3 : EnumDisplayDevicesW(d.DeviceName, 0, &m, 0) ? 2 : 1; if (s > score) { score = s; best = { d.DeviceName, on }; } }
    return best;
}
inline bool attached(const std::wstring& name) { DISPLAY_DEVICEW d{ sizeof d }; for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &d, 0); i++) if (name == d.DeviceName) return d.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP; return false; }
// When Windows duplicates the virtual monitor with a real one, it vanishes from the normal monitor list but keeps an active display path
// at the same desktop position as its partner (only visible to queries that are aware of virtual modes). Returns the partner's device name, or an empty string when the desktop is not duplicated.
inline std::wstring partner() {
    std::vector<DISPLAYCONFIG_PATH_INFO> p; std::vector<DISPLAYCONFIG_MODE_INFO> m; LONG r; UINT32 np = 0, nm = 0;
    do { const UINT32 f = QDC_ONLY_ACTIVE_PATHS | QDC_VIRTUAL_MODE_AWARE; if (GetDisplayConfigBufferSizes(f, &np, &nm)) return L""; p.resize(np); m.resize(nm); r = QueryDisplayConfig(f, &np, p.data(), &nm, m.data(), nullptr); } while (r == ERROR_INSUFFICIENT_BUFFER);
    if (r) return L""; Dev v = find(); if (v.name.empty() || v.on) return L"";
    struct Source { std::wstring name; POINTL at; }; std::vector<Source> all; const Source* mine = nullptr;
    for (UINT32 i = 0; i < np; i++) {
        auto& s = p[i].sourceInfo; UINT32 k = s.sourceModeInfoIdx; if (k >= nm || m[k].infoType != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) continue;
        DISPLAYCONFIG_SOURCE_DEVICE_NAME n{}; n.header = { DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof n, s.adapterId, s.id }; if (!DisplayConfigGetDeviceInfo(&n.header)) all.push_back({ n.viewGdiDeviceName, m[k].sourceMode.position });
    }
    for (auto& s : all) if (s.name == v.name) mine = &s;
    if (mine) for (auto& s : all) if (s.name != v.name && s.at.x == mine->at.x && s.at.y == mine->at.y && attached(s.name)) return s.name; // With three duplicated screens, only one is attached.
    return L"";
}
// The helper service enables or disables the whole device, which also removes it from Windows' display settings.
inline bool helper(DWORD code, const wchar_t* name = L"USBDisplayHelper") {
    SC_HANDLE m = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT), v = m ? OpenServiceW(m, name, SERVICE_QUERY_STATUS | SERVICE_START | SERVICE_USER_DEFINED_CONTROL) : nullptr; bool ok = false; SERVICE_STATUS st{};
    if (v) { QueryServiceStatus(v, &st); if (code && st.dwCurrentState != SERVICE_RUNNING) { StartServiceW(v, 0, nullptr); for (int i = 0; i < 30 && st.dwCurrentState != SERVICE_RUNNING; i++) { Sleep(100); QueryServiceStatus(v, &st); } } ok = !code || ControlService(v, code, &st); if (!ok) printf("helper service error %lu\n", GetLastError()); CloseServiceHandle(v); }
    if (m) CloseServiceHandle(m); return ok;
}
// 130 pauses and 131 resumes Windows' search for other Wi-Fi networks. Development builds use their own service, so the installed one stays as it is.
#ifdef DEV
inline bool wifiHelper(DWORD code) { return helper(code, L"USBDisplayHelperDev"); }
#else
inline bool wifiHelper(DWORD code) { return helper(code); }
#endif
inline LONG apply(const std::wstring& n, int x, int y, int w, int h, int hz) {
    DEVMODEW m{}; m.dmSize = sizeof m; m.dmFields = DM_POSITION | DM_PELSWIDTH | DM_PELSHEIGHT; m.dmPosition = { x, y }; m.dmPelsWidth = w; m.dmPelsHeight = h; if (w) { m.dmFields |= DM_DISPLAYFREQUENCY | DM_BITSPERPEL; m.dmDisplayFrequency = hz; m.dmBitsPerPel = 32; }
    LONG r = ChangeDisplaySettingsExW(n.c_str(), &m, nullptr, CDS_UPDATEREGISTRY | CDS_NORESET, nullptr); return r == DISP_CHANGE_SUCCESSFUL ? ChangeDisplaySettingsExW(nullptr, nullptr, nullptr, 0, nullptr) : r;
}
inline DWORD get(const wchar_t* n, DWORD def) { DWORD v = def, c = sizeof v; RegGetValueW(HKEY_CURRENT_USER, KEY, n, RRF_RT_REG_DWORD, nullptr, &v, &c); return v; }
inline void off(bool final = false) {
    std::lock_guard<std::mutex> l(lock); closing |= final; Dev d = find();
    if (!d.on) { if (!d.name.empty() && !hidden) { hidden = true; if (helper(0)) printf("removing the switched-off monitor: %d\n", helper(129)); } return; } DEVMODEW m{}; m.dmSize = sizeof m;
    if (EnumDisplaySettingsExW(d.name.c_str(), ENUM_CURRENT_SETTINGS, &m, 0)) { HKEY k; if (!RegCreateKeyExW(HKEY_CURRENT_USER, KEY, 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr)) { auto set = [&](const wchar_t* n, DWORD v) { RegSetValueExW(k, n, 0, REG_DWORD, (BYTE*)&v, 4); }; set(L"X", m.dmPosition.x); set(L"Y", m.dmPosition.y); set(L"Width", m.dmPelsWidth); set(L"Height", m.dmPelsHeight); set(L"Hz", m.dmDisplayFrequency); RegCloseKey(k); } }
    if (helper(129)) { for (int i = 0; i < 80 && find().on; i++) Sleep(100); printf("virtual monitor removed: %d\n", !find().on); if (!find().on) return; }
    LONG r = apply(d.name, 0, 0, 0, 0, 0); for (int i = 0; i < 20 && find().on; i++) Sleep(100); printf("virtual monitor off: %ld, still on: %d\n", r, find().on);
}
inline bool expected() { return helper(0) || !find().name.empty(); }
// Returns true once the monitor is part of the desktop.
inline bool on() {
    std::lock_guard<std::mutex> l(lock); if (closing) return false; hidden = false; Dev d = find();
    static HANDLE active = CreateMutexW(nullptr, FALSE, L"Global\\UsbDisplayActive"); // Tells the helper that the monitor is in use.
    if (!d.on && !partner().empty()) return true; // Duplicated: leave the user's choice alone.
    if (!d.on && helper(128)) { for (int i = 0; i < 100 && find().name.empty(); i++) Sleep(100); for (int i = 0; i < 15 && !find().on && partner().empty(); i++) Sleep(100); d = find(); printf("virtual monitor added: present %d, active %d\n", !d.name.empty(), d.on); }
    if (d.name.empty()) return false; if (d.on) return true;
    if (std::wstring p = partner(); !p.empty()) { printf("virtual monitor duplicates %ls\n", p.c_str()); Sleep(300); return true; }
    int right = GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN); LONG r = apply(d.name, (int)get(L"X", right), (int)get(L"Y", 0), get(L"Width", 2560), get(L"Height", 1600), get(L"Hz", 60));
    if (r != DISP_CHANGE_SUCCESSFUL || !find().on) { printf("virtual monitor: direct switch gave %ld, extending the desktop instead\n", r); SetDisplayConfig(0, nullptr, 0, nullptr, SDC_APPLY | SDC_TOPOLOGY_EXTEND); }
    for (int i = 0; i < 30 && !find().on; i++) Sleep(100); bool ok = find().on; printf("virtual monitor on: %d\n", ok); if (ok) Sleep(300); return ok;
}
// Test aid: puts a window on the virtual monitor, switches the monitor off and on, and reports where the window went.
inline int test() {
    auto show = [](const char* t, HWND w) { MSG m; for (int i = 0; i < 100; i++) { while (PeekMessage(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessage(&m); Sleep(10); } RECT r; GetWindowRect(w, &r); MONITORINFOEXW mi{}; mi.cbSize = sizeof mi; HMONITOR h = MonitorFromWindow(w, MONITOR_DEFAULTTONULL); if (h) GetMonitorInfoW(h, &mi); printf("%s: window at %ld,%ld on %ls; %d monitors\n", t, r.left, r.top, h ? mi.szDevice : L"NO MONITOR", GetSystemMetrics(SM_CMONITORS)); };
    auto mode = [] { Dev d = find(); DEVMODEW m{}; m.dmSize = sizeof m; EnumDisplaySettingsExW(d.name.c_str(), ENUM_CURRENT_SETTINGS, &m, 0); printf("   %ls on=%d %lux%lu@%lu at %ld,%ld\n", d.name.c_str(), d.on, m.dmPelsWidth, m.dmPelsHeight, m.dmDisplayFrequency, m.dmPosition.x, m.dmPosition.y); return m; };
    DEVMODEW m = mode(); HWND w = CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"USB Display test", WS_OVERLAPPEDWINDOW, m.dmPosition.x + 400, m.dmPosition.y + 300, 500, 300, nullptr, nullptr, nullptr, nullptr); ShowWindow(w, SW_SHOWNOACTIVATE);
    show("before", w); off(); show("monitor off", w); on(); mode(); show("monitor on again", w); DestroyWindow(w); return 0;
}
}
