package org.hunterredeemer.recomp;

import android.content.Context;
import android.content.SharedPreferences;
import android.graphics.Canvas;
import android.graphics.DashPathEffect;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.view.DisplayCutout;
import android.view.InputDevice;
import android.view.MotionEvent;
import android.view.View;
import android.view.WindowInsets;

/* The on-screen controls, drawn over the game; src/common/touch_pad.cpp makes them controller 1. Every control can be
 * moved, sized, shown or hidden (F1 menu, CONTROLS, Customize). They step aside while the settings menu is open and
 * once a controller, keyboard or mouse is used, until the screen is touched. */
final class TouchPad extends View {
    static native void nativeTouch(int buttons, int analog, int lx, int ly, int rx, int ry);
    static native int nativeState(boolean shown);  // STATE_ bits, then how often another device was used
    static native void nativeMenu();
    static native void nativeEditDone();
    private static final int STATE_ON = 1, STATE_MENU = 2, STATE_EDIT = 4, STATE_USED = 8;  // the count's step

    private static final int UP = 1, DOWN = 2, LEFT = 4, RIGHT = 8, START = 16, BACK = 32, LTHUMB = 64, RTHUMB = 128;
    private static final int A = 1, B = 2, X = 4, Y = 8, BLACK = 16, WHITE = 32, LT = 64, RT = 128;
    private static final int BUTTON = 0, MOVE = 1, AIM = 2, DPAD = 3, MENU = 4;

    private static final class Control {
        final String id, letter, label;
        final int kind, buttons, analog, color;
        final float ax, ay, r;      // where it starts, in units: from the left (ax < 0: the right) edge or the middle...
        final int corner;           // 0 the bottom left, 1 the bottom right, 2 the top's middle
        final boolean shownFirst;
        float fx = -1, fy;          // where the player put it, as a share of the safe area; -1 not moved
        int size = 100;             // percent
        boolean shown;
        float cx, cy, pr;           // pixels, from layout()
        int finger = -1;
        float ox, oy, dx, dy;       // a stick: where the thumb came down, how far it is pushed (-1 to 1, y down)

        Control(String id, String letter, String label, int kind, int buttons, int analog, int color, int corner,
                float ax, float ay, float r, boolean shownFirst) {
            this.id = id; this.letter = letter; this.label = label; this.kind = kind; this.buttons = buttons;
            this.analog = analog; this.color = color; this.corner = corner; this.ax = ax; this.ay = ay; this.r = r;
            this.shownFirst = shown = shownFirst;
        }
        boolean stick() { return kind == MOVE || kind == AIM; }
    }

    private final Control[] mAll = {
        new Control("move", "", "MOVE", MOVE, 0, 0, 0xFFFFFF, 0, 108, 112, 62, true),
        new Control("aim", "", "AIM", AIM, 0, 0, 0xFFFFFF, 1, 108, 112, 62, true),
        new Control("rt", "RT", "ATTACK", BUTTON, 0, RT, 0xE0443C, 1, 222, 62, 34, true),
        new Control("a", "A", "ACTION", BUTTON, 0, A, 0x5DB043, 1, 214, 140, 28, true),
        new Control("b", "B", "SPECIAL", BUTTON, 0, B, 0xE0443C, 1, 176, 208, 26, true),
        new Control("y", "Y", "EDGE", BUTTON, 0, Y, 0xF0B828, 1, 110, 234, 26, true),
        new Control("x", "X", "WEAPON", BUTTON, 0, X, 0x3C78D8, 1, 44, 218, 26, true),
        new Control("lt", "LT", "JUMP", BUTTON, 0, LT, 0xFFFFFF, 0, 222, 62, 32, true),
        new Control("black", "", "RELOAD", BUTTON, 0, BLACK, 0xFFFFFF, 0, 214, 140, 26, true),
        new Control("white", "", "TAUNT", BUTTON, 0, WHITE, 0xFFFFFF, 0, 176, 208, 26, false),
        new Control("dpad", "", "ZOOM", DPAD, 0, 0, 0xFFFFFF, 0, 62, 246, 50, false),
        new Control("start", "", "PAUSE", BUTTON, START, 0, 0xFFFFFF, 2, 34, 30, 22, true),
        new Control("back", "", "BACK", BUTTON, BACK, 0, 0xFFFFFF, 2, 90, 30, 22, false),
        new Control("menu", "", "MENU", MENU, 0, 0, 0xFFFFFF, 2, -34, 30, 22, true),
        new Control("ls", "LS", "", BUTTON, LTHUMB, 0, 0xFFFFFF, 0, 280, 40, 22, false),
        new Control("rs", "RS", "", BUTTON, RTHUMB, 0, 0xFFFFFF, 1, 284, 40, 22, false),
    };

    private final SharedPreferences mPrefs;
    private final Paint mFill = new Paint(Paint.ANTI_ALIAS_FLAG), mEdge = new Paint(Paint.ANTI_ALIAS_FLAG),
            mText = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final float mDensity;
    private float mU = 1;                 // a unit in pixels
    private int mW, mH, mL, mT, mR, mB;   // the size, and the insets of a camera cut-out
    private int mOpacity = 50;
    private boolean mAimAttacks = true;
    private boolean mOn, mMenuOpen, mEditing, mAway;
    private int mUsed = -1;

    TouchPad(Context c) {
        super(c);
        mAway = padThere();
        mDensity = c.getResources().getDisplayMetrics().density;
        mPrefs = c.getSharedPreferences("touch", Context.MODE_PRIVATE);
        mEdge.setStyle(Paint.Style.STROKE);
        mText.setTypeface(Typeface.DEFAULT_BOLD);
        mText.setTextAlign(Paint.Align.CENTER);
        load();
        setFocusable(false);
        poll();
    }

    // ---- the player's layout -------------------------------------------------------------------------------------

    private void load() {
        mOpacity = mPrefs.getInt("opacity", 50);
        mAimAttacks = mPrefs.getBoolean("aim_attacks", true);
        for (Control c : mAll) {
            c.fx = mPrefs.getFloat(c.id + ".x", -1);
            c.fy = mPrefs.getFloat(c.id + ".y", 0);
            c.size = mPrefs.getInt(c.id + ".size", 100);
            c.shown = mPrefs.getBoolean(c.id + ".shown", c.shownFirst);
        }
    }

    private void save() {
        SharedPreferences.Editor e = mPrefs.edit().clear();
        e.putInt("opacity", mOpacity).putBoolean("aim_attacks", mAimAttacks);
        for (Control c : mAll) {
            if (c.fx >= 0) e.putFloat(c.id + ".x", c.fx).putFloat(c.id + ".y", c.fy);
            if (c.size != 100) e.putInt(c.id + ".size", c.size);
            if (c.shown != c.shownFirst) e.putBoolean(c.id + ".shown", c.shown);
        }
        e.apply();
    }

    private void reset() {
        mOpacity = 50;
        mAimAttacks = true;
        for (Control c : mAll) {
            c.fx = -1;
            c.size = 100;
            c.shown = c.shownFirst;
        }
        mSel = null;
        layout();
    }

    private void layout() {
        if (mW == 0 || mH == 0) return;
        float w = mW - mL - mR, h = mH - mT - mB;
        // as large as on a phone, a little larger on a tablet, and never so large that the two sides meet
        mU = Math.min(Math.min(Math.max(h / 390, 0.6f * mDensity), 1.25f * mDensity), w / 640);
        for (Control c : mAll) {
            c.pr = c.r * mU * c.size / 100;
            if (c.fx >= 0) {
                c.cx = mL + c.fx * w;
                c.cy = mT + c.fy * h;
            } else {
                c.cx = c.corner == 0 ? mL + c.ax * mU : c.corner == 1 ? mW - mR - c.ax * mU : mL + w / 2 + c.ax * mU;
                c.cy = c.corner == 2 ? mT + c.ay * mU : mH - mB - c.ay * mU;
            }
            c.cx = clamp(c.cx, mL + c.pr, mW - mR - c.pr);
            c.cy = clamp(c.cy, mT + c.pr, mH - mB - c.pr);
        }
        placeBar();
        invalidate();
    }

    private static float clamp(float v, float lo, float hi) { return Math.max(lo, Math.min(hi, v)); }

    @Override
    protected void onSizeChanged(int w, int h, int ow, int oh) {
        mW = w;
        mH = h;
        mBarX = -1;
        layout();
    }

    @Override
    public WindowInsets onApplyWindowInsets(WindowInsets in) {
        DisplayCutout c = in.getDisplayCutout();
        mL = c != null ? c.getSafeInsetLeft() : 0;
        mT = c != null ? c.getSafeInsetTop() : 0;
        mR = c != null ? c.getSafeInsetRight() : 0;
        mB = c != null ? c.getSafeInsetBottom() : 0;
        layout();
        return super.onApplyWindowInsets(in);
    }

    /* a handheld's own buttons, or a controller already connected: hidden until the screen is touched */
    private static boolean padThere() {
        int pad = InputDevice.SOURCE_GAMEPAD, stick = InputDevice.SOURCE_JOYSTICK;
        for (int id : InputDevice.getDeviceIds()) {
            InputDevice d = InputDevice.getDevice(id);
            if (d != null && !d.isVirtual() && (d.getSources() & pad) == pad && (d.getSources() & stick) == stick) return true;
        }
        return false;
    }

    // ---- the game's side ----------------------------------------------------------------------------------------

    private void poll() {
        int s = nativeState(playing());
        boolean on = (s & STATE_ON) != 0, menu = (s & STATE_MENU) != 0, edit = (s & STATE_EDIT) != 0;
        int used = s / STATE_USED;
        if (mUsed >= 0 && used != mUsed) mAway = true;
        mUsed = used;
        if (on != mOn || menu != mMenuOpen || edit != mEditing || (mAway && !mWasAway)) {
            if (mEditing && !edit) save();
            if (edit && !mEditing) {
                mSel = null;
                mBarX = -1;
            }
            mOn = on;
            mMenuOpen = menu;
            mEditing = edit;
            releaseAll();
            layout();
        }
        mWasAway = mAway;
        postDelayed(this::poll, 60);
    }
    private boolean mWasAway;

    private boolean playing() { return mOn && !mMenuOpen && !mEditing && !mAway; }

    private static void let(Control c) {
        c.finger = -1;
        c.dx = c.dy = 0;
    }

    private void releaseAll() {
        for (Control c : mAll) let(c);
        mDrag = null;
        mBarDrag = false;
        nativeTouch(0, 0, 0, 0, 0, 0);
    }

    private void send() {
        int buttons = 0, analog = 0, lx = 0, ly = 0, rx = 0, ry = 0;
        for (Control c : mAll) {
            if (c.finger < 0) continue;
            buttons |= c.buttons;
            analog |= c.analog;
            int x = Math.round(c.dx * 32767), y = Math.round(-c.dy * 32767);  // the pad's y points up
            if (c.kind == MOVE) {
                lx = x;
                ly = y;
            } else if (c.kind == AIM) {
                rx = x;
                ry = y;
                if (mAimAttacks && Math.hypot(c.dx, c.dy) > 0.6) analog |= RT;
            } else if (c.kind == DPAD && Math.hypot(c.dx, c.dy) > 0.25) {
                if (Math.abs(c.dx) > Math.abs(c.dy)) buttons |= c.dx > 0 ? RIGHT : LEFT;
                else buttons |= c.dy > 0 ? DOWN : UP;
            }
        }
        nativeTouch(buttons, analog, lx, ly, rx, ry);
        invalidate();
    }

    private void push(Control c, float x, float y) {
        float dx = (x - c.ox) / c.pr, dy = (y - c.oy) / c.pr, d = (float) Math.hypot(dx, dy);
        if (d > 1) {
            dx /= d;
            dy /= d;
        }
        c.dx = dx;
        c.dy = dy;
    }

    /* the control under a finger; a stick is taken from a little around it too, but a button there goes first */
    private Control hit(float x, float y, boolean hidden) {
        Control best = null;
        float near = Float.MAX_VALUE;
        for (Control c : mAll) {
            if (!c.shown && !hidden) continue;
            float d = (float) Math.hypot(x - c.cx, y - c.cy) / c.pr;
            float reach = hidden ? 1.15f : c.stick() ? 1.5f : 1.25f;
            if (d > reach) continue;
            if (c.stick() && d > 1) d += 1;
            if (d < near) {
                near = d;
                best = c;
            }
        }
        return best;
    }

    @Override
    public boolean onTouchEvent(MotionEvent e) {
        if (mEditing) return edit(e);
        if (!mOn || mMenuOpen || e.isFromSource(InputDevice.SOURCE_MOUSE)) return false;  // the game window's
        int what = e.getActionMasked(), at = e.getActionIndex(), id = e.getPointerId(at);
        if (mAway) {  // the first touch only brings them back
            if (what == MotionEvent.ACTION_UP || what == MotionEvent.ACTION_CANCEL) {
                mAway = false;
                invalidate();
            }
            return true;
        }
        switch (what) {
            case MotionEvent.ACTION_DOWN:
                releaseAll();
            case MotionEvent.ACTION_POINTER_DOWN: {
                Control c = hit(e.getX(at), e.getY(at), false);
                if (c == null || c.finger >= 0) break;
                c.finger = id;
                boolean centred = c.stick();  // the stick's middle is where the thumb came down
                c.ox = centred ? e.getX(at) : c.cx;
                c.oy = centred ? e.getY(at) : c.cy;
                push(c, e.getX(at), e.getY(at));
                break;
            }
            case MotionEvent.ACTION_MOVE:
                for (Control c : mAll) {
                    if (c.finger < 0) continue;
                    int i = e.findPointerIndex(c.finger);
                    if (i >= 0) push(c, e.getX(i), e.getY(i));
                    else let(c);  // its lifting was missed
                }
                break;
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_POINTER_UP:
                for (Control c : mAll) {
                    if (c.finger != id && (c.finger < 0 || what != MotionEvent.ACTION_UP)) continue;  // the last one frees all
                    let(c);
                    if (c.kind == MENU && Math.hypot(e.getX(at) - c.cx, e.getY(at) - c.cy) < c.pr * 1.5) nativeMenu();
                }
                break;
            case MotionEvent.ACTION_CANCEL:
                releaseAll();
                break;
        }
        send();
        return true;
    }

    // ---- drawing ------------------------------------------------------------------------------------------------

    @Override
    protected void onDraw(Canvas g) {
        if (mEditing) g.drawColor(0xA0060A18);
        else if (!playing()) return;
        for (Control c : mAll)
            if (c.shown || mEditing) draw(g, c);
        if (mEditing) drawBar(g);
    }

    private void draw(Canvas g, Control c) {
        int a = Math.round(255 * mOpacity / 100f);
        if (mEditing) a = c.shown ? Math.max(a, 60) : 50;
        boolean down = c.finger >= 0, moving = down && c.stick();
        float x = moving ? c.ox : c.cx, y = moving ? c.oy : c.cy;
        mEdge.setStrokeWidth(2 * mU);
        mEdge.setPathEffect(mEditing && !c.shown ? new DashPathEffect(new float[] {6 * mU, 5 * mU}, 0) : null);
        mFill.setColor(down && !c.stick() ? c.color : 0x0A0E18);
        mFill.setAlpha(down && !c.stick() ? Math.min(255, a * 3 / 2) : a * 3 / 5);
        mEdge.setColor(c.color);
        mEdge.setAlpha(a);
        if (c.kind == DPAD) {
            float w = c.pr * 0.36f;
            Path p = new Path();
            p.addRoundRect(new RectF(x - c.pr, y - w, x + c.pr, y + w), w / 3, w / 3, Path.Direction.CW);
            Path q = new Path();
            q.addRoundRect(new RectF(x - w, y - c.pr, x + w, y + c.pr), w / 3, w / 3, Path.Direction.CW);
            p.op(q, Path.Op.UNION);
            g.drawPath(p, mFill);
            g.drawPath(p, mEdge);
        } else {
            g.drawCircle(x, y, c.pr, mFill);
            g.drawCircle(x, y, c.pr, mEdge);
        }
        mEdge.setPathEffect(null);
        int ink = Math.min(255, a * 3 / 2);
        if (c.stick()) {
            mFill.setColor(0xFFFFFF);
            mFill.setAlpha(a * 3 / 4);
            g.drawCircle(x + c.dx * c.pr, y + c.dy * c.pr, c.pr * 0.4f, mFill);
            mText.setColor(0x0A0E18);
            text(g, c.label, x + c.dx * c.pr, y + c.dy * c.pr, c.pr * 0.17f, ink);
        } else if (c.kind == MENU) {
            mFill.setColor(0xFFFFFF);
            mFill.setAlpha(ink);
            for (int i = -1; i <= 1; i++) {
                float ly = y + i * c.pr * 0.32f;
                g.drawRoundRect(x - c.pr * 0.45f, ly - c.pr * 0.07f, x + c.pr * 0.45f, ly + c.pr * 0.07f, c.pr, c.pr, mFill);
            }
        } else {
            mText.setColor(0xFFFFFF);
            if (c.letter.isEmpty()) {
                text(g, c.label, x, y, c.pr * 0.4f, ink);
            } else if (c.label.isEmpty()) {
                text(g, c.letter, x, y, c.pr * 0.7f, ink);
            } else {
                text(g, c.letter, x, y - c.pr * 0.17f, c.pr * 0.68f, ink);
                text(g, c.label, x, y + c.pr * 0.46f, c.pr * 0.3f, ink);
            }
        }
        if (mEditing && c == mSel) {
            mEdge.setColor(0xFFC428);
            mEdge.setAlpha(255);
            mEdge.setStrokeWidth(3 * mU);
            g.drawCircle(x, y, c.pr + 5 * mU, mEdge);
        }
    }

    private void text(Canvas g, String s, float x, float y, float size, int alpha) {
        mText.setTextSize(size);
        mText.setAlpha(alpha);
        Paint.FontMetrics m = mText.getFontMetrics();
        g.drawText(s, x, y - (m.ascent + m.descent) / 2, mText);
    }

    // ---- the editor: drag a control, then the bar's buttons change the chosen one (none: all of them) -----------

    private Control mSel, mDrag;
    private float mGrabX, mGrabY, mBarX = -1, mBarY;
    private boolean mBarDrag;
    private static final float BAR_W = 300, ROW = 34;
    private static final String[][] BAR = {{"size-", "size", "size+"}, {"show"}, {"dim-", "dim", "dim+"}, {"aim"}, {"reset", "done"}};

    private void placeBar() {
        float bw = BAR_W * mU, bh = barHeight();
        if (mBarX < 0) {
            mBarX = mL + (mW - mL - mR - bw) / 2;
            mBarY = mT + (mH - mT - mB - bh) / 2;
        }
        mBarX = clamp(mBarX, 0, Math.max(0, mW - bw));
        mBarY = clamp(mBarY, 0, Math.max(0, mH - bh));
    }
    private float barHeight() { return (ROW * (BAR.length + 1) + 10) * mU; }

    private RectF cell(int row, int col) {
        float x0 = mBarX + 8 * mU, w = (BAR_W - 16) * mU, y = mBarY + (ROW * (row + 1) + 4) * mU, h = (ROW - 4) * mU;
        int n = BAR[row].length;
        float side = 56 * mU;
        if (n == 3) {
            float a = col == 0 ? 0 : col == 1 ? side : w - side, b = col == 0 ? side : col == 1 ? w - side : w;
            return new RectF(x0 + a, y, x0 + b - (col == 2 ? 0 : 4 * mU), y + h);
        }
        return new RectF(x0 + w * col / n, y, x0 + w * (col + 1) / n - (col == n - 1 ? 0 : 4 * mU), y + h);
    }

    private String caption(String id) {
        switch (id) {
            case "size-": case "dim-": return "\u2212";
            case "size+": case "dim+": return "+";
            case "size": return mSel != null ? "Size  " + mSel.size + "%" : "Size of all";
            case "show": return mSel == null ? "Tap a control to choose it" : mSel.shown ? "Shown: tap to hide" : "Hidden: tap to show";
            case "dim": return "Opacity  " + mOpacity + "%";
            case "aim": return "Aim stick also attacks: " + (mAimAttacks ? "On" : "Off");
            case "reset": return "Reset all";
            default: return "Done";
        }
    }

    private String name(Control c) {
        return c.kind == DPAD ? "D-pad (zoom)" : c.letter.isEmpty() || c.label.isEmpty() ? c.letter + c.label : c.letter + "  " + c.label;
    }

    private void drawBar(Canvas g) {
        RectF bar = new RectF(mBarX, mBarY, mBarX + BAR_W * mU, mBarY + barHeight());
        mFill.setColor(0xF00C1430);
        g.drawRoundRect(bar, 10 * mU, 10 * mU, mFill);
        mEdge.setColor(0xFF9AAED0);
        mEdge.setStrokeWidth(1.5f * mU);
        g.drawRoundRect(bar, 10 * mU, 10 * mU, mEdge);
        mText.setColor(0xFFFFC428);
        text(g, mSel != null ? name(mSel) : "Drag the controls into place", bar.centerX(), mBarY + (ROW / 2 + 2) * mU, 14 * mU, 255);
        for (int r = 0; r < BAR.length; r++)
            for (int k = 0; k < BAR[r].length; k++) {
                String id = BAR[r][k];
                RectF c = cell(r, k);
                boolean label = id.equals("size") || id.equals("dim") || (id.equals("show") && mSel == null);
                if (!label) {
                    mFill.setColor(id.equals("done") ? 0xFFC8282E : 0xFF22345F);
                    g.drawRoundRect(c, 6 * mU, 6 * mU, mFill);
                }
                mText.setColor(label ? 0xFFC8D4EA : 0xFFFFFFFF);
                text(g, caption(id), c.centerX(), c.centerY(), (id.endsWith("-") || id.endsWith("+") ? 20 : 13) * mU, 255);
            }
    }

    private void press(String id) {
        switch (id) {
            case "size-": case "size+": {
                int by = id.endsWith("+") ? 10 : -10;
                for (Control c : mAll)
                    if (mSel == null || c == mSel) c.size = (int) clamp(c.size + by, 50, 200);
                break;
            }
            case "show": if (mSel != null) mSel.shown = !mSel.shown; break;
            case "dim-": case "dim+": mOpacity = (int) clamp(mOpacity + (id.endsWith("+") ? 10 : -10), 10, 100); break;
            case "aim": mAimAttacks = !mAimAttacks; break;
            case "reset": reset(); break;
            case "done": nativeEditDone(); break;
        }
        layout();
    }

    private boolean edit(MotionEvent e) {
        float x = e.getX(), y = e.getY();
        switch (e.getActionMasked()) {
            case MotionEvent.ACTION_DOWN: {
                mDrag = null;
                mBarDrag = false;
                if (new RectF(mBarX, mBarY, mBarX + BAR_W * mU, mBarY + barHeight()).contains(x, y)) {
                    for (int r = 0; r < BAR.length; r++)
                        for (int k = 0; k < BAR[r].length; k++)
                            if (cell(r, k).contains(x, y) && !BAR[r][k].equals("size") && !BAR[r][k].equals("dim")) {
                                press(BAR[r][k]);
                                return true;
                            }
                    mBarDrag = true;
                    mGrabX = x - mBarX;
                    mGrabY = y - mBarY;
                    break;
                }
                mSel = mDrag = hit(x, y, true);
                if (mDrag != null) {
                    mGrabX = x - mDrag.cx;
                    mGrabY = y - mDrag.cy;
                }
                break;
            }
            case MotionEvent.ACTION_MOVE:
                if (mBarDrag) {
                    mBarX = Math.max(0, x - mGrabX);
                    mBarY = Math.max(0, y - mGrabY);
                    layout();
                } else if (mDrag != null) {
                    float cx = clamp(x - mGrabX, mL + mDrag.pr, mW - mR - mDrag.pr);
                    float cy = clamp(y - mGrabY, mT + mDrag.pr, mH - mB - mDrag.pr);
                    if (mDrag.fx < 0 && Math.hypot(cx - mDrag.cx, cy - mDrag.cy) < 4 * mU) break;  // a tap, not a drag
                    mDrag.fx = (cx - mL) / (mW - mL - mR);
                    mDrag.fy = (cy - mT) / (mH - mT - mB);
                    layout();
                }
                break;
            default:
                if (e.getActionMasked() == MotionEvent.ACTION_UP || e.getActionMasked() == MotionEvent.ACTION_CANCEL) {
                    mDrag = null;
                    mBarDrag = false;
                }
        }
        invalidate();
        return true;
    }
}
