// Wi-Fi link to a tablet that was paired over the cable. Must match android/src/dev/usbdisplay/WifiLink.java.
// The PC always connects out to the tablet, so Windows Firewall needs no new rule.
#pragma once
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>
#include <bcrypt.h>
#include <dpapi.h>
#include <wlanapi.h>
#include <array>
#include <atomic>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>
#include "monitor.h"
#pragma comment(lib, "bcrypt")
#pragma comment(lib, "crypt32")
#pragma comment(lib, "iphlpapi")
#pragma comment(lib, "wlanapi")
namespace wifi {
#ifdef DEV
static const u_short PORT = 27286;
#else
static const u_short PORT = 27284;
#endif
using Bytes = std::vector<uint8_t>; using Key = std::array<uint8_t, 32>;
static const uint8_t MAGIC[9] = "USBDWIF1"; static const uint32_t MAX_RECORD = 1 << 20; // The tablet only sends short messages.
inline void ok(NTSTATUS s, const char* what) { if (s < 0) throw std::runtime_error(std::string("encryption: ") + what); }
inline Bytes cat(std::initializer_list<Bytes> p) { Bytes r; for (auto& x : p) r.insert(r.end(), x.begin(), x.end()); return r; }
inline Bytes bytes(const void* p, size_t n) { return Bytes((const uint8_t*)p, (const uint8_t*)p + n); }
inline Bytes random(size_t n) { Bytes b(n); ok(BCryptGenRandom(nullptr, b.data(), (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG), "random"); return b; }
inline Bytes sha(const Bytes& d) { Bytes r(32); ok(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, (PUCHAR)d.data(), (ULONG)d.size(), r.data(), 32), "hash"); return r; }
inline Bytes mac(const Bytes& key, const char* label, const Bytes& d) { Bytes m = cat({ bytes(label, strlen(label)), d }), r(32); ok(BCryptHash(BCRYPT_HMAC_SHA256_ALG_HANDLE, (PUCHAR)key.data(), (ULONG)key.size(), m.data(), (ULONG)m.size(), r.data(), 32), "hmac"); return r; }
inline bool same(const uint8_t* a, const uint8_t* b, size_t n) { uint8_t d = 0; while (n--) d |= *a++ ^ *b++; return !d; } // Takes equally long wherever they differ.

struct Gcm {
    BCRYPT_KEY_HANDLE k = nullptr; uint64_t n = 0; ~Gcm() { if (k) BCryptDestroyKey(k); }
    void init(const Bytes& key) { if (k) BCryptDestroyKey(k); k = nullptr; n = 0; ok(BCryptGenerateSymmetricKey(BCRYPT_AES_GCM_ALG_HANDLE, &k, nullptr, 0, (PUCHAR)key.data(), (ULONG)key.size(), 0), "key"); }
    // Works in place; the 16-byte check follows the data. The counter is never repeated, so records cannot be replayed or reordered.
    bool run(bool encrypt, uint8_t* d, uint32_t len, uint8_t* aad) {
        uint8_t iv[12]{}; memcpy(iv, &n, 8); n++; BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO i; BCRYPT_INIT_AUTH_MODE_INFO(i); i.pbNonce = iv; i.cbNonce = 12; i.pbAuthData = aad; i.cbAuthData = 4; i.pbTag = d + len; i.cbTag = 16; ULONG got = 0;
        return (encrypt ? BCryptEncrypt(k, d, len, &i, nullptr, 0, d, len, &got, 0) : BCryptDecrypt(k, d, len, &i, nullptr, 0, d, len, &got, 0)) >= 0 && got == len;
    }
};

struct Pipe {
    SOCKET s = INVALID_SOCKET; Gcm tx, rx; Bytes buf, enc; size_t pos = 0, lim = 0; in_addr local{};
    ~Pipe() { close(); }
    void close() { if (s != INVALID_SOCKET) closesocket(s); s = INVALID_SOCKET; }
    void abort() { if (s != INVALID_SOCKET) shutdown(s, SD_BOTH); }
    bool all(const void* d, size_t n) { auto* p = (const char*)d; while (n) { int k = ::send(s, p, (int)std::min<size_t>(n, 1 << 20), 0); if (k <= 0) return false; p += k; n -= k; } return true; }
    bool get(void* d, size_t n) { auto* p = (char*)d; while (n) { int k = recv(s, p, (int)std::min<size_t>(n, 1 << 20), 0); if (k <= 0) return false; p += k; n -= k; } return true; }
    // Returns false if the tablet cannot be reached; throws if it is reachable but cannot prove that it knows the key.
    bool open(sockaddr_in a, const Bytes& key, const sockaddr_in* from = nullptr) {
        close(); pos = lim = 0; s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP); if (from) bind(s, (sockaddr*)from, sizeof *from); int one = 1, big = 256 * 1024; DWORD ms = 3000; u_long nb = 1; setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (char*)&one, sizeof one); setsockopt(s, SOL_SOCKET, SO_SNDBUF, (char*)&big, sizeof big);
        ioctlsocket(s, FIONBIO, &nb); connect(s, (sockaddr*)&a, sizeof a); fd_set w, e; FD_ZERO(&w); FD_SET(s, &w); e = w; timeval t{ 1, 500000 }; if (select(0, nullptr, &w, &e, &t) <= 0 || !FD_ISSET(s, &w)) { close(); return false; }
        nb = 0; ioctlsocket(s, FIONBIO, &nb); setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (char*)&ms, sizeof ms); setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (char*)&ms, sizeof ms); sockaddr_in me{}; int len = sizeof me; getsockname(s, (sockaddr*)&me, &len); local = me.sin_addr;
        struct Keys { BCRYPT_KEY_HANDLE mine = nullptr, theirs = nullptr; BCRYPT_SECRET_HANDLE z = nullptr; ~Keys() { if (z) BCryptDestroySecret(z); if (theirs) BCryptDestroyKey(theirs); if (mine) BCryptDestroyKey(mine); } } k;
        ok(BCryptGenerateKeyPair(BCRYPT_ECDH_P256_ALG_HANDLE, &k.mine, 256, 0), "key pair"); ok(BCryptFinalizeKeyPair(k.mine, 0), "key pair"); uint8_t blob[72]; ULONG got; ok(BCryptExportKey(k.mine, nullptr, BCRYPT_ECCPUBLIC_BLOB, blob, sizeof blob, &got, 0), "export");
        Bytes np = random(32), pp = bytes(blob + 8, 64), magic = bytes(MAGIC, 8), hello = cat({ magic, np, pp, mac(key, "open", cat({ np, pp })) }); uint8_t r[128];
        if (!all(hello.data(), hello.size()) || !get(r, sizeof r)) { close(); return false; }
        Bytes nt = bytes(r, 32), pt = bytes(r + 32, 64), t0 = sha(cat({ magic, np, pp, nt, pt })), want = mac(key, "tablet", t0); if (!same(want.data(), r + 96, 32)) { close(); throw std::runtime_error("the device on Wi-Fi is not the paired tablet"); }
        memcpy(blob + 8, r + 32, 64); ok(BCryptImportKeyPair(BCRYPT_ECDH_P256_ALG_HANDLE, nullptr, BCRYPT_ECCPUBLIC_BLOB, &k.theirs, blob, sizeof blob, 0), "tablet key"); ok(BCryptSecretAgreement(k.mine, k.theirs, &k.z, 0), "agreement");
        Bytes secret(32); BCryptBuffer hb{ sizeof BCRYPT_SHA256_ALGORITHM, KDF_HASH_ALGORITHM, (void*)BCRYPT_SHA256_ALGORITHM }; BCryptBufferDesc hd{ BCRYPTBUFFER_VERSION, 1, &hb }; ok(BCryptDeriveKey(k.z, BCRYPT_KDF_HASH, &hd, secret.data(), 32, &got, 0), "derive");
        Bytes proof = mac(key, "pc", t0), base = mac(key, "keys", cat({ secret, t0 })); tx.init(mac(base, "pc to tablet", {})); rx.init(mac(base, "tablet to pc", {})); if (!all(proof.data(), 32)) { close(); return false; }
        return true;
    }
    // The caller serializes writes. One call becomes one record.
    bool write(const void* head, size_t hn, const void* d, size_t n) {
        uint32_t len = (uint32_t)(hn + n), full = len + 16; enc.resize(4 + (size_t)full); memcpy(enc.data(), &full, 4); memcpy(&enc[4], head, hn); if (n) memcpy(&enc[4 + hn], d, n);
        return tx.run(true, &enc[4], len, enc.data()) && all(enc.data(), enc.size());
    }
    bool read(void* d, size_t n) {
        auto* p = (uint8_t*)d;
        while (n) {
            if (pos == lim) { uint32_t full; if (!get(&full, 4) || full < 17 || full > MAX_RECORD) return false; if (buf.size() < full) buf.resize(full); if (!get(buf.data(), full) || !rx.run(false, buf.data(), full - 16, (uint8_t*)&full)) return false; pos = 0; lim = full - 16; }
            size_t c = std::min(n, lim - pos); memcpy(p, &buf[pos], c); pos += c; p += c; n -= c;
        }
        return true;
    }
};

// Addresses where the tablet was reached before, newest first. A router may keep cable and Wi-Fi devices in separate ranges, where a broadcast does not arrive.
inline std::vector<uint32_t> known() { std::vector<uint32_t> v(4); DWORD n = 16; if (RegGetValueW(HKEY_CURRENT_USER, vmon::KEY, L"WifiSeen", RRF_RT_REG_BINARY, nullptr, v.data(), &n)) n = 0; v.resize(n / 4); return v; }
inline void remember(uint32_t a) { auto v = known(); if (!a || (!v.empty() && v[0] == a)) return; v.erase(std::remove(v.begin(), v.end(), a), v.end()); v.insert(v.begin(), a); if (v.size() > 4) v.resize(4); RegSetKeyValueW(HKEY_CURRENT_USER, vmon::KEY, L"WifiSeen", REG_BINARY, v.data(), (DWORD)v.size() * 4); }

// Asks on every local network whether the paired tablet is there. The answer proves that it knows the key; nothing else replies.
// If the tablet answers through both, this PC's network cable is preferred over its Wi-Fi, because then the picture crosses the air only once.
inline bool find(const Bytes& key, sockaddr_in& out, sockaddr_in& from, int ms = 600) {
    auto seen = known(); std::vector<sockaddr_in> own; std::vector<bool> cable; Bytes nonce = random(16), probe = cat({ bytes(MAGIC, 8), nonce, mac(key, "probe", nonce) }), want = cat({ bytes(MAGIC, 8), mac(key, "here", nonce) }); std::vector<SOCKET> socks; std::vector<NET_IFINDEX> wireless;
    struct Close { std::vector<SOCKET>& s; ~Close() { for (auto x : s) closesocket(x); } } closer{ socks }; ULONG size = 32768; std::vector<BYTE> b(size); auto* first = (IP_ADAPTER_ADDRESSES*)b.data(); const ULONG f = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    ULONG r = GetAdaptersAddresses(AF_INET, f, nullptr, first, &size); if (r == ERROR_BUFFER_OVERFLOW) { b.resize(size); first = (IP_ADAPTER_ADDRESSES*)b.data(); r = GetAdaptersAddresses(AF_INET, f, nullptr, first, &size); } if (r) return false;
    PMIB_IPNET_TABLE2 table = nullptr; GetIpNetTable2(AF_INET, &table);
    for (auto* a = first; a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || (a->IfType != IF_TYPE_IEEE80211 && a->IfType != IF_TYPE_ETHERNET_CSMACD)) continue;
        for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
            sockaddr_in me = *(sockaddr_in*)u->Address.lpSockaddr; uint32_t ip = ntohl(me.sin_addr.s_addr), mask = u->OnLinkPrefixLength ? ~0u << (32 - u->OnLinkPrefixLength) : 0; if ((ip >> 16) == 0xA9FE || u->OnLinkPrefixLength > 30) continue;
            SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP); int one = 1; setsockopt(s, SOL_SOCKET, SO_BROADCAST, (char*)&one, sizeof one); me.sin_port = 0; if (bind(s, (sockaddr*)&me, sizeof me)) { closesocket(s); continue; } socks.push_back(s); own.push_back(me); cable.push_back(a->IfType == IF_TYPE_ETHERNET_CSMACD);
            auto ask = [&](uint32_t to) { sockaddr_in d{}; d.sin_family = AF_INET; d.sin_port = htons(PORT); d.sin_addr.s_addr = to; sendto(s, (char*)probe.data(), (int)probe.size(), 0, (sockaddr*)&d, sizeof d); };
            ask(htonl(ip | ~mask)); for (auto x : seen) ask(x);
            // Wi-Fi often drops broadcasts, so also ask the devices already known on this PC's own wireless network.
            if (table && a->IfType == IF_TYPE_IEEE80211) for (ULONG i = 0; i < table->NumEntries; i++) { auto& n = table->Table[i]; uint32_t x = ntohl(n.Address.Ipv4.sin_addr.s_addr); if (n.InterfaceIndex == a->IfIndex && ((x ^ ip) & mask) == 0 && x != ip && x != (ip | ~mask)) ask(htonl(x)); }
        }
    }
    if (table) FreeMibTable(table); if (socks.empty()) return false;
    bool found = false; for (ULONGLONG end = GetTickCount64() + ms; GetTickCount64() < end;) {
        fd_set rd; FD_ZERO(&rd); for (auto s : socks) if (rd.fd_count < FD_SETSIZE) FD_SET(s, &rd); timeval t{ 0, 50000 }; if (select(0, &rd, nullptr, nullptr, &t) <= 0) continue;
        for (size_t i = 0; i < socks.size(); i++) if (FD_ISSET(socks[i], &rd)) {
            char m[256]; sockaddr_in src{}; int fl = sizeof src, n = recvfrom(socks[i], m, sizeof m, 0, (sockaddr*)&src, &fl); if (n != (int)want.size() || !same((uint8_t*)m, want.data(), n) || (found && !cable[i])) continue;
            out = src; out.sin_port = htons(PORT); from = own[i]; if (cable[i]) { remember(src.sin_addr.s_addr); return true; }
            found = true; end = std::min(end, GetTickCount64() + 250); // Give the cable a moment to answer too.
        }
    }
    if (found) remember(out.sin_addr.s_addr); return found;
}

// ---- Settings: a stored code means that Wi-Fi is on. It is typed on the tablet once, or its key is sent through the cable.
// 12 characters carry 60 random bits and the key derivation is slow on purpose, so recorded traffic does not give the code away.
// Windows protects the stored code for this user. Switching Wi-Fi off deletes it, which also unpairs every tablet. ----
struct State { std::string code; Bytes key; }; static std::mutex g_lock; static State g_state;
inline State state() { std::lock_guard<std::mutex> l(g_lock); return g_state; }
inline Bytes keyFromCode(const std::string& code) { static const char salt[] = "USB Display Wi-Fi"; Bytes k(32); ok(BCryptDeriveKeyPBKDF2(BCRYPT_HMAC_SHA256_ALG_HANDLE, (PUCHAR)code.data(), (ULONG)code.size(), (PUCHAR)salt, sizeof salt - 1, 200000, k.data(), 32, 0), "code"); return k; }
inline std::string newCode() { std::string c; for (auto b : random(12)) c += "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"[b & 31]; return c; }
inline void load() {
    BYTE b[1024]; DWORD n = sizeof b; if (RegGetValueW(HKEY_CURRENT_USER, vmon::KEY, L"WifiCode", RRF_RT_REG_BINARY, nullptr, b, &n)) return;
    DATA_BLOB in{ n, b }, out{}; if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return; State s; if (out.cbData == 12) { s.code.assign((char*)out.pbData, 12); s.key = keyFromCode(s.code); }
    SecureZeroMemory(out.pbData, out.cbData); LocalFree(out.pbData); std::lock_guard<std::mutex> l(g_lock); g_state = s;
}
inline bool enable(bool on) {
    State s; if (on) { s.code = newCode(); s.key = keyFromCode(s.code); DATA_BLOB in{ 12, (BYTE*)s.code.data() }, out{}; if (!CryptProtectData(&in, L"USB Display", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return false; LONG r = RegSetKeyValueW(HKEY_CURRENT_USER, vmon::KEY, L"WifiCode", REG_BINARY, out.pbData, out.cbData); LocalFree(out.pbData); if (r) return false; }
    else RegDeleteKeyValueW(HKEY_CURRENT_USER, vmon::KEY, L"WifiCode");
    std::lock_guard<std::mutex> l(g_lock); g_state = s; return true;
}

// Windows looks for other networks once a minute, which stalls this link for seconds. This holds that off for as long as it exists.
struct Quiet {
    HANDLE h = nullptr; bool helper = false;
    void start(in_addr local) {
        // Only matters when the link really uses this PC's Wi-Fi adapter, not a router reached by cable.
        bool wireless = false; ULONG size = 65536; std::vector<BYTE> b(size); auto* a = (IP_ADAPTER_ADDRESSES*)b.data(); if (!GetAdaptersAddresses(AF_INET, 0, nullptr, a, &size)) for (; a; a = a->Next) for (auto* u = a->FirstUnicastAddress; u; u = u->Next) if (((sockaddr_in*)u->Address.lpSockaddr)->sin_addr.s_addr == local.s_addr) wireless |= a->IfType == IF_TYPE_IEEE80211;
        DWORD v; WLAN_INTERFACE_INFO_LIST* l = nullptr; if (!wireless || WlanOpenHandle(2, nullptr, &v, &h) || WlanEnumInterfaces(h, nullptr, &l)) return; bool idle = false;
        for (DWORD i = 0; i < l->dwNumberOfItems; i++) {
            auto& x = l->InterfaceInfo[i]; if (x.isState == wlan_interface_state_disconnected) { idle = true; continue; }
            if (x.isState == wlan_interface_state_connected) { BOOL no = FALSE, yes = TRUE; DWORD r1 = WlanSetInterface(h, &x.InterfaceGuid, wlan_intf_opcode_background_scan_enabled, sizeof no, &no, nullptr), r2 = WlanSetInterface(h, &x.InterfaceGuid, wlan_intf_opcode_media_streaming_mode, sizeof yes, &yes, nullptr); printf("Wi-Fi search paused by the app: %lu %lu\n", r1, r2); }
        }
        WlanFreeMemory(l); if (idle) { helper = vmon::wifiHelper(130); printf("Wi-Fi search paused by the helper: %d\n", helper); } // Running as this PC's own hotspot.
    }
    ~Quiet() { if (helper) vmon::wifiHelper(131); if (h) WlanCloseHandle(h, nullptr); }
};
}
