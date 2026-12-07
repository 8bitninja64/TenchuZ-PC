package io.github.tenchuzpc;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStreamReader;
import java.io.OutputStreamWriter;
import java.io.Writer;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

// TenchuZ.ini, edited in place the way the game does it (runtime/host/settings.cpp saveSettings):
// a key's line is replaced, a missing key goes at the end of its section, everything else
// (comments, other settings) stays. The game reads defaults first and the file on top, so a
// file holding only a few keys is fine.
final class IniFile {
    private final File file;
    private final List<String> lines = new ArrayList<>();

    IniFile(File file) {
        this.file = file;
        if (!file.exists()) return;
        try (BufferedReader reader = new BufferedReader(
                new InputStreamReader(new FileInputStream(file), StandardCharsets.UTF_8))) {
            for (String line; (line = reader.readLine()) != null;) lines.add(line);
        } catch (IOException ignored) {
        }
    }

    private static String content(String line) {
        String text = line.trim();
        return text.startsWith(";") || text.startsWith("#") ? "" : text;
    }

    String get(String section, String key, String fallback) {
        String current = "";
        for (String raw : lines) {
            String line = content(raw);
            if (line.length() > 1 && line.startsWith("[") && line.endsWith("]")) {
                current = line.substring(1, line.length() - 1);
                continue;
            }
            int equals = line.indexOf('=');
            if (equals < 0 || !current.equals(section)) continue;
            if (line.substring(0, equals).trim().toLowerCase(Locale.ROOT).equals(key))
                return line.substring(equals + 1).trim();
        }
        return fallback;
    }

    boolean getBool(String section, String key, boolean fallback) {
        String value = get(section, key, null);
        if (value == null) return fallback;
        return value.equalsIgnoreCase("true") || value.equals("1") || value.equalsIgnoreCase("on");
    }

    void set(String section, String key, String value) {
        String current = "";
        int sectionEnd = -1;
        for (int i = 0; i < lines.size(); ++i) {
            String line = content(lines.get(i));
            if (line.length() > 1 && line.startsWith("[") && line.endsWith("]")) {
                current = line.substring(1, line.length() - 1);
                if (current.equals(section)) sectionEnd = i + 1;
                continue;
            }
            int equals = line.indexOf('=');
            if (equals < 0 || !current.equals(section)) continue;
            sectionEnd = i + 1;
            if (line.substring(0, equals).trim().toLowerCase(Locale.ROOT).equals(key)) {
                lines.set(i, key + " = " + value);
                return;
            }
        }
        if (sectionEnd < 0) {
            lines.add("");
            lines.add("[" + section + "]");
            sectionEnd = lines.size();
        }
        lines.add(sectionEnd, key + " = " + value);
    }

    boolean save() {
        File parent = file.getParentFile();
        if (parent != null) parent.mkdirs();
        try (Writer writer = new OutputStreamWriter(new FileOutputStream(file), StandardCharsets.UTF_8)) {
            for (String line : lines) writer.write(line + "\n");
            return true;
        } catch (IOException e) {
            return false;
        }
    }
}
