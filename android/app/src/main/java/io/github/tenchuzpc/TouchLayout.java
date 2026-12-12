package io.github.tenchuzpc;

import android.content.Context;

import java.util.HashMap;
import java.util.Locale;
import java.util.Map;

// The player's changes to the on-screen pad (issues #13, #21): position, size, tap-to-hold and hidden,
// per button. Kept in the launcher's preferences as "bits:x,y,scale,hold,hidden;..." where bits are the
// button's TouchControls bits and x/y its centre as a fraction of the screen (-1 = the standard place).
final class TouchLayout {
    private static final String KEY = "touch_layout";
    static final float MIN_SCALE = 0.6f, MAX_SCALE = 2.0f;

    static final class Entry {
        float x = -1, y = -1, scale = 1;
        boolean hold, hidden;
    }

    private final Map<Integer, Entry> entries = new HashMap<>();

    static TouchLayout load(Context context) {
        return parse(Launch.prefs(context).getString(KEY, ""));
    }

    static TouchLayout parse(String text) {
        TouchLayout layout = new TouchLayout();
        for (String part : text.split(";")) {
            String[] sides = part.split(":");
            if (sides.length != 2) continue;
            String[] values = sides[1].split(",");
            if (values.length != 5) continue;
            try {
                Entry e = new Entry();
                e.x = Float.parseFloat(values[0]);
                e.y = Float.parseFloat(values[1]);
                e.scale = Math.max(MIN_SCALE, Math.min(MAX_SCALE, Float.parseFloat(values[2])));
                e.hold = values[3].equals("1");
                e.hidden = values[4].equals("1");
                layout.entries.put(Integer.parseInt(sides[0]), e);
            } catch (NumberFormatException ignored) {
            }
        }
        return layout;
    }

    @Override
    public String toString() {
        StringBuilder out = new StringBuilder();
        for (Map.Entry<Integer, Entry> item : entries.entrySet()) {
            Entry e = item.getValue();
            out.append(String.format(Locale.ROOT, "%d:%.4f,%.4f,%.2f,%d,%d;", item.getKey(), e.x, e.y, e.scale,
                    e.hold ? 1 : 0, e.hidden ? 1 : 0));
        }
        return out.toString();
    }

    void save(Context context) {
        Launch.prefs(context).edit().putString(KEY, toString()).apply();
    }

    Entry get(int bits) {
        Entry e = entries.get(bits);
        if (e == null) entries.put(bits, e = new Entry());
        return e;
    }

    void clear() {
        entries.clear();
    }
}
