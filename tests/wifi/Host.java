package dev.usbdisplay;

import java.io.*;
import java.net.*;
import java.util.*;

/** Runs the tablet's side of the Wi-Fi link on this PC, on the local-only address, and echoes messages back. */
class Host {
    public static void main(String[] a) throws Exception {
        int port = Integer.parseInt(a[0]); byte[] key = WifiLink.keyFromCode(a[1]); InetAddress local = InetAddress.getByName("127.0.0.1");
        WifiLink w = new WifiLink(new WifiLink.Host() {
            public List<byte[]> keys() { return Arrays.asList(new byte[32], key); }
            public boolean busy() { return false; }
            public void log(String s) { System.out.println("tablet: " + s); }
            public void serve(InputStream i, OutputStream out) throws Exception {
                DataInputStream in = new DataInputStream(i); byte[] n = new byte[4];
                while (true) { in.readFully(n); int len = (n[0] & 255) | (n[1] & 255) << 8 | (n[2] & 255) << 16 | (n[3] & 255) << 24; byte[] d = new byte[len]; in.readFully(d); out.write(d, 0, Math.min(len, 1000000)); }
            }
        }, port);
        w.udp = new DatagramSocket(port, local); w.tcp = new ServerSocket(port, 5, local); System.out.println("tablet: ready"); new Thread(w::answerProbes).start(); w.accept();
    }
}
