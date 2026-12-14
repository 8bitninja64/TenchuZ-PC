package io.github.tenchuzpc;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.view.HapticFeedbackConstants;
import android.view.MotionEvent;
import android.view.View;

import java.util.ArrayList;
import java.util.List;

// On-screen Xbox-style pad drawn over the game (issue #21). Every change of its state goes to the
// game through nativeState (app/android_touch.cpp -> host/touch_pad.cpp), where it joins controller 1.
//
// Layout (landscape; u = 1% of the screen's short side): a floating left stick in the lower left
// (it centres where the thumb lands, or stays put: Launch.FIXED_STICK), camera = right stick by dragging anywhere free on the right half,
// A/B/X/Y lower right, d-pad left middle, LT/LB and RB/RT along the top corners, Back / Menu
// (Back + Start: the recomp's settings menu) / Start top centre, LS/RS stick clicks beside the sticks.
// The player can move, resize and hide buttons and make them tap-to-hold (TouchLayout, TouchLayoutActivity).
// A finger may slide from button to button (face buttons, d-pad); sticks keep the finger that grabbed them.
public final class TouchControls extends View {
    static volatile TenchuActivity owner;

    // Called by the game (app/android_touch.cpp) when [input] touch_controls / touch_opacity change in its
    // menus; mode 0 auto, 1 on, 2 off.
    static void configure(int mode, int opacityPercent) {
        TenchuActivity activity = owner;
        if (activity != null) activity.runOnUiThread(() -> activity.applyTouchSettings(mode, opacityPercent));
    }

    static native void nativeState(boolean shown, int buttons, int leftTrigger, int rightTrigger, int lx, int ly,
                                   int rx, int ry);

    // XINPUT_GAMEPAD_* bits.
    static final int UP = 0x0001, DOWN = 0x0002, LEFT = 0x0004, RIGHT = 0x0008, START = 0x0010, BACK = 0x0020,
            LS = 0x0040, RS = 0x0080, LB = 0x0100, RB = 0x0200, A = 0x1000, B = 0x2000, X = 0x4000, Y = 0x8000;
    static final int LT = 0x10000, RT = 0x20000;  // ours: the triggers, sent as 255

    private static final class Button {
        final String label;
        final int bits;
        final int color;
        final boolean round;
        final boolean slide;  // a finger sliding onto it presses it
        final RectF box = new RectF();
        final RectF home = new RectF();  // the standard place
        TouchLayout.Entry custom = new TouchLayout.Entry();

        Button(String label, int bits, int color, boolean round, boolean slide) {
            this.label = label;
            this.bits = bits;
            this.color = color;
            this.round = round;
            this.slide = slide;
        }
    }

    private static final class Stick {
        float restX, restY;   // drawn here when idle
        float baseX, baseY;   // where the finger landed
        float knobX, knobY;
        int pointer = -1;
        int x, y;             // -32767..32767, y up
    }

    private final List<Button> buttons = new ArrayList<>();
    private final Stick move = new Stick(), look = new Stick();
    private final int[] pointerBits = new int[16];  // what each finger is pressing (bits)
    private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG), line = new Paint(Paint.ANTI_ALIAS_FLAG),
            text = new Paint(Paint.ANTI_ALIAS_FLAG);
    private float unit = 1, stickRadius = 1;
    private int opacity = 140;  // 0-255
    private boolean shown = true;
    private final boolean fixedStick;  // the left stick stays in its place instead of jumping to the thumb (#23)
    private int latched;  // tap-to-hold buttons currently held
    private TouchLayout layout;
    // Layout editor: touches select and move buttons, nothing reaches the game.
    private final boolean editing;
    private Button selected;
    private float grabX, grabY;
    private Runnable selectionListener;
    private int lastButtons = -1, lastLx, lastLy, lastRx, lastRy;

    public TouchControls(Context context) {
        this(context, false);
    }

    TouchControls(Context context, boolean editing) {
        super(context);
        this.editing = editing;
        layout = TouchLayout.load(context);
        fixedStick = Launch.prefs(context).getBoolean(Launch.FIXED_STICK, false);
        buttons.add(new Button("A", A, 0xFF3FA34D, true, true));
        buttons.add(new Button("B", B, 0xFFD23B3B, true, true));
        buttons.add(new Button("X", X, 0xFF3B6FD2, true, true));
        buttons.add(new Button("Y", Y, 0xFFE0B526, true, true));
        buttons.add(new Button("▲", UP, 0xFF8A8F98, true, true));
        buttons.add(new Button("▼", DOWN, 0xFF8A8F98, true, true));
        buttons.add(new Button("◀", LEFT, 0xFF8A8F98, true, true));
        buttons.add(new Button("▶", RIGHT, 0xFF8A8F98, true, true));
        buttons.add(new Button("LT", LT, 0xFF8A8F98, false, false));
        buttons.add(new Button("LB", LB, 0xFF8A8F98, false, false));
        buttons.add(new Button("RB", RB, 0xFF8A8F98, false, false));
        buttons.add(new Button("RT", RT, 0xFF8A8F98, false, false));
        buttons.add(new Button("Back", BACK, 0xFF8A8F98, false, false));
        buttons.add(new Button("Menu", BACK | START, 0xFFB0303A, false, false));
        buttons.add(new Button("Start", START, 0xFF8A8F98, false, false));
        buttons.add(new Button("LS", LS, 0xFF8A8F98, true, false));
        buttons.add(new Button("RS", RS, 0xFF8A8F98, true, false));
        text.setTextAlign(Paint.Align.CENTER);
        text.setTypeface(Typeface.DEFAULT_BOLD);
        line.setStyle(Paint.Style.STROKE);
        setHapticFeedbackEnabled(true);
    }

    // 20-100 (% of full opacity).
    void setOpacityPercent(int percent) {
        opacity = Math.max(20, Math.min(100, percent)) * 255 / 100;
        invalidate();
    }

    // Shown controls take every touch; hidden ones none (the game counts no touch pad then).
    void setShown(boolean value) {
        if (shown == value) return;
        shown = value;
        release();
        setVisibility(value ? VISIBLE : INVISIBLE);
        send();
    }


    private Button find(String label) {
        for (Button b : buttons) if (b.label.equals(label)) return b;
        throw new IllegalArgumentException(label);
    }

    private static void circle(RectF box, float x, float y, float r) {
        box.set(x - r, y - r, x + r, y + r);
    }

    @Override
    protected void onSizeChanged(int w, int h, int oldW, int oldH) {
        unit = Math.min(w, h) / 100f;
        final float u = unit;
        stickRadius = 15 * u;
        move.restX = 26 * u;
        move.restY = h - 26 * u;
        look.restX = w - 60 * u;  // only drawn while used
        look.restY = h - 26 * u;
        float fx = w - 24 * u, fy = h - 30 * u, arm = 11.5f * u, face = 7.5f * u;
        circle(find("Y").box, fx, fy - arm, face);
        circle(find("A").box, fx, fy + arm, face);
        circle(find("X").box, fx - arm, fy, face);
        circle(find("B").box, fx + arm, fy, face);
        float dx = 18 * u, dy = 40 * u, darm = 9.5f * u, pad = 6 * u;
        circle(find("▲").box, dx, dy - darm, pad);
        circle(find("▼").box, dx, dy + darm, pad);
        circle(find("◀").box, dx - darm, dy, pad);
        circle(find("▶").box, dx + darm, dy, pad);
        find("LT").box.set(3 * u, 3 * u, 24 * u, 14 * u);
        find("LB").box.set(27 * u, 3 * u, 48 * u, 14 * u);
        find("RB").box.set(w - 48 * u, 3 * u, w - 27 * u, 14 * u);
        find("RT").box.set(w - 24 * u, 3 * u, w - 3 * u, 14 * u);
        float cx = w / 2f;
        find("Back").box.set(cx - 30 * u, 3 * u, cx - 11 * u, 12 * u);
        find("Menu").box.set(cx - 9 * u, 3 * u, cx + 9 * u, 12 * u);
        find("Start").box.set(cx + 11 * u, 3 * u, cx + 30 * u, 12 * u);
        circle(find("LS").box, 50 * u, h - 12 * u, 5.5f * u);
        circle(find("RS").box, w - 50 * u, h - 12 * u, 5.5f * u);
        for (Button b : buttons) b.home.set(b.box);
        applyLayout();
        resetStick(move);
        resetStick(look);
        text.setTextSize(4.2f * u);
        line.setStrokeWidth(0.6f * u);
    }

    private void applyLayout() {
        for (Button b : buttons) {
            b.custom = layout.get(b.bits);
            float halfW = b.home.width() / 2 * b.custom.scale, halfH = b.home.height() / 2 * b.custom.scale;
            float x = b.custom.x < 0 ? b.home.centerX() : b.custom.x * getWidth();
            float y = b.custom.y < 0 ? b.home.centerY() : b.custom.y * getHeight();
            x = Math.max(halfW, Math.min(getWidth() - halfW, x));
            y = Math.max(halfH, Math.min(getHeight() - halfH, y));
            b.box.set(x - halfW, y - halfH, x + halfW, y + halfH);
        }
        invalidate();
    }

    // ---- Layout editor (TouchLayoutActivity) ----
    void setSelectionListener(Runnable listener) {
        selectionListener = listener;
    }

    String selectedLabel() {
        return selected == null ? null : selected.label;
    }

    TouchLayout.Entry selectedEntry() {
        return selected == null ? null : selected.custom;
    }

    // The menu button always stays: without a controller it is the only way to the recomp's settings.
    boolean selectedIsMenu() {
        return selected != null && selected.bits == (BACK | START);
    }

    void layoutChanged() {
        layout.save(getContext());
        applyLayout();
    }

    void resetLayout() {
        layout.clear();
        selected = null;
        layoutChanged();
        if (selectionListener != null) selectionListener.run();
    }

    private boolean editTouch(MotionEvent event) {
        float x = event.getX(), y = event.getY();
        switch (event.getActionMasked()) {
            case MotionEvent.ACTION_DOWN:
                selected = hit(x, y, false);
                if (selected != null) {
                    grabX = x - selected.box.centerX();
                    grabY = y - selected.box.centerY();
                }
                if (selectionListener != null) selectionListener.run();
                break;
            case MotionEvent.ACTION_MOVE:
                // A tap that trembles a little only selects.
                if (selected == null || Math.hypot(x - grabX - selected.box.centerX(), y - grabY - selected.box.centerY()) < unit)
                    break;
                selected.custom.x = Math.max(0, Math.min(1, (x - grabX) / getWidth()));
                selected.custom.y = Math.max(0, Math.min(1, (y - grabY) / getHeight()));
                applyLayout();
                break;
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_CANCEL:
                layoutChanged();
                break;
            default:
                break;
        }
        invalidate();
        return true;
    }

    private void resetStick(Stick s) {
        s.pointer = -1;
        s.baseX = s.knobX = s.restX;
        s.baseY = s.knobY = s.restY;
        s.x = s.y = 0;
    }

    private Button hit(float x, float y, boolean slideOnly) {
        float slop = 1.5f * unit;
        for (Button b : buttons) {
            if (slideOnly && !b.slide) continue;
            if (b.custom.hidden && !editing) continue;
            if (x >= b.box.left - slop && x <= b.box.right + slop && y >= b.box.top - slop && y <= b.box.bottom + slop)
                return b;
        }
        return null;
    }

    private void moveStick(Stick s, float x, float y) {
        float dx = x - s.baseX, dy = y - s.baseY;
        float length = (float) Math.hypot(dx, dy);
        float scale = length > stickRadius ? stickRadius / length : 1;
        s.knobX = s.baseX + dx * scale;
        s.knobY = s.baseY + dy * scale;
        s.x = Math.round(32767 * dx * scale / stickRadius);
        s.y = Math.round(-32767 * dy * scale / stickRadius);
    }

    private void release() {
        java.util.Arrays.fill(pointerBits, 0);
        latched = 0;
        resetStick(move);
        resetStick(look);
    }

    @Override
    public boolean onTouchEvent(MotionEvent event) {
        if (!shown) return false;
        if (editing) return editTouch(event);
        int action = event.getActionMasked();
        int index = event.getActionIndex();
        int before = pressedBits();
        switch (action) {
            case MotionEvent.ACTION_DOWN:
            case MotionEvent.ACTION_POINTER_DOWN:
                down(event.getPointerId(index), event.getX(index), event.getY(index));
                break;
            case MotionEvent.ACTION_MOVE:
                for (int i = 0; i < event.getPointerCount(); ++i)
                    drag(event.getPointerId(i), event.getX(i), event.getY(i));
                break;
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_POINTER_UP:
                up(event.getPointerId(index));
                break;
            case MotionEvent.ACTION_CANCEL:
                release();
                break;
            default:
                break;
        }
        int after = pressedBits();
        if ((after & ~before) != 0) performHapticFeedback(HapticFeedbackConstants.KEYBOARD_TAP);
        send();
        invalidate();
        return true;
    }

    private void down(int pointer, float x, float y) {
        if (pointer < 0 || pointer >= pointerBits.length) return;
        Button b = hit(x, y, false);
        if (b != null) {
            if (b.custom.hold) latched ^= b.bits;  // held until the next tap
            else pointerBits[pointer] = b.bits;
            return;
        }
        Stick s = x < getWidth() / 2f ? move : look;
        if (s.pointer != -1) return;
        if (s == move && fixedStick) {
            // Only a touch on or just around the stick takes it, and it tilts towards the thumb at once.
            if (Math.hypot(x - s.restX, y - s.restY) > 1.6f * stickRadius) return;
            s.pointer = pointer;
            moveStick(s, x, y);
            return;
        }
        s.pointer = pointer;
        s.baseX = s.knobX = x;
        s.baseY = s.knobY = y;
    }

    private void drag(int pointer, float x, float y) {
        if (pointer < 0 || pointer >= pointerBits.length) return;
        if (move.pointer == pointer) moveStick(move, x, y);
        else if (look.pointer == pointer) moveStick(look, x, y);
        else if (pointerBits[pointer] != 0) {
            // Slide between face buttons / d-pad directions; other buttons stay held while the finger is down.
            Button now = hit(x, y, true);
            boolean slidable = false;
            for (Button b : buttons) if (b.bits == pointerBits[pointer] && b.slide) slidable = true;
            if (slidable && now != null) pointerBits[pointer] = now.bits;
        }
    }

    private void up(int pointer) {
        if (pointer < 0 || pointer >= pointerBits.length) return;
        pointerBits[pointer] = 0;
        if (move.pointer == pointer) resetStick(move);
        if (look.pointer == pointer) resetStick(look);
    }

    private int pressedBits() {
        int bits = latched;
        for (int b : pointerBits) bits |= b;
        return bits;
    }

    private void send() {
        if (editing) return;
        int bits = shown ? pressedBits() : 0;
        int lx = shown ? move.x : 0, ly = shown ? move.y : 0, rx = shown ? look.x : 0, ry = shown ? look.y : 0;
        if (bits == lastButtons && lx == lastLx && ly == lastLy && rx == lastRx && ry == lastRy) return;
        lastButtons = bits;
        lastLx = lx;
        lastLy = ly;
        lastRx = rx;
        lastRy = ry;
        try {
            nativeState(shown, bits & 0xFFFF, (bits & LT) != 0 ? 255 : 0, (bits & RT) != 0 ? 255 : 0, lx, ly, rx, ry);
        } catch (UnsatisfiedLinkError e) {
            // libmain.so not loaded yet: the next touch sends the state again.
            lastButtons = -1;
        }
    }

    // Tells the game the controls exist (pad 1 connected) even before the first touch.
    void announce() {
        lastButtons = -1;
        send();
    }

    private int alpha(int color, int a) {
        return (a << 24) | (color & 0x00FFFFFF);
    }

    @Override
    protected void onDraw(Canvas canvas) {
        if (!shown) return;
        int pressed = pressedBits();
        for (Button b : buttons) {
            if (b.custom.hidden && !editing) continue;
            boolean on = editing ? b == selected : (pressed & b.bits) == b.bits;
            int strength = b.custom.hidden ? opacity / 3 : opacity;
            fill.setColor(alpha(b.color, on ? Math.min(255, strength + 90) : strength / 2));
            line.setColor(alpha(0xFFFFFF, on ? 230 : strength));
            if (b.round) {
                canvas.drawCircle(b.box.centerX(), b.box.centerY(), b.box.width() / 2, fill);
                canvas.drawCircle(b.box.centerX(), b.box.centerY(), b.box.width() / 2, line);
            } else {
                float r = b.box.height() / 2;
                canvas.drawRoundRect(b.box, r, r, fill);
                canvas.drawRoundRect(b.box, r, r, line);
            }
            text.setColor(alpha(0xFFFFFF, on ? 255 : Math.min(255, strength + 60)));
            text.setTextSize(4.2f * unit * b.custom.scale);
            canvas.drawText(b.label, b.box.centerX(), b.box.centerY() - (text.descent() + text.ascent()) / 2, text);
            // A bar under the letters marks tap-to-hold.
            if (b.custom.hold) {
                float bar = 2.5f * unit * b.custom.scale, y = b.box.centerY() + 3.2f * unit * b.custom.scale;
                canvas.drawLine(b.box.centerX() - bar, y, b.box.centerX() + bar, y, line);
            }
        }
        drawStick(canvas, move, true);
        drawStick(canvas, look, false);
    }

    private void drawStick(Canvas canvas, Stick s, boolean always) {
        if (!always && s.pointer == -1) return;
        fill.setColor(alpha(0x202630, opacity / 2));
        line.setColor(alpha(0xFFFFFF, opacity));
        canvas.drawCircle(s.baseX, s.baseY, stickRadius, fill);
        canvas.drawCircle(s.baseX, s.baseY, stickRadius, line);
        fill.setColor(alpha(0xC8CDD6, s.pointer == -1 ? opacity : Math.min(255, opacity + 80)));
        canvas.drawCircle(s.knobX, s.knobY, 6.5f * unit, fill);
    }
}
