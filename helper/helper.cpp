// USB Display helper service. Runs as SYSTEM and does two things: enables or disables the virtual monitor device, and pauses Windows' search
// for other Wi-Fi networks while the screen is sent over this PC's own hotspot. It takes no input besides four service control codes.
#include <windows.h>
#include <wlanapi.h>
#pragma comment(lib, "wlanapi")
#include <setupapi.h>
#include <string>
#ifdef DEV // The development service handles Wi-Fi only; the installed service keeps looking after the monitor.
static const wchar_t NAME[] = L"USBDisplayHelperDev", STATE[] = L"Software\\USB Display Dev";
#else
static const wchar_t NAME[] = L"USBDisplayHelper", STATE[] = L"Software\\USB Display";
#endif
static const wchar_t HWID[] = L"Root\\MttVDD"; enum { MONITOR_ON = 128, MONITOR_OFF = 129, SEARCH_PAUSE = 130, SEARCH_RESUME = 131 };
static const GUID DISPLAY_CLASS = { 0x4d36e968, 0xe325, 0x11ce, { 0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18 } };
static SERVICE_STATUS_HANDLE g_h; static HANDLE g_wake; static volatile LONG g_want = -1, g_search = -1, g_stop = 0;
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
// Pauses the search on adapters that are not connected to a network. Their ids are stored first, so that a crash or restart cannot leave it off.
static void pauseSearch(bool pause) {
    HANDLE h; DWORD v; if (WlanOpenHandle(2, nullptr, &v, &h)) return; GUID ids[8]; DWORD n = sizeof ids, count = 0; if (!RegGetValueW(HKEY_LOCAL_MACHINE, STATE, L"SearchPaused", RRF_RT_REG_BINARY, nullptr, ids, &n)) count = n / sizeof(GUID);
    if (pause) {
        WLAN_INTERFACE_INFO_LIST* l = nullptr; if (WlanEnumInterfaces(h, nullptr, &l)) l = nullptr;
        for (DWORD i = 0; l && i < l->dwNumberOfItems && count < 8; i++) {
            auto& x = l->InterfaceInfo[i]; BOOL* on = nullptr; DWORD s; bool known = false; for (DWORD k = 0; k < count; k++) known |= !memcmp(&ids[k], &x.InterfaceGuid, sizeof(GUID)); if (known || x.isState != wlan_interface_state_disconnected) continue;
            if (WlanQueryInterface(h, &x.InterfaceGuid, wlan_intf_opcode_autoconf_enabled, nullptr, &s, (void**)&on, nullptr)) continue; bool was = *on; WlanFreeMemory(on); if (!was) continue; // Already off: not ours to turn on again.
            ids[count++] = x.InterfaceGuid; if (RegSetKeyValueW(HKEY_LOCAL_MACHINE, STATE, L"SearchPaused", REG_BINARY, ids, count * sizeof(GUID))) { count--; continue; }
            BOOL off = FALSE; if (DWORD e = WlanSetInterface(h, &x.InterfaceGuid, wlan_intf_opcode_autoconf_enabled, sizeof off, &off, nullptr)) event((L"Pausing the Wi-Fi search failed: " + std::to_wstring(e)).c_str());
        }
        if (l) WlanFreeMemory(l);
    } else {
        bool all = true; for (DWORD k = 0; k < count; k++) { BOOL yes = TRUE; DWORD e = WlanSetInterface(h, &ids[k], wlan_intf_opcode_autoconf_enabled, sizeof yes, &yes, nullptr); if (e && e != ERROR_NOT_FOUND) { all = false; event((L"Resuming the Wi-Fi search failed: " + std::to_wstring(e)).c_str()); } }
        if (all) RegDeleteKeyValueW(HKEY_LOCAL_MACHINE, STATE, L"SearchPaused");
    }
    WlanCloseHandle(h, nullptr);
}
static DWORD WINAPI handler(DWORD c, DWORD, void*, void*) {
    if (c == SEARCH_PAUSE || c == SEARCH_RESUME) { InterlockedExchange(&g_search, c == SEARCH_PAUSE); SetEvent(g_wake); return NO_ERROR; }
    if (c == MONITOR_ON || c == MONITOR_OFF) { InterlockedExchange(&g_want, c == MONITOR_ON); SetEvent(g_wake); return NO_ERROR; }
    if (c == SERVICE_CONTROL_STOP || c == SERVICE_CONTROL_SHUTDOWN) { g_stop = 1; SetEvent(g_wake); return NO_ERROR; }
    return c == SERVICE_CONTROL_INTERROGATE ? NO_ERROR : ERROR_CALL_NOT_IMPLEMENTED;
}
static void WINAPI serviceMain(DWORD, LPWSTR*) {
    g_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr); g_h = RegisterServiceCtrlHandlerExW(NAME, handler, nullptr); report(SERVICE_RUNNING); bool on = true, quiet = false; int missing = 0; pauseSearch(false);
#ifdef DEV
    on = false;
#endif
    while (!g_stop) {
        WaitForSingleObject(g_wake, on || quiet ? 2000 : INFINITE); if (g_stop) break;
        LONG q = InterlockedExchange(&g_search, -1); if (q >= 0) { quiet = q != 0; missing = 0; pauseSearch(quiet); } else if (quiet) pauseSearch(true); // An adapter that was busy a moment ago gets another try.
        LONG w = InterlockedExchange(&g_want, -1); if (w >= 0) { setMonitor(w != 0); on = w != 0; missing = 0; continue; }
        // The app holds this mutex while it uses the monitor. If it is gone twice in a row, the app crashed or is not running.
        HANDLE m = on || quiet ? OpenMutexW(SYNCHRONIZE, FALSE, L"Global\\UsbDisplayActive") : nullptr; if (m) { CloseHandle(m); missing = 0; } else if ((on || quiet) && ++missing >= 2) { if (on) setMonitor(false); if (quiet) pauseSearch(false); on = quiet = false; }
    }
    if (quiet) pauseSearch(false);
    report(SERVICE_STOPPED);
}
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) { SERVICE_TABLE_ENTRYW t[] = { { (LPWSTR)NAME, serviceMain }, {} }; return StartServiceCtrlDispatcherW(t) ? 0 : 1; }
