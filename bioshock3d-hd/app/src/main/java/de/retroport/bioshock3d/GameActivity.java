package de.retroport.bioshock3d;

import android.app.Activity;
import android.content.Context;
import android.content.SharedPreferences;
import android.content.res.AssetManager;
import android.graphics.Color;
import android.os.Build;
import android.os.Bundle;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.FrameLayout;
import android.widget.TextView;
import android.widget.Toast;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;

/** The app's only screen: unpacks the game data on the very first launch, then starts the game
 *  directly, shows the 320x240 handset display and forwards controller input. */
public class GameActivity extends Activity implements SurfaceHolder.Callback {
    public static final String PREFS = "settings";
    public static final String PREF_STRETCH = "stretch";
    public static final String PREF_FPS = "fps";
    public static final String PREF_DIAG = "diag";
    private static final String[] GAME_FILES = {
            "bio1.dat", "bio2.dat", "bio3.dat", "bio4.dat", "bio5.dat", "bio6.dat", "bio7.dat",
            "bio3d.idx", "bio3d.mif", "bio3d.mod"
    };
    /** increase when the bundled game data changes (2 = release data of the LG enV / VX9900) */
    private static final String DATA_VERSION = "2";

    private final InputMapper mInput = new InputMapper();
    private SurfaceView mSurface;

    /** SurfaceView that fills the screen or keeps the aspect ratio of the original screen
     *  (res/values/config.xml: 320x240 = 4:3, 800x480 = 5:3). */
    static final class AspectSurfaceView extends SurfaceView {
        private final boolean mStretch;
        private final int mAw, mAh;

        AspectSurfaceView(Context c, boolean stretch) {
            super(c);
            mStretch = stretch;
            mAw = c.getResources().getInteger(R.integer.screen_w);
            mAh = c.getResources().getInteger(R.integer.screen_h);
        }

        @Override
        protected void onMeasure(int widthSpec, int heightSpec) {
            int w = MeasureSpec.getSize(widthSpec);
            int h = MeasureSpec.getSize(heightSpec);
            if (mStretch) {
                setMeasuredDimension(w, h);
                return;
            }
            if (w * mAh > h * mAw) {
                w = h * mAw / mAh;
            } else {
                h = w * mAh / mAw;
            }
            setMeasuredDimension(w, h);
        }
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        requestWindowFeature(Window.FEATURE_NO_TITLE);
        getWindow().setFlags(WindowManager.LayoutParams.FLAG_FULLSCREEN, WindowManager.LayoutParams.FLAG_FULLSCREEN);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);

        FrameLayout root = new FrameLayout(this);
        root.setBackgroundColor(Color.BLACK);
        SharedPreferences prefs = getSharedPreferences(PREFS, MODE_PRIVATE);
        mSurface = new AspectSurfaceView(this, prefs.getBoolean(PREF_STRETCH, true));
        FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT, Gravity.CENTER);
        root.addView(mSurface, lp);

        if (prefs.getBoolean(PREF_DIAG, false)) {
            final TextView diag = new TextView(this);
            diag.setTextColor(Color.YELLOW);
            diag.setBackgroundColor(0x99000000);
            diag.setTextSize(11);
            diag.setPadding(8, 4, 8, 4);
            diag.setText("Eingabe-Diagnose: Stick oder Taste bewegen");
            root.addView(diag, new FrameLayout.LayoutParams(
                    FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT,
                    Gravity.TOP | Gravity.CENTER_HORIZONTAL));
            mInput.setListener(new InputMapper.Listener() {
                @Override
                public void onInputInfo(String text) {
                    diag.setText(text);
                }
            });
        }
        setContentView(root);
        mRoot = root;

        mSurface.getHolder().addCallback(this);
        mSurface.setFocusable(true);
        mSurface.setFocusableInTouchMode(true);
        mSurface.requestFocus();

        NativeBridge.setActivity(this);
        SoundBridge.init(this);
        setVolumeControlStream(android.media.AudioManager.STREAM_MUSIC);
        try {
            NativeBridge.setDiagnostics(prefs.getBoolean(PREF_DIAG, false));
        } catch (UnsatisfiedLinkError e) {
            // native part from an older build: runs without diagnostics
        }
        hideSystemUi();
        logInstallInfo();
        warnIfNativeOutdated();
        prepareDataAndStart();
    }

    private FrameLayout mRoot;
    private TextView mStatus;

    /** Copy the bundled game data from the APK to internal storage (first launch only), then start. */
    private void prepareDataAndStart() {
        final File dir = new File(getFilesDir(), "game");
        final File marker = new File(dir, ".data_version");
        if (marker.exists() && DATA_VERSION.equals(readSmall(marker))) {
            startGame(dir);
            return;
        }
        mStatus = new TextView(this);
        mStatus.setTextColor(Color.rgb(222, 184, 92));
        mStatus.setTextSize(16);
        mStatus.setGravity(Gravity.CENTER);
        mStatus.setText(R.string.unpacking);
        mRoot.addView(mStatus, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT, Gravity.CENTER));
        new Thread(new Runnable() {
            @Override
            public void run() {
                boolean ok = true;
                try {
                    if (!dir.isDirectory() && !dir.mkdirs()) throw new Exception("mkdir");
                    AssetManager am = getAssets();
                    byte[] buf = new byte[64 * 1024];
                    for (String name : GAME_FILES) {
                        InputStream in = am.open("game/" + name);
                        OutputStream out = new FileOutputStream(new File(dir, name));
                        int n;
                        while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
                        out.close();
                        in.close();
                    }
                    OutputStream m = new FileOutputStream(marker);
                    m.write(DATA_VERSION.getBytes("UTF-8"));
                    m.close();
                } catch (Exception e) {
                    ok = false;
                }
                final boolean success = ok;
                runOnUiThread(new Runnable() {
                    @Override
                    public void run() {
                        if (isFinishing()) return;
                        if (!success) {
                            mStatus.setText(R.string.unpack_failed);
                            return;
                        }
                        mRoot.removeView(mStatus);
                        mStatus = null;
                        startGame(dir);
                    }
                });
            }
        }).start();
    }

    private void startGame(File dir) {
        int fps = getSharedPreferences(PREFS, MODE_PRIVATE).getInt(PREF_FPS, 20);
        if (!NativeBridge.start(dir.getAbsolutePath(), NativeBridge.MODE_NATIVE, fps)) {
            Toast.makeText(this, R.string.start_failed, Toast.LENGTH_LONG).show();
            finish();
        }
    }

    /** Logcat (tag BREWIN): installed version and the icon resource the launcher gets. */
    private void logInstallInfo() {
        try {
            android.content.pm.PackageInfo pi = getPackageManager().getPackageInfo(getPackageName(), 0);
            int appIcon = getApplicationInfo().icon;
            int actIcon = getPackageManager().getActivityInfo(getComponentName(), 0).getIconResource();
            android.util.Log.i("BREWIN", "App " + pi.versionName + " (" + pi.versionCode + "), Icon App: "
                    + getResources().getResourceEntryName(appIcon) + ", Icon Start: "
                    + getResources().getResourceEntryName(actIcon));
        } catch (Exception e) {
            android.util.Log.i("BREWIN", "App-Info nicht lesbar: " + e);
        }
    }

    /** Shows a hint if the native library does not belong to this app build (stale build). */
    private void warnIfNativeOutdated() {
        String msg = null;
        try {
            int appVersion = getPackageManager().getPackageInfo(getPackageName(), 0).versionCode;
            int nv = NativeBridge.nativeVersion();
            if (nv != appVersion) msg = getString(R.string.native_outdated, nv, appVersion);
        } catch (UnsatisfiedLinkError e) {
            msg = getString(R.string.native_outdated_old);
        } catch (Exception e) {
            // version unknown: no hint
        }
        if (msg != null) Toast.makeText(this, msg, Toast.LENGTH_LONG).show();
    }

    private static String readSmall(File f) {
        try {
            InputStream in = new FileInputStream(f);
            byte[] b = new byte[32];
            int n = in.read(b);
            in.close();
            return n > 0 ? new String(b, 0, n, "UTF-8").trim() : "";
        } catch (Exception e) {
            return "";
        }
    }

    /** Android 9+ / 11+: draw behind the camera cutout and hide the system bars (kept in its own class for old Android versions). */
    static final class ModernUi {
        static void apply(Window w) {
            if (Build.VERSION.SDK_INT >= 28) {
                WindowManager.LayoutParams lp = w.getAttributes();
                lp.layoutInDisplayCutoutMode = Build.VERSION.SDK_INT >= 30
                        ? WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS
                        : WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
                w.setAttributes(lp);
            }
            if (Build.VERSION.SDK_INT >= 30) {
                w.setDecorFitsSystemWindows(false);
                WindowInsetsController c = w.getInsetsController();
                if (c != null) {
                    c.hide(WindowInsets.Type.systemBars());
                    c.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
                }
            }
        }
    }

    private void hideSystemUi() {
        if (Build.VERSION.SDK_INT >= 28) ModernUi.apply(getWindow());
        View decor = getWindow().getDecorView();
        if (Build.VERSION.SDK_INT >= 19) {
            decor.setSystemUiVisibility(View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                    | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                    | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                    | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                    | View.SYSTEM_UI_FLAG_FULLSCREEN
                    | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY);
        } else {
            decor.setSystemUiVisibility(View.SYSTEM_UI_FLAG_LOW_PROFILE);
        }
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) {
            hideSystemUi();
        } else {
            mInput.releaseAll();
        }
    }

    @Override
    protected void onPause() {
        super.onPause();
        mInput.releaseAll();
        NativeBridge.pause(true);
        SoundBridge.pauseAll(true);
    }

    @Override
    protected void onResume() {
        super.onResume();
        NativeBridge.pause(false);
        SoundBridge.pauseAll(false);
        hideSystemUi();
    }

    @Override
    protected void onDestroy() {
        NativeBridge.setActivity(null);
        super.onDestroy();
    }

    @Override
    public boolean dispatchKeyEvent(KeyEvent event) {
        if (mInput.onKey(event)) return true;
        return super.dispatchKeyEvent(event);
    }

    @Override
    public boolean dispatchGenericMotionEvent(MotionEvent event) {
        if (mInput.onMotion(event)) return true;
        return super.dispatchGenericMotionEvent(event);
    }

    @Override
    public void surfaceCreated(SurfaceHolder holder) {
        NativeBridge.setSurface(holder.getSurface());
    }

    @Override
    public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
        NativeBridge.setSurface(holder.getSurface());
    }

    @Override
    public void surfaceDestroyed(SurfaceHolder holder) {
        NativeBridge.setSurface(null);
    }
}
