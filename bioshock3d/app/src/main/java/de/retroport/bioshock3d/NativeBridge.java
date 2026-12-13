package de.retroport.bioshock3d;

import android.app.Activity;
import android.os.Handler;
import android.os.Looper;
import android.view.Surface;
import android.widget.Toast;

/** JNI interface to the BREW compatibility runtime (libbrewport.so). */
public final class NativeBridge {
    public static final int MODE_INTERP = 0;
    public static final int MODE_NATIVE = 1;

    static {
        System.loadLibrary("brewport");
    }

    private static volatile Activity sActivity;

    private NativeBridge() {
    }

    public static native boolean start(String dataDir, int mode, int fps);

    public static native void setSurface(Surface surface);

    public static native void key(int avk, boolean down);

    public static native void pause(boolean paused);

    public static native int activeMode();

    /** version code the native part was built with (detects stale native builds) */
    public static native int nativeVersion();

    public static native void setDiagnostics(boolean on);

    /** turn speed in permille (right stick deflection), 1000 = the game's normal speed */
    public static native void setTurnScale(int permille);

    public static native boolean isRunning();

    static void setActivity(Activity activity) {
        sActivity = activity;
    }

    /** Called from the native game thread when the game ends (code 0) or fails to start. */
    static void onGameExit(final int code) {
        final Activity a = sActivity;
        if (a == null) {
            android.os.Process.killProcess(android.os.Process.myPid());
            return;
        }
        a.runOnUiThread(new Runnable() {
            @Override
            public void run() {
                if (code != 0) {
                    Toast.makeText(a, R.string.start_failed, Toast.LENGTH_LONG).show();
                }
                a.finish();
                // The original game cannot be restarted inside the same process.
                new Handler(Looper.getMainLooper()).postDelayed(new Runnable() {
                    @Override
                    public void run() {
                        android.os.Process.killProcess(android.os.Process.myPid());
                    }
                }, code != 0 ? 3500 : 400);
            }
        });
    }
}
