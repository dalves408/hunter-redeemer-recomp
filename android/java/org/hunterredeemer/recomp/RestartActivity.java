package org.hunterredeemer.recomp;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;
import java.io.File;

/* Android cannot replace a process as the desktops do: this one, in a process of its own, waits for the game's to end
 * and opens the game again with the arguments it left. */
public class RestartActivity extends Activity {
    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        final int pid = getIntent().getIntExtra(MainActivity.EXTRA_PID, -1);
        final String[] args = getIntent().getStringArrayExtra(MainActivity.EXTRA_ARGS);
        new Thread(() -> {
            File old = new File("/proc/" + pid);
            long until = System.currentTimeMillis() + 5000;
            while (pid > 0 && old.exists() && System.currentTimeMillis() < until) {
                try { Thread.sleep(50); } catch (InterruptedException e) { break; }
            }
            if (pid > 0 && old.exists()) android.os.Process.killProcess(pid);
            runOnUiThread(() -> {
                Intent i = new Intent(this, args != null ? MainActivity.class : SetupActivity.class);
                i.putExtra(MainActivity.EXTRA_ARGS, args);
                i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TASK);
                startActivity(i);
                finish();
            });
        }).start();
    }
}
