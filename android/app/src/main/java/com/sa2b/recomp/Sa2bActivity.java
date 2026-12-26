package com.sa2b.recomp;

import android.content.Context;
import android.content.res.AssetFileDescriptor;
import android.graphics.Color;
import android.hardware.input.InputManager;
import android.os.Build;
import android.os.Bundle;
import android.view.InputDevice;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowManager;
import dev.encounter.aurora.AuroraSurface;
import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileNotFoundException;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.Locale;
import org.libsdl.app.SDLActivity;
import org.libsdl.app.SDLSurface;

public class Sa2bActivity extends SDLActivity implements InputManager.InputDeviceListener {
    private static native void nativeSetDiscProgress(int percent, String message);
    private static native void nativeBackPressed();

    private TouchOverlayView touchOverlay;
    private InputManager inputManager;
    private volatile boolean stopping;
    private boolean gameplayActive;
    private int touchMode;  // 0 = Auto, 1 = On, 2 = Off

    @Override
    protected String[] getLibraries() {
        return new String[] { "main" };
    }

    @Override
    protected SDLSurface createSDLSurface(Context context) {
        return new AuroraSurface(context);
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        // SA2B midnight blue background so there is no white flash before Vulkan draws frame 1.
        getWindow().getDecorView().setBackgroundColor(Color.parseColor("#03030A"));
        inputManager = (InputManager) getSystemService(Context.INPUT_SERVICE);
        if (inputManager != null) {
            inputManager.registerInputDeviceListener(this, null);
        }
        if (!mBrokenLibraries) {
            touchOverlay = new TouchOverlayView(this);
            touchOverlay.setVisibility(View.GONE);
            addContentView(touchOverlay, new ViewGroup.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.MATCH_PARENT));
        }
        immersive();
    }

    @Override
    public void onBackPressed() {
        if (!mBrokenLibraries) {
            nativeBackPressed();
        } else {
            super.onBackPressed();
        }
    }

    private void immersive() {
        getWindow().getDecorView().setSystemUiVisibility(
                View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                        | View.SYSTEM_UI_FLAG_FULLSCREEN
                        | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                        | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                        | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                        | View.SYSTEM_UI_FLAG_LAYOUT_STABLE);
        if (Build.VERSION.SDK_INT >= 28) {
            WindowManager.LayoutParams params = getWindow().getAttributes();
            params.layoutInDisplayCutoutMode =
                    WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
            getWindow().setAttributes(params);
        }
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) immersive();
    }

    public String getExternalFilesPath() {
        File dir = getExternalFilesDir(null);
        return (dir != null ? dir : getFilesDir()).getAbsolutePath();
    }

    // Called on the native launcher's worker thread. Progress updates go straight into the
    // authentic SA2B Vulkan disc-art Setup screen via nativeSetDiscProgress().
    public String prepareBundledDisc() {
        final String expected;
        final long length;
        try (AssetFileDescriptor asset = getAssets().openFd("game.iso")) {
            length = asset.getLength();
        } catch (FileNotFoundException absent) {
            return null;
        } catch (IOException error) {
            throw new IllegalStateException("Cannot open bundled disc", error);
        }
        try (BufferedReader reader = new BufferedReader(new InputStreamReader(
                getAssets().open("game.iso.sha256"), StandardCharsets.US_ASCII))) {
            expected = reader.readLine();
            if (expected == null || !expected.matches("[0-9a-f]{64}") || length <= 0) {
                throw new IOException("Invalid bundled disc metadata");
            }
        } catch (IOException error) {
            throw new IllegalStateException("Cannot read bundled disc checksum", error);
        }

        File directory = new File(getExternalFilesPath());
        directory.mkdirs();
        File disc = new File(directory, "bundled-game.iso");
        File marker = new File(directory, "bundled-game.iso.sha256");
        try {
            if (disc.isFile() && disc.length() == length && marker.isFile()) {
                try (BufferedReader reader = new BufferedReader(new InputStreamReader(
                        new FileInputStream(marker), StandardCharsets.US_ASCII))) {
                    if (expected.equals(reader.readLine())) {
                        nativeSetDiscProgress(100, "Ready");
                        return disc.getAbsolutePath();
                    }
                }
            }
        } catch (IOException ignored) {
            // Re-extract below.
        }

        File temporary = new File(directory, "bundled-game.iso.tmp");
        if (temporary.exists() && !temporary.delete()) {
            throw new IllegalStateException("Cannot remove partial disc extraction");
        }
        if (directory.getUsableSpace() < length + 16L * 1024 * 1024) {
            throw new IllegalStateException("Not enough free space to unpack bundled disc");
        }

        nativeSetDiscProgress(0, "Unpacking bundled disc image...");
        try {
            MessageDigest digest = MessageDigest.getInstance("SHA-256");
            long copied = 0;
            int lastPercent = -1;
            try (InputStream in = getAssets().open("game.iso");
                 FileOutputStream out = new FileOutputStream(temporary)) {
                byte[] buf = new byte[1024 * 1024];
                int n;
                while ((n = in.read(buf)) != -1) {
                    if (stopping) throw new IOException("Stopped during disc preparation");
                    out.write(buf, 0, n);
                    digest.update(buf, 0, n);
                    copied += n;
                    int percent = (int) (copied * 100L / length);
                    if (percent != lastPercent) {
                        lastPercent = percent;
                        nativeSetDiscProgress(percent, "Unpacking bundled disc image...");
                    }
                }
                out.getFD().sync();
            }
            nativeSetDiscProgress(100, "Verifying disc image...");
            StringBuilder actual = new StringBuilder();
            for (byte b : digest.digest()) {
                actual.append(String.format(Locale.ROOT, "%02x", b & 0xFF));
            }
            if (copied != length || !actual.toString().equals(expected)) {
                throw new IOException("Bundled disc SHA-256 mismatch");
            }
            if (!temporary.renameTo(disc)) {
                throw new IOException("Cannot finalize bundled disc");
            }
            try (FileOutputStream out = new FileOutputStream(marker)) {
                out.write(expected.getBytes(StandardCharsets.US_ASCII));
                out.getFD().sync();
            }
            return disc.getAbsolutePath();
        } catch (Exception error) {
            throw new IllegalStateException("Failed to unpack bundled disc", error);
        } finally {
            temporary.delete();
        }
    }

    public void setTouchOverlayState(boolean active, int mode) {
        gameplayActive = active;
        touchMode = mode;
        runOnUiThread(() -> {
            if (touchOverlay == null) return;
            touchOverlay.setVisibility(active ? View.VISIBLE : View.GONE);
            if (active) {
                applyTouchVisibility();
                immersive();
            } else {
                touchOverlay.setControlsVisible(false);
            }
        });
    }

    private boolean hasPhysicalGamepad() {
        for (int id : InputDevice.getDeviceIds()) {
            InputDevice dev = InputDevice.getDevice(id);
            if (dev == null || dev.isVirtual()) continue;
            int src = dev.getSources();
            if ((src & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD) {
                return true;
            }
        }
        return false;
    }

    private void applyTouchVisibility() {
        if (touchOverlay == null) return;
        boolean show = (touchMode == 1) || (touchMode == 0 && !hasPhysicalGamepad());
        touchOverlay.setControlsVisible(show);
    }

    @Override
    public void onInputDeviceAdded(int deviceId) {
        if (gameplayActive && touchMode == 0) runOnUiThread(this::applyTouchVisibility);
    }

    @Override
    public void onInputDeviceRemoved(int deviceId) {
        if (gameplayActive && touchMode == 0) runOnUiThread(this::applyTouchVisibility);
    }

    @Override
    public void onInputDeviceChanged(int deviceId) {
        if (gameplayActive && touchMode == 0) runOnUiThread(this::applyTouchVisibility);
    }

    @Override
    protected void onDestroy() {
        stopping = true;
        if (inputManager != null) {
            inputManager.unregisterInputDeviceListener(this);
        }
        super.onDestroy();
    }
}
