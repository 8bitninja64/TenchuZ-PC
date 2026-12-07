package io.github.tenchuzpc;

import android.content.Context;

import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

// Vulkan drivers the player imported (Drivers page): AdrenoTools driver packages (.zip with
// meta.json naming the library, as published for emulators) or a bare driver .so. Each lives in
// <app storage>/drivers/<folder>/ with info.txt (name, then details). The game loads the chosen
// one with libadrenotools instead of the bundled Turnip (TENCHU_TURNIP_LIBRARY).
final class Drivers {
    static final class Driver {
        String folder, name, details, library;
    }

    private Drivers() {}

    static File root(Context context) {
        return new File(context.getFilesDir(), "drivers");
    }

    static List<Driver> installed(Context context) {
        List<Driver> result = new ArrayList<>();
        File[] folders = root(context).listFiles();
        if (folders == null) return result;
        for (File folder : folders) {
            String[] info = readText(new File(folder, "info.txt")).split("\n", 3);
            if (info.length < 2) continue;
            Driver driver = new Driver();
            driver.folder = folder.getName();
            driver.library = info[0].trim();
            driver.name = info[1].trim();
            driver.details = info.length > 2 ? info[2].trim() : "";
            if (new File(folder, driver.library).isFile()) result.add(driver);
        }
        return result;
    }

    static Driver find(Context context, String folder) {
        for (Driver driver : installed(context))
            if (driver.folder.equals(folder)) return driver;
        return null;
    }

    static File library(Context context, String folder) {
        Driver driver = find(context, folder);
        return driver == null ? null : new File(new File(root(context), folder), driver.library);
    }

    static void delete(Context context, String folder) {
        deleteTree(new File(root(context), folder));
    }

    // Installs a driver from a stream (.zip or .so). Returns the folder name; throws with a reason.
    static String install(Context context, InputStream input, String fileName) throws IOException {
        byte[] data = readAll(input);
        String base = fileName.replaceAll("\\.(zip|so)$", "").replaceAll("[^A-Za-z0-9._-]", "_");
        if (base.isEmpty()) base = "driver";
        String folderName = base;
        for (int i = 2; new File(root(context), folderName).exists(); ++i) folderName = base + "-" + i;
        File folder = new File(root(context), folderName);
        if (!folder.mkdirs()) throw new IOException("cannot create " + folder);
        try {
            boolean zip = data.length > 4 && data[0] == 'P' && data[1] == 'K';
            boolean elf = data.length > 4 && data[0] == 0x7F && data[1] == 'E' && data[2] == 'L' && data[3] == 'F';
            String library, name, details;
            if (elf) {
                library = fileName.endsWith(".so") ? fileName.replaceAll("[^A-Za-z0-9._-]", "_") : "libvulkan_custom.so";
                writeFile(new File(folder, library), data);
                name = base;
                details = library;
            } else if (zip) {
                String meta = null;
                List<String> libraries = new ArrayList<>();
                try (ZipInputStream entries = new ZipInputStream(new java.io.ByteArrayInputStream(data))) {
                    for (ZipEntry entry; (entry = entries.getNextEntry()) != null;) {
                        if (entry.isDirectory()) continue;
                        String entryName = new File(entry.getName()).getName();  // flatten, no ../
                        if (entryName.isEmpty()) continue;
                        byte[] content = readAll(entries);
                        if (entryName.equals("meta.json")) meta = new String(content, StandardCharsets.UTF_8);
                        if (entryName.endsWith(".so")) libraries.add(entryName);
                        writeFile(new File(folder, entryName), content);
                    }
                }
                library = null;
                name = base;
                details = "";
                if (meta != null) {
                    try {
                        JSONObject json = new JSONObject(meta);
                        library = json.optString("libraryName", null);
                        name = json.optString("name", base);
                        String version = json.optString("driverVersion", "");
                        String vendor = json.optString("vendor", "");
                        details = (version + (vendor.isEmpty() ? "" : " · " + vendor)).trim();
                    } catch (Exception ignored) {
                    }
                }
                if (library == null || !new File(folder, library).isFile())
                    library = libraries.isEmpty() ? null : libraries.get(0);
                if (library == null) throw new IOException("the .zip holds no driver library (.so)");
                details = (details.isEmpty() ? "" : details + " · ") + library;
            } else {
                throw new IOException("not a driver: choose an AdrenoTools .zip or a .so file");
            }
            writeFile(new File(folder, "info.txt"), (library + "\n" + name + "\n" + details).getBytes(StandardCharsets.UTF_8));
            return folderName;
        } catch (IOException e) {
            deleteTree(folder);
            throw e;
        }
    }

    static byte[] readAll(InputStream input) throws IOException {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        byte[] buffer = new byte[1 << 16];
        for (int n; (n = input.read(buffer)) > 0;) out.write(buffer, 0, n);
        return out.toByteArray();
    }

    static void writeFile(File file, byte[] data) throws IOException {
        try (OutputStream out = new FileOutputStream(file)) {
            out.write(data);
        }
    }

    static String readText(File file) {
        try (InputStream in = new FileInputStream(file)) {
            return new String(readAll(in), StandardCharsets.UTF_8);
        } catch (IOException e) {
            return "";
        }
    }

    static void deleteTree(File file) {
        File[] children = file.listFiles();
        if (children != null)
            for (File child : children) deleteTree(child);
        file.delete();
    }
}
