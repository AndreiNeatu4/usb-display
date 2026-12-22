// "Start with Windows" for the current user, through the standard Run key. Needs no admin rights.
#pragma once
#include <windows.h>
#include <string>
#include <cstdio>
namespace autostart {
static const wchar_t RUN[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", APPROVED[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
inline std::wstring command() { wchar_t p[1024]; GetModuleFileNameW(nullptr, p, 1024); return L"\"" + std::wstring(p) + L"\""; }
inline bool enabled(const wchar_t* name) {
    wchar_t v[1100]{}; DWORD n = sizeof v; if (RegGetValueW(HKEY_CURRENT_USER, RUN, name, RRF_RT_REG_SZ, nullptr, v, &n) || _wcsicmp(v, command().c_str())) return false;
    // Task Manager and Settings switch an entry off by storing an odd first byte here.
    BYTE a[64]{}; n = sizeof a; return RegGetValueW(HKEY_CURRENT_USER, APPROVED, name, RRF_RT_REG_BINARY, nullptr, a, &n) || !(a[0] & 1);
}
inline bool set(const wchar_t* name, bool on) {
    LONG r; std::wstring c = command(); RegDeleteKeyValueW(HKEY_CURRENT_USER, APPROVED, name);
    if (on) r = RegSetKeyValueW(HKEY_CURRENT_USER, RUN, name, REG_SZ, c.c_str(), (DWORD)(c.size() + 1) * 2); else { r = RegDeleteKeyValueW(HKEY_CURRENT_USER, RUN, name); if (r == ERROR_FILE_NOT_FOUND) r = 0; }
    printf("start with Windows %s: %ld\n", on ? "on" : "off", r); return !r;
}
#ifdef DEV
// Test aid: uses its own entry name and removes it afterwards.
inline int test() {
    const wchar_t N[] = L"USB Display autostart test"; int bad = 0; auto expect = [&](const char* what, bool got, bool want) { printf("%s: %s\n", what, got == want ? "ok" : "WRONG"); bad += got != want; };
    expect("off at first", enabled(N), false); set(N, true); expect("on after switching on", enabled(N), true);
    BYTE d[12]{ 3 }; RegSetKeyValueW(HKEY_CURRENT_USER, APPROVED, N, REG_BINARY, d, sizeof d); expect("off when disabled in Task Manager", enabled(N), false);
    set(N, true); expect("on again from the menu", enabled(N), true);
    RegSetKeyValueW(HKEY_CURRENT_USER, RUN, N, REG_SZ, L"\"C:\\old\\x.exe\"", 28); expect("off when it points to another copy", enabled(N), false);
    set(N, false); expect("off after switching off", enabled(N), false); expect("switching off twice is fine", set(N, false), true); return bad;
}
#endif
}
