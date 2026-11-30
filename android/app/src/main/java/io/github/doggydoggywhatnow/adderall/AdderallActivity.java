package io.github.doggydoggywhatnow.adderall;

import android.graphics.Rect;
import android.os.Build;
import android.os.Bundle;
import android.view.View;
import android.view.WindowInsets;

import org.libsdl.app.SDLActivity;

/**
 * SDL's SDLActivity loads libSDL3.so and libmain.so (the C program) and runs
 * its main(); everything else is C. The one thing the C side cannot find out by
 * itself is how tall the on-screen keyboard is, so this reports it, and the
 * program keeps its pop-ups above the keyboard.
 */
public class AdderallActivity extends SDLActivity {
    /** Implemented in src/android.c. */
    public static native void nativeKeyboardHeight(int pixels);

    private int lastReported = -1;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        // Insets are handed down from the window to the layout SDL put its surface in. Watching them
        // on the way past (and passing them on untouched) gives the keyboard's height as it rises.
        if (mLayout != null) {
            mLayout.setOnApplyWindowInsetsListener((v, insets) -> {
                report(insets);
                return v.onApplyWindowInsets(insets);
            });
        }
        // Older Androids do not always send insets for the keyboard, but the visible area changes.
        getWindow().getDecorView().getViewTreeObserver().addOnGlobalLayoutListener(() -> report(null));
    }

    private void report(WindowInsets insets) {
        final View root = getWindow().getDecorView();
        int height = 0;
        if (Build.VERSION.SDK_INT >= 30) {
            WindowInsets wi = insets != null ? insets : root.getRootWindowInsets();
            if (wi != null && wi.isVisible(WindowInsets.Type.ime())) {
                height = wi.getInsets(WindowInsets.Type.ime()).bottom;
            }
        }
        if (height <= 0) {
            // The part of the window that is not covered, compared with the whole window. A strip of
            // under a fifth of the screen is a navigation bar, not a keyboard.
            Rect visible = new Rect();
            root.getWindowVisibleDisplayFrame(visible);
            final int total = root.getRootView().getHeight();
            final int covered = total - visible.bottom;
            if (total > 0 && covered > total / 5) {
                height = covered;
            }
        }
        if (height != lastReported) {
            lastReported = height;
            try {
                nativeKeyboardHeight(height);
            } catch (UnsatisfiedLinkError e) {
                // the C library is not loaded yet; the next change reports it
                lastReported = -1;
            }
        }
    }
}
