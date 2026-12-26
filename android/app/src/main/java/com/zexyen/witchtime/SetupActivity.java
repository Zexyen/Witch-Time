package com.zexyen.witchtime;

import android.app.Activity;
import android.content.Intent;
import android.graphics.Typeface;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.provider.Settings;
import android.view.Gravity;
import android.view.View;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;

/**
 * The app's first screen: makes the game ready from the player's own dump, on the phone, then starts it
 * (WitchTimeActivity). The work is agbuild's (`agbuild phone`, affogato/tools/agbuild/src/android.rs), which the app carries as
 * libagbuild.so: it reads the dump, places the game's files in the app's folder and writes build/game.tbl, the tables
 * the app's game library runs the game's own code with. Nothing is compiled.
 *
 * The dump is looked for in the app's folder (Android/data/com.zexyen.witchtime/files/dump) and, once the player allows
 * the app to read the shared storage, in WitchTime/ at its top: a folder with exefs/ and romfs/, or .nsp / .xci files
 * with prod.keys. The tables are made again after an update of the app (new patches); the game's files only once.
 */
public class SetupActivity extends Activity {
    private TextView step, log;
    private Button allow;
    private boolean running;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(48, 48, 48, 48);
        step = new TextView(this);
        step.setTextSize(22);
        log = new TextView(this);
        log.setTypeface(Typeface.MONOSPACE);
        log.setTextSize(13);
        allow = new Button(this);
        allow.setText("Allow access to the shared storage");
        allow.setVisibility(View.GONE);
        allow.setOnClickListener(v -> startActivity(new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION, Uri.parse("package:" + getPackageName()))));
        ScrollView scroll = new ScrollView(this);
        scroll.addView(log);
        box.addView(step);
        box.addView(allow, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT));
        box.addView(scroll);
        box.setGravity(Gravity.START);
        setContentView(box);
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (!running) prepare();        // also after the player came back from the permission screen
    }

    /** what this installation of the app is: tables made by another one are made again */
    private String stamp() {
        try {
            return getPackageManager().getPackageInfo(getPackageName(), 0).versionName + " " + getPackageManager().getPackageInfo(getPackageName(), 0).lastUpdateTime;
        } catch (Exception e) {
            return "?";
        }
    }

    private void prepare() {
        File files = getExternalFilesDir(null);
        File tbl = new File(files, "build/game.tbl"), mark = new File(files, "build/game.tbl.stamp");
        String have = "";
        try { have = new String(Files.readAllBytes(mark.toPath()), StandardCharsets.UTF_8); } catch (Exception e) { /* none yet */ }
        if (new File(files, "build/game.so").isFile() || (tbl.isFile() && have.equals(stamp()))) {
            play();
            return;
        }
        File dump = new File(files, "dump"), shared = new File(Environment.getExternalStorageDirectory(), "WitchTime");
        boolean ready = new File(files, "targets/exefs/main.npdm").isFile() && new File(files, "targets/romfs").isDirectory();
        boolean all = Build.VERSION.SDK_INT >= 30 && Environment.isExternalStorageManager();
        if (!ready && !dump.exists() && all && shared.exists()) dump = shared;
        if (!ready && !dump.exists()) {
            step.setText("Witch Time needs your own dump of the game");
            log.setText("Put it in one of these folders, then come back:\n\n  " + new File(files, "dump") + "\n  " + shared
                + (all ? "" : "   (after allowing access below)")
                + "\n\nA dump is a folder with exefs/ and romfs/, or the game's .nsp / .xci files with your prod.keys beside them."
                + "\nThe game's data needs about 15 GB free.");
            allow.setVisibility(all ? View.GONE : View.VISIBLE);
            return;
        }
        allow.setVisibility(View.GONE);
        running = true;
        step.setText("Preparing the game");
        log.setText("");
        final File from = dump;
        new Thread(() -> {
            String error = "";
            int code = -1;
            try {
                Process p = new ProcessBuilder(getApplicationInfo().nativeLibraryDir + "/libagbuild.so", "phone", files.getPath(), "--dump", from.getPath())
                    .redirectErrorStream(true).start();
                BufferedReader r = new BufferedReader(new InputStreamReader(p.getInputStream(), StandardCharsets.UTF_8));
                for (String line; (line = r.readLine()) != null; ) {
                    final String l = line;
                    error = l;
                    runOnUiThread(() -> { if (l.startsWith("step ")) step.setText(l.substring(5)); else log.append(l + "\n"); });
                }
                code = p.waitFor();
            } catch (Exception e) {
                error = e.toString();
            }
            final int exit = code;
            final String last = error;
            runOnUiThread(() -> {
                running = false;
                if (exit != 0) {
                    step.setText("The game could not be prepared");
                    log.append("\n" + last + "\n");
                    return;
                }
                try (FileOutputStream o = new FileOutputStream(mark)) {
                    o.write(stamp().getBytes(StandardCharsets.UTF_8));
                } catch (Exception e) { /* the tables are made again at the next start */ }
                play();
            });
        }).start();
    }

    private void play() {
        startActivity(new Intent(this, WitchTimeActivity.class));
        finish();
    }
}
