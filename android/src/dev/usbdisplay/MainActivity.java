package dev.usbdisplay;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.*;
import android.graphics.*;
import android.hardware.usb.*;
import android.media.*;
import android.net.*;
import android.net.wifi.WifiManager;
import android.os.*;
import android.os.Process;
import android.system.*;
import android.util.Log;
import android.view.*;
import android.widget.*;
import java.io.*;
import java.nio.*;
import java.util.*;
import java.util.concurrent.ConcurrentHashMap;

public class MainActivity extends Activity implements SurfaceHolder.Callback {
    static final String TAG = "UsbDisplay";
    static final int CONFIG = 1, VIDEO = 2, CURSOR_POS = 3, CURSOR_SHAPE = 4, PING = 5, WIFI_KEY = 6, PONG = 10, DECODED = 11, RENDERED = 12, TOUCH = 13, WIFI_ADDRESS = 14;
    static final int SHELL_UID = 2000;
    FrameLayout root; SurfaceView video; CursorView cursor; TextView status; LinearLayout waiting; Button wifiButton;
    volatile Surface surface; volatile int vw = 2560, vh = 1440; 
    float maxRate = 60; volatile boolean running; LocalServerSocket server; volatile LocalSocket client;
    HandlerThread callbacks, input; Handler inputHandler; volatile Session session;

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        WindowManager.LayoutParams lp = getWindow().getAttributes();
        lp.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS;
        // A rate above the user's limit is rejected and drops the screen to 60 Hz, so stay within it.
        float limit = 120; try { limit = android.provider.Settings.System.getFloat(getContentResolver(), "peak_refresh_rate", 120); } catch (RuntimeException e) { Log.w(TAG, "refresh limit unreadable, using 120"); }
        if (limit < 1) limit = 120;
        Display.Mode best = null;
        for (Display.Mode m : getDisplay().getSupportedModes())
            if (m.getPhysicalWidth() == getDisplay().getMode().getPhysicalWidth() && m.getRefreshRate() <= limit + 0.5f && (best == null || m.getRefreshRate() > best.getRefreshRate())) best = m;
        if (best == null) best = getDisplay().getMode();
        lp.preferredDisplayModeId = best.getModeId(); getWindow().setAttributes(lp);
        maxRate = best.getRefreshRate(); Log.i(TAG, "requested refresh rate " + best.getRefreshRate());
        root = new FrameLayout(this); root.setBackgroundColor(Color.BLACK);
        video = new SurfaceView(this); video.getHolder().addCallback(this);
        cursor = new CursorView();
        status = new TextView(this); status.setTextColor(Color.WHITE); status.setTextSize(22); status.setGravity(Gravity.CENTER);
        root.addView(video, new FrameLayout.LayoutParams(-1, -1, Gravity.CENTER));
        root.addView(cursor, new FrameLayout.LayoutParams(-1, -1));
        wifiButton = new Button(this); wifiButton.setText("Connect over Wi-Fi"); wifiButton.setOnClickListener(v -> askCode());
        waiting = new LinearLayout(this); waiting.setOrientation(LinearLayout.VERTICAL); waiting.setGravity(Gravity.CENTER); waiting.addView(status); LinearLayout.LayoutParams bp = new LinearLayout.LayoutParams(-2, -2); bp.topMargin = 60; bp.gravity = Gravity.CENTER; waiting.addView(wifiButton, bp);
        root.addView(waiting, new FrameLayout.LayoutParams(-1, -1)); describe();
        root.addOnLayoutChangeListener((v, l, t, r, bo, a, c, d, e) -> { if (r - l != d - a || bo - t != e - c) root.post(this::fit); });
        setContentView(root);
        awake = getApplicationContext().getSystemService(WifiManager.class).createWifiLock(WifiManager.WIFI_MODE_FULL_LOW_LATENCY, "usbdisplay:link"); awake.setReferenceCounted(false);
        callbacks = new HandlerThread("codec-callbacks", Process.THREAD_PRIORITY_URGENT_DISPLAY); callbacks.start();
        input = new HandlerThread("touch-sender", Process.THREAD_PRIORITY_URGENT_DISPLAY); input.start(); inputHandler = new Handler(input.getLooper());
        root.setOnTouchListener((v, e) -> onTouch(e));
        running = true; new Thread(this::serve, "server").start();
        registerReceiver(permission, new IntentFilter(ACTION_PERMISSION), RECEIVER_NOT_EXPORTED); new Handler(callbacks.getLooper()).post(this::watch); openAccessory();
    }
    // ---- Wi-Fi link ----
    WifiLink wifi; WifiManager.WifiLock awake; volatile List<byte[]> wifiKeys = new ArrayList<>(); final Object oneSession = new Object();
    int wifiPort() { return getPackageName().endsWith(".dev") ? 27286 : 27284; } // Must match pc/wifi.h.
    void loadKeys() { List<byte[]> l = new ArrayList<>(); for (String h : getSharedPreferences("wifi", 0).getString("keys", "").split(",")) if (h.length() == 64) l.add(new java.math.BigInteger("01" + h, 16).toByteArray()); List<byte[]> r = new ArrayList<>(); for (byte[] k : l) r.add(Arrays.copyOfRange(k, 1, 33)); wifiKeys = r; }
    /** This tablet's IPv4 address on Wi-Fi in network byte order, or 0. */
    static long wifiAddress() {
        try { for (java.net.NetworkInterface n : Collections.list(java.net.NetworkInterface.getNetworkInterfaces())) if (n.isUp() && n.getName().startsWith("wlan")) for (java.net.InetAddress a : Collections.list(n.getInetAddresses())) if (a instanceof java.net.Inet4Address) return ByteBuffer.wrap(a.getAddress()).order(ByteOrder.LITTLE_ENDIAN).getInt() & 0xffffffffL; } catch (IOException e) { }
        return 0;
    }
    /** Remembers the PCs that were paired last, newest first. */
    void addKey(byte[] key) {
        for (byte[] k : wifiKeys) if (Arrays.equals(k, key)) return; StringBuilder s = new StringBuilder(); List<byte[]> all = new ArrayList<>(); all.add(key); all.addAll(wifiKeys);
        for (byte[] k : all.subList(0, Math.min(5, all.size()))) { if (s.length() > 0) s.append(','); for (byte x : k) s.append(String.format("%02x", x & 255)); }
        getSharedPreferences("wifi", 0).edit().putString("keys", s.toString()).apply(); loadKeys(); Log.i(TAG, "paired for Wi-Fi"); runOnUiThread(() -> { describe(); if (visible) startWifi(); });
    }
    boolean visible;
    @Override protected void onStart() { super.onStart(); visible = true; loadKeys(); describe(); startWifi(); }
    @Override protected void onStop() { super.onStop(); visible = false; if (wifi != null) { wifi.stop(); wifi = null; } }
    void startWifi() {
        if (wifi != null || wifiKeys.isEmpty()) return; WifiLink w = new WifiLink(new WifiLink.Host() {
            @Override public List<byte[]> keys() { return wifiKeys; }
            @Override public boolean busy() { Session s = session; return surface == null || (s != null && s.live); }
            @Override public void serve(InputStream in, OutputStream out) throws Exception {
                Session s = new Session(in, out, false); lastData = SystemClock.elapsedRealtime(); session = s; awake.acquire(); Log.i(TAG, "Wi-Fi session");
                try { s.run(); } finally { awake.release(); if (session == s) { session = null; showWaiting(); } }
            }
            @Override public void log(String s) { Log.i(TAG, s); }
        }, wifiPort());
        try { w.start(); wifi = w; } catch (IOException e) { Log.e(TAG, "Wi-Fi link failed", e); }
    }
    void describe() { status.setText("USB Display\n\nWaiting for the PC. Start USB Display on the PC, then " + (wifiKeys.isEmpty() ? "plug in the cable or connect over Wi-Fi." : "plug in the cable or use the same Wi-Fi network.")); wifiButton.setText(wifiKeys.isEmpty() ? "Connect over Wi-Fi" : "Pair another PC over Wi-Fi"); }
    void askCode() {
        EditText t = new EditText(this); t.setSingleLine(); t.setInputType(android.text.InputType.TYPE_CLASS_TEXT | android.text.InputType.TYPE_TEXT_FLAG_CAP_CHARACTERS | android.text.InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS); t.setHint("XXXX XXXX XXXX");
        new AlertDialog.Builder(this).setTitle("Wi-Fi code").setMessage("On the PC, click the USB Display icon next to the clock and turn on \"Use Wi-Fi when unplugged\". Type the code it shows.").setView(t).setNegativeButton("Cancel", null).setPositiveButton("Connect", (d, w) -> {
            String c = t.getText().toString().toUpperCase(Locale.ROOT).replaceAll("[^A-Z0-9]", "");
            if (!c.matches("[A-HJ-NP-Z2-9]{12}")) { Toast.makeText(this, "The code has 12 letters and digits, without I, O, 0 and 1.", Toast.LENGTH_LONG).show(); return; }
            new Thread(() -> { try { addKey(WifiLink.keyFromCode(c)); } catch (Exception e) { Log.e(TAG, "code failed", e); } }).start(); Toast.makeText(this, "Looking for the PC...", Toast.LENGTH_LONG).show();
        }).show();
    }
    // ---- Direct USB link (accessory mode) ----
    static final String ACTION_PERMISSION = "dev.usbdisplay.PERMISSION";
    static final byte[] HELLO = { (byte) 0x9e, 0x41, (byte) 0xd7, 0x0c, 0x5b, (byte) 0xf2, 0x68, (byte) 0xa3, 0x17, (byte) 0xce, (byte) 0x84, 0x3d, (byte) 0xb0, 0x76, (byte) 0xe9, 0x2a };
    static final int HELLO_ACK = 20; boolean asked; ParcelFileDescriptor accessory; volatile long lastData;
    final BroadcastReceiver permission = new BroadcastReceiver() { @Override public void onReceive(Context c, Intent i) { openAccessory(); } };

    @Override protected void onNewIntent(Intent i) { super.onNewIntent(i); asked = false; openAccessory(); }
    @Override protected void onResume() { super.onResume(); openAccessory(); }
    void openAccessory() {
        if (accessory != null) return; UsbManager m = getSystemService(UsbManager.class); UsbAccessory[] list = m.getAccessoryList(); if (list == null) return;
        UsbAccessory a = list[0]; if (!(getPackageName().endsWith(".dev") ? "UsbDisplayDev" : "UsbDisplay").equals(a.getManufacturer())) return;
        if (!m.hasPermission(a)) { if (!asked) { asked = true; m.requestPermission(a, android.app.PendingIntent.getBroadcast(this, 0, new Intent(ACTION_PERMISSION).setPackage(getPackageName()), android.app.PendingIntent.FLAG_MUTABLE)); } return; }
        try { accessory = m.openAccessory(a); } catch (RuntimeException e) { Log.w(TAG, "open failed", e); }
        if (accessory != null) { ParcelFileDescriptor f = accessory; new Thread(() -> serveUsb(f), "usb").start(); }
    }
    static class NewSession extends IOException { }
    /** Reads whole USB transfers, because the driver discards what does not fit, and spots the PC's greeting even in the middle of a broken message. */
    static class UsbIn extends InputStream {
        final FileDescriptor fd; final byte[] b = new byte[16384]; int pos, lim; final byte[] nonce = new byte[8]; UsbIn(FileDescriptor fd) { this.fd = fd; }
        boolean fill() throws IOException {
            try { pos = 0; lim = Os.read(fd, b, 0, b.length); } catch (ErrnoException e) { lim = 0; throw new EOFException("cable: " + e.getMessage()); }
            int o = lim - 24; if (o < 0) return false; for (int i = 0; i < 16; i++) if (b[o + i] != HELLO[i]) return false;
            System.arraycopy(b, o + 16, nonce, 0, 8); pos = lim; return true;
        }
        @Override public int read(byte[] d, int off, int len) throws IOException { while (pos == lim) if (fill()) throw new NewSession(); int n = Math.min(len, lim - pos); System.arraycopy(b, pos, d, off, n); pos += n; return n; }
        @Override public int read() throws IOException { byte[] o = new byte[1]; read(o, 0, 1); return o[0] & 255; }
    }
    static class UsbOut extends OutputStream {
        final FileDescriptor fd; UsbOut(FileDescriptor fd) { this.fd = fd; }
        @Override public void write(byte[] d, int off, int len) throws IOException { try { Os.write(fd, d, off, len); } catch (ErrnoException e) { throw new IOException(e); } }
        @Override public void write(int v) throws IOException { write(new byte[] { (byte) v }, 0, 1); }
    }
    void serveUsb(ParcelFileDescriptor f) {
        Log.i(TAG, "USB link open"); UsbIn in = new UsbIn(f.getFileDescriptor()); UsbOut out = new UsbOut(f.getFileDescriptor()); boolean greeted = false;
        try {
            while (running) {
                while (!greeted) greeted = in.fill();
                greeted = false; byte[] ack = new byte[13]; ack[0] = HELLO_ACK; System.arraycopy(in.nonce, 0, ack, 5, 8); out.write(ack, 0, 13);
                try { lastData = SystemClock.elapsedRealtime(); session = new Session(in, out, true); session.run(); }
                catch (NewSession e) { greeted = true; } catch (EOFException e) { throw e; } catch (Exception e) { Log.i(TAG, "session ended: " + e); }
                session = null; if (!greeted) showWaiting();
            }
        } catch (IOException e) { Log.i(TAG, "USB link closed: " + e); }
        session = null; try { f.close(); } catch (IOException e) { }
        showWaiting(); runOnUiThread(() -> { accessory = null; asked = false; openAccessory(); });
    }
    void showWaiting() { runOnUiThread(() -> { if (session != null) return; cursor.move(0, 0, false); waiting.setVisibility(View.VISIBLE); }); }
    /** USB has no "PC program closed" signal, so treat silence as the end of a session. The PC pings ten times a second. */
    void watch() {
        Session s = session; if (s != null && s.live && lastData != 0 && SystemClock.elapsedRealtime() - lastData > 2500) { s.live = false; runOnUiThread(() -> { cursor.move(0, 0, false); waiting.setVisibility(View.VISIBLE); }); }
        if (running) new Handler(callbacks.getLooper()).postDelayed(this::watch, 500);
    }
    @Override public void onWindowFocusChanged(boolean f) {
        super.onWindowFocusChanged(f); if (!f) return;
        WindowInsetsController c = getWindow().getInsetsController();
        c.hide(WindowInsets.Type.systemBars()); c.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
    }
    @Override protected void onDestroy() {
        running = false;
        try { if (client != null) client.close(); } catch (IOException e) { }
        try { // accept() ignores close(), so wake it with a connection first.
            LocalSocket s = new LocalSocket(); s.connect(new LocalSocketAddress("usbdisplay")); s.close();
            if (server != null) server.close();
        } catch (IOException e) { }
        callbacks.quitSafely(); input.quitSafely(); unregisterReceiver(permission); super.onDestroy();
        if (accessory != null) Process.killProcess(Process.myPid()); // A blocked accessory read cannot be cancelled, and it would keep the link busy.
    }
    /** Sends every finger on each event: id, action (0 down, 1 move, 2 up, 3 cancel), then x and y as 0..65535 across the picture. */
    boolean onTouch(MotionEvent e) {
        Session s = session; int w = video.getWidth(), h = video.getHeight(); if (s == null || w == 0 || h == 0) return true;
        int act = e.getActionMasked(), idx = e.getActionIndex(), n = Math.min(e.getPointerCount(), 10); long[] v = new long[n * 4];
        if (act == MotionEvent.ACTION_DOWN) root.requestUnbufferedDispatch(e);
        for (int i = 0; i < n; i++) {
            int a = 1;
            if (act == MotionEvent.ACTION_CANCEL) a = 3;
            else if (act == MotionEvent.ACTION_DOWN || (act == MotionEvent.ACTION_POINTER_DOWN && i == idx)) a = 0;
            else if (act == MotionEvent.ACTION_UP || (act == MotionEvent.ACTION_POINTER_UP && i == idx)) a = 2;
            v[i * 4] = e.getPointerId(i); v[i * 4 + 1] = a;
            v[i * 4 + 2] = Math.round((e.getX(i) - video.getLeft()) * 65535.0 / w); v[i * 4 + 3] = Math.round((e.getY(i) - video.getTop()) * 65535.0 / h);
        }
        long ts = e.getEventTime() * 1000; inputHandler.post(() -> s.send(TOUCH, ts, v)); return true;
    }
    void fit() {
        int w = root.getWidth(), h = root.getHeight(); if (w == 0 || h == 0) return;
        float s = Math.min(w / (float) vw, h / (float) vh);
        video.setLayoutParams(new FrameLayout.LayoutParams(Math.round(vw * s), Math.round(vh * s), Gravity.CENTER));
    }
    @Override public void surfaceCreated(SurfaceHolder h) { surface = h.getSurface(); surface.setFrameRate(maxRate, Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE, Surface.CHANGE_FRAME_RATE_ALWAYS); }
    @Override public void surfaceChanged(SurfaceHolder h, int f, int w, int he) { Log.i(TAG, "surface " + w + "x" + he + ", display " + getDisplay().getRefreshRate() + " Hz"); }
    @Override public void surfaceDestroyed(SurfaceHolder h) { surface = null; Session s = session; if (s != null) s.live = false; try { if (client != null) client.close(); } catch (IOException e) { } }

    void serve() {
        try { server = new LocalServerSocket("usbdisplay"); } catch (IOException e) { Log.e(TAG, "listen failed", e); return; }
        while (running) {
            try (LocalSocket s = server.accept()) {
                if (!running) break;
                int uid = s.getPeerCredentials().getUid(); // Only adb may feed the display, not other apps.
                if (uid != SHELL_UID && uid != 0) { Log.w(TAG, "refused uid " + uid); continue; }
                client = s; lastData = 0; s.getOutputStream().write('U'); session = new Session(new BufferedInputStream(s.getInputStream(), 1 << 18), s.getOutputStream(), false); session.run();
            } catch (Exception e) { Log.i(TAG, "session ended: " + e); }
            client = null; session = null;
            showWaiting();
        }
    }

    class Session {
        final DataInputStream in; final OutputStream out; final ByteBuffer msg = ByteBuffer.allocate(400).order(ByteOrder.LITTLE_ENDIAN);
        final ConcurrentHashMap<Long, Long> received = new ConcurrentHashMap<>(); MediaCodec codec; volatile boolean live = true; Thread drain;
        final boolean cable; Session(InputStream i, OutputStream o, boolean cable) { in = new DataInputStream(i); out = o; this.cable = cable; }
        synchronized void send(int type, long ts, long... v) {
            try { msg.clear(); msg.put((byte) type).putInt(v.length * 8).putLong(ts); for (long x : v) msg.putLong(x); out.write(msg.array(), 0, msg.position()); } catch (IOException e) { live = false; }
        }
        /** The next session waits until the previous one has let go of the decoder and the screen. */
        void run() throws Exception { synchronized (oneSession) { work(); } }
        void work() throws Exception {
            Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_DISPLAY);
            Log.i(TAG, "PC connected"); byte[] head = new byte[13], buf = new byte[1 << 20];
            try {
                while (live && running) {
                    in.readFully(head); if (lastData != 0) lastData = SystemClock.elapsedRealtime(); ByteBuffer h = ByteBuffer.wrap(head).order(ByteOrder.LITTLE_ENDIAN); int type = h.get(), len = h.getInt(); long ts = h.getLong();
                    if (len < 0 || len > (32 << 20)) throw new IOException("bad length " + len);
                    if (len > buf.length) buf = new byte[len];
                    in.readFully(buf, 0, len); ByteBuffer d = ByteBuffer.wrap(buf, 0, len).order(ByteOrder.LITTLE_ENDIAN);
                    switch (type) {
                        case PING: send(PONG, ts, System.nanoTime() / 1000); break;
                        case CONFIG: configure(d.getInt(), d.getInt(), d.getInt() == 1, d.getInt()); break;
                        case WIFI_KEY: if (cable && len == 32) { addKey(Arrays.copyOf(buf, 32)); long a = wifiAddress(); if (a != 0) send(WIFI_ADDRESS, ts, a); } break; // Only ever accepted through the cable.
                        case VIDEO:
                            received.put(ts, System.nanoTime() / 1000); int i = codec.dequeueInputBuffer(1000000); if (i < 0) throw new IOException("decoder stalled");
                            codec.getInputBuffer(i).put(buf, 0, len); codec.queueInputBuffer(i, 0, len, ts, 0); break;
                        case CURSOR_POS: { int x = d.getInt(), y = d.getInt(); boolean vis = d.getInt() != 0; cursor.move(x, y, vis); break; }
                        case CURSOR_SHAPE: { int w = d.getInt(), he = d.getInt(); d.getInt(); d.getInt(); int[] px = new int[w * he]; d.asIntBuffer().get(px); Bitmap bm = Bitmap.createBitmap(px, w, he, Bitmap.Config.ARGB_8888); bm.setDensity(Bitmap.DENSITY_NONE); cursor.shape = bm; cursor.postInvalidateOnAnimation(); break; }
                    }
                }
            } finally {
                live = false; if (drain != null) drain.join(500);
                if (codec != null) { try { codec.stop(); } catch (IllegalStateException e) { } codec.release(); }
            }
        }
        void configure(int w, int h, boolean hevc, int fps) throws Exception {
            vw = w; vh = h; runOnUiThread(() -> { fit(); waiting.setVisibility(View.GONE); });
            for (int i = 0; surface == null && i < 100; i++) Thread.sleep(20);
            if (surface == null) throw new IOException("no surface");
            String mime = hevc ? MediaFormat.MIMETYPE_VIDEO_HEVC : MediaFormat.MIMETYPE_VIDEO_AVC; MediaFormat f = MediaFormat.createVideoFormat(mime, w, h);
            f.setInteger(MediaFormat.KEY_LOW_LATENCY, 1); f.setInteger(MediaFormat.KEY_PRIORITY, 0); f.setInteger(MediaFormat.KEY_OPERATING_RATE, Math.max(fps, 240)); f.setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, 8 << 20);
            f.setInteger(MediaFormat.KEY_COLOR_STANDARD, MediaFormat.COLOR_STANDARD_BT709); f.setInteger(MediaFormat.KEY_COLOR_RANGE, MediaFormat.COLOR_RANGE_LIMITED); f.setInteger(MediaFormat.KEY_COLOR_TRANSFER, MediaFormat.COLOR_TRANSFER_SDR_VIDEO);
            String name = null;
            for (MediaCodecInfo ci : new MediaCodecList(MediaCodecList.ALL_CODECS).getCodecInfos())
                if (!ci.isEncoder() && ci.isHardwareAccelerated()) for (String t : ci.getSupportedTypes())
                    if (t.equalsIgnoreCase(mime) && !ci.getName().contains("secure") && (name == null || ci.getName().endsWith("low_latency"))) name = ci.getName();
            codec = name != null ? MediaCodec.createByCodecName(name) : MediaCodec.createDecoderByType(mime);
            codec.setOnFrameRenderedListener((c, pts, nano) -> send(RENDERED, pts, nano / 1000), new Handler(callbacks.getLooper()));
            codec.configure(f, surface, null, 0); codec.start(); surface.setFrameRate(maxRate, Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE, Surface.CHANGE_FRAME_RATE_ALWAYS); Log.i(TAG, "decoder " + codec.getName() + " " + w + "x" + h + "@" + fps);
            drain = new Thread(this::drain, "decoder-output"); drain.start();
        }
        void drain() {
            Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_DISPLAY); MediaCodec.BufferInfo bi = new MediaCodec.BufferInfo();
            try {
                while (live) {
                    int i = codec.dequeueOutputBuffer(bi, 10000); if (i < 0) continue;
                    long t = System.nanoTime() / 1000; codec.releaseOutputBuffer(i, true); Long r = received.remove(bi.presentationTimeUs); send(DECODED, bi.presentationTimeUs, r == null ? t : r, t);
                }
            } catch (IllegalStateException e) { if (live) Log.e(TAG, "decoder failed", e); live = false; }
        }
    }
    /**
     * Draws the PC cursor over the video. It covers the whole screen on purpose: Android clips a window above a SurfaceView
     * to the view bounds from the last layout, so a small view moved by translation disappears.
     */
    class CursorView extends View {
        volatile Bitmap shape; volatile int px, py; volatile boolean shown; final Paint paint = new Paint(Paint.FILTER_BITMAP_FLAG); final RectF dst = new RectF();
        CursorView() { super(MainActivity.this); setWillNotDraw(false); }
        void move(int x, int y, boolean vis) { px = x; py = y; shown = vis; postInvalidateOnAnimation(); }
        @Override protected void onDraw(Canvas c) {
            Bitmap b = shape; if (!shown || b == null) return;
            float s = video.getWidth() / (float) vw, x = video.getLeft() + px * s, y = video.getTop() + py * s;
            dst.set(x, y, x + b.getWidth() * s, y + b.getHeight() * s); c.drawBitmap(b, null, dst, paint);
        }
    }
}
