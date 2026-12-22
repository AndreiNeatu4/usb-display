package dev.usbdisplay.wifitest;

import java.io.*;
import java.net.*;

/** Answers test traffic: UDP packets are echoed, and every complete TCP "video frame" is confirmed. Carries test data only. No Android code, so it also runs on a PC. */
class Echo {
    interface Host { void lock(boolean on); String info(); void status(String s); }
    static final int PORT = 27290, MAGIC = 0x55445754, LOCK = 1, FRAME = 2, INFO = 3;
    final Host host; volatile boolean running = true; ServerSocket tcp; DatagramSocket udp;
    Echo(Host h) { host = h; }

    void start() throws IOException {
        tcp = new ServerSocket(); tcp.setReuseAddress(true); tcp.setReceiveBufferSize(1 << 20); tcp.bind(new InetSocketAddress(PORT), 1); udp = new DatagramSocket(PORT);
        new Thread(this::udpLoop, "udp").start(); new Thread(this::tcpLoop, "tcp").start();
    }
    void stop() { running = false; try { tcp.close(); } catch (IOException e) { } udp.close(); }

    void udpLoop() {
        byte[] b = new byte[2048]; DatagramPacket p = new DatagramPacket(b, b.length);
        while (running) try { p.setLength(b.length); udp.receive(p); if (p.getLength() >= 16) { p.setLength(16); udp.send(p); } } catch (IOException e) { if (!running) return; }
    }
    void tcpLoop() {
        while (running) try (Socket s = tcp.accept()) {
            s.setTcpNoDelay(true); s.setSoTimeout(10000); DataInputStream in = new DataInputStream(new BufferedInputStream(s.getInputStream(), 1 << 17)); DataOutputStream out = new DataOutputStream(new BufferedOutputStream(s.getOutputStream()));
            if (in.readInt() != MAGIC) continue; host.status("Testing..."); byte[] b = new byte[1 << 16];
            while (running) {
                int type = in.readUnsignedByte();
                if (type == LOCK) { host.lock(in.readUnsignedByte() != 0); out.writeByte(LOCK); }
                else if (type == INFO) { out.writeByte(INFO); out.writeUTF(host.info()); }
                else if (type == FRAME) { long id = in.readLong(); int n = in.readInt(); if (n < 0 || n > 4 << 20) break; while (n > 0) { int k = in.read(b, 0, Math.min(n, b.length)); if (k < 0) throw new EOFException(); n -= k; } out.writeByte(FRAME); out.writeLong(id); }
                else break;
                out.flush();
            }
        } catch (IOException e) { if (!running) return; } finally { host.lock(false); host.status("Waiting for the PC"); }
    }

    /** PC-side check of this class. */
    public static void main(String[] a) throws Exception { new Echo(new Host() { boolean on; public void lock(boolean o) { on = o; } public String info() { return "local check, lock " + on; } public void status(String s) { System.out.println(s); } }).start(); }
}
