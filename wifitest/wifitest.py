"""Measures the Wi-Fi link to the tablet's "USB Display Wi-Fi Test" app. Usage: python wifitest.py <tablet address>"""
import ctypes, socket, struct, sys, threading, time
if sys.platform == "win32": ctypes.windll.winmm.timeBeginPeriod(1)  # Otherwise sleeping is only accurate to 16 ms.
IP, PORT, now = sys.argv[1], 27290, time.perf_counter
scale = float(sys.argv[2]) if len(sys.argv) > 2 else 1

def wait(until):
    while (left := until - now()) > 0: time.sleep(left - .002 if left > .003 else 0)

def stats(name, sent, r):
    if not r: return print(f"{name}: no answers of {sent}")
    r = sorted(x * 1000 for x in r); p = lambda q: r[min(len(r) - 1, int(len(r) * q))]
    print(f"{name}: sent {sent}, lost {100 * (sent - len(r)) / sent:.1f}%, ms: median {p(.5):.1f}, p95 {p(.95):.1f}, p99 {p(.99):.1f}, max {r[-1]:.1f}, over 30 ms: {100 * sum(x > 30 for x in r) / len(r):.1f}%", flush=True)

def udp(name, secs, gap, size=200):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.connect((IP, PORT)); s.settimeout(.2); got, end, done = {}, now() + secs, False
    def rx():
        while not done or now() < end + 1:
            try: d = s.recv(64)
            except socket.timeout: continue
            except OSError: time.sleep(.01); continue
            if len(d) == 16: i, t = struct.unpack("!qd", d); got.setdefault(i, now() - t)
    th = threading.Thread(target=rx); th.start(); n, start = 0, now()
    while now() < end:
        try: s.send(struct.pack("!qd", n, now()).ljust(size, b"x"))
        except OSError: pass
        n += 1; wait(start + n * gap)
    done = True; th.join(); s.close(); stats(name, n, got.values())

c = socket.create_connection((IP, PORT), 5); c.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1); c.settimeout(8); f = c.makefile("rb"); c.sendall(struct.pack("!I", 0x55445754))
def lock(on): c.sendall(bytes([1, on])); assert f.read(1) == b"\1"
def info(): c.sendall(b"\3"); assert f.read(1) == b"\3"; return f.read(struct.unpack("!H", f.read(2))[0]).decode()

def video(mbps, secs, fps=60):
    size, sent, got, n = int(mbps * 1e6 / 8 / fps), {}, [], int(secs * fps); body = bytes(size)
    def rx():
        for _ in range(n):
            try: d = f.read(9)
            except OSError: return
            if len(d) < 9: return
            got.append(now() - sent[struct.unpack("!q", d[1:])[0]])
    th = threading.Thread(target=rx); th.start(); start = now()
    for i in range(n):
        wait(start + i / fps); sent[i] = start + i / fps  # A late start counts as delay too.
        try: c.sendall(struct.pack("!BqI", 2, i, size) + body)
        except OSError as e: print("  connection stalled:", e); break
    th.join(); secs2 = now() - start; stats(f"video {mbps} Mbit/s, frame sent and confirmed", n, got); print(f"  delivered {len(got) * size * 8 / secs2 / 1e6:.1f} Mbit/s")

def under(mbps, secs):
    t = threading.Thread(target=udp, args=(f"  small messages during {mbps} Mbit/s video", secs, .025)); t.start(); video(mbps, secs); t.join(); info()

# info() between the parts also keeps the connection from timing out on the tablet after 10 quiet seconds.
if "video" not in sys.argv:
    lock(0); time.sleep(1); print(info()); udp("small messages, normal Wi-Fi", 8 * scale, .025); info()
    lock(1); time.sleep(2 * scale); print(info()); udp("small messages, Wi-Fi kept awake", 8 * scale, .025); info(); udp("frequent messages, Wi-Fi kept awake", 6 * scale, .008); info()
else: lock(1); time.sleep(1); print(info())
under(15, 8 * scale); under(30, 20 * scale); under(60, 8 * scale)
lock(0); print("without keeping Wi-Fi awake:"); under(30, 8 * scale); print(info()); c.close()
