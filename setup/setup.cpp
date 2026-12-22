// USB Display setup. No arguments: install. --tablet: pair a tablet. --uninstall: remove everything it added.
#include <windows.h>
#include <shlobj.h>
#include <newdev.h>
#include <cfgmgr32.h>
#include <initguid.h>
#include <devpkey.h>
#include <sddl.h>
#include "../pc/usb.h"
#include <cstdio>
#include <functional>
static const wchar_t APP[] = L"USB Display", VDD[] = L"Root\\MttVDD", UNKEY[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\USBDisplay", CFGDIR[] = L"C:\\VirtualDisplayDriver", CFG[] = L"C:\\VirtualDisplayDriver\\vdd_settings.xml";
static const GUID DISPLAY_CLASS = { 0x4d36e968, 0xe325, 0x11ce, { 0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18 } };
static const wchar_t USBDEVICE_CLASS[] = L"{88BAE032-5A81-49f0-BC3D-A4FF138216D6}";
static std::wstring dir; static FILE* lg;
static void log(const wchar_t* f, ...) { if (!lg) return; va_list a; va_start(a, f); vfwprintf(lg, f, a); va_end(a); fputwc(L'\n', lg); fflush(lg); }
static int say(const std::wstring& t, UINT f = MB_OK | MB_ICONINFORMATION) { log(L"message: %ls", t.c_str()); int r = MessageBoxW(nullptr, t.c_str(), L"USB Display setup", f | MB_SETFOREGROUND | MB_TOPMOST); log(L"answer: %d", r); return r; }
static std::wstring known(REFKNOWNFOLDERID id) { PWSTR p; SHGetKnownFolderPath(id, 0, nullptr, &p); std::wstring s = p; CoTaskMemFree(p); return s; }

static std::wstring prop(HDEVINFO s, SP_DEVINFO_DATA& d, const DEVPROPKEY& k) { BYTE b[4096]{}; DEVPROPTYPE t; if (!SetupDiGetDevicePropertyW(s, &d, &k, &t, b, sizeof b - 4, nullptr, 0)) return L""; std::wstring r; if (t == DEVPROP_TYPE_STRING) return (wchar_t*)b; if (t == DEVPROP_TYPE_STRING_LIST) for (wchar_t* p = (wchar_t*)b; *p; p += wcslen(p) + 1) r += std::wstring(p) + L"|"; return r; }
static std::wstring instance(HDEVINFO s, SP_DEVINFO_DATA& d) { wchar_t b[512]{}; SetupDiGetDeviceInstanceIdW(s, &d, b, 512, nullptr); return b; }
// Calls f for each device; stops when it returns true.
static bool each(const GUID* cls, const wchar_t* en, DWORD fl, std::function<bool(HDEVINFO, SP_DEVINFO_DATA&)> f) { HDEVINFO s = SetupDiGetClassDevsW(cls, en, nullptr, fl); SP_DEVINFO_DATA d{ sizeof d }; bool r = false; for (DWORD i = 0; !r && SetupDiEnumDeviceInfo(s, i, &d); i++) r = f(s, d); SetupDiDestroyDeviceInfoList(s); return r; }
static void rescan() { DEVINST r; if (CM_Locate_DevNodeW(&r, nullptr, CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS) CM_Reenumerate_DevNode(r, CM_REENUMERATE_SYNCHRONOUS); }

// ---- virtual monitor ----
static bool vddPresent() { return each(&DISPLAY_CLASS, nullptr, 0, [](HDEVINFO s, SP_DEVINFO_DATA& d) { return prop(s, d, DEVPKEY_Device_HardwareIds).find(VDD) != std::wstring::npos; }); }
static bool installVdd() {
    if (vddPresent()) { log(L"virtual monitor already installed"); return true; }
    CreateDirectoryW(CFGDIR, nullptr); CopyFileW((dir + L"\\driver\\vdd_settings.xml").c_str(), CFG, TRUE);
    HDEVINFO s = SetupDiCreateDeviceInfoList(&DISPLAY_CLASS, nullptr); SP_DEVINFO_DATA d{ sizeof d }; wchar_t id[32]{}; wcscpy_s(id, VDD); BOOL rb = FALSE;
    bool ok = SetupDiCreateDeviceInfoW(s, L"Display", &DISPLAY_CLASS, nullptr, nullptr, DICD_GENERATE_ID, &d) && SetupDiSetDeviceRegistryPropertyW(s, &d, SPDRP_HARDWAREID, (BYTE*)id, (DWORD)((wcslen(id) + 2) * 2)) && SetupDiCallClassInstaller(DIF_REGISTERDEVICE, s, &d);
    if (ok && !UpdateDriverForPlugAndPlayDevicesW(nullptr, VDD, (dir + L"\\driver\\MttVDD.inf").c_str(), INSTALLFLAG_FORCE, &rb)) { log(L"driver install failed 0x%08lX", GetLastError()); DiUninstallDevice(nullptr, s, &d, 0, &rb); ok = false; }
    SetupDiDestroyDeviceInfoList(s); log(L"virtual monitor installed: %d", ok); return ok;
}
static void removeVdd() {
    std::wstring inf; HDEVINFO s = SetupDiGetClassDevsW(&DISPLAY_CLASS, nullptr, nullptr, 0); SP_DEVINFO_DATA d{ sizeof d };
    for (DWORD i = 0; SetupDiEnumDeviceInfo(s, i, &d); i++) if (prop(s, d, DEVPKEY_Device_HardwareIds).find(VDD) != std::wstring::npos) { inf = prop(s, d, DEVPKEY_Device_DriverInfPath); BOOL r; log(L"remove virtual monitor: %d", DiUninstallDevice(nullptr, s, &d, 0, &r)); }
    SetupDiDestroyDeviceInfoList(s); if (!inf.empty()) log(L"remove driver %ls: %d", inf.c_str(), SetupUninstallOEMInfW(inf.c_str(), SUOI_FORCEDELETE, nullptr)); DeleteFileW(CFG); RemoveDirectoryW(CFGDIR);
}

// ---- tablet: Windows' own WinUSB driver, chosen the way Device Manager's "pick from a list" does ----
static bool bindWinUsb(const std::wstring& id) {
    HDEVINFO s = SetupDiCreateDeviceInfoList(nullptr, nullptr); SP_DEVINFO_DATA d{ sizeof d }; bool ok = false; BOOL rb = FALSE; const wchar_t* step = L"open device";
    if (SetupDiOpenDeviceInfoW(s, id.c_str(), nullptr, 0, &d)) {
        HKEY hk = SetupDiCreateDevRegKeyW(s, &d, DICS_FLAG_GLOBAL, 0, DIREG_DEV, nullptr, nullptr); wchar_t g[64]{}; wcscpy_s(g, OUR_GUID_TEXT);
        if (hk != INVALID_HANDLE_VALUE) { log(L"  interface setting: %ld", RegSetValueExW(hk, L"DeviceInterfaceGUIDs", 0, REG_MULTI_SZ, (BYTE*)g, (DWORD)((wcslen(g) + 2) * 2))); RegCloseKey(hk); } else log(L"  interface setting: no key 0x%08lX", GetLastError());
        step = L"set class"; SetupDiSetDeviceRegistryPropertyW(s, &d, SPDRP_CLASSGUID, (BYTE*)USBDEVICE_CLASS, sizeof USBDEVICE_CLASS);
        SP_DEVINSTALL_PARAMS_W p{ sizeof p }; SetupDiGetDeviceInstallParamsW(s, &d, &p); p.Flags |= DI_ENUMSINGLEINF; p.FlagsEx |= DI_FLAGSEX_ALLOWEXCLUDEDDRVS; wchar_t win[MAX_PATH]; GetWindowsDirectoryW(win, MAX_PATH); swprintf_s(p.DriverPath, L"%ls\\INF\\winusb.inf", win);
        step = L"list drivers"; SP_DRVINFO_DATA_W v{ sizeof v };
        if (SetupDiSetDeviceInstallParamsW(s, &d, &p) && SetupDiBuildDriverInfoList(s, &d, SPDIT_CLASSDRIVER)) {
            bool found = false; for (DWORD i = 0; !found && SetupDiEnumDriverInfoW(s, &d, SPDIT_CLASSDRIVER, i, &v); i++) { log(L"  driver option: %ls", v.Description); found = !_wcsicmp(v.Description, L"WinUsb Device"); }
            step = L"install driver"; rb = FALSE; if (found && SetupDiSetSelectedDriverW(s, &d, &v)) ok = DiInstallDevice(nullptr, s, &d, &v, 0, &rb) != 0;
        }
    }
    DWORD err = ok ? 0 : GetLastError(); log(L"WinUSB on %ls: %d (step %ls, error 0x%08lX, needs replug %d)", id.c_str(), ok, step, err, rb);
    if (ok) { HKEY k; if (!RegCreateKeyExW(HKEY_LOCAL_MACHINE, TABLETS_KEY, 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr)) { RegSetValueExW(k, id.c_str(), 0, REG_SZ, (BYTE*)L"", 2); RegCloseKey(k); } } SetupDiDestroyDeviceInfoList(s); return ok;
}
// Forgets our driver choice so Windows picks its usual one (file transfer) again.
static int restoreTablets() {
    auto ids = pairedIds();
    for (auto& id : ids) { HDEVINFO s = SetupDiCreateDeviceInfoList(nullptr, nullptr); SP_DEVINFO_DATA d{ sizeof d }; BOOL r; if (SetupDiOpenDeviceInfoW(s, id.c_str(), nullptr, 0, &d)) log(L"restore %ls: %d", id.c_str(), DiUninstallDevice(nullptr, s, &d, 0, &r)); SetupDiDestroyDeviceInfoList(s); }
    RegDeleteKeyW(HKEY_LOCAL_MACHINE, TABLETS_KEY); if (!ids.empty()) rescan(); return (int)ids.size();
}
struct Found { std::wstring id, name; bool composite = false, accessory = false; };
static Found findTablet() {
    Found f; each(nullptr, L"USB", DIGCF_PRESENT | DIGCF_ALLCLASSES, [&](HDEVINFO s, SP_DEVINFO_DATA& d) {
        std::wstring id = instance(s, d), hw = prop(s, d, DEVPKEY_Device_HardwareIds), ci = prop(s, d, DEVPKEY_Device_CompatibleIds), nm = prop(s, d, DEVPKEY_Device_BusReportedDeviceDesc); if (nm.empty()) nm = prop(s, d, DEVPKEY_Device_FriendlyName); if (nm.empty()) nm = L"Android device";
        if (id.find(L"USB\\VID_18D1&PID_2D0") == 0 && id.find(L"&MI_") == std::wstring::npos) { f = { id, nm, id.find(L"PID_2D01") != std::wstring::npos, true }; return true; }
        if (ci.find(L"MS_COMP_MTP") != std::wstring::npos || ci.find(L"Class_06&SubClass_01&Prot_01") != std::wstring::npos) { bool part = id.find(L"&MI_") != std::wstring::npos; f = { id, nm, part, false }; return !part; }
        if (ci.find(L"Class_ff&SubClass_42&Prot_01") != std::wstring::npos && f.id.empty()) f = { id, nm, true, false };
        return false; });
    return f;
}
static std::wstring pathFor(const std::wstring& id) { std::wstring want = lower(id); for (int i = 0; i < 40; i++) { for (auto& p : pairedPaths()) if (lower(p).find(want) != std::wstring::npos) return p; Sleep(150); } return L""; }
static bool usesWinUsb(const std::wstring& id) { return each(nullptr, L"USB", DIGCF_PRESENT | DIGCF_ALLCLASSES, [&](HDEVINFO s, SP_DEVINFO_DATA& d) { return instance(s, d) == id && !_wcsicmp(prop(s, d, DEVPKEY_Device_Service).c_str(), L"WINUSB"); }); }

// ---- SuperDisplay's service claims every tablet that is plugged in, so both cannot run at once ----
static const wchar_t SETTINGS[] = L"Software\\USB Display";
static bool superDisplay(bool pause) {
    SC_HANDLE m = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT), v = OpenServiceW(m, L"SuperDisplay", SERVICE_QUERY_STATUS | SERVICE_QUERY_CONFIG | SERVICE_START | SERVICE_STOP | SERVICE_CHANGE_CONFIG); if (!v) { if (m) CloseServiceHandle(m); return true; }
    bool ok = true; DWORD paused = 0, n = sizeof paused; RegGetValueW(HKEY_LOCAL_MACHINE, SETTINGS, L"SuperDisplayPaused", RRF_RT_REG_DWORD, nullptr, &paused, &n); SERVICE_STATUS st{}; QueryServiceStatus(v, &st);
    if (pause && st.dwCurrentState != SERVICE_STOPPED) {
        if (say(L"SuperDisplay's background service takes over the tablet whenever it is plugged in, so USB Display cannot use it.\n\nStop the service and keep it from starting with Windows? SuperDisplay will not work until you uninstall USB Display, which turns the service back on.", MB_YESNO | MB_ICONQUESTION) != IDYES) ok = false;
        else {
            BYTE b[8192]; DWORD need; auto* q = (QUERY_SERVICE_CONFIGW*)b; bool automatic = QueryServiceConfigW(v, q, sizeof b, &need) && q->dwStartType == SERVICE_AUTO_START;
            ControlService(v, SERVICE_CONTROL_STOP, &st); for (int i = 0; i < 60 && st.dwCurrentState != SERVICE_STOPPED; i++) { Sleep(250); QueryServiceStatus(v, &st); } ok = st.dwCurrentState == SERVICE_STOPPED;
            if (ok && automatic) { ChangeServiceConfigW(v, SERVICE_NO_CHANGE, SERVICE_DEMAND_START, SERVICE_NO_CHANGE, 0, 0, 0, 0, 0, 0, 0); HKEY k; if (!RegCreateKeyExW(HKEY_LOCAL_MACHINE, SETTINGS, 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr)) { DWORD one = 1; RegSetValueExW(k, L"SuperDisplayPaused", 0, REG_DWORD, (BYTE*)&one, 4); RegCloseKey(k); } }
            log(L"SuperDisplay service stopped: %d (was automatic: %d)", ok, automatic); if (!ok) say(L"The SuperDisplay service did not stop.", MB_OK | MB_ICONERROR);
        }
    } else if (!pause && paused) { ChangeServiceConfigW(v, SERVICE_NO_CHANGE, SERVICE_AUTO_START, SERVICE_NO_CHANGE, 0, 0, 0, 0, 0, 0, 0); log(L"SuperDisplay service restarted: %d", StartServiceW(v, 0, nullptr)); }
    CloseServiceHandle(v); CloseServiceHandle(m); return ok;
}
static void stopApp();
static bool pairTablet() {
    stopApp(); if (!superDisplay(true)) return false;
    if (say(L"Now connect the tablet.\n\n1. On the tablet, turn off USB debugging and USB tethering.\n2. Unplug the USB cable, plug it back in, and unlock the tablet.\n\nThen click OK.", MB_OKCANCEL | MB_ICONINFORMATION) != IDOK) return false;
    Found f; for (;;) {
        for (int i = 0; i < 20; i++) { f = findTablet(); if (!f.id.empty() && !f.composite && !f.accessory) break; Sleep(250); }
        log(L"found '%ls' %ls composite=%d accessory=%d", f.name.c_str(), f.id.c_str(), f.composite, f.accessory); if (!f.id.empty() && !f.composite && !f.accessory) break;
        if (say(f.accessory ? L"The tablet is still in the display mode of an earlier connection. Unplug the cable, plug it back in, wait a few seconds and click Retry." : f.id.empty() ? L"No tablet found. Check the cable, unlock the tablet and, if it asks, choose File transfer." : L"USB debugging or USB tethering is still on. Turn both off on the tablet, then replug the cable.", MB_RETRYCANCEL | MB_ICONWARNING) != IDRETRY) return false;
    }
    if (!f.accessory) {
        if (say(L"Use \"" + f.name + L"\" as a screen?\n\nWhile USB Display is installed, this device will not appear in File Explorer on this PC, so you cannot copy files to it over USB. Uninstalling restores that.", MB_YESNO | MB_ICONQUESTION) != IDYES) return false;
        std::wstring why; int proto = 0;
        if (!bindWinUsb(f.id)) why = L"Windows could not assign the USB driver."; else { UsbHandle u; std::wstring p = pathFor(f.id); if (p.empty()) { say(L"Unplug the tablet, plug it back in and unlock it, then click OK."); p = pathFor(f.id); } log(L"path: %ls", p.empty() ? L"none" : p.c_str()); if (p.empty() || !u.open(p)) { log(L"open error %lu", GetLastError()); why = L"The device could not be opened."; } else { proto = accessoryProtocol(u); log(L"accessory protocol %d", proto); if (!proto) why = L"This device does not support display mode."; else { if (!startAccessory(u)) why = L"The tablet refused display mode."; log(L"switch: %hs", g_usbNote.c_str()); } } }
        if (!why.empty()) { restoreTablets(); say(why + L"\n\nIts normal driver has been restored.", MB_OK | MB_ICONERROR); return false; }
        f = {}; for (int i = 0; i < 60 && !f.accessory; i++) { Sleep(250); f = findTablet(); }
        if (!f.accessory) { restoreTablets(); say(L"The tablet did not come back in display mode. Its normal driver has been restored. Replug the cable and try again.", MB_OK | MB_ICONERROR); return false; }
        Sleep(1500);
    }
    if (f.composite) { restoreTablets(); say(L"USB debugging is still on. Turn it off, replug the tablet and run \"Pair a tablet\" from the Start menu.", MB_OK | MB_ICONWARNING); return false; }
    bool ok = (usesWinUsb(f.id) || bindWinUsb(f.id)) && !pathFor(f.id).empty(); log(L"paired: %d", ok); if (!ok) { restoreTablets(); say(L"Windows could not set up the tablet's display mode.", MB_OK | MB_ICONERROR); } return ok;
}

// ---- helper service: lets the app add and remove the virtual monitor without an admin prompt ----
static void removeHelper() {
    SC_HANDLE m = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT), v = OpenServiceW(m, L"USBDisplayHelper", SERVICE_STOP | SERVICE_QUERY_STATUS | DELETE); if (!v) { CloseServiceHandle(m); return; }
    SERVICE_STATUS st{}; ControlService(v, SERVICE_CONTROL_STOP, &st); for (int i = 0; i < 60 && QueryServiceStatus(v, &st) && st.dwCurrentState != SERVICE_STOPPED; i++) Sleep(250); log(L"helper removed: %d", DeleteService(v)); CloseServiceHandle(v); CloseServiceHandle(m); Sleep(500);
}
static bool installHelper() {
    SC_HANDLE m = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE | SC_MANAGER_CONNECT), v = CreateServiceW(m, L"USBDisplayHelper", L"USB Display Helper", SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL, (L"\"" + dir + L"\\USBDisplayHelper.exe\"").c_str(), nullptr, nullptr, nullptr, nullptr, nullptr); DWORD e = GetLastError(); bool ok = v != nullptr;
    if (v) {
        SERVICE_DESCRIPTIONW d{ (LPWSTR)L"Adds the USB Display screen when the tablet connects and removes it afterwards. Pauses the search for other Wi-Fi networks while the screen is sent over Wi-Fi." }; ChangeServiceConfig2W(v, SERVICE_CONFIG_DESCRIPTION, &d);
        // Signed-in users may query, start and send the on/off codes. Only administrators may change or stop it.
        PSECURITY_DESCRIPTOR sd = nullptr; ok = ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:(A;;CCLCSWRPWPDTLOCRRC;;;SY)(A;;CCDCLCSWRPWPDTLOCRSDRCWDWO;;;BA)(A;;LCRPLOCR;;;IU)", SDDL_REVISION_1, &sd, nullptr) && SetServiceObjectSecurity(v, DACL_SECURITY_INFORMATION, sd); if (sd) LocalFree(sd);
        ok = ok && StartServiceW(v, 0, nullptr); e = GetLastError(); CloseServiceHandle(v);
    }
    CloseServiceHandle(m); log(L"helper installed: %d (0x%08lX)", ok, ok ? 0 : e); return ok;
}

// ---- files, shortcuts, uninstall entry ----
static bool extract(int id, const std::wstring& to) { HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(id), RT_RCDATA); if (!r) return false; HGLOBAL g = LoadResource(nullptr, r); DWORD n = SizeofResource(nullptr, r), w = 0; HANDLE f = CreateFileW(to.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr); if (f == INVALID_HANDLE_VALUE) { log(L"cannot write %ls 0x%08lX", to.c_str(), GetLastError()); return false; } WriteFile(f, LockResource(g), n, &w, nullptr); CloseHandle(f); return w == n; }
static void shortcut(const std::wstring& lnk, const std::wstring& exe, const wchar_t* args) { IShellLinkW* l; if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&l)))) return; l->SetPath(exe.c_str()); l->SetArguments(args); l->SetWorkingDirectory(dir.c_str()); IPersistFile* f; if (SUCCEEDED(l->QueryInterface(&f))) { f->Save(lnk.c_str(), TRUE); f->Release(); } l->Release(); }
static void stopApp() { HWND h = FindWindowW(L"UsbDisplayTray", nullptr); if (!h) return; DWORD pid; GetWindowThreadProcessId(h, &pid); HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, pid); PostMessageW(h, WM_CLOSE, 0, 0); if (p) { WaitForSingleObject(p, 5000); CloseHandle(p); } }
static int uninstall(const std::wstring& menu) {
    if (say(L"Remove USB Display, its virtual monitor and the tablet's USB setup?", MB_YESNO | MB_ICONQUESTION) != IDYES) return 1; stopApp(); RegDeleteKeyValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", APP); removeHelper(); restoreTablets(); removeVdd(); superDisplay(false); RegDeleteTreeW(HKEY_LOCAL_MACHINE, SETTINGS);
    for (auto n : { L"\\USB Display.lnk", L"\\Pair a tablet.lnk", L"\\Tablet app (APK).lnk" }) DeleteFileW((menu + n).c_str()); RemoveDirectoryW(menu.c_str()); RegDeleteKeyW(HKEY_LOCAL_MACHINE, UNKEY);
    for (auto n : { L"\\USBDisplay.exe", L"\\USBDisplayHelper.exe", L"\\USBDisplay-tablet.apk", L"\\driver\\MttVDD.inf", L"\\driver\\MttVDD.cat", L"\\driver\\MttVDD.dll", L"\\driver\\vdd_settings.xml" }) DeleteFileW((dir + n).c_str()); RemoveDirectoryW((dir + L"\\driver").c_str());
    if (lg) fclose(lg); lg = nullptr; DeleteFileW((dir + L"\\setup.log").c_str()); say(L"USB Display was removed. Replug the tablet to use it normally.");
    std::wstring c = L"cmd /c ping -n 3 127.0.0.1 >nul & del \"" + dir + L"\\setup.exe\" & rmdir \"" + dir + L"\""; STARTUPINFOW si{ sizeof si }; PROCESS_INFORMATION pi; if (CreateProcessW(nullptr, c.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, known(FOLDERID_Windows).c_str(), &si, &pi)) { CloseHandle(pi.hProcess); CloseHandle(pi.hThread); } return 0;
}
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR cmd, int) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED); dir = known(FOLDERID_ProgramFiles) + L"\\" + APP; std::wstring menu = known(FOLDERID_CommonPrograms) + L"\\" + APP, args = cmd;
    CreateDirectoryW(dir.c_str(), nullptr); lg = _wfsopen((dir + L"\\setup.log").c_str(), args.empty() ? L"w" : L"a", _SH_DENYWR); if (args == L"--uninstall") return uninstall(menu);
    if (args.empty()) {
        if (say(L"This installs USB Display:\n\n\u2022 the app, in Program Files\n\u2022 a virtual monitor driver (Virtual Display Driver, open source)\n\u2022 a small helper service that adds and removes that monitor\n\u2022 Windows' own USB driver for your tablet\n\nInstall the tablet app first: USBDisplay-tablet.apk. Your screens may flicker briefly.\n\nContinue?", MB_YESNO | MB_ICONQUESTION) != IDYES) return 1;
        stopApp(); removeHelper(); CreateDirectoryW((dir + L"\\driver").c_str(), nullptr); wchar_t self[MAX_PATH]; GetModuleFileNameW(nullptr, self, MAX_PATH);
        bool ok = extract(101, dir + L"\\USBDisplay.exe") && extract(102, dir + L"\\USBDisplay-tablet.apk") && extract(103, dir + L"\\driver\\MttVDD.inf") && extract(104, dir + L"\\driver\\MttVDD.cat") && extract(105, dir + L"\\driver\\MttVDD.dll") && extract(106, dir + L"\\driver\\vdd_settings.xml") && extract(107, dir + L"\\USBDisplayHelper.exe") && CopyFileW(self, (dir + L"\\setup.exe").c_str(), FALSE);
        if (!ok) { say(L"The files could not be copied to Program Files.", MB_OK | MB_ICONERROR); return 1; }
        CreateDirectoryW(menu.c_str(), nullptr); shortcut(menu + L"\\USB Display.lnk", dir + L"\\USBDisplay.exe", L""); shortcut(menu + L"\\Pair a tablet.lnk", dir + L"\\setup.exe", L"--tablet"); shortcut(menu + L"\\Tablet app (APK).lnk", known(FOLDERID_Windows) + L"\\explorer.exe", (L"/select,\"" + dir + L"\\USBDisplay-tablet.apk\"").c_str());
        HKEY k; if (!RegCreateKeyExW(HKEY_LOCAL_MACHINE, UNKEY, 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr)) { auto set = [&](const wchar_t* n, const std::wstring& v) { RegSetValueExW(k, n, 0, REG_SZ, (BYTE*)v.c_str(), (DWORD)(v.size() + 1) * 2); }; set(L"DisplayName", APP); set(L"DisplayVersion", L"0.6.1"); set(L"InstallLocation", dir); set(L"DisplayIcon", dir + L"\\USBDisplay.exe"); set(L"UninstallString", L"\"" + dir + L"\\setup.exe\" --uninstall"); DWORD one = 1; RegSetValueExW(k, L"NoModify", 0, REG_DWORD, (BYTE*)&one, 4); RegSetValueExW(k, L"NoRepair", 0, REG_DWORD, (BYTE*)&one, 4); RegCloseKey(k); }
        if (!installVdd()) { say(L"The virtual monitor driver could not be installed. Details are in setup.log in Program Files\\USB Display.", MB_OK | MB_ICONERROR); return 1; }
    }
    if (args.empty() && !installHelper()) say(L"The helper service could not be installed. The app still works, but Windows Settings will keep listing the extra screen.", MB_OK | MB_ICONWARNING);
    if (args.empty() && !pairedIds().empty()) log(L"update: tablet already paired");
    else if (!pairTablet()) { say(L"The tablet is not set up yet. You can do it later with \"Pair a tablet\" in the Start menu."); return 1; }
    // Started through Explorer so the app does not inherit admin rights.
    ShellExecuteW(nullptr, L"open", (known(FOLDERID_Windows) + L"\\explorer.exe").c_str(), (L"\"" + menu + L"\\USB Display.lnk\"").c_str(), nullptr, SW_SHOWNORMAL);
    say(L"Done. The extra screen now appears only while the tablet is connected.\n\nIf the tablet asks whether to open USB Display for this accessory, tick \"Always\" and allow it.\n\nThe app runs in the notification area next to the clock."); return 0;
}
