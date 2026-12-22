package dev.usbdisplay.wifitest;

import android.app.Activity;
import android.net.wifi.*;
import android.os.Bundle;
import android.view.*;
import android.widget.TextView;
import java.net.*;
import java.util.Collections;

public class TestActivity extends Activity implements Echo.Host {
    TextView text; Echo echo; WifiManager wifi; WifiManager.WifiLock lock; String status = "Waiting for the PC";

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b); getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        text = new TextView(this); text.setTextSize(24); text.setGravity(Gravity.CENTER); text.setTextColor(0xFFFFFFFF); setContentView(text);
        wifi = (WifiManager) getApplicationContext().getSystemService(WIFI_SERVICE); lock = wifi.createWifiLock(WifiManager.WIFI_MODE_FULL_LOW_LATENCY, "usbdisplay:test"); lock.setReferenceCounted(false);
    }
    @Override protected void onStart() { super.onStart(); echo = new Echo(this); try { echo.start(); status("Waiting for the PC"); } catch (Exception e) { status("Could not start: " + e.getMessage()); } }
    @Override protected void onStop() { super.onStop(); if (echo.tcp != null && echo.udp != null) echo.stop(); lock(false); }

    @Override public synchronized void lock(boolean on) { if (on) lock.acquire(); else if (lock.isHeld()) lock.release(); }
    @SuppressWarnings("deprecation") @Override public String info() { WifiInfo i = wifi.getConnectionInfo(); return "lock " + lock.isHeld() + ", " + i.getFrequency() + " MHz, link " + i.getTxLinkSpeedMbps() + " up / " + i.getRxLinkSpeedMbps() + " down Mbit/s, signal " + i.getRssi() + " dBm, standard " + i.getWifiStandard(); }
    @Override public void status(String s) { status = s; runOnUiThread(() -> text.setText("USB Display Wi-Fi Test\n\n" + status + "\n\nTablet address: " + address() + "\nKeep this screen open during the test.")); }

    static String address() {
        StringBuilder r = new StringBuilder();
        try { for (NetworkInterface n : Collections.list(NetworkInterface.getNetworkInterfaces())) if (n.isUp() && !n.isLoopback()) for (InetAddress a : Collections.list(n.getInetAddresses())) if (a instanceof Inet4Address) r.append(r.length() > 0 ? ", " : "").append(a.getHostAddress()); } catch (SocketException e) { }
        return r.length() == 0 ? "not connected" : r.toString();
    }
}
