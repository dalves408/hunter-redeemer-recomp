package org.hunterredeemer.recomp;

import android.content.Context;
import android.content.Intent;
import android.net.wifi.WifiManager;
import android.os.Bundle;
import android.view.Display;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.view.WindowManager;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.ByteBuffer;
import java.nio.file.Files;
import java.util.Arrays;
import org.libsdl.app.SDLActivity;
import org.libsdl.app.SDLSurface;

/* The game. The native side (sdk/runtime/posix/window.cpp, http.cpp) calls restart, slowScreen and request. */
public class MainActivity extends SDLActivity {
    static final String EXTRA_ARGS = "args", EXTRA_PID = "pid";
    private WifiManager.MulticastLock mMulticast;

    @Override
    protected String[] getLibraries() {
        return new String[] {"main"};  // SDL is linked into it
    }

    @Override
    protected String[] getArguments() {
        String[] a = getIntent().getStringArrayExtra(EXTRA_ARGS);
        return a != null ? a : new String[0];
    }

    /* SDL's surface without the accelerometer: the game has no use for it, and it wakes the app all the time */
    private static class Surface extends SDLSurface {
        Surface(Context context) { super(context); }

        @Override
        protected void enableSensor(int type, boolean enabled) {}
    }

    @Override
    protected SDLSurface createSDLSurface(Context context) { return new Surface(context); }

    @Override
    protected void onCreate(Bundle state) {
        copyAsset("shader_keys.bin");
        copyAsset("pipelines.bin");
        super.onCreate(state);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        // without this Android paints the hidden navigation bar's place black over the game
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_DRAWS_SYSTEM_BAR_BACKGROUNDS);
        getWindow().setNavigationBarColor(0);
        getWindow().setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_ADJUST_NOTHING);  // place() does it
        if (mSurface != null) {
            mSurface.setDefaultFocusHighlightEnabled(false);
            mLayout.setOnApplyWindowInsetsListener((v, in) -> {
                place(in);
                return v.onApplyWindowInsets(in);
            });
            mLayout.addView(new TouchPad(this), new ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT));
        }
        // the search for lobbies on the network uses broadcasts
        WifiManager wifi = (WifiManager) getApplicationContext().getSystemService(WIFI_SERVICE);
        if (wifi != null) {
            mMulticast = wifi.createMulticastLock("lobby");
            mMulticast.acquire();
        }
    }

    @Override
    protected void onDestroy() {
        if (mMulticast != null && mMulticast.isHeld()) mMulticast.release();
        super.onDestroy();
    }

    private static int sTyping;

    /* native: the lower edge of the text being typed, 0 when nothing is */
    public static void typing(int bottom) {
        mSingleton.runOnUiThread(() -> {
            sTyping = bottom;
            place(mLayout.getRootWindowInsets());
        });
    }

    /* native: whether the screen may run at 60 Hz, all that the frame limit needs. A screen that cannot keeps its own */
    public static void slowScreen(boolean slow) {
        mSingleton.runOnUiThread(() -> {
            Display d = mSingleton.getDisplay();
            if (d == null) return;
            Display.Mode now = d.getMode(), pick = null;
            for (Display.Mode m : d.getSupportedModes())
                if (m.getPhysicalWidth() == now.getPhysicalWidth() && m.getPhysicalHeight() == now.getPhysicalHeight() &&
                    Math.round(m.getRefreshRate()) == 60) pick = m;
            WindowManager.LayoutParams p = mSingleton.getWindow().getAttributes();
            p.preferredDisplayModeId = slow && pick != null ? pick.getModeId() : 0;  // 0: the system's choice
            mSingleton.getWindow().setAttributes(p);
        });
    }

    /* the picture moves up as far as the keyboard would cover the text being typed */
    private static void place(WindowInsets in) {
        if (mSurface == null || in == null) return;
        int keyboard = in.getInsets(WindowInsets.Type.ime()).bottom;
        int over = sTyping + keyboard / 20 - (mLayout.getHeight() - keyboard);
        mSurface.setTranslationY(sTyping > 0 && keyboard > 0 && over > 0 ? -over : 0);
    }

    private void copyAsset(String name) {
        File to = new File(getExternalFilesDir(null), name);
        try (InputStream in = getAssets().open(name)) {
            ByteArrayOutputStream all = new ByteArrayOutputStream();
            SetupActivity.copy(in, all, null);
            if (to.length() == all.size() && Arrays.equals(Files.readAllBytes(to.toPath()), all.toByteArray())) return;
            try (FileOutputStream out = new FileOutputStream(to)) {
                all.writeTo(out);
            }
        } catch (IOException e) {
            android.util.Log.w("HunterRedeemer", name + ": " + e);
        }
    }

    /* native: opens the game again with these arguments once this process has ended (it ends itself) */
    public static void restart(String[] args) {
        Intent i = new Intent(mSingleton, RestartActivity.class);
        i.putExtra(EXTRA_PID, android.os.Process.myPid());
        i.putExtra(EXTRA_ARGS, args);
        i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        mSingleton.startActivity(i);
    }

    /* native: a GET, or with a form a POST; the status in four bytes (0: no answer), then the body */
    public static byte[] request(String url, byte[] form, int max) {
        int status = 0;
        ByteArrayOutputStream body = new ByteArrayOutputStream();
        HttpURLConnection c = null;
        try {
            c = (HttpURLConnection) new URL(url).openConnection();
            c.setConnectTimeout(10000);
            c.setReadTimeout(20000);
            c.setRequestProperty("User-Agent", "HunterRedeemer");
            if (form != null) {
                c.setDoOutput(true);
                c.setFixedLengthStreamingMode(form.length);
                c.setRequestProperty("Content-Type", "application/x-www-form-urlencoded");
                c.getOutputStream().write(form);
            }
            status = c.getResponseCode();
            if (form == null && status == 200) {
                try (InputStream in = c.getInputStream()) {
                    byte[] b = new byte[65536];
                    for (int n; (n = in.read(b)) > 0; ) {
                        if (body.size() + n > max) throw new IOException("too big");
                        body.write(b, 0, n);
                    }
                }
            }
        } catch (Exception e) {
            status = 0;
        } finally {
            if (c != null) c.disconnect();
        }
        return ByteBuffer.allocate(4 + body.size()).putInt(status).put(body.toByteArray()).array();
    }
}
