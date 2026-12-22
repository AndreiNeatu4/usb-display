package dev.usbdisplay;

import java.io.*;
import java.math.BigInteger;
import java.net.*;
import java.nio.charset.StandardCharsets;
import java.security.*;
import java.security.interfaces.ECPublicKey;
import java.security.spec.*;
import java.util.*;
import javax.crypto.*;
import javax.crypto.spec.*;

/**
 * Wi-Fi link to a PC that was paired over the cable. Both sides prove that they know the pairing key, agree on fresh keys (ECDH P-256),
 * and encrypt every message with AES-256-GCM. Anyone without the key gets no answer. Must match pc/wifi.h. No Android code, so it can be tested on a PC.
 */
class WifiLink {
    interface Host { List<byte[]> keys(); boolean busy(); void serve(InputStream in, OutputStream out) throws Exception; void log(String s); }
    static final byte[] MAGIC = "USBDWIF1".getBytes(StandardCharsets.US_ASCII); static final int MAX = 33 << 20;
    final Host host; final int port; volatile boolean running = true; ServerSocket tcp; DatagramSocket udp; volatile Socket client;
    WifiLink(Host h, int port) { host = h; this.port = port; }

    void start() throws IOException {
        tcp = new ServerSocket(); tcp.setReuseAddress(true); tcp.setReceiveBufferSize(1 << 20); tcp.bind(new InetSocketAddress(port), 2);
        try { udp = new DatagramSocket(port); } catch (IOException e) { tcp.close(); throw e; }
        new Thread(this::answerProbes, "wifi-probe").start(); new Thread(this::accept, "wifi").start();
    }
    void stop() { running = false; udp.close(); try { tcp.close(); } catch (IOException e) { } Socket c = client; if (c != null) try { c.close(); } catch (IOException e) { } }

    /** The PC looks for the tablet with a random number and proof that it knows the key; the answer proves the same. */
    void answerProbes() {
        byte[] b = new byte[256];
        while (running) try {
            DatagramPacket p = new DatagramPacket(b, b.length); udp.receive(p); if (p.getLength() != 56 || !startsWith(b, MAGIC)) continue;
            byte[] nonce = Arrays.copyOfRange(b, 8, 24), tag = Arrays.copyOfRange(b, 24, 56);
            for (byte[] k : host.keys()) if (MessageDigest.isEqual(tag, mac(k, "probe", nonce))) { byte[] r = cat(MAGIC, mac(k, "here", nonce)); udp.send(new DatagramPacket(r, r.length, p.getSocketAddress())); break; }
        } catch (Exception e) { if (!running) return; host.log("probe: " + e); }
    }
    void accept() {
        while (running) try (Socket s = tcp.accept()) {
            if (host.busy()) continue;
            client = s; s.setTcpNoDelay(true); s.setSoTimeout(3000); Object[] io = handshake(new BufferedInputStream(s.getInputStream(), 1 << 17), s.getOutputStream()); if (io == null) { host.log("refused a connection without the right key"); continue; }
            host.serve((InputStream) io[0], (OutputStream) io[1]);
        } catch (Exception e) { if (running) host.log("Wi-Fi link closed: " + e); } finally { client = null; }
    }

    Object[] handshake(InputStream raw, OutputStream out) throws Exception {
        DataInputStream in = new DataInputStream(raw); byte[] magic = new byte[8], np = new byte[32], pp = new byte[64], tag = new byte[32];
        in.readFully(magic); if (!Arrays.equals(magic, MAGIC)) return null; in.readFully(np); in.readFully(pp); in.readFully(tag);
        byte[] key = null; for (byte[] k : host.keys()) if (MessageDigest.isEqual(tag, mac(k, "open", np, pp))) key = k; if (key == null) return null;
        KeyPairGenerator g = KeyPairGenerator.getInstance("EC"); g.initialize(new ECGenParameterSpec("secp256r1")); KeyPair mine = g.generateKeyPair(); ECPublicKey pub = (ECPublicKey) mine.getPublic();
        byte[] pt = cat(fixed(pub.getW().getAffineX()), fixed(pub.getW().getAffineY())), nt = new byte[32]; new SecureRandom().nextBytes(nt);
        PublicKey theirs = KeyFactory.getInstance("EC").generatePublic(new ECPublicKeySpec(new ECPoint(new BigInteger(1, Arrays.copyOf(pp, 32)), new BigInteger(1, Arrays.copyOfRange(pp, 32, 64))), pub.getParams()));
        KeyAgreement a = KeyAgreement.getInstance("ECDH"); a.init(mine.getPrivate()); a.doPhase(theirs, true); byte[] secret = sha(a.generateSecret()), all = sha(MAGIC, np, pp, nt, pt);
        out.write(cat(nt, pt, mac(key, "tablet", all))); byte[] proof = new byte[32]; in.readFully(proof); if (!MessageDigest.isEqual(proof, mac(key, "pc", all))) return null;
        byte[] base = mac(key, "keys", secret, all); return new Object[] { new In(in, mac(base, "pc to tablet")), new Out(out, mac(base, "tablet to pc")) };
    }

    /** One record is a 4-byte length, then the encrypted message with its 16-byte check. The counter is never repeated, so records cannot be replayed or reordered. */
    static class Gcm {
        final Cipher c = Cipher.getInstance("AES/GCM/NoPadding"); final SecretKeySpec k; long n; Gcm(byte[] key) throws GeneralSecurityException { k = new SecretKeySpec(key, "AES"); }
        void next(int mode, byte[] len) throws GeneralSecurityException { byte[] iv = new byte[12]; long v = n++; for (int i = 0; i < 8; i++) iv[i] = (byte) (v >>> 8 * i); c.init(mode, k, new GCMParameterSpec(128, iv)); c.updateAAD(len); }
    }
    static class In extends InputStream {
        final DataInputStream in; final Gcm g; byte[] enc = new byte[1 << 17], buf = new byte[1 << 17]; int pos, lim; In(DataInputStream i, byte[] key) throws GeneralSecurityException { in = i; g = new Gcm(key); }
        void fill() throws IOException {
            byte[] l = new byte[4]; in.readFully(l); int n = (l[0] & 255) | (l[1] & 255) << 8 | (l[2] & 255) << 16 | (l[3] & 255) << 24; if (n < 17 || n > MAX) throw new IOException("bad record length");
            if (enc.length < n) enc = new byte[n]; if (buf.length < n) buf = new byte[n]; in.readFully(enc, 0, n);
            try { g.next(Cipher.DECRYPT_MODE, l); pos = 0; lim = 0; lim = g.c.doFinal(enc, 0, n, buf, 0); } catch (GeneralSecurityException e) { throw new IOException("a message was damaged or forged"); }
        }
        @Override public int read(byte[] d, int off, int len) throws IOException { if (len == 0) return 0; while (pos == lim) fill(); int n = Math.min(len, lim - pos); System.arraycopy(buf, pos, d, off, n); pos += n; return n; }
        @Override public int read() throws IOException { byte[] o = new byte[1]; read(o, 0, 1); return o[0] & 255; }
    }
    static class Out extends OutputStream {
        final OutputStream out; final Gcm g; Out(OutputStream o, byte[] key) throws GeneralSecurityException { out = o; g = new Gcm(key); }
        @Override public synchronized void write(byte[] d, int off, int len) throws IOException {
            int n = len + 16; byte[] l = { (byte) n, (byte) (n >> 8), (byte) (n >> 16), (byte) (n >> 24) };
            try { g.next(Cipher.ENCRYPT_MODE, l); byte[] r = new byte[4 + n]; System.arraycopy(l, 0, r, 0, 4); g.c.doFinal(d, off, len, r, 4); out.write(r); } catch (GeneralSecurityException e) { throw new IOException(e); }
        }
        @Override public void write(int v) throws IOException { write(new byte[] { (byte) v }, 0, 1); }
    }
    static byte[] keyFromCode(String code) throws GeneralSecurityException { return SecretKeyFactory.getInstance("PBKDF2WithHmacSHA256").generateSecret(new PBEKeySpec(code.toCharArray(), "USB Display Wi-Fi".getBytes(StandardCharsets.US_ASCII), 200000, 256)).getEncoded(); }
    static byte[] cat(byte[]... p) { int n = 0; for (byte[] x : p) n += x.length; byte[] r = new byte[n]; n = 0; for (byte[] x : p) { System.arraycopy(x, 0, r, n, x.length); n += x.length; } return r; }
    static byte[] sha(byte[]... p) throws GeneralSecurityException { return MessageDigest.getInstance("SHA-256").digest(cat(p)); }
    static byte[] mac(byte[] key, String label, byte[]... p) throws GeneralSecurityException { Mac m = Mac.getInstance("HmacSHA256"); m.init(new SecretKeySpec(key, "HmacSHA256")); m.update(label.getBytes(StandardCharsets.US_ASCII)); m.update(cat(p)); return m.doFinal(); }
    static byte[] fixed(BigInteger v) { byte[] b = v.toByteArray(), r = new byte[32]; int n = Math.min(32, b.length); System.arraycopy(b, b.length - n, r, 32 - n, n); return r; }
    static boolean startsWith(byte[] b, byte[] p) { for (int i = 0; i < p.length; i++) if (b[i] != p[i]) return false; return true; }
}
