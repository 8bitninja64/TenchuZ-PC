package io.github.tenchuzpc;

import android.app.Activity;
import android.app.AlertDialog;
import android.graphics.Color;
import android.graphics.drawable.GradientDrawable;
import android.os.Bundle;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;

// The touch layout editor (launcher, Controls page): drag a button to move it; the bar in the middle
// resizes the chosen button, makes it tap-to-hold or hides it. Every change is saved at once.
public class TouchLayoutActivity extends Activity {
    private TouchControls pad;
    private TextView title;
    private Button smaller, bigger, hold, hide;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        FrameLayout root = new FrameLayout(this);
        root.setBackgroundColor(0xFF14161B);
        pad = new TouchControls(this, true);
        pad.setOpacityPercent(80);
        root.addView(pad, new FrameLayout.LayoutParams(-1, -1));

        LinearLayout bar = new LinearLayout(this);
        bar.setOrientation(LinearLayout.VERTICAL);
        bar.setGravity(Gravity.CENTER_HORIZONTAL);
        title = new TextView(this);
        title.setTextColor(Color.WHITE);
        title.setGravity(Gravity.CENTER);
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
        bar.addView(title);
        LinearLayout first = new LinearLayout(this), second = new LinearLayout(this);
        smaller = add(first, "Smaller", v -> resize(-0.1f));
        bigger = add(first, "Bigger", v -> resize(0.1f));
        hold = add(first, "", v -> {
            TouchLayout.Entry e = pad.selectedEntry();
            if (e == null) return;
            e.hold = !e.hold;
            changed();
        });
        hide = add(first, "", v -> {
            TouchLayout.Entry e = pad.selectedEntry();
            if (e == null) return;
            e.hidden = !e.hidden;
            changed();
        });
        add(second, "Reset all", v -> new AlertDialog.Builder(this).setTitle("Reset the touch layout?")
                .setMessage("Every button goes back to its standard place, size and behaviour.")
                .setPositiveButton("Reset", (d, w) -> pad.resetLayout()).setNegativeButton("Cancel", null).show());
        add(second, "Done", v -> finish());
        first.setGravity(Gravity.CENTER);
        second.setGravity(Gravity.CENTER);
        bar.addView(first);
        bar.addView(second);
        root.addView(bar, new FrameLayout.LayoutParams(-2, -2, Gravity.CENTER));
        setContentView(root);
        pad.setSelectionListener(this::refresh);
        refresh();
    }

    private Button add(LinearLayout row, String label, View.OnClickListener action) {
        float density = getResources().getDisplayMetrics().density;
        Button button = new Button(this);
        button.setText(label);
        button.setAllCaps(false);
        button.setTextColor(Color.WHITE);
        button.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        button.setMinWidth(0);
        button.setMinimumWidth(0);
        GradientDrawable shape = new GradientDrawable();
        shape.setColor(0xFF2B313C);
        shape.setCornerRadius(10 * density);
        button.setBackground(shape);
        button.setOnClickListener(action);
        int pad = Math.round(12 * density), gap = Math.round(3 * density);
        button.setPadding(pad, 0, pad, 0);
        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(-2, Math.round(40 * density));
        params.setMargins(gap, gap, gap, gap);
        row.addView(button, params);
        return button;
    }

    private void resize(float step) {
        TouchLayout.Entry e = pad.selectedEntry();
        if (e == null) return;
        e.scale = Math.max(TouchLayout.MIN_SCALE, Math.min(TouchLayout.MAX_SCALE, e.scale + step));
        changed();
    }

    private void changed() {
        pad.layoutChanged();
        refresh();
    }

    private void refresh() {
        TouchLayout.Entry e = pad.selectedEntry();
        title.setText(e == null ? "Drag a button to move it. Tap one to change it."
                : pad.selectedLabel() + "  " + Math.round(e.scale * 100) + "%");
        boolean menu = pad.selectedIsMenu();
        enable(smaller, e != null);
        enable(bigger, e != null);
        enable(hold, e != null && !menu);
        enable(hide, e != null && !menu);
        hold.setText(e != null && e.hold ? "Tap to hold: on" : "Tap to hold: off");
        hide.setText(e != null && e.hidden ? "Show" : "Hide");
    }

    private static void enable(Button button, boolean on) {
        button.setEnabled(on);
        button.setAlpha(on ? 1 : 0.4f);
    }

    @Override
    public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused);
        if (focused)
            getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_FULLSCREEN
                    | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                    | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                    | View.SYSTEM_UI_FLAG_LAYOUT_STABLE);
    }
}
