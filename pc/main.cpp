// USB display prototype: capture a monitor, encode on the GPU, send through an adb-forwarded socket.
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <shellapi.h>
#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <mferror.h>
#include <codecapi.h>
#include <strmif.h>
#include <wrl/client.h>
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>
#include <map>
#include <string>
#include <algorithm>
#include <cstdio>
#include <cstdint>
#include <stdexcept>
using Microsoft::WRL::ComPtr;

static int64_t g_freq;
static int64_t ticksToUs(int64_t t) { return t / g_freq * 1000000 + t % g_freq * 1000000 / g_freq; }
static int64_t nowUs() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return ticksToUs(t.QuadPart); }
static void check(HRESULT hr, const char* what) {
    if (FAILED(hr)) { char b[200]; sprintf_s(b, "%s failed: 0x%08X", what, (unsigned)hr); throw std::runtime_error(b); }
}

// PC -> tablet message types, then tablet -> PC.
enum : uint8_t { CONFIG = 1, VIDEO = 2, CURSOR_POS = 3, CURSOR_SHAPE = 4, PING = 5, WIFI_KEY = 6, PONG = 10, DECODED = 11, RENDERED = 12, TOUCH = 13, WIFI_ADDRESS = 14 };
#pragma pack(push, 1)
struct Header { uint8_t type; uint32_t len; int64_t ts; };
#pragma pack(pop)

#include "usb.h"
#include "monitor.h"
#include "autostart.h"
#include "wifi.h"

struct Options { int monitor = -1, /* -1: the virtual monitor, else the primary one */ fps = 60, mbps = 30, seconds = 0, port = 27283; bool hevc = true, synthetic = false, activity = false, retry = false, touchtest = false, viaAdb = false, wifiOnly = false; int limit = 0; /* Test aid: Mbit/s that the network pretends to have. */ };
struct Record { int64_t submit = 0, encoded = 0, sent = 0, recv = 0, decoded = 0, rendered = 0; size_t bytes = 0; };

struct Link {
    UsbPipe usb; wifi::Pipe air; bool viaUsb = false, viaWifi = false; SOCKET s = INVALID_SOCKET; std::mutex m; std::atomic<bool> alive{ false };
    void open(int port) {
        s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        int one = 1; setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (char*)&one, sizeof one);
        int buf = 256 * 1024; setsockopt(s, SOL_SOCKET, SO_SNDBUF, (char*)&buf, sizeof buf);
        sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons((u_short)port); inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
        if (connect(s, (sockaddr*)&a, sizeof a)) throw std::runtime_error("cannot connect: is adb forward set up?");
        // adb accepts locally even with no app listening, so wait for the app's hello byte.
        char hello = 0; if (recv(s, &hello, 1, 0) != 1 || hello != 'U') throw std::runtime_error("tablet app is not listening");
        alive = true;
    }
    void openUsb() { usb.open(); viaUsb = true; alive = true; }
    // The cable always goes first. Wi-Fi is used when it is switched on and the tablet is not on the cable.
    void openAny(bool wifiOnly) {
        std::string why = "waiting for the tablet"; if (!wifiOnly) try { openUsb(); return; } catch (const std::exception& e) { why = e.what(); }
        auto st = wifi::state(); if (st.key.empty()) throw std::runtime_error(why);
        sockaddr_in a{}, from{}; if (wifi::find(st.key, a, from) && air.open(a, st.key, &from)) { char t[2][20]; inet_ntop(AF_INET, &a.sin_addr, t[0], 20); inet_ntop(AF_INET, &from.sin_addr, t[1], 20); printf("Wi-Fi link: %s to %s\n", t[1], t[0]); viaWifi = true; alive = true; return; }
        throw std::runtime_error(pairedPaths().empty() ? "waiting for the tablet on the cable or Wi-Fi" : why);
    }
    void stop() { alive = false; if (viaWifi) air.abort(); else if (viaUsb) usb.abort(); else shutdown(s, SD_BOTH); }
    ~Link() { if (s != INVALID_SOCKET) closesocket(s); }
    bool all(const char* p, size_t n) { while (n) { int k = ::send(s, p, (int)std::min<size_t>(n, 1 << 20), 0); if (k <= 0) { alive = false; return false; } p += k; n -= k; } return true; }
    void send(uint8_t type, int64_t ts, const void* d, size_t n) {
        std::lock_guard<std::mutex> l(m); Header h{ type, (uint32_t)n, ts };
        if (viaWifi) { if (!alive || !air.write(&h, sizeof h, d, n)) alive = false; return; }
        // One message per USB transfer, so the tablet can always find message boundaries again.
        if (viaUsb) { static thread_local std::vector<char> b; b.resize(sizeof h + n); memcpy(b.data(), &h, sizeof h); if (n) memcpy(b.data() + sizeof h, d, n); if (!usb.write(b.data(), b.size())) alive = false; return; }
        if (n < 1400) { char b[1500]; memcpy(b, &h, sizeof h); if (n) memcpy(b + sizeof h, d, n); all(b, sizeof h + n); }
        else if (all((char*)&h, sizeof h)) all((const char*)d, n);
    }
    bool read(void* d, size_t n) { char* p = (char*)d; if (viaWifi) { if (!air.read(p, n)) alive = false; return alive; } if (viaUsb) { if (!usb.read(p, n)) alive = false; return alive; } while (n) { int k = recv(s, p, (int)n, 0); if (k <= 0) { alive = false; return false; } p += k; n -= k; } return true; }
};

// Test aid: a small window that never takes focus and repaints constantly on the captured monitor.
static void activityWindow(RECT r, std::atomic<bool>& alive) {
    HWND w = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP, r.right - 420, r.top + 60, 360, 200, nullptr, nullptr, nullptr, nullptr);
    ShowWindow(w, SW_SHOWNOACTIVATE); int n = 0; timeBeginPeriod(1);
    while (alive) {
        MSG m; while (PeekMessage(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessage(&m);
        HDC d = GetDC(w); RECT a{ 0, 0, 360, 200 }; HBRUSH b = CreateSolidBrush(RGB(n * 3 % 256, 90, 160)); FillRect(d, &a, b); DeleteObject(b);
        char t[40]; sprintf_s(t, "latency test %d", n++); TextOutA(d, 20 + n * 2 % 200, 90, t, (int)strlen(t)); ReleaseDC(w, d); GdiFlush(); Sleep(8);
    }
    DestroyWindow(w);
}

// Turns tablet contacts into Windows touch input. Coordinates arrive as 0..65535 across the streamed monitor.
struct Contact { int32_t id, action, x, y; }; // action: 0 down, 1 move, 2 up, 3 cancel
struct Touch {
    HSYNTHETICPOINTERDEVICE dev = nullptr; std::mutex m; std::map<int, POINT> held; RECT r{}; int errors = 0, frames = 0;
    void open(RECT rect) { r = rect; dev = CreateSyntheticPointerDevice(PT_TOUCH, 10, POINTER_FEEDBACK_DEFAULT); if (!dev) printf("touch unavailable: %lu\n", GetLastError()); }
    ~Touch() { if (dev) { releaseAll(); DestroySyntheticPointerDevice(dev); } }
    static POINTER_TYPE_INFO make(int id, POINT p, POINTER_FLAGS f) {
        POINTER_TYPE_INFO t{}; t.type = PT_TOUCH; auto& i = t.touchInfo; i.pointerInfo.pointerType = PT_TOUCH; i.pointerInfo.pointerId = id; i.pointerInfo.pointerFlags = f;
        // The synthetic device measures from the top-left of the whole desktop, not from the primary monitor.
        i.pointerInfo.ptPixelLocation = { p.x - GetSystemMetrics(SM_XVIRTUALSCREEN), p.y - GetSystemMetrics(SM_YVIRTUALSCREEN) }; return t;
    }
    void inject(std::vector<POINTER_TYPE_INFO>& v) { if (v.empty()) return; frames++; if (!InjectSyntheticPointerInput(dev, v.data(), (UINT32)v.size()) && errors++ < 5) printf("touch rejected: %lu\n", GetLastError()); }
    void handle(const Contact* c, int n) {
        if (!dev) return; std::lock_guard<std::mutex> l(m); std::vector<POINTER_TYPE_INFO> v;
        for (int i = 0; i < n; i++) {
            int a = c[i].action; bool known = held.count(c[i].id); if (c[i].id < 0 || c[i].id > 9 || (!known && a != 0)) continue;
            POINT p{ r.left + (LONG)((int64_t)std::clamp(c[i].x, 0, 65535) * (r.right - r.left - 1) / 65535), r.top + (LONG)((int64_t)std::clamp(c[i].y, 0, 65535) * (r.bottom - r.top - 1) / 65535) };
            POINTER_FLAGS f = a >= 2 ? POINTER_FLAG_UP | (a == 3 ? POINTER_FLAG_CANCELED : 0) : POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT | (known ? POINTER_FLAG_UPDATE : POINTER_FLAG_DOWN);
            v.push_back(make(c[i].id, p, f)); if (a >= 2) held.erase(c[i].id); else held[c[i].id] = p;
        }
        inject(v);
    }
    // Windows drops a contact that goes quiet, so a finger held still has to be repeated.
    void keepAlive() { std::lock_guard<std::mutex> l(m); std::vector<POINTER_TYPE_INFO> v; for (auto& [id, p] : held) v.push_back(make(id, p, POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT | POINTER_FLAG_UPDATE)); if (dev) inject(v); }
    void releaseAll() { std::lock_guard<std::mutex> l(m); std::vector<POINTER_TYPE_INFO> v; for (auto& [id, p] : held) v.push_back(make(id, p, POINTER_FLAG_UP | POINTER_FLAG_CANCELED)); inject(v); held.clear(); }
};

// Test aid: a faint overlay over every monitor that logs touches, so simulated taps never reach real windows.
static LRESULT CALLBACK touchProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_POINTERDOWN || m == WM_POINTERUP || m == WM_POINTERUPDATE) {
        static std::map<UINT32, int> moves; static size_t most = 0; UINT32 id = GET_POINTERID_WPARAM(w); POINTER_INFO i{}; GetPointerInfo(id, &i);
        if (i.pointerType == PT_TOUCH) {
            if (m == WM_POINTERDOWN) { moves[id] = 0; most = moves.size(); printf("  window got DOWN at %ld,%ld (fingers %zu)\n", i.ptPixelLocation.x, i.ptPixelLocation.y, most); }
            else if (m == WM_POINTERUPDATE) moves[id]++; else { printf("  window got UP   at %ld,%ld after %d moves%s\n", i.ptPixelLocation.x, i.ptPixelLocation.y, moves[id], i.pointerFlags & POINTER_FLAG_CANCELED ? " CANCELED" : ""); moves.erase(id); }
        }
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
static void touchWindow(std::atomic<bool>& alive, std::atomic<bool>& ready) {
    WNDCLASSW c{}; c.lpfnWndProc = touchProc; c.hInstance = GetModuleHandle(nullptr); c.lpszClassName = L"UsbDisplayTouchTest"; c.hbrBackground = (HBRUSH)GetStockObject(GRAY_BRUSH); RegisterClassW(&c);
    HWND w = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED, c.lpszClassName, L"", WS_POPUP, GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN), GetSystemMetrics(SM_CXVIRTUALSCREEN), GetSystemMetrics(SM_CYVIRTUALSCREEN), nullptr, nullptr, c.hInstance, nullptr);
    SetLayeredWindowAttributes(w, 0, 60, LWA_ALPHA); ShowWindow(w, SW_SHOWNOACTIVATE); ready = IsWindowVisible(w);
    while (alive) { MSG m; while (PeekMessage(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessage(&m); Sleep(2); }
    ready = false; DestroyWindow(w); UnregisterClassW(c.lpszClassName, c.hInstance);
}

static void setStatus(const std::string&);
static bool isVirtual(const wchar_t* device) {
    DISPLAY_DEVICEW d{ sizeof d }; for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &d, 0); i++) if (!wcscmp(d.DeviceName, device)) return wcsstr(d.DeviceString, L"Virtual Display Driver") != nullptr;
    return false;
}

struct Session {
    Options o; Link link; Touch touch; std::vector<int64_t> touchLag; std::atomic<bool> overlay{ false }; std::atomic<int64_t> lastPong{ 0 };
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx; ComPtr<IDXGIOutput1> output; ComPtr<IDXGIOutputDuplication> dup;
    ComPtr<ID3D11Texture2D> desktop; std::vector<ComPtr<ID3D11Texture2D>> pool; size_t next = 0;
    ComPtr<ID3D11VideoDevice> vdev; ComPtr<ID3D11VideoContext> vctx; ComPtr<ID3D11VideoProcessor> vp; ComPtr<ID3D11VideoProcessorEnumerator> ven;
    ComPtr<IMFTransform> enc; ComPtr<IMFMediaEventGenerator> events; ComPtr<IMFDXGIDeviceManager> mgr;
    UINT w = 0, h = 0; RECT rect{}; std::atomic<int> need{ 0 }, inflight{ 0 }; HANDLE wake = CreateEvent(nullptr, FALSE, FALSE, nullptr);
    std::mutex rm; std::map<int64_t, Record> rec; int64_t bestRtt = INT64_MAX, offset = 0; std::vector<int64_t> rtts;
    std::wstring twin; // The real monitor that Windows duplicates on the tablet, if any.
    ComPtr<ICodecAPI> codec; std::atomic<int> rate{ 0 }; int applied = 0, calm = 0, windowN = 0; int64_t windowT = 0, windowSum = 0; // Wi-Fi only: Mbit/s
    // Lowers the picture's data rate while frames take long to arrive, and raises it again once the network has been quick for a few seconds.
    void adapt(int64_t transit) {
        windowSum += transit; windowN++; int64_t t = nowUs(); if (!windowT) windowT = t; if (t - windowT < 1000000 || windowN < 5) return;
        double ms = windowSum / 1000.0 / windowN; windowSum = windowN = 0; windowT = t; int now = rate, want = now;
        if (ms > 25) { want = std::max(5, now * 7 / 10); calm = 0; } else if (ms > 12) calm = 0; else if (++calm >= 4) { want = std::min(o.mbps, now + std::max(1, now / 4)); calm = 0; }
        if (want != now) { rate = want; printf("frames take %.0f ms over Wi-Fi: %d Mbit/s\n", ms, want); }
    }
    bool lost = false, linked = false; int captured = 0, skipped = 0, cursorMsgs = 0;

    ~Session() { CloseHandle(wake); }

    void initDevice() {
        ComPtr<IDXGIFactory1> f; check(CreateDXGIFactory1(IID_PPV_ARGS(&f)), "CreateDXGIFactory1");
        ComPtr<IDXGIAdapter1> a, pick; int idx = 0, chosen = -1; bool foundVirtual = false; if (o.monitor < 0) twin = vmon::partner();
        for (UINT i = 0; f->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; i++) {
            DXGI_ADAPTER_DESC1 ad; a->GetDesc1(&ad); ComPtr<IDXGIOutput> out;
            for (UINT j = 0; a->EnumOutputs(j, &out) != DXGI_ERROR_NOT_FOUND; j++) {
                DXGI_OUTPUT_DESC d; out->GetDesc(&d);
                bool virt = twin.empty() ? isVirtual(d.DeviceName) : twin == d.DeviceName, prim = !d.DesktopCoordinates.left && !d.DesktopCoordinates.top;
                printf("monitor %d: %ls%s (%ldx%ld)\n", idx, d.DeviceName, virt ? twin.empty() ? " virtual" : " duplicated on the tablet" : prim ? " primary" : "", d.DesktopCoordinates.right - d.DesktopCoordinates.left, d.DesktopCoordinates.bottom - d.DesktopCoordinates.top);
                bool take = o.monitor >= 0 ? idx == o.monitor : (virt && !foundVirtual) || (prim && !foundVirtual); foundVirtual |= virt; idx++;
                if (take) { chosen = idx - 1; pick = a; output.Reset(); check(out.As(&output), "IDXGIOutput1"); rect = d.DesktopCoordinates; }
            }
        }
        if (!pick || (o.monitor < 0 && !foundVirtual && vmon::expected())) throw std::runtime_error("the monitor is not ready");
        printf("streaming monitor %d\n", chosen); w = rect.right - rect.left; h = rect.bottom - rect.top;
        D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_1;
        check(D3D11CreateDevice(pick.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, &fl, 1, D3D11_SDK_VERSION, &dev, nullptr, &ctx), "D3D11CreateDevice");
        ComPtr<ID3D11Multithread> mt; ctx.As(&mt); mt->SetMultithreadProtected(TRUE);
        ComPtr<IDXGIDevice1> xd; dev.As(&xd); xd->SetGPUThreadPriority(7); xd->SetMaximumFrameLatency(1);
        if (!o.synthetic) check(output->DuplicateOutput(dev.Get(), &dup), "DuplicateOutput");

        D3D11_TEXTURE2D_DESC t{ w, h, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0 };
        check(dev->CreateTexture2D(&t, nullptr, &desktop), "desktop texture");
        t.Format = DXGI_FORMAT_NV12; t.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_VIDEO_ENCODER;
        for (int i = 0; i < 6; i++) {
            ComPtr<ID3D11Texture2D> x; HRESULT hr = dev->CreateTexture2D(&t, nullptr, &x);
            if (FAILED(hr)) { t.BindFlags = D3D11_BIND_RENDER_TARGET; hr = dev->CreateTexture2D(&t, nullptr, &x); }
            check(hr, "NV12 texture"); pool.push_back(x);
        }
        check(dev.As(&vdev), "video device"); check(ctx.As(&vctx), "video context");
        D3D11_VIDEO_PROCESSOR_CONTENT_DESC c{ D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE, { (UINT)o.fps, 1 }, w, h, { (UINT)o.fps, 1 }, w, h, D3D11_VIDEO_USAGE_OPTIMAL_SPEED };
        check(vdev->CreateVideoProcessorEnumerator(&c, &ven), "processor enumerator"); check(vdev->CreateVideoProcessor(ven.Get(), 0, &vp), "video processor");
        ComPtr<ID3D11VideoContext1> v1;
        if (SUCCEEDED(vctx.As(&v1))) {
            v1->VideoProcessorSetStreamColorSpace1(vp.Get(), 0, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
            v1->VideoProcessorSetOutputColorSpace1(vp.Get(), DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709);
        }
        vctx->VideoProcessorSetStreamAutoProcessingMode(vp.Get(), 0, FALSE);
    }

    void initEncoder() {
        GUID sub = o.hevc ? MFVideoFormat_HEVC : MFVideoFormat_H264; MFT_REGISTER_TYPE_INFO out{ MFMediaType_Video, sub }; IMFActivate** acts = nullptr; UINT32 n = 0;
        check(MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER, nullptr, &out, &acts, &n), "MFTEnumEx");
        if (!n) throw std::runtime_error("no hardware encoder");
        LPWSTR name = nullptr; UINT32 nl; acts[0]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &name, &nl); printf("encoder: %ls\n", name ? name : L"?"); CoTaskMemFree(name);
        HRESULT hr = acts[0]->ActivateObject(IID_PPV_ARGS(&enc)); for (UINT i = 0; i < n; i++) acts[i]->Release(); CoTaskMemFree(acts); check(hr, "encoder activate");
        ComPtr<IMFAttributes> at; check(enc->GetAttributes(&at), "encoder attributes"); at->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE); at->SetUINT32(MF_LOW_LATENCY, TRUE);
        UINT tok; check(MFCreateDXGIDeviceManager(&tok, &mgr), "device manager"); check(mgr->ResetDevice(dev.Get(), tok), "ResetDevice");
        check(enc->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, (ULONG_PTR)mgr.Get()), "SET_D3D_MANAGER");
        ComPtr<ICodecAPI> api; enc.As(&api); codec = api; rate = applied = o.mbps;
        auto set = [&](const GUID& g, ULONG v, bool b, const char* nm) { VARIANT x; VariantInit(&x); if (b) { x.vt = VT_BOOL; x.boolVal = v ? VARIANT_TRUE : VARIANT_FALSE; } else { x.vt = VT_UI4; x.ulVal = v; } HRESULT r = api ? api->SetValue(&g, &x) : E_NOINTERFACE; if (FAILED(r)) printf("  encoder option %s not applied (0x%08X)\n", nm, (unsigned)r); };
        set(CODECAPI_AVLowLatencyMode, 1, true, "low latency"); set(CODECAPI_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_CBR, false, "CBR");
        set(CODECAPI_AVEncCommonMeanBitRate, o.mbps * 1000000, false, "bitrate"); set(CODECAPI_AVEncMPVDefaultBPictureCount, 0, false, "no B-frames");
        set(CODECAPI_AVEncMPVGOPSize, o.fps * 10, false, "GOP"); set(CODECAPI_AVEncCommonQualityVsSpeed, 0, false, "speed");
        auto type = [&](const GUID& s) { ComPtr<IMFMediaType> m; MFCreateMediaType(&m); m->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video); m->SetGUID(MF_MT_SUBTYPE, s); MFSetAttributeSize(m.Get(), MF_MT_FRAME_SIZE, w, h); MFSetAttributeRatio(m.Get(), MF_MT_FRAME_RATE, o.fps, 1); MFSetAttributeRatio(m.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1); m->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
            m->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709); m->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709); m->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709); m->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235); return m; };
        auto ot = type(sub); ot->SetUINT32(MF_MT_AVG_BITRATE, o.mbps * 1000000); if (!o.hevc) ot->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
        check(enc->SetOutputType(0, ot.Get(), 0), "SetOutputType"); check(enc->SetInputType(0, type(MFVideoFormat_NV12).Get(), 0), "SetInputType");
        check(enc.As(&events), "event generator");
        check(enc->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0), "begin streaming"); check(enc->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0), "start of stream");
    }

    void encoderLoop() {
        while (link.alive) {
            ComPtr<IMFMediaEvent> e; HRESULT hr = events->GetEvent(MF_EVENT_FLAG_NO_WAIT, &e);
            if (hr == MF_E_NO_EVENTS_AVAILABLE) { Sleep(0); std::this_thread::sleep_for(std::chrono::microseconds(200)); continue; }
            if (FAILED(hr)) break;
            MediaEventType t; e->GetType(&t);
            if (t == METransformNeedInput) { need++; SetEvent(wake); }
            else if (t == METransformHaveOutput) {
                MFT_OUTPUT_STREAM_INFO si{}; enc->GetOutputStreamInfo(0, &si); MFT_OUTPUT_DATA_BUFFER b{}; ComPtr<IMFSample> own;
                if (!(si.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES))) { ComPtr<IMFMediaBuffer> mb; MFCreateSample(&own); MFCreateMemoryBuffer(std::max<DWORD>(si.cbSize, w * h), &mb); own->AddBuffer(mb.Get()); b.pSample = own.Get(); }
                DWORD st = 0; hr = enc->ProcessOutput(0, 1, &b, &st); if (b.pEvents) b.pEvents->Release();
                if (FAILED(hr)) { printf("ProcessOutput 0x%08X\n", (unsigned)hr); if (hr == MF_E_TRANSFORM_STREAM_CHANGE) { ComPtr<IMFMediaType> mt; enc->GetOutputAvailableType(0, 0, &mt); enc->SetOutputType(0, mt.Get(), 0); } continue; }
                ComPtr<IMFSample> smp; if (own) smp = own; else smp.Attach(b.pSample);
                LONGLONG st100 = 0; smp->GetSampleTime(&st100); int64_t ts = st100 / 10; ComPtr<IMFMediaBuffer> mb; smp->ConvertToContiguousBuffer(&mb); BYTE* p; DWORD len; mb->Lock(&p, nullptr, &len);
                int64_t t0 = nowUs(); if (o.limit) std::this_thread::sleep_for(std::chrono::microseconds(int64_t(len) * 8 / o.limit)); link.send(VIDEO, ts, p, len); int64_t t1 = nowUs(); mb->Unlock();
                std::lock_guard<std::mutex> l(rm); auto& r = rec[ts]; r.encoded = t0; r.sent = t1; r.bytes = len;
            }
        }
    }

    void receiveLoop() {
        Header h; int64_t v[40];
        while (link.read(&h, sizeof h) && h.len <= sizeof v && link.read(v, h.len)) {
            if (h.type == PONG) { lastPong = nowUs(); int64_t t1 = nowUs(), rtt = t1 - h.ts; std::lock_guard<std::mutex> l(rm); rtts.push_back(rtt); if (rtt < bestRtt) { bestRtt = rtt; offset = v[0] - (h.ts + t1) / 2; } }
            else if (h.type == DECODED) { inflight--; SetEvent(wake); std::lock_guard<std::mutex> l(rm); auto& r = rec[h.ts]; r.recv = v[0]; r.decoded = v[1]; if (link.viaWifi && r.encoded && bestRtt < INT64_MAX) adapt(r.recv - offset - r.encoded); }
            else if (h.type == WIFI_ADDRESS && link.viaUsb) { if (h.len == 8) wifi::remember((uint32_t)v[0]); } // Lets Wi-Fi work later even when a broadcast cannot reach the tablet.
            else if (h.type == TOUCH) {
                Contact c[10]; int n = std::min<int>(h.len / 32, 10); for (int i = 0; i < n; i++) c[i] = { (int)v[i * 4], (int)v[i * 4 + 1], (int)v[i * 4 + 2], (int)v[i * 4 + 3] };
                if (!o.touchtest || overlay) touch.handle(c, n);
                std::lock_guard<std::mutex> l(rm); if (touchLag.size() < 100000) touchLag.push_back(nowUs() + offset - h.ts);
            }
            else if (h.type == RENDERED) { std::lock_guard<std::mutex> l(rm); rec[h.ts].rendered = v[0]; }
        }
        link.alive = false; SetEvent(wake);
    }

    void encode(int64_t ts) {
        if (int r = rate; r != applied) { applied = r; VARIANT x; VariantInit(&x); x.vt = VT_UI4; x.ulVal = r * 1000000; HRESULT hr = codec ? codec->SetValue(&CODECAPI_AVEncCommonMeanBitRate, &x) : E_NOINTERFACE; if (FAILED(hr)) { static bool told = false; if (!told) printf("data rate not changed (0x%08X)\n", (unsigned)hr); told = true; } }
        auto& t = pool[next++ % pool.size()]; ComPtr<ID3D11VideoProcessorInputView> iv; ComPtr<ID3D11VideoProcessorOutputView> ov;
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC id{ 0, D3D11_VPIV_DIMENSION_TEXTURE2D, { 0, 0 } }; D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC od{ D3D11_VPOV_DIMENSION_TEXTURE2D };
        check(vdev->CreateVideoProcessorInputView(desktop.Get(), ven.Get(), &id, &iv), "input view"); check(vdev->CreateVideoProcessorOutputView(t.Get(), ven.Get(), &od, &ov), "output view");
        D3D11_VIDEO_PROCESSOR_STREAM s{}; s.Enable = TRUE; s.pInputSurface = iv.Get(); check(vctx->VideoProcessorBlt(vp.Get(), ov.Get(), 0, 1, &s), "Blt");
        ComPtr<IMFMediaBuffer> mb; check(MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), t.Get(), 0, FALSE, &mb), "surface buffer"); DWORD len; mb->GetMaxLength(&len); mb->SetCurrentLength(len);
        ComPtr<IMFSample> smp; MFCreateSample(&smp); smp->AddBuffer(mb.Get()); smp->SetSampleTime(ts * 10); smp->SetSampleDuration(10000000 / o.fps);
        { std::lock_guard<std::mutex> l(rm); rec[ts].submit = nowUs(); }
        need--; inflight++; check(enc->ProcessInput(0, smp.Get(), 0), "ProcessInput"); captured++;
    }

    void sendShape(const DXGI_OUTDUPL_POINTER_SHAPE_INFO& i, const std::vector<BYTE>& src) {
        bool mono = i.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME; UINT ch = mono ? i.Height / 2 : i.Height; std::vector<uint8_t> m(16 + (size_t)i.Width * ch * 4); int32_t hd[4] = { (int)i.Width, (int)ch, i.HotSpot.x, i.HotSpot.y }; memcpy(m.data(), hd, 16); auto* px = (uint32_t*)(m.data() + 16);
        for (UINT y = 0; y < ch; y++) for (UINT x = 0; x < i.Width; x++) {
            uint32_t c;
            if (mono) { bool a = src[y * i.Pitch + x / 8] >> (7 - x % 8) & 1, b = src[(y + ch) * i.Pitch + x / 8] >> (7 - x % 8) & 1; c = a ? (b ? 0xFF000000u : 0) : (b ? 0xFFFFFFFFu : 0xFF000000u); }
            else { c = *(const uint32_t*)&src[y * i.Pitch + x * 4]; if (i.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR) c = (c >> 24) ? ((c & 0xFFFFFF) ? 0xFF000000u : 0) : (c | 0xFF000000u); }
            px[y * i.Width + x] = c;
        }
        link.send(CURSOR_SHAPE, nowUs(), m.data(), m.size());
    }

    void drawSynthetic(int n) {
        ComPtr<ID3D11RenderTargetView> rtv; dev->CreateRenderTargetView(desktop.Get(), nullptr, &rtv); ComPtr<ID3D11DeviceContext1> c1; ctx.As(&c1);
        float bg[4] = { .12f, .14f, .18f, 1 }; ctx->ClearRenderTargetView(rtv.Get(), bg);
        for (int i = 0; i < 60; i++) { LONG x = (i * 211 + n * (3 + i % 9)) % (w - 200), y = (i * 137 + n * (2 + i % 5)) % (h - 120); float c[4] = { (i * 37 % 100) / 100.f, (i * 53 % 100) / 100.f, (i * 71 % 100) / 100.f, 1 }; D3D11_RECT r{ x, y, x + 200, y + 120 }; c1->ClearView(rtv.Get(), c, &r, 1); }
    }

    void run() {
        if (o.viaAdb) link.open(o.port); else link.openAny(o.wifiOnly);
        wifi::Quiet quiet; if (link.viaWifi) quiet.start(link.air.local);
        linked = true; { // Switching the monitor on takes a moment; keep pinging so the tablet does not give up meanwhile.
            std::atomic<bool> busy{ true }; std::thread ping([&] { while (busy) { link.send(PING, nowUs(), nullptr, 0); Sleep(200); } }); struct Join { std::atomic<bool>& b; std::thread& t; ~Join() { b = false; t.join(); } } join{ busy, ping };
            if (o.monitor < 0 && vmon::expected() && !vmon::on()) throw std::runtime_error("the virtual monitor did not switch on");
            initDevice(); initEncoder();
        }
        lastPong = nowUs();
        int32_t cfg[4] = { (int)w, (int)h, o.hevc ? 1 : 0, o.fps }; link.send(CONFIG, nowUs(), cfg, sizeof cfg);
        setStatus(link.viaWifi ? "connected over Wi-Fi" : "connected"); std::thread te([this] { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST); encoderLoop(); }), tr([this] { receiveLoop(); });
        touch.open(rect); wifi::Bytes sentKey;
        // Plugging in the cable during a Wi-Fi session moves the screen to the cable. A cable that was already there did not work, so only a new one counts.
        std::atomic<bool> cable{ false }; std::thread tc; if (link.viaWifi && !o.wifiOnly) tc = std::thread([&] { bool before = !pairedPaths().empty(); while (link.alive && !cable) { for (int i = 0; i < 10 && link.alive; i++) Sleep(100); bool is = !pairedPaths().empty(); if (is && !before) cable = true; before = is; } });
        struct JoinCable { Link& l; std::thread& t; ~JoinCable() { l.alive = false; if (t.joinable()) t.join(); } } joinCable{ link, tc };
        std::thread ta; if (o.touchtest) ta = std::thread([this] { touchWindow(link.alive, overlay); }); else if (o.activity) ta = std::thread([this] { activityWindow(rect, link.alive); });
        int64_t start = nowUs(), lastPing = 0, lastTouch = 0, lastMode = start, pinchStep = 0, frameTs = 0, nextSynth = start; int n = 0; bool dirty = false; std::vector<BYTE> shape;
        try {
            while (link.alive && (!o.seconds || nowUs() - start < o.seconds * 1000000LL)) {
                if (nowUs() - lastPing > 100000) {
                    lastPing = nowUs(); link.send(PING, lastPing, nullptr, 0);
                    // Only timed tests need the full history; otherwise it would grow all day.
                    if (!o.seconds) { std::lock_guard<std::mutex> l(rm); while (rec.size() > 600) rec.erase(rec.begin()); if (rtts.size() > 1000) rtts.clear(); if (touchLag.size() > 1000) touchLag.clear(); }
                }
                if (cable) throw std::runtime_error("switching to the cable");
                if (link.viaUsb) { auto k = wifi::state().key; if (k != sentKey) { sentKey = k; if (!k.empty()) link.send(WIFI_KEY, nowUs(), k.data(), k.size()); } } // The cable pairs Wi-Fi without typing the code.
                if (nowUs() - lastPong > 3000000) throw std::runtime_error("the tablet stopped answering");
                // Leaving duplicate mode does not disturb the real monitor's capture, so it has to be noticed here.
                if (!twin.empty() && nowUs() - lastMode > 1000000) { lastMode = nowUs(); if (vmon::partner() != twin) throw std::runtime_error("the display changed"); }
                if (nowUs() - lastTouch > 40000) { lastTouch = nowUs(); touch.keepAlive(); }
                if (o.touchtest && overlay && nowUs() - start > 6000000 + pinchStep * 16000 && pinchStep <= 30) { // Two-finger spread, fed through the same path as real touches.
                    int a = pinchStep == 0 ? 0 : pinchStep == 30 ? 2 : 1, k = (int)pinchStep * 500; Contact c[2] = { { 0, a, 30000 - k, 32768 }, { 1, a, 35000 + k, 32768 } }; if (!a) printf("two-finger test\n"); touch.handle(c, 2); pinchStep++;
                }
                if (o.synthetic) {
                    if (nowUs() >= nextSynth) { if (dirty) skipped++; drawSynthetic(n++); frameTs = nowUs(); dirty = true; nextSynth += 1000000 / o.fps; }
                    else if (!dirty || need <= 0 || inflight >= 3) WaitForSingleObject(wake, 1);
                } else {
                    DXGI_OUTDUPL_FRAME_INFO fi{}; ComPtr<IDXGIResource> res; HRESULT hr = dup->AcquireNextFrame(dirty ? 1 : 8, &fi, &res);
                    if (hr == DXGI_ERROR_ACCESS_LOST) throw std::runtime_error("the display changed");
                    if (SUCCEEDED(hr)) {
                        if (fi.LastMouseUpdateTime.QuadPart) { int32_t p[3] = { fi.PointerPosition.Position.x, fi.PointerPosition.Position.y, fi.PointerPosition.Visible }; link.send(CURSOR_POS, ticksToUs(fi.LastMouseUpdateTime.QuadPart), p, sizeof p); cursorMsgs++; }
                        if (fi.PointerShapeBufferSize) { shape.resize(fi.PointerShapeBufferSize); UINT need2; DXGI_OUTDUPL_POINTER_SHAPE_INFO si; if (SUCCEEDED(dup->GetFramePointerShape((UINT)shape.size(), shape.data(), &need2, &si))) sendShape(si, shape); }
                        if (fi.LastPresentTime.QuadPart) { ComPtr<ID3D11Texture2D> tex; res.As(&tex); ctx->CopyResource(desktop.Get(), tex.Get()); if (dirty) skipped++; frameTs = ticksToUs(fi.LastPresentTime.QuadPart); dirty = true; }
                        dup->ReleaseFrame();
                    } else if (hr != DXGI_ERROR_WAIT_TIMEOUT) check(hr, "AcquireNextFrame");
                }
                if (dirty && need > 0 && inflight < 3) { encode(frameTs); dirty = false; }
            }
            lost = !link.alive; Sleep(300);
        } catch (...) { link.stop(); te.join(); tr.join(); if (ta.joinable()) ta.join(); throw; }
        link.stop(); te.join(); tr.join(); if (ta.joinable()) ta.join(); report((nowUs() - start) / 1e6);
    }

    void report(double secs) {
        std::vector<double> v[6]; size_t bytes = 0; int done = 0;
        for (auto& [ts, r] : rec) { bytes += r.bytes; if (!r.submit || !r.encoded || !r.decoded) continue; done++;
            v[0].push_back((r.submit - ts) / 1e3); v[1].push_back((r.encoded - r.submit) / 1e3); v[2].push_back((r.recv - offset - r.encoded) / 1e3); v[3].push_back((r.decoded - r.recv) / 1e3); v[4].push_back((r.decoded - offset - ts) / 1e3); }
        printf("clock offset us %lld\n", (long long)offset); printf("\n%.1f s, submitted %d, fully timed %d, skipped %d, %.1f fps, %.1f Mbit/s, cursor updates %d, best round trip %.2f ms\n", secs, captured, done, skipped, captured / secs, bytes * 8 / secs / 1e6, cursorMsgs, bestRtt / 1e3);
        const char* nm[6] = { "present -> submit", "encode", "USB transfer", "decode", "TOTAL to decoded", "" }; printf("%-18s %8s %8s %8s\n", "stage (ms)", "median", "p95", "max");
        for (int i = 0; i < 6; i++) if (!v[i].empty()) { auto& a = v[i]; std::sort(a.begin(), a.end()); printf("%-18s %8.1f %8.1f %8.1f\n", nm[i], a[a.size() / 2], a[a.size() * 95 / 100], a.back()); }
        if (!touchLag.empty()) { std::sort(touchLag.begin(), touchLag.end()); printf("touch: %zu events, tablet -> Windows median %.1f ms, p95 %.1f ms, rejected %d\n", touchLag.size(), touchLag[touchLag.size() / 2] / 1e3, touchLag[touchLag.size() * 95 / 100] / 1e3, touch.errors); }
        if (!rtts.empty()) { std::sort(rtts.begin(), rtts.end()); printf("cursor path estimate (half round trip): median %.2f ms, p95 %.2f ms\n", rtts[rtts.size() / 2] / 2e3, rtts[rtts.size() * 95 / 100] / 2e3); }
    }
};

// Runs adb with a time limit, because a stalled tablet connection otherwise blocks forever.
static void adb(const wchar_t* args, const char* what) {
    std::wstring c = std::wstring(L"\"C:\\Program Files\\SuperDisplay\\adb\\adb.exe\" ") + args; STARTUPINFOW si{ sizeof si }; PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, c.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) throw std::runtime_error("adb.exe not found");
    DWORD code = 1; bool done = WaitForSingleObject(pi.hProcess, 8000) == WAIT_OBJECT_0; if (done) GetExitCodeProcess(pi.hProcess, &code); else TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    if (!done) throw std::runtime_error(std::string(what) + ": the tablet did not answer within 8 s. Close SuperDisplay on the tablet and replug the cable.");
    if (code) throw std::runtime_error(std::string(what) + " failed. Check the cable, USB debugging, and that the tablet is unlocked.");
}

static void setStatus(const std::string&);

#ifdef DEV
#define APP_NAME L"USB Display Dev"
#define TRAY_ID L"UsbDisplayTrayDev"
// Both versions need the same tablet and virtual monitor, so a development build waits its turn.
static bool installedVersionRuns() { return FindWindowW(L"UsbDisplayTray", nullptr) != nullptr; }
#else
#define APP_NAME L"USB Display"
#define TRAY_ID L"UsbDisplayTray"
#endif

static int program(int argc, char** argv) {
#ifdef DEV
    if (argc > 1 && !strcmp(argv[1], "--autostart-test")) return autostart::test();
    if (installedVersionRuns()) { printf("The installed USB Display is running. Exit it from its icon next to the clock first.\n"); return 2; }
#endif
    setvbuf(stdout, nullptr, _IONBF, 0); LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_freq = f.QuadPart;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2); timeBeginPeriod(1);
    WSADATA wd; WSAStartup(MAKEWORD(2, 2), &wd); CoInitializeEx(nullptr, COINIT_MULTITHREADED); MFStartup(MF_VERSION);
    bool launch = false; Options opt; for (int i = 1; i < argc; i++) { std::string a = argv[i]; auto val = [&] { return i + 1 < argc ? atoi(argv[++i]) : 0; };
        if (a == "--monitor-test") return vmon::test(); else if (a == "--wifi-only") opt.wifiOnly = true; else if (a == "--limit") opt.limit = val(); else if (a == "--wifi-address") { in_addr x{}; inet_pton(AF_INET, argv[++i], &x); wifi::remember(x.s_addr); } else if (a == "--wifi-code") { wifi::State st; st.code = argv[++i]; st.key = wifi::keyFromCode(st.code); wifi::g_state = st; } else if (a == "--launch") launch = true; else if (a == "--monitor") opt.monitor = val(); else if (a == "--fps") opt.fps = val(); else if (a == "--mbps") opt.mbps = val(); else if (a == "--seconds") opt.seconds = val(); else if (a == "--port") opt.port = val(); else if (a == "--h264") opt.hevc = false; else if (a == "--touchtest") opt.touchtest = true; else if (a == "--adb") opt.viaAdb = true; else if (a == "--retry") opt.retry = true; else if (a == "--activity") opt.activity = true; else if (a == "--synthetic") opt.synthetic = true; else { printf("unknown option %s\n", a.c_str()); return 2; } }
    // Display changes, the lock screen and unplugging all end a session, so keep reconnecting unless this is a timed test.
    std::string last; bool opened = false; int64_t seen = nowUs(); // When the tablet was last connected.
    for (;;) {
        std::string why = "the tablet disconnected";
        try {
            if (launch && opt.viaAdb) {
                adb((L"forward tcp:" + std::to_wstring(opt.port) + L" localabstract:usbdisplay").c_str(), "USB link setup");
                if (!opened) { adb(L"shell am start -n dev.usbdisplay/.MainActivity", "Opening the tablet app"); Sleep(1500); opened = true; }
            }
            Session s; s.o = opt; struct Mark { Session& s; int64_t& t; ~Mark() { if (s.linked) t = nowUs(); } } mark{ s, seen }; s.run(); if (opt.seconds && !s.lost) return 0;
        } catch (const std::exception& e) { why = e.what(); }
        if (opt.seconds && !opt.retry) { printf("ERROR: %s\n", why.c_str()); return 1; }
        if (why != last) printf("Reconnecting: %s\n", why.c_str());
        setStatus(why); last = why;
        // Unplugged: hand the windows back quickly. Plugged in but silent (locked, app in the background): allow a little longer.
        bool plugged = false; for (auto& p : pairedPaths()) plugged |= isAccessory(p);
        if (!opt.viaAdb && opt.monitor < 0 && nowUs() - seen > (plugged ? 10000000 : wifi::state().key.empty() ? 1500000 : 6000000)) vmon::off();
        Sleep(700);
    }
}

#ifdef TRAY
static HWND g_tray; static NOTIFYICONDATAW g_icon{};
static void setStatus(const std::string& t) {
    static std::string shown; if (t == shown) return; shown = t; printf("status: %s\n", t.c_str()); std::wstring w = APP_NAME L": " + std::wstring(t.begin(), t.end()); wcsncpy_s(g_icon.szTip, w.c_str(), _TRUNCATE);
    if (g_tray) { g_icon.uFlags = NIF_TIP; Shell_NotifyIconW(NIM_MODIFY, &g_icon); }
}
static void showCode(HWND h) {
    std::string c = wifi::state().code; if (c.size() != 12) return; std::wstring t(c.begin(), c.end());
    MessageBoxW(h, (L"Wi-Fi code:   " + t.substr(0, 4) + L" - " + t.substr(4, 4) + L" - " + t.substr(8) + L"\n\n1. Connect the tablet and this PC to the same Wi-Fi network or router, or connect the tablet to this PC's Mobile hotspot.\n2. Open the app on the tablet, tap \"Connect over Wi-Fi\" and type this code.\n\nYou only do this once per tablet. A tablet that is plugged in with the cable gets the code by itself.\n\nSwitching Wi-Fi off in the menu makes this code invalid.").c_str(), APP_NAME, MB_OK | MB_ICONINFORMATION);
}
static LRESULT CALLBACK trayProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    static UINT created = RegisterWindowMessageW(L"TaskbarCreated");
    if (m == created) { g_icon.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP; Shell_NotifyIconW(NIM_ADD, &g_icon); return 0; }
    if (m == WM_APP && (LOWORD(l) == WM_RBUTTONUP || LOWORD(l) == WM_LBUTTONUP)) {
        HMENU menu = CreatePopupMenu(); AppendMenuW(menu, MF_GRAYED, 0, g_icon.szTip); AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        bool startup = autostart::enabled(APP_NAME); AppendMenuW(menu, startup ? MF_CHECKED : 0, 3, L"Start with Windows"); bool air = !wifi::state().code.empty(); AppendMenuW(menu, air ? MF_CHECKED : 0, 4, L"Use Wi-Fi when unplugged"); if (air) AppendMenuW(menu, 0, 5, L"Show Wi-Fi code"); AppendMenuW(menu, 0, 2, L"Display settings"); AppendMenuW(menu, 0, 1, L"Exit"); POINT p; GetCursorPos(&p); SetForegroundWindow(h);
        int c = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, p.x, p.y, 0, h, nullptr); DestroyMenu(menu);
        if (c == 1) DestroyWindow(h); else if (c == 4) { if (!wifi::enable(!air)) MessageBoxW(h, L"Wi-Fi could not be switched on.", APP_NAME, MB_OK | MB_ICONWARNING); else if (!air) showCode(h); } else if (c == 5) showCode(h); else if (c == 3) { if (!autostart::set(APP_NAME, !startup)) MessageBoxW(h, L"Windows did not allow changing this setting.", APP_NAME, MB_OK | MB_ICONWARNING); } else if (c == 2) ShellExecuteW(nullptr, L"open", L"ms-settings:display", nullptr, nullptr, SW_SHOWNORMAL); return 0;
    }
    if (m == WM_DESTROY) { Shell_NotifyIconW(NIM_DELETE, &g_icon); vmon::off(true); PostQuitMessage(0); return 0; }
    if (m == WM_ENDSESSION && w) { vmon::off(true); return 0; }
    return DefWindowProcW(h, m, w, l);
}
int WINAPI WinMain(HINSTANCE inst, HINSTANCE, LPSTR, int) {
#ifdef DEV
    if (installedVersionRuns()) { MessageBoxW(nullptr, L"The installed USB Display is running. Exit it from its icon next to the clock first, then replug the tablet.", APP_NAME, MB_OK | MB_ICONINFORMATION); return 2; }
#endif
    CreateMutexW(nullptr, FALSE, L"Local\\" TRAY_ID); if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;
    wchar_t dir[MAX_PATH]; ExpandEnvironmentStringsW(L"%LOCALAPPDATA%\\" APP_NAME, dir, MAX_PATH); CreateDirectoryW(dir, nullptr);
    
#pragma warning(suppress : 4996) // The _s variant locks the log against readers.
    _wfreopen((std::wstring(dir) + L"\\log.txt").c_str(), L"w", stdout);
    WNDCLASSW c{}; c.lpfnWndProc = trayProc; c.hInstance = inst; c.lpszClassName = TRAY_ID; RegisterClassW(&c); g_tray = CreateWindowW(c.lpszClassName, APP_NAME, 0, 0, 0, 0, 0, nullptr, nullptr, inst, nullptr);
    g_icon.cbSize = sizeof g_icon; g_icon.hWnd = g_tray; g_icon.uID = 1; g_icon.uCallbackMessage = WM_APP; g_icon.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_icon.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1)); if (!g_icon.hIcon) g_icon.hIcon = LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
    wcscpy_s(g_icon.szTip, APP_NAME L": starting"); Shell_NotifyIconW(NIM_ADD, &g_icon);
    wifi::load(); std::thread([] { program(__argc, __argv); }).detach();
    MSG m; while (GetMessage(&m, nullptr, 0, 0) > 0) { TranslateMessage(&m); DispatchMessage(&m); } ExitProcess(0);
}
#else
static void setStatus(const std::string&) {}
int main(int argc, char** argv) { return program(argc, argv); }
#endif
