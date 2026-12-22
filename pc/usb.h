// Direct USB link: switches an Android device into accessory mode and talks to it through WinUSB. No USB debugging involved.
#pragma once
#include <windows.h>
#include <winusb.h>
#include <setupapi.h>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>
#include <cstdint>
// Setup writes OUR_GUID for the tablets it pairs. Other vendors' WinUSB packages expose the generic WINUSB_GUID, which covers a
// tablet in accessory mode whose driver came from another program. Windows creates neither for a plain WinUSB device.
static const GUID OUR_GUID = { 0x6d1c4c1e, 0x3b0a, 0x4f57, { 0x9a, 0x52, 0x7e, 0x1d, 0x8c, 0x35, 0xb2, 0x40 } };
static const wchar_t OUR_GUID_TEXT[] = L"{6D1C4C1E-3B0A-4F57-9A52-7E1D8C35B240}";
static const GUID WINUSB_GUID = { 0xdee824ef, 0x729b, 0x4a0e, { 0x9c, 0x14, 0xb7, 0x11, 0x7d, 0x33, 0xa8, 0x17 } };
static const wchar_t TABLETS_KEY[] = L"Software\\USB Display\\Tablets"; // Value names are the instance ids that setup paired.
#ifdef DEV // Development builds pair with the "USB Display Dev" tablet app, so they never touch the installed version.
#define AOA_MAKER "UsbDisplayDev"
#else
#define AOA_MAKER "UsbDisplay"
#endif
static const char* const AOA_STRINGS[6] = { AOA_MAKER, "UsbDisplay PC", "Second screen over USB", "1", "", "1" }; // Must match res/xml/accessory.xml.
static const uint8_t HELLO_MAGIC[16] = { 0x9e, 0x41, 0xd7, 0x0c, 0x5b, 0xf2, 0x68, 0xa3, 0x17, 0xce, 0x84, 0x3d, 0xb0, 0x76, 0xe9, 0x2a };
enum : uint8_t { HELLO_ACK = 20 };

struct UsbHandle {
    HANDLE f = INVALID_HANDLE_VALUE; WINUSB_INTERFACE_HANDLE h = nullptr;
    bool open(const std::wstring& path) { close(); f = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr); if (f == INVALID_HANDLE_VALUE) return false; if (!WinUsb_Initialize(f, &h)) { h = nullptr; close(); return false; } return true; }
    void close() { if (h) WinUsb_Free(h); h = nullptr; if (f != INVALID_HANDLE_VALUE) CloseHandle(f); f = INVALID_HANDLE_VALUE; }
    bool control(uint8_t type, uint8_t req, uint16_t index, void* d, uint16_t n) { WINUSB_SETUP_PACKET p{ type, req, 0, index, n }; ULONG got = 0; return WinUsb_ControlTransfer(h, p, (PUCHAR)d, n, &got, nullptr) != 0; }
    ~UsbHandle() { close(); }
};
// Returns the accessory protocol version, or 0 if the device does not support accessory mode.
inline int accessoryProtocol(UsbHandle& u) { uint16_t v = 0; return u.control(0xC0, 51, 0, &v, 2) ? v : 0; }
static std::string g_usbNote; // What the last switch attempt did, for logs.
inline bool startAccessory(UsbHandle& u) {
    g_usbNote.clear();
    for (uint16_t i = 0; i < 6; i++) {
        if (!*AOA_STRINGS[i]) continue;
        char b[64]{}; strcpy_s(b, AOA_STRINGS[i]); bool ok = false; DWORD e = 0; // WinUSB needs a writable buffer even for outgoing data.
        for (int t = 0; t < 3 && !ok; t++) { ok = u.control(0x40, 52, i, b, (uint16_t)(strlen(b) + 1)); if (!ok) { e = GetLastError(); Sleep(50); } }
        g_usbNote += "text" + std::to_string(i) + (ok ? "=ok " : "=error " + std::to_string(e) + " "); if (!ok) return false;
    }
    // The tablet may drop off the bus before confirming this one; whether it returns in display mode is what counts.
    char none = 0; bool ok = u.control(0x40, 53, 0, &none, 0); g_usbNote += ok ? "start=ok" : "start=error " + std::to_string(GetLastError()); return true;
}
inline std::wstring lower(std::wstring t) { for (auto& c : t) c = c == L'\\' ? L'#' : towlower(c); return t; }
inline std::vector<std::wstring> pairedIds() { std::vector<std::wstring> r; HKEY k; if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, TABLETS_KEY, 0, KEY_READ, &k)) return r; wchar_t n[512]; for (DWORD i = 0;; i++) { DWORD c = 512; if (RegEnumValueW(k, i, n, &c, nullptr, nullptr, nullptr, nullptr)) break; r.push_back(n); } RegCloseKey(k); return r; }
// Paired tablets, plus any device already in accessory mode. Other WinUSB devices are left alone.
inline std::vector<std::wstring> pairedPaths() {
    std::vector<std::wstring> out, seen; auto ids = pairedIds();
    for (const GUID* g : { &OUR_GUID, &WINUSB_GUID }) {
        HDEVINFO s = SetupDiGetClassDevsW(g, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE); SP_DEVICE_INTERFACE_DATA i{ sizeof i };
        for (DWORD k = 0; SetupDiEnumDeviceInterfaces(s, nullptr, g, k, &i); k++) {
            DWORD n = 0; SetupDiGetDeviceInterfaceDetailW(s, &i, nullptr, 0, &n, nullptr); std::vector<BYTE> b(n); auto* d = (SP_DEVICE_INTERFACE_DETAIL_DATA_W*)b.data(); d->cbSize = sizeof *d; if (!SetupDiGetDeviceInterfaceDetailW(s, &i, d, n, nullptr, nullptr)) continue;
            std::wstring q = lower(d->DevicePath), dev = q.substr(0, q.rfind(L"#{")); bool ours = g == &OUR_GUID || q.find(L"vid_18d1&pid_2d0") != std::wstring::npos; for (auto& id : ids) ours |= q.find(lower(id)) != std::wstring::npos;
            for (auto& x : seen) if (x == dev) ours = false; if (ours) { seen.push_back(dev); out.push_back(d->DevicePath); }
        }
        SetupDiDestroyDeviceInfoList(s);
    }
    return out;
}
inline bool isAccessory(std::wstring p) { for (auto& c : p) c = towlower(c); return p.find(L"vid_18d1&pid_2d0") != std::wstring::npos; }

struct UsbPipe {
    UsbHandle u; UCHAR in = 0, out = 0; std::vector<char> buf = std::vector<char>(16384); size_t pos = 0, lim = 0;
    void open() {
        std::wstring acc;
        for (int tries = 0; acc.empty(); tries++) {
            auto all = pairedPaths(); for (auto& p : all) if (isAccessory(p)) acc = p;
            if (!acc.empty()) break;
            if (all.empty()) throw std::runtime_error(tries ? "waiting for the tablet to switch to display mode" : "waiting for a paired tablet to be plugged in");
            if (tries >= 40) throw std::runtime_error("the tablet did not switch to display mode");
            if (!tries) { UsbHandle t; if (!t.open(all[0])) throw std::runtime_error("the tablet is in use by another program"); if (!accessoryProtocol(t) || !startAccessory(t)) throw std::runtime_error("the tablet refused display mode"); }
            for (int i = 0; i < 40 && acc.empty(); i++) { Sleep(150); for (auto& p : pairedPaths()) if (isAccessory(p)) acc = p; }
            if (acc.empty()) throw std::runtime_error("the tablet did not come back in display mode");
        }
        if (!u.open(acc)) throw std::runtime_error("the tablet is in use by another program");
        USB_INTERFACE_DESCRIPTOR d; WinUsb_QueryInterfaceSettings(u.h, 0, &d);
        for (UCHAR i = 0; i < d.bNumEndpoints; i++) { WINUSB_PIPE_INFORMATION p; if (WinUsb_QueryPipe(u.h, 0, i, &p) && p.PipeType == UsbdPipeTypeBulk) (USB_ENDPOINT_DIRECTION_IN(p.PipeId) ? in : out) = p.PipeId; }
        if (!in || !out) throw std::runtime_error("unexpected USB endpoints");
        UCHAR on = 1; WinUsb_SetPipePolicy(u.h, out, SHORT_PACKET_TERMINATE, 1, &on); ULONG ms = 2000; WinUsb_SetPipePolicy(u.h, out, PIPE_TRANSFER_TIMEOUT, sizeof ms, &ms);
        // Leftovers from an earlier session may be queued either way, so repeat a random greeting until it is echoed.
        uint8_t hello[24]; memcpy(hello, HELLO_MAGIC, 16); std::random_device rd; uint32_t r[2] = { rd(), rd() }; memcpy(hello + 16, r, 8);
        ULONG wait = 300; WinUsb_SetPipePolicy(u.h, in, PIPE_TRANSFER_TIMEOUT, sizeof wait, &wait);
        for (int i = 0; i < 15; i++) {
            ULONG n = 0; if (!WinUsb_WritePipe(u.h, out, hello, sizeof hello, &n, nullptr)) { if (GetLastError() != ERROR_SEM_TIMEOUT) throw std::runtime_error("the tablet disconnected"); WinUsb_AbortPipe(u.h, out); continue; }
            while (WinUsb_ReadPipe(u.h, in, (PUCHAR)buf.data(), (ULONG)buf.size(), &n, nullptr)) if (n == 13 && (uint8_t)buf[0] == HELLO_ACK && !memcmp(&buf[5], r, 8)) { wait = 0; WinUsb_SetPipePolicy(u.h, in, PIPE_TRANSFER_TIMEOUT, sizeof wait, &wait); return; }
        }
        // Another program may have switched the tablet under its own name, so introduce ourselves once.
        static bool introduced = false; if (!introduced) { introduced = true; if (accessoryProtocol(u)) startAccessory(u); u.close(); throw std::runtime_error("switching the tablet to USB Display"); }
        throw std::runtime_error("open USB Display on the tablet and allow the connection");
    }
    bool write(const void* d, size_t n) { ULONG k = 0; return WinUsb_WritePipe(u.h, out, (PUCHAR)d, (ULONG)n, &k, nullptr) && k == n; }
    bool read(char* p, size_t n) { while (n) { if (pos == lim) { ULONG k = 0; if (!WinUsb_ReadPipe(u.h, in, (PUCHAR)buf.data(), (ULONG)buf.size(), &k, nullptr)) return false; pos = 0; lim = k; continue; } size_t c = n < lim - pos ? n : lim - pos; memcpy(p, &buf[pos], c); pos += c; p += c; n -= c; } return true; }
    void abort() { if (u.h) { WinUsb_AbortPipe(u.h, in); WinUsb_AbortPipe(u.h, out); } }
};
