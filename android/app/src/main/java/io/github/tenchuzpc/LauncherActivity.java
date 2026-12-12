package io.github.tenchuzpc;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.ContentValues;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageInfo;
import android.database.Cursor;
import android.graphics.Bitmap;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.StateListDrawable;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.provider.MediaStore;
import android.provider.OpenableColumns;
import android.provider.Settings;
import android.text.TextUtils;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.widget.Button;
import android.widget.HorizontalScrollView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

// The app's start screen (issue #13): set up the game without a file manager, then Play.
// Home: disc, game module and a summary; Graphics: presets and the main TenchuZ.ini settings;
// Controls; Drivers: phone driver, bundled Turnip or an imported one; More: language, log, about.
// Plain Android views, no extra libraries. Everything is saved at once: TenchuZ.ini for game
// settings (the in-game menu writes the same file), SharedPreferences for the launcher's choices.
public class LauncherActivity extends Activity {
    private static final int PICK_ISO = 1, PICK_FOLDER = 2, PICK_MODULE = 3, PICK_DRIVER = 4;

    // Colors
    private static final int BG = 0xFF0E1014, CARD = 0xFF181B21, TILE = 0xFF20242B, LINE = 0xFF2C313A;
    private static final int TEXT = 0xFFECEEF2, DIM = 0xFF9AA1AD, RED = 0xFFD7263D, RED_DARK = 0xFF4A1219;
    private static final int GOOD = 0xFF7FD1AE, WARN = 0xFFF2C14E;

    private static final String[] TABS = {"Home", "Graphics", "Controls", "Drivers", "More"};
    private int tab = 0;
    private LinearLayout content;
    private LinearLayout tabBar;
    private boolean waitingForFilesAccess;
    private final Handler main = new Handler(Looper.getMainLooper());

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        requestWindowFeature(Window.FEATURE_NO_TITLE);
        getWindow().setStatusBarColor(BG);
        getWindow().setNavigationBarColor(BG);
        if (state != null) tab = state.getInt("tab", 0);
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(BG);
        ScrollView scroll = new ScrollView(this);
        scroll.setFillViewport(true);
        content = new LinearLayout(this);
        content.setOrientation(LinearLayout.VERTICAL);
        content.setPadding(dp(16), dp(16), dp(16), dp(24));
        scroll.addView(content);
        root.addView(scroll, new LinearLayout.LayoutParams(-1, 0, 1));
        tabBar = new LinearLayout(this);
        tabBar.setOrientation(LinearLayout.HORIZONTAL);
        tabBar.setBackgroundColor(0xFF15181D);
        tabBar.setPadding(dp(4), dp(6), dp(4), dp(6));
        root.addView(tabBar, new LinearLayout.LayoutParams(-1, -2));
        setContentView(root);
        show(tab);
    }

    @Override
    protected void onSaveInstanceState(Bundle state) {
        super.onSaveInstanceState(state);
        state.putInt("tab", tab);
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (waitingForFilesAccess) {
            waitingForFilesAccess = false;
            if (hasFilesAccess()) pickFolder();
            else toast("All files access is needed to read a game folder.");
        }
        show(tab);  // settings may have changed in the game
    }

    // ---- Small view helpers ----------------------------------------------------------------
    private int dp(float value) {
        return Math.round(TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, value, getResources().getDisplayMetrics()));
    }

    private GradientDrawable shape(int color, float radius, int stroke) {
        GradientDrawable drawable = new GradientDrawable();
        drawable.setColor(color);
        drawable.setCornerRadius(dp(radius));
        if (stroke != 0) drawable.setStroke(dp(1), stroke);
        return drawable;
    }

    // Pressed/focused states, so a controller (D-pad focus) shows where it is.
    private StateListDrawable states(int color, float radius, int stroke) {
        StateListDrawable list = new StateListDrawable();
        list.addState(new int[]{android.R.attr.state_pressed}, shape(blend(color, 0xFFFFFFFF, 0.12f), radius, stroke));
        list.addState(new int[]{android.R.attr.state_focused}, shape(color, radius, 0xFFFFFFFF));
        list.addState(new int[]{}, shape(color, radius, stroke));
        return list;
    }

    private static int blend(int a, int b, float t) {
        int r = (int) (Color.red(a) + (Color.red(b) - Color.red(a)) * t);
        int g = (int) (Color.green(a) + (Color.green(b) - Color.green(a)) * t);
        int bl = (int) (Color.blue(a) + (Color.blue(b) - Color.blue(a)) * t);
        return Color.argb(255, r, g, bl);
    }

    private TextView text(String value, float size, int color, boolean bold) {
        TextView view = new TextView(this);
        view.setText(value);
        view.setTextSize(TypedValue.COMPLEX_UNIT_SP, size);
        view.setTextColor(color);
        if (bold) view.setTypeface(Typeface.DEFAULT_BOLD);
        return view;
    }

    private LinearLayout card() {
        LinearLayout card = new LinearLayout(this);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setBackground(shape(CARD, 20, LINE));
        card.setPadding(dp(18), dp(16), dp(18), dp(18));
        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(-1, -2);
        params.bottomMargin = dp(14);
        content.addView(card, params);
        return card;
    }

    private void heading(LinearLayout card, String title, String subtitle) {
        card.addView(text(title, 20, TEXT, true));
        if (subtitle != null && !subtitle.isEmpty()) {
            TextView sub = text(subtitle, 14, DIM, false);
            sub.setPadding(0, dp(4), 0, dp(10));
            card.addView(sub);
        } else {
            card.addView(space(8));
        }
    }

    private View space(int height) {
        View view = new View(this);
        view.setLayoutParams(new LinearLayout.LayoutParams(1, dp(height)));
        return view;
    }

    private Button button(String label, int fill, int textColor, View.OnClickListener click) {
        Button button = new Button(this);
        button.setText(label);
        button.setAllCaps(false);
        button.setTextSize(TypedValue.COMPLEX_UNIT_SP, 16);
        button.setTextColor(textColor);
        button.setTypeface(Typeface.DEFAULT_BOLD);
        button.setBackground(states(fill, 26, fill == CARD ? LINE : 0));
        button.setPadding(dp(18), dp(10), dp(18), dp(10));
        button.setStateListAnimator(null);
        button.setOnClickListener(click);
        return button;
    }

    private void addButton(LinearLayout parent, Button button) {
        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(-1, dp(52));
        params.topMargin = dp(8);
        parent.addView(button, params);
    }

    // A tile: small label over a value; tap to act.
    private View tile(String label, String value, int valueColor, View.OnClickListener click) {
        LinearLayout tile = new LinearLayout(this);
        tile.setOrientation(LinearLayout.VERTICAL);
        tile.setBackground(states(TILE, 16, 0));
        tile.setPadding(dp(14), dp(12), dp(14), dp(12));
        tile.addView(text(label, 13, DIM, false));
        TextView v = text(value, 17, valueColor, true);
        v.setMaxLines(2);
        v.setEllipsize(TextUtils.TruncateAt.END);
        tile.addView(v);
        if (click != null) {
            tile.setFocusable(true);
            tile.setClickable(true);
            tile.setOnClickListener(click);
        }
        return tile;
    }

    private void tileRow(LinearLayout parent, View left, View right) {
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams a = new LinearLayout.LayoutParams(0, -1, 1);
        a.rightMargin = dp(5);
        LinearLayout.LayoutParams b = new LinearLayout.LayoutParams(0, -1, 1);
        b.leftMargin = dp(5);
        row.addView(left, a);
        if (right != null) row.addView(right, b);
        else row.addView(new View(this), b);
        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(-1, -2);
        params.topMargin = dp(10);
        parent.addView(row, params);
    }

    // A row of pills; the one matching `current` is highlighted. Saves through `pick`.
    interface Pick { void chosen(int index); }

    private void choices(LinearLayout parent, String label, String[] names, int current, Pick pick) {
        if (label != null) {
            TextView title = text(label, 15, TEXT, true);
            title.setPadding(0, dp(12), 0, dp(6));
            parent.addView(title);
        }
        HorizontalScrollView scroller = new HorizontalScrollView(this);
        scroller.setHorizontalScrollBarEnabled(false);
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        for (int i = 0; i < names.length; ++i) {
            final int index = i;
            boolean on = i == current;
            Button pill = button((on ? "✓ " : "") + names[i], on ? RED : CARD, on ? 0xFFFFFFFF : TEXT, v -> pick.chosen(index));
            pill.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
            LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(-2, dp(44));
            params.rightMargin = dp(8);
            row.addView(pill, params);
        }
        scroller.addView(row);
        parent.addView(scroller);
    }

    private void toggle(LinearLayout parent, String label, String detail, boolean on, Pick pick) {
        choices(parent, label, new String[]{"Off", "On"}, on ? 1 : 0, pick);
        if (detail != null) {
            TextView note = text(detail, 13, DIM, false);
            note.setPadding(0, dp(4), 0, 0);
            parent.addView(note);
        }
    }

    private void note(LinearLayout parent, String value, int color) {
        TextView view = text(value, 14, color, false);
        view.setPadding(0, dp(8), 0, 0);
        view.setLineSpacing(0, 1.15f);
        parent.addView(view);
    }

    private void toast(String message) {
        Toast.makeText(this, message, Toast.LENGTH_LONG).show();
    }

    // ---- Tabs ------------------------------------------------------------------------------
    private void show(int which) {
        tab = which;
        content.removeAllViews();
        switch (which) {
            case 1: graphicsPage(); break;
            case 2: controlsPage(); break;
            case 3: driversPage(); break;
            case 4: morePage(); break;
            default: homePage(); break;
        }
        tabBar.removeAllViews();
        for (int i = 0; i < TABS.length; ++i) {
            final int index = i;
            boolean on = i == tab;
            Button tabButton = button(TABS[i], on ? 0xFF2A2F37 : 0xFF15181D, on ? RED : DIM, v -> show(index));
            tabButton.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
            tabButton.setPadding(dp(2), 0, dp(2), 0);
            LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(0, dp(46), 1);
            params.leftMargin = params.rightMargin = dp(2);
            tabBar.addView(tabButton, params);
        }
    }

    // ---- Home ------------------------------------------------------------------------------
    private void homePage() {
        boolean disc = Launch.discReady(this);
        File module = Launch.module(this);
        boolean ready = disc && module != null;

        LinearLayout hero = card();
        hero.setBackground(shape(0xFF1A1416, 20, LINE));
        hero.addView(text("T E N C H U", 15, DIM, true));
        hero.addView(text("Z  Recomp", 34, TEXT, true));
        View bar = new View(this);
        bar.setBackgroundColor(RED);
        LinearLayout.LayoutParams barParams = new LinearLayout.LayoutParams(dp(64), dp(4));
        barParams.topMargin = dp(6);
        barParams.bottomMargin = dp(14);
        hero.addView(bar, barParams);
        TextView chip = text(ready ? "Ready to play" : "Setup needed", 15, ready ? GOOD : WARN, true);
        chip.setBackground(shape(ready ? 0xFF1C3530 : 0xFF3A3220, 16, 0));
        chip.setPadding(dp(14), dp(6), dp(14), dp(6));
        LinearLayout.LayoutParams chipParams = new LinearLayout.LayoutParams(-2, -2);
        chipParams.bottomMargin = dp(12);
        hero.addView(chip, chipParams);
        Button play = button("▶  PLAY", ready ? RED : RED_DARK, ready ? 0xFFFFFFFF : 0xFFB98A90, v -> play());
        play.setTextSize(TypedValue.COMPLEX_UNIT_SP, 20);
        LinearLayout.LayoutParams playParams = new LinearLayout.LayoutParams(-1, dp(62));
        hero.addView(play, playParams);
        if (ready) play.requestFocus();

        LinearLayout setup = card();
        heading(setup, "Game setup", "Tap a tile to change it");
        String discText = Launch.discText(this);
        tileRow(setup,
                tile("Disc", disc ? discText : "Not chosen", disc ? TEXT : WARN, v -> chooseDisc()),
                tile("Game module", module != null ? sizeText(module.length()) : "Not imported", module != null ? TEXT : WARN,
                        v -> pick(PICK_MODULE, "*/*")));
        IniFile ini = Launch.ini(this);
        tileRow(setup,
                tile("Resolution", resolutionName(ini.get("display", "resolution_scale", "1")), TEXT, v -> show(1)),
                tile("FPS limit", fpsName(ini.get("display", "frame_rate_limit", "60")), TEXT, v -> show(1)));
        tileRow(setup,
                tile("Anti-aliasing", msaaName(ini.get("graphics", "msaa", "2")), TEXT, v -> show(1)),
                tile("Driver", driverName(Launch.prefs(this).getString(Launch.DRIVER, "auto")), TEXT, v -> show(3)));

        if (!ready) {
            LinearLayout help = card();
            heading(help, "How to set up", null);
            note(help, (disc ? "✓ " : "1. ") + "Disc: your own Tenchu Z disc as an .iso, or the extracted disc folder "
                    + "(the one holding default.xex). Tap Disc. It can stay anywhere on the phone or SD card.", disc ? GOOD : TEXT);
            note(help, (module != null ? "✓ " : "2. ") + "Game module: tenchu_game.so is built on a PC from the same disc. "
                    + "On Windows, run \"Android module.cmd\" from the Tenchu Z Recomp download and choose your disc; "
                    + "copy the tenchu_game.so it makes to the phone, then tap Game module.", module != null ? GOOD : TEXT);
            note(help, "3. A controller is recommended (Bluetooth or USB). Back + Start opens the game's menu.", TEXT);
        }
    }

    private void play() {
        if (!Launch.discReady(this)) {
            chooseDisc();
            return;
        }
        if (Launch.module(this) == null) {
            new AlertDialog.Builder(this).setTitle("Game module missing")
                    .setMessage("Import tenchu_game.so first. It is built on a PC from your disc with \"Android module.cmd\".")
                    .setPositiveButton("Import", (d, w) -> pick(PICK_MODULE, "*/*"))
                    .setNegativeButton("Cancel", null).show();
            return;
        }
        startActivity(new Intent(this, TenchuActivity.class));
        finish();
    }

    private void chooseDisc() {
        String[] options = {"Disc image (.iso)", "Extracted disc folder", "Use the files folder (" + Launch.appDir(this) + ")"};
        new AlertDialog.Builder(this).setTitle("Where is your disc?")
                .setItems(options, (d, which) -> {
                    if (which == 0) pick(PICK_ISO, "*/*");
                    else if (which == 1) pickFolderWithAccess();
                    else {
                        Launch.prefs(this).edit().remove(Launch.DISC_URI).remove(Launch.DISC_PATH).remove(Launch.DISC_NAME).apply();
                        show(tab);
                    }
                }).show();
    }

    private boolean hasFilesAccess() {
        return Build.VERSION.SDK_INT < 30 || Environment.isExternalStorageManager();
    }

    private void pickFolderWithAccess() {
        if (hasFilesAccess()) {
            pickFolder();
            return;
        }
        new AlertDialog.Builder(this).setTitle("Allow access to the folder")
                .setMessage("An extracted disc is many files, so the game reads them directly. Android asks for "
                        + "\"All files access\" for that. Turn it on for Tenchu Z Recomp on the next screen, then come back.\n\n"
                        + "A disc image (.iso) needs no permission.")
                .setPositiveButton("Continue", (d, w) -> {
                    waitingForFilesAccess = true;
                    try {
                        startActivity(new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                                Uri.parse("package:" + getPackageName())));
                    } catch (Exception e) {
                        startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
                    }
                })
                .setNegativeButton("Cancel", null).show();
    }

    private void pickFolder() {
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
        startActivityForResult(intent, PICK_FOLDER);
    }

    private void pick(int request, String type) {
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.setType(type);
        try {
            startActivityForResult(intent, request);
        } catch (Exception e) {
            toast("No file chooser on this phone.");
        }
    }

    private String displayName(Uri uri) {
        try (Cursor cursor = getContentResolver().query(uri, new String[]{OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (cursor != null && cursor.moveToFirst()) return cursor.getString(0);
        } catch (Exception ignored) {
        }
        String last = uri.getLastPathSegment();
        return last != null ? last : "file";
    }

    @Override
    protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (result != RESULT_OK || data == null || data.getData() == null) return;
        Uri uri = data.getData();
        SharedPreferences.Editor prefs = Launch.prefs(this).edit();
        if (request == PICK_ISO) {
            String name = displayName(uri);
            if (!name.toLowerCase(Locale.ROOT).endsWith(".iso") && !isIso(uri)) {
                toast(name + " is not a disc image (.iso).");
                return;
            }
            try {
                getContentResolver().takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION);
            } catch (Exception ignored) {
            }
            String path = Launch.pathOf(uri);
            prefs.remove(Launch.DISC_URI).remove(Launch.DISC_PATH);
            if (path != null && hasFilesAccess() && new File(path).canRead()) prefs.putString(Launch.DISC_PATH, path);
            else prefs.putString(Launch.DISC_URI, uri.toString());
            prefs.putString(Launch.DISC_NAME, name).apply();
        } else if (request == PICK_FOLDER) {
            String path = Launch.pathOf(uri);
            if (path == null) {
                toast("This folder is not on the phone's storage or SD card.");
                return;
            }
            File folder = new File(path);
            if (!new File(folder, "default.xex").isFile()) {
                File nested = new File(folder, "game");
                if (new File(nested, "default.xex").isFile()) folder = nested;
                else {
                    new AlertDialog.Builder(this).setTitle("No default.xex here")
                            .setMessage(path + " is not an extracted Tenchu Z disc: choose the folder holding default.xex.")
                            .setPositiveButton("OK", null).show();
                    return;
                }
            }
            prefs.remove(Launch.DISC_URI).putString(Launch.DISC_PATH, folder.getAbsolutePath())
                    .putString(Launch.DISC_NAME, folder.getName() + " (folder)").apply();
        } else if (request == PICK_MODULE) {
            importModule(uri);
            return;
        } else if (request == PICK_DRIVER) {
            importDriver(uri);
            return;
        }
        show(tab);
    }

    // XDVDFS discs have no ISO 9660 name: accept a file whose name lacks .iso if it is large.
    private boolean isIso(Uri uri) {
        try (Cursor cursor = getContentResolver().query(uri, new String[]{OpenableColumns.SIZE}, null, null, null)) {
            return cursor != null && cursor.moveToFirst() && cursor.getLong(0) > 1_000_000_000L;
        } catch (Exception e) {
            return false;
        }
    }

    private AlertDialog busy(String message) {
        AlertDialog dialog = new AlertDialog.Builder(this).setMessage(message).setCancelable(false).create();
        dialog.show();
        return dialog;
    }

    private void importModule(Uri uri) {
        AlertDialog dialog = busy("Importing the game module…");
        new Thread(() -> {
            String error = null;
            File target = Launch.importedModule(this), part = new File(target.getPath() + ".part");
            target.getParentFile().mkdirs();
            try (InputStream in = getContentResolver().openInputStream(uri); OutputStream out = new FileOutputStream(part)) {
                if (in == null) throw new IOException("cannot open the file");
                byte[] buffer = new byte[1 << 20];
                long total = 0;
                for (int n; (n = in.read(buffer)) > 0;) {
                    if (total == 0 && (n < 4 || buffer[0] != 0x7F || buffer[1] != 'E' || buffer[2] != 'L' || buffer[3] != 'F'))
                        throw new IOException("this is not tenchu_game.so (not a library)");
                    out.write(buffer, 0, n);
                    total += n;
                }
                if (total < 1_000_000) throw new IOException("the file is too small to be tenchu_game.so");
            } catch (IOException e) {
                error = e.getMessage();
            }
            if (error == null && !part.renameTo(target)) error = "cannot save it in app storage";
            part.delete();
            final String problem = error;
            main.post(() -> {
                dialog.dismiss();
                toast(problem == null ? "Game module imported." : "Not imported: " + problem);
                show(tab);
            });
        }).start();
    }

    private void importDriver(Uri uri) {
        AlertDialog dialog = busy("Installing the driver…");
        String name = displayName(uri);
        new Thread(() -> {
            String error = null, folder = null;
            try (InputStream in = getContentResolver().openInputStream(uri)) {
                if (in == null) throw new IOException("cannot open the file");
                folder = Drivers.install(this, in, name);
            } catch (IOException e) {
                error = e.getMessage();
            }
            final String problem = error, installed = folder;
            main.post(() -> {
                dialog.dismiss();
                if (problem != null) toast("Not installed: " + problem);
                else {
                    Launch.prefs(this).edit().putString(Launch.DRIVER, installed).apply();
                    toast("Driver installed and selected.");
                }
                show(tab);
            });
        }).start();
    }

    private static String sizeText(long bytes) {
        return String.format(Locale.ROOT, "Imported, %.0f MB", bytes / 1048576.0);
    }

    // ---- Graphics --------------------------------------------------------------------------
    private static final String[] RES_NAMES = {"360p", "540p", "720p", "1080p", "1440p"};
    private static final String[] RES_VALUES = {"0.5", "0.75", "1", "1.5", "2"};
    private static final String[] ASPECT_NAMES = {"16:9", "Fit screen", "21:9"};
    private static final String[] ASPECT_VALUES = {"16:9", "auto", "21:9"};
    private static final String[] FPS_NAMES = {"30", "60", "90", "120", "Unlimited"};
    private static final String[] FPS_VALUES = {"30", "60", "90", "120", "0"};
    private static final String[] MSAA_NAMES = {"Off", "2x", "4x"};
    private static final String[] MSAA_VALUES = {"1", "2", "4"};
    private static final String[] ANISO_NAMES = {"Off", "4x", "8x", "16x"};
    private static final String[] ANISO_VALUES = {"1", "4", "8", "16"};

    // Numbers compare as numbers ("1.0" = "1"), words as words (touch_controls "off").
    private static int indexOf(String[] values, String value, int fallback) {
        if (value == null) return fallback;
        for (int i = 0; i < values.length; ++i) {
            if (values[i].equalsIgnoreCase(value.trim())) return i;
            try {
                if (Float.parseFloat(values[i]) == Float.parseFloat(value)) return i;
            } catch (NumberFormatException ignored) {
            }
        }
        return fallback;
    }

    private static String resolutionName(String value) {
        int i = indexOf(RES_VALUES, value, -1);
        return i >= 0 ? RES_NAMES[i] : value + "x";
    }

    private static String fpsName(String value) {
        int i = indexOf(FPS_VALUES, value, -1);
        return i >= 0 ? FPS_NAMES[i] : value;
    }

    private static String msaaName(String value) {
        int i = indexOf(MSAA_VALUES, value, -1);
        return i >= 0 ? MSAA_NAMES[i] : value + "x";
    }

    private void setIni(String section, String key, String value) {
        IniFile ini = Launch.ini(this);
        ini.set(section, key, value);
        if (!ini.save()) toast("Could not save TenchuZ.ini.");
        show(tab);
    }

    private void graphicsPage() {
        IniFile ini = Launch.ini(this);
        note(content, "Settings are saved right away and used when the game starts. Changes made in the game's "
                + "menu (Back + Start) show up here too.", DIM);
        content.addView(space(10));

        LinearLayout presets = card();
        heading(presets, "Graphics preset", "Sets resolution, frame rate and filters at once, by how heavy they are for the GPU.");
        final String[][] presetValues = {
                // resolution, fps, msaa, shadows, anisotropy
                {"0.5", "30", "1", "false", "4"},
                {"0.75", "30", "1", "true", "8"},
                {"1", "60", "1", "true", "16"},
                {"1.5", "60", "2", "true", "16"},
        };
        final String[] presetNames = {"Minimum", "Low", "Medium", "High"};
        final String[] presetDetails = {
                "360p at 30 FPS, no anti-aliasing, no character shadows",
                "540p at 30 FPS, no anti-aliasing, shadows",
                "720p (the original) at 60 FPS, no anti-aliasing, shadows",
                "1080p at 60 FPS, 2x anti-aliasing, shadows (fast phones)",
        };
        for (int i = 0; i < presetNames.length; ++i) {
            final String[] values = presetValues[i];
            boolean current = indexOf(RES_VALUES, ini.get("display", "resolution_scale", "1"), -1) == indexOf(RES_VALUES, values[0], -2)
                    && ini.get("display", "frame_rate_limit", "60").equals(values[1])
                    && ini.get("graphics", "msaa", "2").equals(values[2])
                    && String.valueOf(ini.getBool("graphics", "character_shadows", true)).equals(values[3]);
            LinearLayout option = new LinearLayout(this);
            option.setOrientation(LinearLayout.VERTICAL);
            option.setBackground(states(current ? 0xFF2A1A1E : TILE, 16, current ? RED : 0));
            option.setPadding(dp(14), dp(12), dp(14), dp(12));
            option.addView(text((current ? "✓ " : "") + presetNames[i], 17, TEXT, true));
            option.addView(text(presetDetails[i], 14, DIM, false));
            option.setFocusable(true);
            option.setClickable(true);
            option.setOnClickListener(v -> {
                IniFile edit = Launch.ini(this);
                edit.set("display", "resolution_scale", values[0]);
                edit.set("display", "frame_rate_limit", values[1]);
                edit.set("graphics", "msaa", values[2]);
                edit.set("graphics", "character_shadows", values[3]);
                edit.set("display", "anisotropic_filtering", values[4]);
                if (!edit.save()) toast("Could not save TenchuZ.ini.");
                show(tab);
            });
            LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(-1, -2);
            params.topMargin = dp(8);
            presets.addView(option, params);
        }

        LinearLayout detail = card();
        heading(detail, "Settings", null);
        choices(detail, "Internal resolution", RES_NAMES, indexOf(RES_VALUES, ini.get("display", "resolution_scale", "1"), 2),
                i -> setIni("display", "resolution_scale", RES_VALUES[i]));
        // Phones are wider than 16:9: "Fit screen" fills them (more of the world at the sides; HUD and
        // menus stay 16:9). Applies at the next start (host/aspect.h).
        choices(detail, "Picture shape", ASPECT_NAMES, indexOf(ASPECT_VALUES, ini.get("display", "aspect_ratio", "16:9"), 0),
                i -> setIni("display", "aspect_ratio", ASPECT_VALUES[i]));
        choices(detail, "Frame rate limit", FPS_NAMES, indexOf(FPS_VALUES, ini.get("display", "frame_rate_limit", "60"), 1),
                i -> setIni("display", "frame_rate_limit", FPS_VALUES[i]));
        choices(detail, "Anti-aliasing (MSAA)", MSAA_NAMES, indexOf(MSAA_VALUES, ini.get("graphics", "msaa", "2"), 1),
                i -> setIni("graphics", "msaa", MSAA_VALUES[i]));
        choices(detail, "Texture filtering", ANISO_NAMES, indexOf(ANISO_VALUES, ini.get("display", "anisotropic_filtering", "16"), 3),
                i -> setIni("display", "anisotropic_filtering", ANISO_VALUES[i]));
        toggle(detail, "Character shadows", "Shadows of characters and objects on the ground.",
                ini.getBool("graphics", "character_shadows", true), i -> setIni("graphics", "character_shadows", i == 1 ? "true" : "false"));
        toggle(detail, "Show FPS counter", null, ini.getBool("display", "show_fps", false),
                i -> setIni("display", "show_fps", i == 1 ? "true" : "false"));
    }

    // ---- Controls --------------------------------------------------------------------------
    private void controlsPage() {
        LinearLayout pads = card();
        heading(pads, "Controllers", "Bluetooth or USB controllers work like an Xbox pad.");
        List<String> names = new ArrayList<>();
        for (int id : InputDevice.getDeviceIds()) {
            InputDevice device = InputDevice.getDevice(id);
            if (device == null || device.isVirtual()) continue;
            int sources = device.getSources();
            if ((sources & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
                    || (sources & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK)
                if (!names.contains(device.getName())) names.add(device.getName());
        }
        if (names.isEmpty()) note(pads, "No controller connected right now.", WARN);
        for (String name : names) note(pads, "● " + name, GOOD);
        note(pads, "Back + Start opens the game's menu: Controls there remaps every button.", DIM);

        LinearLayout touchCard = card();
        heading(touchCard, "Touch controls", "An on-screen pad over the game: left stick (it starts where your thumb "
                + "lands), drag on the right half to move the camera, A/B/X/Y, d-pad, LT/LB/RB/RT, LS/RS, Back, "
                + "Start, and Menu (Back + Start: the recomp's settings).");
        String[] touchNames = {"Auto", "On", "Off"};
        String[] touchValues = {"auto", "on", "off"};
        // TenchuZ.ini [input]: the game's Options > Recomp Settings > Controls edits the same keys.
        choices(touchCard, null, touchNames, indexOf(touchValues, Launch.touchModeName(this), 0),
                i -> setIni("input", "touch_controls", touchValues[i]));
        note(touchCard, "Auto: shown until you use a controller, back when you touch the screen. Also in the "
                + "game: Options > Recomp Settings > Controls.", DIM);
        String[] opacityNames = {"Faint", "Normal", "Strong"};
        String[] opacityValues = {"35", "55", "80"};
        int opacity = Launch.touchOpacity(this);
        choices(touchCard, "Visibility", opacityNames, opacity < 45 ? 0 : opacity < 68 ? 1 : 2,
                i -> setIni("input", "touch_opacity", opacityValues[i]));
        TouchLayout layout = TouchLayout.load(this);
        holdToggle(touchCard, layout, "Tap to hold: RB", "Tap RB once to stay crouched and again to stand up.",
                TouchControls.RB);
        holdToggle(touchCard, layout, "Tap to hold: RT", "Tap RT once to stay locked on and again to let go.",
                TouchControls.RT);
        addButton(touchCard, button("Edit touch layout", 0xFF1F3340, TEXT,
                v -> startActivity(new Intent(this, TouchLayoutActivity.class))));
        note(touchCard, "Move, resize or hide each button, and choose which ones stay held after a tap.", DIM);

        IniFile ini = Launch.ini(this);
        LinearLayout feel = card();
        heading(feel, "Vibration", null);
        String[] rumbleNames = {"Off", "50%", "100%"};
        String[] rumbleValues = {"0", "50", "100"};
        choices(feel, null, rumbleNames, indexOf(rumbleValues, ini.get("input", "rumble", "100"), 2),
                i -> setIni("input", "rumble", rumbleValues[i]));
    }

    private void holdToggle(LinearLayout parent, TouchLayout layout, String title, String detail, int bits) {
        toggle(parent, title, detail, layout.get(bits).hold, i -> {
            layout.get(bits).hold = i == 1;
            layout.save(this);
            show(tab);
        });
    }

    // ---- Drivers ---------------------------------------------------------------------------
    private String driverName(String key) {
        switch (key) {
            case "auto": return "Automatic";
            case "system": return "Phone's driver";
            case "turnip": return "Turnip (bundled)";
            case "lavapipe": return "Software (lavapipe)";
            default:
                Drivers.Driver driver = Drivers.find(this, key);
                return driver != null ? driver.name : "Automatic";
        }
    }

    private List<String> logLines(String prefix) {
        List<String> lines = new ArrayList<>();
        File log = Launch.logFile(this);
        if (!log.isFile()) return lines;
        try (BufferedReader reader = new BufferedReader(new InputStreamReader(new FileInputStream(log), StandardCharsets.UTF_8))) {
            for (String line; (line = reader.readLine()) != null && lines.size() < 20;)
                if (line.startsWith(prefix)) lines.add(line.substring(prefix.length()).trim());
        } catch (IOException ignored) {
        }
        return lines;
    }

    private void driversPage() {
        LinearLayout device = card();
        heading(device, "This device", null);
        String soc = Build.VERSION.SDK_INT >= 31 ? (Build.SOC_MANUFACTURER + " " + Build.SOC_MODEL).trim() : Build.HARDWARE;
        note(device, Build.MANUFACTURER + " " + Build.MODEL + " · Android " + Build.VERSION.RELEASE, TEXT);
        note(device, "Chip: " + soc, TEXT);
        List<String> vulkan = logLines("[vulkan]");
        if (vulkan.isEmpty()) note(device, "Start the game once to see what its Vulkan drivers report.", DIM);
        else {
            note(device, "Last start:", DIM);
            for (String line : vulkan) note(device, "• " + line, TEXT);
        }

        String current = Launch.prefs(this).getString(Launch.DRIVER, "auto");
        if (!Launch.builtInDriver(current) && Drivers.find(this, current) == null)
            current = "auto";
        LinearLayout choice = card();
        heading(choice, "Vulkan driver", "Loaded when the game opens. The game needs Vulkan 1.3 with shaderInt64, "
                + "robustness2 and geometry shaders; many Adreno phones only get that from Turnip.");
        driverOption(choice, "auto", "Automatic (recommended)",
                "The phone's driver when it can run the game, otherwise the bundled Turnip on Adreno"
                        + (Launch.apkHas(this, "libvulkan_lvp.so") ? ", else software rendering." : "."), current);
        driverOption(choice, "system", "Phone's driver", "Always the driver that came with the phone.", current);
        if (Launch.apkHas(this, "libvulkan_freedreno.so"))
            driverOption(choice, "turnip", "Turnip (bundled)", "Mesa 26.3.1, the open-source driver for Adreno GPUs.", current);
        if (Launch.apkHas(this, "libvulkan_lvp.so"))
            driverOption(choice, "lavapipe", "Software (lavapipe)",
                    "Mesa's CPU renderer, for the Android emulator. Very slow; for testing only.", current);
        for (Drivers.Driver driver : Drivers.installed(this))
            driverOption(choice, driver.folder, driver.name, driver.details, current);
        addButton(choice, button("Import driver (.zip / .so)", 0xFF1F3340, TEXT, v -> pick(PICK_DRIVER, "*/*")));
        note(choice, "AdrenoTools driver packages (.zip) as published for emulators, or a driver .so. "
                + "Custom drivers only work on Adreno GPUs.", DIM);

        LinearLayout safe = card();
        heading(safe, "Black or flickering picture", null);
        toggle(safe, "Turnip compatibility mode", "For Adreno phones where the game plays but the screen is black or "
                + "flickers. Turnip (bundled or imported) then draws the simplest way, without its speed tricks. Slower; "
                + "please tell us on GitHub whether it helped.",
                Launch.prefs(this).getBoolean(Launch.TURNIP_SAFE, false), i -> {
                    Launch.prefs(this).edit().putBoolean(Launch.TURNIP_SAFE, i == 1).apply();
                    show(tab);
                });

        LinearLayout present = card();
        heading(present, "Presentation", null);
        boolean copy = Launch.prefs(this).getBoolean(Launch.COPY_PRESENT, false);
        toggle(present, "Copy frames to the screen", "Try this if the game plays (you hear it) but the screen stays "
                + "black. The game shows its pictures through its own copy instead of Android's Vulkan "
                + "presentation. Costs some speed; please tell us on GitHub whether it helped.", copy,
                i -> {
                    Launch.prefs(this).edit().putBoolean(Launch.COPY_PRESENT, i == 1).apply();
                    show(tab);
                });
    }

    private void driverOption(LinearLayout parent, String key, String title, String detail, String current) {
        boolean on = key.equals(current);
        LinearLayout option = new LinearLayout(this);
        option.setOrientation(LinearLayout.HORIZONTAL);
        option.setGravity(Gravity.CENTER_VERTICAL);
        option.setBackground(states(on ? 0xFF2A1A1E : TILE, 16, on ? RED : 0));
        option.setPadding(dp(14), dp(12), dp(10), dp(12));
        LinearLayout texts = new LinearLayout(this);
        texts.setOrientation(LinearLayout.VERTICAL);
        texts.addView(text((on ? "✓ " : "") + title, 16, TEXT, true));
        if (detail != null && !detail.isEmpty()) texts.addView(text(detail, 13, DIM, false));
        option.addView(texts, new LinearLayout.LayoutParams(0, -2, 1));
        boolean installed = !Launch.builtInDriver(key);
        if (installed) {
            Button remove = button("Delete", CARD, DIM, v -> new AlertDialog.Builder(this).setTitle("Delete " + title + "?")
                    .setPositiveButton("Delete", (d, w) -> {
                        Drivers.delete(this, key);
                        if (key.equals(Launch.prefs(this).getString(Launch.DRIVER, "auto")))
                            Launch.prefs(this).edit().putString(Launch.DRIVER, "auto").apply();
                        show(tab);
                    }).setNegativeButton("Cancel", null).show());
            remove.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
            option.addView(remove, new LinearLayout.LayoutParams(-2, dp(40)));
        }
        option.setFocusable(true);
        option.setClickable(true);
        option.setOnClickListener(v -> {
            Launch.prefs(this).edit().putString(Launch.DRIVER, key).apply();
            show(tab);
        });
        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(-1, -2);
        params.topMargin = dp(8);
        parent.addView(option, params);
    }

    // ---- More ------------------------------------------------------------------------------
    private void morePage() {
        IniFile ini = Launch.ini(this);
        LinearLayout language = card();
        heading(language, "Game language", "Text and voices of the game (if your disc has them).");
        String[] names = {"English", "French", "German", "Spanish", "Italian"};
        String[] codes = {"en", "fr", "de", "es", "it"};
        String code = ini.get("game", "language", "en");
        int current = 0;
        for (int i = 0; i < codes.length; ++i) if (codes[i].equalsIgnoreCase(code)) current = i;
        choices(language, null, names, current, i -> setIni("game", "language", codes[i]));

        LinearLayout help = card();
        heading(help, "Problems?", "Report them on GitHub with your phone model and the log.");
        boolean pictures = Launch.prefs(this).getBoolean(Launch.TEST_PICTURES, false);
        toggle(help, "Save test pictures", "For a black or broken screen: while the game runs it keeps a picture "
                + "of what it draws (every 10 seconds). \"Share TenchuZ.log\" then shares the picture too and saves it "
                + "in Pictures/TenchuZ. The game stutters briefly each time; turn it off afterwards.", pictures,
                i -> {
                    Launch.prefs(this).edit().putBoolean(Launch.TEST_PICTURES, i == 1).apply();
                    show(tab);
                });
        addButton(help, button("Share TenchuZ.log", 0xFF1F3340, TEXT, v -> shareLog()));
        addButton(help, button("Open the project page", CARD, TEXT, v -> {
            try {
                startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse("https://github.com/8bitninja64/TenchuZ-PC/issues")));
            } catch (Exception e) {
                toast("No browser found.");
            }
        }));

        LinearLayout files = card();
        heading(files, "Files", null);
        note(files, "Saves, settings and logs: " + Launch.appDir(this), TEXT);
        note(files, "Mods go in the mods folder there (see the Modding guide on GitHub). env.txt in that folder "
                + "still sets advanced options.", DIM);
        File module = Launch.module(this);
        note(files, "Game module: " + (module != null ? module.getAbsolutePath() : "none"), DIM);
        if (Launch.importedModule(this).isFile())
            addButton(files, button("Remove the imported game module", CARD, DIM, v -> {
                Launch.importedModule(this).delete();
                show(tab);
            }));

        LinearLayout about = card();
        heading(about, "About", null);
        String version = "?";
        try {
            PackageInfo info = getPackageManager().getPackageInfo(getPackageName(), 0);
            version = info.versionName;
        } catch (Exception ignored) {
        }
        note(about, "Tenchu Z Recomp " + version + " for Android. A fan-made static recompilation; you need your own "
                + "Tenchu Z disc. No game files are included.", TEXT);
        note(about, "Includes SDL3, DXVK, vkd3d-shader, FFmpeg, Dear ImGui, Monocypher, Mesa Turnip and libadrenotools "
                + "(licenses inside the app: assets/licenses).", DIM);
    }

    private void shareLog() {
        File log = Launch.logFile(this);
        if (!log.isFile()) {
            toast("No log yet: start the game once.");
            return;
        }
        String text;
        try (RandomAccessFile file = new RandomAccessFile(log, "r")) {
            long length = file.length(), start = Math.max(0, length - 300_000);  // the end matters most
            byte[] data = new byte[(int) (length - start)];
            file.seek(start);
            file.readFully(data);
            text = (start > 0 ? "[... first " + start + " bytes cut ...]\n" : "") + new String(data, StandardCharsets.UTF_8);
        } catch (IOException e) {
            toast("Cannot read the log: " + e.getMessage());
            return;
        }
        String header = "Tenchu Z Recomp log · " + Build.MANUFACTURER + " " + Build.MODEL + " · Android " + Build.VERSION.RELEASE + "\n\n";
        File picture = new File(Launch.testPictureDir(this), "latest.bmp");
        if (!picture.isFile()) {
            Intent send = new Intent(Intent.ACTION_SEND);
            send.setType("text/plain");
            send.putExtra(Intent.EXTRA_SUBJECT, "TenchuZ.log");
            send.putExtra(Intent.EXTRA_TEXT, header + text);
            startActivity(Intent.createChooser(send, "Share TenchuZ.log"));
            return;
        }
        toast("Preparing the test picture...");
        final String logText = text;
        new Thread(() -> {
            String[] summary = new String[1];
            Uri uri = savePicture(picture, summary);
            new Handler(Looper.getMainLooper()).post(() -> {
                Intent send = new Intent(Intent.ACTION_SEND);
                send.putExtra(Intent.EXTRA_SUBJECT, "TenchuZ.log");
                send.putExtra(Intent.EXTRA_TEXT, header + summary[0] + "\n\n" + logText);
                if (uri != null) {
                    send.setType("image/png");
                    send.putExtra(Intent.EXTRA_STREAM, uri);
                    send.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
                    toast("The test picture is also in Pictures/TenchuZ.");
                } else {
                    send.setType("text/plain");
                }
                startActivity(Intent.createChooser(send, "Share TenchuZ.log"));
            });
        }, "test-picture").start();
    }

    // The game's latest.bmp (32-bit BGRA, bottom-up, written by the renderer's capture) as a PNG in
    // Pictures/TenchuZ, plus a line saying how dark it is. Returns null if it cannot be saved.
    private Uri savePicture(File bmp, String[] summary) {
        summary[0] = "Test picture: could not be read.";
        try {
            byte[] data = new byte[(int) bmp.length()];
            try (FileInputStream in = new FileInputStream(bmp)) {
                int read = 0;
                while (read < data.length) {
                    int n = in.read(data, read, data.length - read);
                    if (n < 0) break;
                    read += n;
                }
            }
            ByteBuffer buffer = ByteBuffer.wrap(data).order(ByteOrder.LITTLE_ENDIAN);
            int offset = buffer.getInt(10), width = buffer.getInt(18), height = buffer.getInt(22);
            int bits = buffer.getShort(28);
            if (data[0] != 'B' || data[1] != 'M' || bits != 32 || width <= 0 || height <= 0
                    || offset + (long) width * height * 4 > data.length) return null;
            int[] pixels = new int[width * height];
            long dark = 0, luma = 0;
            for (int y = 0; y < height; ++y) {
                int row = offset + (height - 1 - y) * width * 4;  // bottom-up
                for (int x = 0; x < width; ++x) {
                    int p = row + x * 4;
                    int b = data[p] & 0xFF, g = data[p + 1] & 0xFF, r = data[p + 2] & 0xFF;
                    pixels[y * width + x] = 0xFF000000 | (r << 16) | (g << 8) | b;  // alpha ignored
                    if (r + g + b < 24) ++dark;
                    luma += (r * 299 + g * 587 + b * 114) / 1000;
                }
            }
            long count = (long) width * height;
            summary[0] = String.format(Locale.ROOT, "Test picture (what the game drew, %dx%d, %s): %d%% black, "
                    + "average brightness %d/255.", width, height,
                    new java.text.SimpleDateFormat("HH:mm:ss", Locale.ROOT).format(bmp.lastModified()),
                    dark * 100 / count, luma / count);
            Bitmap bitmap = Bitmap.createBitmap(pixels, width, height, Bitmap.Config.ARGB_8888);
            ContentValues values = new ContentValues();
            values.put(MediaStore.Images.Media.DISPLAY_NAME, "TenchuZ_test_" + System.currentTimeMillis() + ".png");
            values.put(MediaStore.Images.Media.MIME_TYPE, "image/png");
            values.put(MediaStore.Images.Media.RELATIVE_PATH, Environment.DIRECTORY_PICTURES + "/TenchuZ");
            Uri uri = getContentResolver().insert(MediaStore.Images.Media.EXTERNAL_CONTENT_URI, values);
            if (uri == null) return null;
            try (OutputStream out = getContentResolver().openOutputStream(uri)) {
                if (out == null || !bitmap.compress(Bitmap.CompressFormat.PNG, 100, out)) return null;
            }
            bitmap.recycle();
            return uri;
        } catch (Exception | OutOfMemoryError e) {
            summary[0] = "Test picture: could not be saved (" + e + ").";
            return null;
        }
    }
}
