package io.github.tenchuzpc;

import android.content.Context;
import android.content.SharedPreferences;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.provider.DocumentsContract;
import android.system.Os;

import java.io.File;

// What the launcher chose, and how the game gets it: environment variables set in the app's own
// process before SDL starts libmain.so (app/main.cpp androidPrepare, app/android_vulkan.cpp).
//   TENCHU_DISC            the disc: a folder path, an .iso path, or /proc/self/fd/<n> for an .iso
//                          picked with the system file picker (read through its file descriptor)
//   TENCHU_MODULE          the imported tenchu_game.so (in app storage: code cannot run from shared storage)
//   TENCHU_VULKAN_DRIVER   auto | system | turnip | lavapipe
//   TENCHU_TURNIP_LIBRARY  an imported Vulkan driver (.so) to load instead of the bundled Turnip
//   TENCHU_PRESENT         copy: the game's own swapchain copied into the window (Drivers page), else Android's
//   TU_DEBUG               Turnip's own switches (Drivers page, compatibility mode): no tiled rendering, no
//                          early depth (LRZ), no framebuffer compression, no concurrent binning or resolves
//   TENCHU_SCREENSHOTS     test pictures (More page): user/test_pictures/latest.bmp every 600 frames
// Files in the app's files folder (Android/data/io.github.tenchuzpc/files) keep working as before.
final class Launch {
    static final String PREFS = "launcher";
    static final String DISC_URI = "disc_uri";      // content:// of a picked .iso
    static final String DISC_PATH = "disc_path";    // a folder or file path (all files access)
    static final String DISC_NAME = "disc_name";
    static final String DRIVER = "driver";          // auto, system, turnip, lavapipe, or an installed driver's folder name
    static final String TEST_PICTURES = "test_pictures";  // save what the game draws, for graphics reports
    // Touch controls live in TenchuZ.ini [input] (shared with the game's menus); these preferences held
    // them in android-dev test builds before that and are read only as a fallback.
    static final String TOUCH_CONTROLS = "touch_controls";  // auto (until a controller is used), on, off
    static final String TOUCH_OPACITY = "touch_opacity";    // percent

    static String touchModeName(Context context) {
        return ini(context).get("input", "touch_controls", prefs(context).getString(TOUCH_CONTROLS, "auto"));
    }

    static int touchMode(Context context) {
        String mode = touchModeName(context);
        return mode.equals("on") ? TenchuActivity.TOUCH_ON : mode.equals("off") ? TenchuActivity.TOUCH_OFF
                : TenchuActivity.TOUCH_AUTO;
    }

    static int touchOpacity(Context context) {
        try {
            int value = Integer.parseInt(ini(context).get("input", "touch_opacity",
                    String.valueOf(prefs(context).getInt(TOUCH_OPACITY, 55))).trim());
            return Math.max(20, Math.min(100, value));
        } catch (NumberFormatException e) {
            return 55;
        }
    }
    static final String COPY_PRESENT = "copy_present";    // for a black screen: bypass Android's swapchain (#13, #20)

    static final String TURNIP_SAFE = "turnip_safe";      // black or flickering picture on Adreno 7xx (#20, #23)

    // Drivers in the APK itself (not imported ones). Turnip ships in the arm64 APK, lavapipe in the x86_64 one.
    static boolean builtInDriver(String key) {
        return key.equals("auto") || key.equals("system") || key.equals("turnip") || key.equals("lavapipe");
    }

    static boolean apkHas(Context context, String library) {
        return new File(context.getApplicationInfo().nativeLibraryDir, library).isFile();
    }

    private static ParcelFileDescriptor discDescriptor;  // kept open while the game runs

    private Launch() {}

    static SharedPreferences prefs(Context context) {
        return context.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
    }

    // The game's files folder: TenchuZ.ini, user/ (saves, TenchuZ.log), mods/, env.txt.
    static File appDir(Context context) {
        File dir = context.getExternalFilesDir(null);
        return dir != null ? dir : context.getFilesDir();
    }

    static IniFile ini(Context context) {
        return new IniFile(new File(appDir(context), "TenchuZ.ini"));
    }

    static File logFile(Context context) {
        return new File(new File(appDir(context), "user"), "TenchuZ.log");
    }

    // Test pictures: the game overwrites latest.bmp here every 600 frames (TENCHU_SCREENSHOTS ...,latest).
    static File testPictureDir(Context context) {
        return new File(new File(appDir(context), "user"), "test_pictures");
    }

    static File importedModule(Context context) {
        return new File(new File(context.getFilesDir(), "module"), "tenchu_game.so");
    }

    // The module the game will load: an imported one, else tenchu_game.so in the files folder.
    static File module(Context context) {
        File imported = importedModule(context);
        if (imported.isFile()) return imported;
        File legacy = new File(appDir(context), "tenchu_game.so");
        return legacy.isFile() ? legacy : null;
    }

    // A disc in the files folder, the way earlier versions found it.
    static File legacyDisc(Context context) {
        File base = appDir(context);
        File game = new File(base, "game");
        if (new File(game, "default.xex").isFile()) return game;
        File[] files = base.listFiles();
        if (files != null)
            for (File file : files)
                if (file.isFile() && file.getName().toLowerCase().endsWith(".iso")) return file;
        return null;
    }

    // What the player sees for the disc ("" when there is none).
    static String discText(Context context) {
        SharedPreferences prefs = prefs(context);
        String name = prefs.getString(DISC_NAME, "");
        if (prefs.contains(DISC_URI) || prefs.contains(DISC_PATH)) return name;
        File legacy = legacyDisc(context);
        return legacy != null ? legacy.getName() + " (files folder)" : "";
    }

    static boolean discReady(Context context) {
        SharedPreferences prefs = prefs(context);
        String path = prefs.getString(DISC_PATH, null);
        if (path != null) {
            File file = new File(path);
            return file.isFile() || new File(file, "default.xex").isFile();
        }
        if (prefs.contains(DISC_URI)) return true;  // checked when the game starts
        return legacyDisc(context) != null;
    }

    // A document URI on local storage as a file path, or null (needs all files access to read).
    static String pathOf(Uri uri) {
        try {
            // A folder from ACTION_OPEN_DOCUMENT_TREE is .../tree/<id>; a document inside one is
            // .../tree/<id>/document/<id>. (DocumentsContract.isDocumentUri needs a Context: with null
            // it threw, so every picked folder was refused, #13.)
            java.util.List<String> segments = uri.getPathSegments();
            boolean treeOnly = DocumentsContract.isTreeUri(uri)
                    && !(segments.size() >= 4 && "document".equals(segments.get(2)));
            String id = treeOnly ? DocumentsContract.getTreeDocumentId(uri) : DocumentsContract.getDocumentId(uri);
            if (!"com.android.externalstorage.documents".equals(uri.getAuthority())) {
                if (id.startsWith("raw:")) return id.substring(4);
                return null;
            }
            int colon = id.indexOf(':');
            if (colon < 0) return null;
            String volume = id.substring(0, colon), rest = id.substring(colon + 1);
            // "home" is the Documents folder some pickers offer as its own root.
            String root = "primary".equalsIgnoreCase(volume) ? "/storage/emulated/0"
                    : "home".equalsIgnoreCase(volume) ? "/storage/emulated/0/Documents" : "/storage/" + volume;
            return rest.isEmpty() ? root : root + "/" + rest;
        } catch (RuntimeException e) {
            return null;
        }
    }

    private static void setenv(String name, String value) {
        try {
            Os.setenv(name, value, true);
        } catch (Exception ignored) {
        }
    }

    // Called by TenchuActivity before SDL loads the game. Returns a problem to show, or null.
    static String applyEnvironment(Context context) {
        SharedPreferences prefs = prefs(context);
        String path = prefs.getString(DISC_PATH, null);
        String uri = prefs.getString(DISC_URI, null);
        if (path != null) {
            setenv("TENCHU_DISC", path);
        } else if (uri != null) {
            try {
                if (discDescriptor == null)
                    discDescriptor = context.getContentResolver().openFileDescriptor(Uri.parse(uri), "r");
                if (discDescriptor == null) return "The disc could not be opened. Choose it again in the launcher.";
                setenv("TENCHU_DISC", "/proc/self/fd/" + discDescriptor.getFd());
            } catch (Exception e) {
                return "The disc could not be opened (" + e.getMessage() + "). Choose it again in the launcher.";
            }
        }
        File module = importedModule(context);
        if (module.isFile()) setenv("TENCHU_MODULE", module.getAbsolutePath());
        if (prefs.getBoolean(TEST_PICTURES, false)) {
            // A picture of the back buffer (what DXVK drew) shows whether a black screen comes from
            // drawing or from getting the frames on screen (#13). Last run's picture goes first.
            File dir = testPictureDir(context);
            dir.mkdirs();
            File[] old = dir.listFiles();
            if (old != null) for (File file : old) file.delete();
            setenv("TENCHU_SCREENSHOTS", dir.getAbsolutePath() + ",600,latest");
        }
        setenv("TENCHU_PRESENT", prefs.getBoolean(COPY_PRESENT, false) ? "copy" : "system");
        if (prefs.getBoolean(TURNIP_SAFE, false))
            setenv("TU_DEBUG", "sysmem,nolrz,noubwc,nocb,noconcurrentresolves,noconcurrentunresolves");
        String driver = prefs.getString(DRIVER, "auto");
        if (builtInDriver(driver)) {
            setenv("TENCHU_VULKAN_DRIVER", driver);
        } else {
            File library = Drivers.library(context, driver);
            if (library == null) {
                setenv("TENCHU_VULKAN_DRIVER", "auto");
            } else {
                setenv("TENCHU_VULKAN_DRIVER", "turnip");
                setenv("TENCHU_TURNIP_LIBRARY", library.getAbsolutePath());
            }
        }
        return null;
    }
}
