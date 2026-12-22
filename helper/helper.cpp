// USB Display helper service. Runs as SYSTEM and does exactly one thing: enables or disables the virtual monitor device.
// It takes no input besides two service control codes, so ordinary users can switch the monitor but nothing else.
#include <windows.h>
#include <setupapi.h>
#include <string>
static const wchar_t NAME[] = L"USBDisplayHelper", HWID[] = L"Root\\MttVDD"; enum { MONITOR_ON = 128, MONITOR_OFF = 129 };
static const GUID DISPLAY_CLASS = { 0x4d36e968, 0xe325, 0x11ce, { 0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18 } };
static SERVICE_STATUS_HANDLE g_h; static HANDLE g_wake; static volatile LONG g_want = -1, g_stop = 0;
static void report(DWORD state) { SERVICE_STATUS s{ SERVICE_WIN32_OWN_PROCESS, state, state == SERVICE_RUNNING ? (DWORD)(SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN) : 0 }; SetServiceStatus(g_h, &s); }
static void event(const wchar_t* t) { HANDLE e = RegisterEventSourceW(nullptr, NAME); if (e) { ReportEventW(e, EVENTLOG_WARNING_TYPE, 0, 1, nullptr, 1, 0, &t, nullptr); DeregisterEventSource(e); } }
static void setMonitor(bool on) {
    HDEVINFO s = SetupDiGetClassDevsW(&DISPLAY_CLASS, nullptr, nullptr, DIGCF_PRESENT); SP_DEVINFO_DATA d{ sizeof d };
    for (DWORD i = 0; SetupDiEnumDeviceInfo(s, i, &d); i++) {
        wchar_t id[512]{}; if (!SetupDiGetDeviceRegistryPropertyW(s, &d, SPDRP_HARDWAREID, nullptr, (BYTE*)id, sizeof id - 4, nullptr) || _wcsicmp(id, HWID)) continue;
        SP_PROPCHANGE_PARAMS p{}; p.ClassInstallHeader = { sizeof(SP_CLASSINSTALL_HEADER), DIF_PROPERTYCHANGE }; p.StateChange = on ? DICS_ENABLE : DICS_DISABLE; p.Scope = DICS_FLAG_GLOBAL;
        if (!SetupDiSetClassInstallParamsW(s, &d, &p.ClassInstallHeader, sizeof p) || !SetupDiCallClassInstaller(DIF_PROPERTYCHANGE, s, &d)) event((std::wstring(on ? L"Enabling" : L"Disabling") + L" the virtual monitor failed: " + std::to_wstring(GetLastError())).c_str());
    }
    SetupDiDestroyDeviceInfoList(s);
}
static DWORD WINAPI handler(DWORD c, DWORD, void*, void*) {
    if (c == MONITOR_ON || c == MONITOR_OFF) { InterlockedExchange(&g_want, c == MONITOR_ON); SetEvent(g_wake); return NO_ERROR; }
    if (c == SERVICE_CONTROL_STOP || c == SERVICE_CONTROL_SHUTDOWN) { g_stop = 1; SetEvent(g_wake); return NO_ERROR; }
    return c == SERVICE_CONTROL_INTERROGATE ? NO_ERROR : ERROR_CALL_NOT_IMPLEMENTED;
}
static void WINAPI serviceMain(DWORD, LPWSTR*) {
    g_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr); g_h = RegisterServiceCtrlHandlerExW(NAME, handler, nullptr); report(SERVICE_RUNNING); bool on = true; int missing = 0;
    while (!g_stop) {
        WaitForSingleObject(g_wake, on ? 2000 : INFINITE); if (g_stop) break;
        LONG w = InterlockedExchange(&g_want, -1); if (w >= 0) { setMonitor(w != 0); on = w != 0; missing = 0; continue; }
        // The app holds this mutex while it uses the monitor. If it is gone twice in a row, the app crashed or is not running.
        HANDLE m = on ? OpenMutexW(SYNCHRONIZE, FALSE, L"Global\\UsbDisplayActive") : nullptr; if (m) { CloseHandle(m); missing = 0; } else if (on && ++missing >= 2) { setMonitor(false); on = false; }
    }
    report(SERVICE_STOPPED);
}
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) { SERVICE_TABLE_ENTRYW t[] = { { (LPWSTR)NAME, serviceMain }, {} }; return StartServiceCtrlDispatcherW(t) ? 0 : 1; }
