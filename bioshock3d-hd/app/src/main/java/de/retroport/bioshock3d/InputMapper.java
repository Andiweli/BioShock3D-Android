package de.retroport.bioshock3d;

import android.util.Log;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;

/**
 * Translates gamepad / keyboard input into the keys of the LG enV build of the game.
 *
 * This build is played with the enV's QWERTY keyboard and D-pad (see the game's own
 * tutorial texts): 2 = forward, S = back, Q/E = strafe, Left/Right = turn, Up/Down = look,
 * OK = attack, W = use, Z = crouch, 1/3 = plasmid/weapon mode, LSK = reload/EVE, RSK = heal.
 * The hacking mini game uses 2/4/6/8 and 5, so the left stick and RT also send those
 * (they are unused while walking around).
 *
 * Gamepad layout:
 *   left stick  = walk (2 / S) and strafe (Q / E)     right stick = turn (Left/Right), look (Up/Down)
 *   D-pad       = menus, turn and look                A = OK (confirm / attack)
 *   RT          = attack (OK)                         B = CLR (back / pause); Start = skip a
 *                                                     cutscene, otherwise pause (decided natively)
 *   X           = use (W)                             Y = weapon mode (3)
 *   LT          = plasmid mode (1)                    LB = reload / refill EVE (left soft key)
 *   RB          = heal / skip (right soft key)        L3, Select = crouch (Z)
 *   R3          = crouch (prototype) / change ammo (HD build), decided natively
 */
final class InputMapper {
    static final int AVK_0 = 0xE021, AVK_1 = 0xE022, AVK_2 = 0xE023, AVK_3 = 0xE024, AVK_4 = 0xE025,
            AVK_5 = 0xE026, AVK_6 = 0xE027, AVK_7 = 0xE028, AVK_8 = 0xE029, AVK_9 = 0xE02A,
            AVK_STAR = 0xE02B, AVK_POUND = 0xE02C, AVK_CLR = 0xE030,
            AVK_UP = 0xE031, AVK_DOWN = 0xE032, AVK_LEFT = 0xE033, AVK_RIGHT = 0xE034,
            AVK_SELECT = 0xE035, AVK_SOFT1 = 0xE036, AVK_SOFT2 = 0xE037,
            /* virtual key: the native part turns it into RSK (skip) during cutscenes, else CLR */
            AVK_START = 0xE070,
            /* virtual key: crouch in the prototype, change ammo (0) in the HD build */
            AVK_R3 = 0xE072,
            /* QWERTY keys of the LG enV: the game expects the plain letters ('s', 'w', ...) and
             * translates them itself. Its internal codes (0xE063..0xE06A) sent directly are
             * deliberately blocked by the game, so the letters must be sent. */
            AVK_Q = 'q', AVK_W = 'w', AVK_E = 'e', AVK_A = 'a',
            AVK_S = 's', AVK_D = 'd', AVK_Z = 'z';

    private static final float ON = 0.5f, OFF = 0.3f;
    /* right stick left/right turns analog: it reacts early and its deflection sets the turn speed */
    private static final float RS_ON = 0.15f, RS_OFF = 0.10f;
    private float mRx, mHx;
    private boolean mDpadLeft, mDpadRight;
    private int mTurnScale = -1;

    private static final int SRC_LUP = 0, SRC_LDOWN = 1, SRC_LLEFT = 2, SRC_LRIGHT = 3,
            SRC_RLEFT = 4, SRC_RRIGHT = 5, SRC_LT = 6, SRC_RT = 7,
            SRC_HUP = 8, SRC_HDOWN = 9, SRC_HLEFT = 10, SRC_HRIGHT = 11,
            SRC_RUP = 12, SRC_RDOWN = 13;
    private static final int[][] SRC_AVK = {
            {AVK_2}, {AVK_S, AVK_8}, {AVK_Q, AVK_4}, {AVK_E, AVK_6},
            {AVK_LEFT}, {AVK_RIGHT}, {AVK_1}, {AVK_SELECT, AVK_5},
            {AVK_UP}, {AVK_DOWN}, {AVK_LEFT}, {AVK_RIGHT},
            {AVK_UP}, {AVK_DOWN}
    };
    private static final int[] DPAD_UP = {AVK_UP}, DPAD_DOWN = {AVK_DOWN},
            DPAD_LEFT = {AVK_LEFT}, DPAD_RIGHT = {AVK_RIGHT};
    private static final int[] USE = {AVK_W, AVK_0}, ATTACK = {AVK_SELECT, AVK_5},
            BACK_STRAFE_L = {AVK_Q, AVK_4}, BACK_STRAFE_R = {AVK_E, AVK_6}, BACKWARD = {AVK_S, AVK_8};

    /** receives a short text describing the last input (diagnostics overlay) */
    interface Listener {
        void onInputInfo(String text);
    }

    private static final String TAG = "BREWIN";
    private Listener mListener;
    private String mLastRaw = "";
    private long mLastInfo;
    private final java.util.HashSet<Integer> mSeenDevices = new java.util.HashSet<Integer>();

    void setListener(Listener l) {
        mListener = l;
    }

    static String avkName(int avk) {
        if (avk >= AVK_0 && avk <= AVK_9) return String.valueOf(avk - AVK_0);
        switch (avk) {
            case AVK_STAR: return "*";
            case AVK_POUND: return "#";
            case AVK_CLR: return "CLR";
            case AVK_UP: return "HOCH";
            case AVK_DOWN: return "RUNTER";
            case AVK_LEFT: return "LINKS";
            case AVK_RIGHT: return "RECHTS";
            case AVK_SELECT: return "OK";
            case AVK_SOFT1: return "LSK";
            case AVK_SOFT2: return "RSK";
            case AVK_START: return "START";
            case AVK_R3: return "R3";
            case AVK_Q: return "Q";
            case AVK_W: return "W";
            case AVK_E: return "E";
            case AVK_A: return "A";
            case AVK_S: return "S";
            case AVK_D: return "D";
            case AVK_Z: return "Z";
            default: return Integer.toHexString(avk);
        }
    }

    private String heldKeys() {
        StringBuilder b = new StringBuilder();
        for (int i = 0; i < mCount.length; i++) {
            if (mCount[i] > 0) {
                if (b.length() > 0) b.append(' ');
                b.append(avkName(code(i)));
            }
        }
        return b.length() == 0 ? "-" : b.toString();
    }

    private void info(boolean force) {
        if (mListener == null) return;
        long now = android.os.SystemClock.uptimeMillis();
        if (!force && now - mLastInfo < 100) return;
        mLastInfo = now;
        mListener.onInputInfo(mLastRaw + "\nan Spiel: " + heldKeys());
    }

    private void describeDevice(InputDevice dev) {
        if (dev == null || !mSeenDevices.add(dev.getId())) return;
        StringBuilder b = new StringBuilder();
        b.append("Geraet '").append(dev.getName()).append("' Quellen 0x").append(Integer.toHexString(dev.getSources()));
        java.util.List<InputDevice.MotionRange> ranges = dev.getMotionRanges();
        for (InputDevice.MotionRange r : ranges) {
            b.append(" | ").append(MotionEvent.axisToString(r.getAxis()))
                    .append(" [").append(r.getMin()).append("..").append(r.getMax()).append("]");
        }
        Log.i(TAG, b.toString());
    }

    private final int[] mCount = new int[0x100];

    /* index into mCount: 0x00-0x7F handset keys (0xE000..), 0x80-0xFF plain characters */
    private static int slot(int avk) {
        if (avk >= 0xE000 && avk < 0xE080) return avk - 0xE000;
        if (avk >= 0 && avk < 0x80) return 0x80 + avk;
        return -1;
    }

    private static int code(int slot) {
        return slot < 0x80 ? 0xE000 + slot : slot - 0x80;
    }
    private final boolean[] mSrc = new boolean[SRC_AVK.length];
    private final boolean[] mKeyDown = new boolean[512];

    private void press(int avk, boolean down) {
        int i = slot(avk);
        if (i < 0) return;
        if (down) {
            if (mCount[i]++ == 0) {
                NativeBridge.key(avk, true);
                Log.i(TAG, "-> Spiel: " + avkName(avk) + " gedrueckt");
            }
        } else if (mCount[i] > 0) {
            if (--mCount[i] == 0) {
                NativeBridge.key(avk, false);
                Log.i(TAG, "-> Spiel: " + avkName(avk) + " losgelassen");
            }
        }
    }

    /** release everything (e.g. when the activity loses focus) */
    void releaseAll() {
        for (int i = 0; i < mCount.length; i++) {
            if (mCount[i] > 0) {
                mCount[i] = 0;
                NativeBridge.key(code(i), false);
            }
        }
        for (int i = 0; i < mSrc.length; i++) mSrc[i] = false;
        for (int i = 0; i < mKeyDown.length; i++) mKeyDown[i] = false;
    }

    private void press(int[] avks, boolean down) {
        for (int a : avks) press(a, down);
    }

    /** mapping for keys that send two handset keys at once */
    static int[] mapKeys(int keyCode) {
        switch (keyCode) {
            case KeyEvent.KEYCODE_DPAD_UP:
                return DPAD_UP;
            case KeyEvent.KEYCODE_DPAD_DOWN:
                return DPAD_DOWN;
            case KeyEvent.KEYCODE_DPAD_LEFT:
                return DPAD_LEFT;
            case KeyEvent.KEYCODE_DPAD_RIGHT:
                return DPAD_RIGHT;
            case KeyEvent.KEYCODE_BUTTON_X:
            case KeyEvent.KEYCODE_F:
                return USE;
            case KeyEvent.KEYCODE_BUTTON_R2:
            case KeyEvent.KEYCODE_SPACE:
                return ATTACK;
            case KeyEvent.KEYCODE_S:
                return BACKWARD;
            case KeyEvent.KEYCODE_A:
                return BACK_STRAFE_L;
            case KeyEvent.KEYCODE_D:
                return BACK_STRAFE_R;
            default:
                int a = mapKey(keyCode);
                return a == 0 ? null : new int[]{a};
        }
    }

    static int mapKey(int keyCode) {
        switch (keyCode) {
            case KeyEvent.KEYCODE_BUTTON_A:
            case KeyEvent.KEYCODE_DPAD_CENTER:
            case KeyEvent.KEYCODE_ENTER:
            case KeyEvent.KEYCODE_NUMPAD_ENTER:
                return AVK_SELECT;
            case KeyEvent.KEYCODE_BUTTON_START:
                return AVK_START;
            case KeyEvent.KEYCODE_BUTTON_B:
            case KeyEvent.KEYCODE_BACK:
            case KeyEvent.KEYCODE_ESCAPE:
            case KeyEvent.KEYCODE_DEL:
                return AVK_CLR;
            case KeyEvent.KEYCODE_BUTTON_Y:
                return AVK_3;
            case KeyEvent.KEYCODE_BUTTON_L2:
                return AVK_1;
            case KeyEvent.KEYCODE_BUTTON_L1:
            case KeyEvent.KEYCODE_R:
                return AVK_SOFT1;
            case KeyEvent.KEYCODE_BUTTON_R1:
            case KeyEvent.KEYCODE_H:
                return AVK_SOFT2;
            case KeyEvent.KEYCODE_BUTTON_THUMBR:
                return AVK_R3;
            case KeyEvent.KEYCODE_BUTTON_THUMBL:
            case KeyEvent.KEYCODE_BUTTON_SELECT:
            case KeyEvent.KEYCODE_C:
            case KeyEvent.KEYCODE_Z:
                return AVK_Z;
            case KeyEvent.KEYCODE_W:
                return AVK_2;
            case KeyEvent.KEYCODE_Q:
                return AVK_Q;
            case KeyEvent.KEYCODE_E:
                return AVK_E;
            case KeyEvent.KEYCODE_STAR:
            case KeyEvent.KEYCODE_NUMPAD_MULTIPLY:
                return AVK_STAR;
            case KeyEvent.KEYCODE_POUND:
                return AVK_POUND;
            default:
                break;
        }
        if (keyCode >= KeyEvent.KEYCODE_0 && keyCode <= KeyEvent.KEYCODE_9)
            return AVK_0 + (keyCode - KeyEvent.KEYCODE_0);
        if (keyCode >= KeyEvent.KEYCODE_NUMPAD_0 && keyCode <= KeyEvent.KEYCODE_NUMPAD_9)
            return AVK_0 + (keyCode - KeyEvent.KEYCODE_NUMPAD_0);
        return 0;
    }

    /** @return true if the event was consumed */
    boolean onKey(KeyEvent e) {
        int kc = e.getKeyCode();
        int[] avks = mapKeys(kc);
        describeDevice(e.getDevice());
        if (e.getRepeatCount() == 0) {
            mLastRaw = "Taste " + KeyEvent.keyCodeToString(kc) + (e.getAction() == KeyEvent.ACTION_DOWN ? " runter" : " hoch")
                    + " (Quelle 0x" + Integer.toHexString(e.getSource()) + ")" + (avks == null ? " - nicht belegt" : "");
            Log.i(TAG, mLastRaw);
        }
        if (avks == null) {
            info(true);
            return false;
        }
        if (kc < 0 || kc >= mKeyDown.length) return true;
        if (kc == KeyEvent.KEYCODE_DPAD_LEFT || kc == KeyEvent.KEYCODE_DPAD_RIGHT) {
            boolean down = e.getAction() == KeyEvent.ACTION_DOWN;
            if (kc == KeyEvent.KEYCODE_DPAD_LEFT) mDpadLeft = down; else mDpadRight = down;
            updateTurnScale();
        }
        if (e.getAction() == KeyEvent.ACTION_DOWN) {
            if (!mKeyDown[kc]) {
                mKeyDown[kc] = true;
                press(avks, true);
            }
        } else if (e.getAction() == KeyEvent.ACTION_UP) {
            if (mKeyDown[kc]) {
                mKeyDown[kc] = false;
                press(avks, false);
            }
        }
        info(true);
        return true;
    }

    /** Turn speed: D-pad / keys turn at full speed, the right stick in proportion to its deflection
     *  (quadratic curve: a light push turns about 1 degree per frame, full deflection 10 degrees). */
    private void updateTurnScale() {
        int scale = 1000;
        float m = Math.abs(mRx);
        if (!mDpadLeft && !mDpadRight && Math.abs(mHx) < ON && m >= RS_OFF) {
            float t = (m - RS_OFF) / (1f - RS_OFF);
            if (t < 0f) t = 0f;
            if (t > 1f) t = 1f;
            scale = (int) (100 + 900 * t * t);
        }
        if (mTurnScale < 0 || Math.abs(scale - mTurnScale) >= 20 || (scale == 1000 && mTurnScale != 1000)) {
            mTurnScale = scale;
            NativeBridge.setTurnScale(scale);
        }
    }

    private void source(int src, float value) {
        boolean analog = src == SRC_RLEFT || src == SRC_RRIGHT;
        boolean on = mSrc[src] ? value > (analog ? RS_OFF : OFF) : value >= (analog ? RS_ON : ON);
        if (on != mSrc[src]) {
            mSrc[src] = on;
            press(SRC_AVK[src], on);
        }
    }

    private static float axis(MotionEvent e, int a) {
        return e.getAxisValue(a);
    }

    /** @return true if the event was consumed */
    boolean onMotion(MotionEvent e) {
        int src = e.getSource();
        describeDevice(e.getDevice());
        if ((src & InputDevice.SOURCE_CLASS_JOYSTICK) == 0
                && (src & InputDevice.SOURCE_GAMEPAD) != InputDevice.SOURCE_GAMEPAD
                && (src & InputDevice.SOURCE_DPAD) != InputDevice.SOURCE_DPAD) {
            mLastRaw = "Bewegung (Quelle 0x" + Integer.toHexString(src) + ") ignoriert";
            info(false);
            return false;
        }
        if (e.getAction() != MotionEvent.ACTION_MOVE) return true;

        boolean zIsTrigger = false;
        InputDevice dev = e.getDevice();
        if (dev != null) {
            InputDevice.MotionRange r = dev.getMotionRange(MotionEvent.AXIS_Z, src);
            if (r != null && r.getMin() >= 0f) zIsTrigger = true;
        }

        float lx = axis(e, MotionEvent.AXIS_X);
        float ly = axis(e, MotionEvent.AXIS_Y);
        float rx = axis(e, MotionEvent.AXIS_RX);
        float ry = axis(e, MotionEvent.AXIS_RY);
        float lt = Math.max(axis(e, MotionEvent.AXIS_LTRIGGER), axis(e, MotionEvent.AXIS_BRAKE));
        float rt = Math.max(axis(e, MotionEvent.AXIS_RTRIGGER), axis(e, MotionEvent.AXIS_GAS));
        if (zIsTrigger) {
            lt = Math.max(lt, axis(e, MotionEvent.AXIS_Z));
            rt = Math.max(rt, axis(e, MotionEvent.AXIS_RZ));
        } else {
            float z = axis(e, MotionEvent.AXIS_Z);
            if (Math.abs(z) > Math.abs(rx)) rx = z;
            float rz = axis(e, MotionEvent.AXIS_RZ);
            if (Math.abs(rz) > Math.abs(ry)) ry = rz;
        }
        float hx = axis(e, MotionEvent.AXIS_HAT_X);
        float hy = axis(e, MotionEvent.AXIS_HAT_Y);

        source(SRC_LUP, -ly);
        source(SRC_LDOWN, ly);
        source(SRC_LLEFT, -lx);
        source(SRC_LRIGHT, lx);
        /* looking up/down with a slightly sideways stick should not turn: if the vertical
         * deflection clearly dominates, the small horizontal part is ignored */
        float trx = (Math.abs(ry) >= ON && Math.abs(rx) * 2.5f < Math.abs(ry)) ? 0f : rx;
        source(SRC_RLEFT, -trx);
        source(SRC_RRIGHT, trx);
        source(SRC_LT, lt);
        source(SRC_RT, rt);
        source(SRC_HUP, -hy);
        source(SRC_HDOWN, hy);
        source(SRC_HLEFT, -hx);
        source(SRC_HRIGHT, hx);
        source(SRC_RUP, -ry);
        source(SRC_RDOWN, ry);
        mRx = trx;
        mHx = hx;
        updateTurnScale();
        mLastRaw = String.format(java.util.Locale.ROOT,
                "Achsen X%.2f Y%.2f Z%.2f RZ%.2f RX%.2f HAT%.0f/%.0f LT%.2f RT%.2f (Quelle 0x%s)",
                lx, ly, axis(e, MotionEvent.AXIS_Z), axis(e, MotionEvent.AXIS_RZ), axis(e, MotionEvent.AXIS_RX),
                hx, hy, lt, rt, Integer.toHexString(src));
        info(false);
        return true;
    }
}
