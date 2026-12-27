package org.hunterredeemer.recomp;

import android.app.Activity;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.content.pm.ApplicationInfo;
import android.net.Uri;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import android.view.View;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.TextView;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.ByteBuffer;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;

/* The launcher's entry: opens the game when the player's disc image is there, else asks for it and copies it into the
 * app's folder (Android/data/org.hunterredeemer.recomp/files/assets/game.iso). The game itself checks the release. */
public class SetupActivity extends Activity {
    interface Progress { void at(long bytes); }

    private static final int PICK = 1;
    private static final long[] PARTITIONS = {0, 0x18300000L};  // where a disc image's game part starts (kernel/disc.cpp)
    private static final String MAGIC = "MICROSOFT*XBOX*MEDIA";
    private Button mPick;
    private ProgressBar mBar;
    private TextView mStatus;

    static void copy(InputStream in, OutputStream out, Progress p) throws IOException {
        byte[] b = new byte[1 << 20];
        long all = 0;
        for (int n; (n = in.read(b)) > 0; ) {
            out.write(b, 0, n);
            all += n;
            if (p != null) p.at(all);
        }
    }

    private File folder() { return new File(getExternalFilesDir(null), "assets"); }

    private boolean installed() {
        return new File(folder(), "game.iso").exists() || new File(folder(), "default.xbe").exists();
    }

    private void play() {
        Intent i = new Intent(this, MainActivity.class).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        // a test build takes adb's: am start ... --esa args --env=NAME=value
        if ((getApplicationInfo().flags & ApplicationInfo.FLAG_DEBUGGABLE) != 0)
            i.putExtra(MainActivity.EXTRA_ARGS, getIntent().getStringArrayExtra(MainActivity.EXTRA_ARGS));
        startActivity(i);
        finish();
    }

    private TextView text(LinearLayout to, String s, float size) {
        TextView t = new TextView(this);
        t.setText(s);
        t.setTextSize(size);
        t.setPadding(0, 0, 0, to.getPaddingLeft() / 2);
        to.addView(t);
        return t;
    }

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        if (installed()) {
            play();
            return;
        }
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        int pad = (int) (24 * getResources().getDisplayMetrics().density);
        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        col.setPadding(pad, pad, pad, pad);
        text(col, "Hunter: The Reckoning - Redeemer", 26);
        text(col, "The game runs from your own copy: choose the disc image (.iso or .xiso) of the USA Xbox disc. "
                + "It is copied into the app's folder, so you need free space for it. Play with the controls on the screen or a controller.", 16);
        mPick = new Button(this);
        mPick.setText("Choose the disc image");
        mPick.setOnClickListener(v -> {
            try {
                startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT)
                        .addCategory(Intent.CATEGORY_OPENABLE).setType("*/*"), PICK);
            } catch (ActivityNotFoundException e) {  // some Android TV boxes
                folder().mkdirs();
                mStatus.setText("This device has no file picker. Copy the disc image from a PC to " + folder()
                        + "/game.iso and start the game again.");
            }
        });
        col.addView(mPick);
        mBar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        mBar.setMax(1000);
        mBar.setVisibility(View.INVISIBLE);
        col.addView(mBar);
        mStatus = text(col, new File(folder(), "game.iso.unusable").exists()
                ? "The disc image chosen before is not the USA release of the game, or cannot be read." : "", 16);
        ScrollView all = new ScrollView(this);
        all.addView(col);
        setContentView(all);
        mPick.requestFocus();
    }

    @Override
    protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (request != PICK || result != RESULT_OK || data == null || data.getData() == null) return;
        final Uri uri = data.getData();
        mPick.setEnabled(false);
        mBar.setVisibility(View.VISIBLE);
        mStatus.setText("Copying ...");
        new Thread(() -> {
            String error;
            try {
                error = install(uri);
            } catch (Exception e) {
                error = "The copy failed: " + e.getMessage();
            }
            final String why = error;
            runOnUiThread(() -> {
                if (why == null) {
                    play();
                    return;
                }
                mPick.setEnabled(true);
                mBar.setVisibility(View.INVISIBLE);
                mStatus.setText(why);
            });
        }).start();
    }

    private static boolean isDisc(FileChannel c) throws IOException {
        for (long at : PARTITIONS) {
            ByteBuffer b = ByteBuffer.allocate(MAGIC.length());
            if (c.read(b, at + 0x10000) == MAGIC.length()
                    && MAGIC.equals(new String(b.array(), StandardCharsets.US_ASCII))) return true;
        }
        return false;
    }

    /* null, or why not */
    private String install(Uri uri) throws IOException {
        File dir = folder(), part = new File(dir, "game.iso.part");
        dir.mkdirs();
        new File(dir, "game.iso.unusable").delete();  // the app's own copy of an image the game refused
        try (ParcelFileDescriptor fd = getContentResolver().openFileDescriptor(uri, "r");
             FileInputStream in = new FileInputStream(fd.getFileDescriptor())) {
            final long size = fd.getStatSize();
            if (!isDisc(in.getChannel())) return "That is not an Xbox disc image.";
            if (size > dir.getUsableSpace())
                return "There is not enough free space: " + (size >> 20) + " MB are needed.";
            in.getChannel().position(0);
            final long[] shown = {0};
            try (FileOutputStream out = new FileOutputStream(part)) {
                copy(in, out, n -> {
                    if (n - shown[0] < 16 << 20) return;
                    shown[0] = n;
                    runOnUiThread(() -> {
                        mBar.setProgress((int) (n * 1000 / Math.max(size, 1)));
                        mStatus.setText("Copying: " + (n >> 20) + " of " + (size >> 20) + " MB");
                    });
                });
                out.getFD().sync();
            }
        } catch (IOException e) {
            part.delete();
            throw e;
        }
        return part.renameTo(new File(dir, "game.iso")) ? null : "The copy could not be finished.";
    }
}
