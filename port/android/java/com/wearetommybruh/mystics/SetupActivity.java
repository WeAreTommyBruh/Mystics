package com.wearetommybruh.mystics;

import android.app.Activity;
import android.content.Intent;
import android.database.Cursor;
import android.graphics.Color;
import android.graphics.Typeface;
import android.net.Uri;
import android.os.Bundle;
import android.os.StatFs;
import android.provider.OpenableColumns;
import android.view.Gravity;
import android.view.View;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.TextView;

import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;

// The app's first screen. With a disc image already in files/disc/ it goes straight to the game (MysticsActivity). Otherwise it asks
// for the player's own .iso through Android's file picker, copies it into files/disc/ (the folder host/settings.cpp looks in), and
// starts the game when the player taps Continue. The game itself checks that the image is Legaia 2 (SLUS-20414).
public class SetupActivity extends Activity {
    private static final int PICK_DISC = 1;
    private static final String[] SERIAL = {"SLUS_204.14"};

    private TextView status;
    private ProgressBar progress;
    private Button choose, next;

    private File discDir() {
        File dir = new File(getExternalFilesDir(null), "disc");
        dir.mkdirs();
        return dir;
    }

    private File installedDisc() {
        File[] files = discDir().listFiles();
        if (files == null) return null;
        for (File f : files)
            if (f.isFile() && f.getName().toLowerCase().endsWith(".iso") && f.length() > 0) return f;
        return null;
    }

    private void startGame() {
        startActivity(new Intent(this, MysticsActivity.class));
        finish();
    }

    @Override
    protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        if (installedDisc() != null) {
            startGame();
            return;
        }
        float dp = getResources().getDisplayMetrics().density;
        LinearLayout page = new LinearLayout(this);
        page.setOrientation(LinearLayout.VERTICAL);
        page.setGravity(Gravity.CENTER);
        page.setBackgroundColor(Color.rgb(24, 20, 30));
        int pad = (int) (32 * dp);
        page.setPadding(pad, pad, pad, pad);

        TextView title = new TextView(this);
        title.setText("Mystics");
        title.setTextColor(Color.rgb(236, 220, 172));
        title.setTextSize(30);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        title.setGravity(Gravity.CENTER);
        page.addView(title);

        status = new TextView(this);
        status.setText("Choose the disc image (.iso) of your own copy of Legaia 2: Duel Saga (USA, SLUS-20414).\n"
                + "It is copied into the app once; after that the game starts right away.");
        status.setTextColor(Color.rgb(230, 228, 236));
        status.setTextSize(16);
        status.setGravity(Gravity.CENTER);
        status.setPadding(0, (int) (16 * dp), 0, (int) (16 * dp));
        page.addView(status);

        progress = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        progress.setMax(1000);
        progress.setVisibility(View.GONE);
        page.addView(progress, new LinearLayout.LayoutParams((int) (320 * dp), LinearLayout.LayoutParams.WRAP_CONTENT));

        choose = new Button(this);
        choose.setText("Choose disc image");
        choose.setOnClickListener(v -> pick());
        page.addView(choose);

        next = new Button(this);
        next.setText("Continue");
        next.setVisibility(View.GONE);
        next.setOnClickListener(v -> startGame());
        page.addView(next);

        setContentView(page);
    }

    private void pick() {
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.setType("*/*");  // .iso has no MIME type that every file manager knows
        startActivityForResult(intent, PICK_DISC);
    }

    @Override
    protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (request != PICK_DISC || result != RESULT_OK || data == null || data.getData() == null) return;
        final Uri uri = data.getData();
        String name = "legaia2.iso";
        long size = -1;
        try (Cursor c = getContentResolver().query(uri, null, null, null, null)) {
            if (c != null && c.moveToFirst()) {
                int n = c.getColumnIndex(OpenableColumns.DISPLAY_NAME), s = c.getColumnIndex(OpenableColumns.SIZE);
                if (n >= 0 && c.getString(n) != null) name = c.getString(n);
                if (s >= 0 && !c.isNull(s)) size = c.getLong(s);
            }
        } catch (Exception ignored) {
        }
        if (!name.toLowerCase().endsWith(".iso")) {
            status.setText("That is not an .iso file (" + name + "). Choose the disc image of your Legaia 2 disc.");
            return;
        }
        final File dir = discDir();
        if (size > 0 && new StatFs(dir.getPath()).getAvailableBytes() < size + (64L << 20)) {
            status.setText("Not enough free space on the phone: the disc image needs " + (size >> 20) + " MB.");
            return;
        }
        final long total = size;
        final File target = new File(dir, "legaia2.iso"), partial = new File(dir, "legaia2.iso.part");
        choose.setEnabled(false);
        progress.setVisibility(View.VISIBLE);
        progress.setIndeterminate(total <= 0);
        status.setText("Copying " + name + "…");
        new Thread(() -> {
            String error = null;
            long done = 0;
            try (InputStream in = getContentResolver().openInputStream(uri); FileOutputStream out = new FileOutputStream(partial)) {
                if (in == null) throw new java.io.IOException("the file cannot be opened");
                byte[] buffer = new byte[1 << 20];
                int last = -1;
                for (int got; (got = in.read(buffer)) > 0;) {
                    out.write(buffer, 0, got);
                    done += got;
                    if (total > 0) {
                        final int step = (int) (done * 1000 / total);
                        if (step != last) {
                            last = step;
                            runOnUiThread(() -> progress.setProgress(step));
                        }
                    }
                }
                out.getFD().sync();
                if (!isTheGame(partial)) error = "This disc image is not Legaia 2: Duel Saga (USA, SLUS-20414).";
                else if (!partial.renameTo(target)) error = "The copy could not be finished.";
            } catch (Exception e) {
                error = "The copy failed: " + e.getMessage();
            }
            if (error != null) partial.delete();
            final String failed = error;
            runOnUiThread(() -> {
                progress.setVisibility(View.GONE);
                choose.setEnabled(true);
                if (failed != null) {
                    status.setText(failed);
                } else {
                    status.setText("Disc image ready.");
                    choose.setVisibility(View.GONE);
                    next.setVisibility(View.VISIBLE);
                }
            });
        }).start();
    }

    // The boot program's name (SLUS_204.14) in the image's first megabytes, where the disc's directory lives: a quick check before the
    // game's own full one, so a wrong file is turned away here and not after a black screen
    private static boolean isTheGame(File iso) {
        try (java.io.RandomAccessFile f = new java.io.RandomAccessFile(iso, "r")) {
            byte[] head = new byte[(int) Math.min(f.length(), 4L << 20)];
            f.readFully(head);
            String text = new String(head, "ISO-8859-1");
            for (String s : SERIAL)
                if (text.contains(s)) return true;
        } catch (Exception ignored) {
        }
        return false;
    }
}
