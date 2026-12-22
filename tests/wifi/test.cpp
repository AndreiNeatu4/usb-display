// Checks pc/wifi.h against the tablet's own code (Host.java), including what an attacker on the same network could try.
#define NOMINMAX
#include <winsock2.h>
#include <windows.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include "../../pc/wifi.h"
using namespace wifi;
static int g_bad = 0; static void expect(bool ok, const char* what) { printf("%s: %s\n", ok ? "ok  " : "FAIL", what); g_bad += !ok; }
static sockaddr_in g_a; static Bytes g_key;
static bool closed(SOCKET s) { char c; int k = recv(s, &c, 1, 0); return k == 0 || (k < 0 && WSAGetLastError() != WSAETIMEDOUT); }
static bool say(Pipe& p, const Bytes& d) { uint32_t n = (uint32_t)d.size(); return p.write(&n, 4, d.data(), d.size()); }
static bool echo(Pipe& p, const Bytes& d) { Bytes r(std::min<size_t>(d.size(), 1000000)); return say(p, d) && p.read(r.data(), r.size()) && !memcmp(r.data(), d.data(), r.size()); }
static SOCKET raw() { SOCKET s = socket(AF_INET, SOCK_STREAM, 0); DWORD ms = 5000; setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (char*)&ms, sizeof ms); connect(s, (sockaddr*)&g_a, sizeof g_a); return s; }
static int probe(const Bytes& key, Bytes* got = nullptr) {
    Bytes nonce = random(16), m = cat({ bytes(MAGIC, 8), nonce, mac(key, "probe", nonce) }); SOCKET s = socket(AF_INET, SOCK_DGRAM, 0); DWORD ms = 400; setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (char*)&ms, sizeof ms); sendto(s, (char*)m.data(), (int)m.size(), 0, (sockaddr*)&g_a, sizeof g_a);
    char b[256]; int n = recv(s, b, sizeof b, 0); closesocket(s); if (n <= 0) return 0; return n == 40 && same((uint8_t*)b + 8, mac(key, "here", nonce).data(), 32) ? 1 : -1;
}
int main(int, char** v) {
    WSADATA w; WSAStartup(0x202, &w); g_a.sin_family = AF_INET; g_a.sin_port = htons((u_short)atoi(v[1])); g_a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); g_key = keyFromCode(v[2]); Bytes wrong = keyFromCode("AAAAAAAAAAAA");
    expect(probe(g_key) == 1, "the tablet answers a PC with the right code"); expect(probe(wrong) == 0, "it does not answer a wrong code");
    { Pipe p; expect(p.open(g_a, g_key), "both sides agree on keys"); expect(echo(p, random(1)) && echo(p, random(1000)) && echo(p, random(3000000)), "messages of 1 byte to 3 MB arrive unchanged");
      Bytes d = random(65000); LARGE_INTEGER f, a, b; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&a); bool ok = true; for (int i = 0; i < 400; i++) ok &= echo(p, d); QueryPerformanceCounter(&b); double s = double(b.QuadPart - a.QuadPart) / f.QuadPart; expect(ok, "400 video-sized messages both ways"); printf("      %.2f ms each, there and back\n", s * 1000 / 400); }
    { Pipe p; expect(!p.open(g_a, wrong), "a wrong code cannot connect"); }
    { Pipe p; p.open(g_a, g_key); uint32_t n = 100; Bytes d = random(100), m = cat({ bytes(&n, 4), d }); m.resize(120); uint32_t full = 120; p.tx.run(true, m.data(), 104, (uint8_t*)&full); m[50] ^= 1; p.all(&full, 4); p.all(m.data(), 120); expect(closed(p.s), "a changed message ends the connection"); }
    { Pipe p; p.open(g_a, g_key); Bytes d = random(100), r(100); say(p, d); bool first = p.read(r.data(), 100); p.all(p.enc.data(), p.enc.size()); expect(first && closed(p.s), "a repeated message ends the connection"); }
    { Pipe p; p.open(g_a, g_key); say(p, random(100)); uint32_t full; p.get(&full, 4); Bytes m(full); p.get(m.data(), full); m[3] ^= 1; expect(!p.rx.run(false, m.data(), full - 16, (uint8_t*)&full), "the PC rejects a changed answer"); }
    { Pipe p; p.open(g_a, g_key); uint32_t huge = 0x7fffffff; p.all(&huge, 4); expect(closed(p.s), "an absurd message length is refused"); }
    // A recorded greeting is valid, but without the code nobody can finish the exchange.
    { Bytes n = random(32), pt = random(64), hello = cat({ bytes(MAGIC, 8), n, pt, mac(g_key, "open", cat({ n, pt })) }); SOCKET s = raw(); send(s, (char*)hello.data(), (int)hello.size(), 0); expect(closed(s), "a greeting with an invalid curve point is refused"); closesocket(s); }
    { BCRYPT_KEY_HANDLE k; BCryptGenerateKeyPair(BCRYPT_ECDH_P256_ALG_HANDLE, &k, 256, 0); BCryptFinalizeKeyPair(k, 0); uint8_t b[72]; ULONG g; BCryptExportKey(k, nullptr, BCRYPT_ECCPUBLIC_BLOB, b, 72, &g, 0); BCryptDestroyKey(k); Bytes n = random(32), pt = bytes(b + 8, 64), hello = cat({ bytes(MAGIC, 8), n, pt, mac(g_key, "open", cat({ n, pt })) }), other = hello;
      SOCKET s = raw(); send(s, (char*)hello.data(), (int)hello.size(), 0); char r[128]; int got = recv(s, r, 128, MSG_WAITALL); Bytes fake = random(32); send(s, (char*)fake.data(), 32, 0); expect(got == 128 && closed(s), "a recorded greeting cannot be reused"); closesocket(s);
      other[45] ^= 1; s = raw(); send(s, (char*)other.data(), (int)other.size(), 0); expect(closed(s), "a swapped key in the greeting is refused"); closesocket(s); }
    { SOCKET s = raw(); Bytes junk = random(4000); send(s, (char*)junk.data(), 4000, 0); expect(closed(s), "junk is refused"); closesocket(s); s = raw(); expect(closed(s), "a silent connection is dropped after 3 seconds"); closesocket(s); }
    { Pipe p; expect(p.open(g_a, g_key) && echo(p, random(5000)), "the tablet still works after all of that"); }
    // The PC's side: something that pretends to be the tablet but does not know the code.
    { SOCKET l = socket(AF_INET, SOCK_STREAM, 0); sockaddr_in a = g_a; a.sin_port = 0; bind(l, (sockaddr*)&a, sizeof a); int n = sizeof a; getsockname(l, (sockaddr*)&a, &n); listen(l, 1); std::thread t([&] { SOCKET s = accept(l, nullptr, nullptr); char b[256]; recv(s, b, 136, MSG_WAITALL); Bytes r = random(128); send(s, (char*)r.data(), 128, 0); recv(s, b, 1, 0); closesocket(s); });
      bool refused = false; { Pipe p; try { p.open(a, g_key); } catch (const std::exception&) { refused = true; } } t.join(); closesocket(l); expect(refused, "the PC refuses a fake tablet"); }
    bool good = true; std::string c = newCode(); for (char x : c) good &= strchr("ABCDEFGHJKLMNPQRSTUVWXYZ23456789", x) != nullptr; expect(good && c.size() == 12 && c != newCode(), "new codes are random and easy to type");
    printf("%s\n", g_bad ? "SOME CHECKS FAILED" : "all checks passed"); return g_bad;
}
