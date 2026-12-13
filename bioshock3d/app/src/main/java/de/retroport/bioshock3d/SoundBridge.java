package de.retroport.bioshock3d;

import android.content.Context;
import android.content.res.AssetFileDescriptor;
import android.content.res.AssetManager;
import android.media.AudioManager;
import android.media.MediaPlayer;
import android.os.Handler;
import android.os.HandlerThread;
import android.util.Log;

/**
 * Plays the game's sounds. The native runtime identifies each sound by a hash and asks for
 * the matching pre-converted file in assets/snd (OGG for voice/effects, MIDI for music).
 * All MediaPlayer work runs on a dedicated audio thread so the game never waits for it.
 */
final class SoundBridge {
    private static final String TAG = "BREWSND";
    private static final int CHANNELS = 16;

    private static AssetManager sAssets;
    private static Handler sHandler;
    private static final MediaPlayer[] sPlayers = new MediaPlayer[CHANNELS];
    private static final boolean[] sResumeAfterPause = new boolean[CHANNELS];
    private static boolean sPaused;

    private SoundBridge() {
    }

    static synchronized void init(Context c) {
        if (sHandler != null) return;
        sAssets = c.getApplicationContext().getAssets();
        HandlerThread t = new HandlerThread("BrewAudio");
        t.start();
        sHandler = new Handler(t.getLooper());
    }

    /** BREW volume 0..100 -> MediaPlayer gain (slightly boosted curve) */
    private static float gain(int brewVolume) {
        float v = Math.max(0, Math.min(100, brewVolume)) / 100f;
        return (float) Math.sqrt(v);
    }

    private static void post(Runnable r) {
        Handler h = sHandler;
        if (h != null) h.post(r);
    }

    /** called from the native game thread */
    static void play(final int ch, final String name, final int volume) {
        if (ch < 0 || ch >= CHANNELS) return;
        post(new Runnable() {
            @Override
            public void run() {
                doPlay(ch, name, volume);
            }
        });
    }

    /** called from the native game thread */
    static void stop(final int ch) {
        if (ch < 0 || ch >= CHANNELS) return;
        post(new Runnable() {
            @Override
            public void run() {
                doStop(ch);
            }
        });
    }

    /** called from the native game thread */
    static void volume(final int ch, final int volume) {
        if (ch < 0 || ch >= CHANNELS) return;
        post(new Runnable() {
            @Override
            public void run() {
                MediaPlayer p = sPlayers[ch];
                float g = gain(volume);
                if (p != null) p.setVolume(g, g);
            }
        });
    }

    /** pause / resume everything together with the activity */
    static void pauseAll(final boolean pause) {
        post(new Runnable() {
            @Override
            public void run() {
                sPaused = pause;
                for (int i = 0; i < CHANNELS; i++) {
                    MediaPlayer p = sPlayers[i];
                    if (p == null) continue;
                    try {
                        if (pause) {
                            sResumeAfterPause[i] = p.isPlaying();
                            if (sResumeAfterPause[i]) p.pause();
                        } else if (sResumeAfterPause[i]) {
                            sResumeAfterPause[i] = false;
                            p.start();
                        }
                    } catch (Exception e) {
                        Log.w(TAG, "pause/resume failed: " + e);
                    }
                }
            }
        });
    }

    private static void doStop(int ch) {
        MediaPlayer p = sPlayers[ch];
        if (p == null) return;
        sPlayers[ch] = null;
        sResumeAfterPause[ch] = false;
        try {
            p.stop();
        } catch (Exception ignored) {
        }
        p.release();
    }

    private static void doPlay(final int ch, String name, int volume) {
        doStop(ch);
        AssetFileDescriptor afd = null;
        try {
            afd = sAssets.openFd("snd/" + name);
            MediaPlayer p = new MediaPlayer();
            p.setAudioStreamType(AudioManager.STREAM_MUSIC);
            p.setDataSource(afd.getFileDescriptor(), afd.getStartOffset(), afd.getLength());
            float g = gain(volume);
            p.setVolume(g, g);
            p.setOnCompletionListener(new MediaPlayer.OnCompletionListener() {
                @Override
                public void onCompletion(MediaPlayer mp) {
                    if (sPlayers[ch] == mp) sPlayers[ch] = null;
                    mp.release();
                }
            });
            p.prepare();
            sPlayers[ch] = p;
            if (sPaused) {
                sResumeAfterPause[ch] = true;
            } else {
                p.start();
            }
        } catch (Exception e) {
            Log.w(TAG, "cannot play " + name + ": " + e);
        } finally {
            if (afd != null) {
                try {
                    afd.close();
                } catch (Exception ignored) {
                }
            }
        }
    }
}
