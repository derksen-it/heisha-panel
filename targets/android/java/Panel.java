package org.heisha.panel;

import android.app.Activity;
import android.content.Intent;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Rect;
import android.os.Build;
import android.os.Bundle;
import android.view.MotionEvent;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import java.io.File;

public final class Panel extends Activity {
    static { System.loadLibrary("panel"); }
    private static native int init(String settings);
    private static native boolean render(Bitmap bitmap);
    private static native void touch(int x, int y, boolean pressed, boolean cancel);
    static native boolean start();
    static native void stop();
    static native byte[] screenshot();
    private PanelView panel;

    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        int size = init(new File(getFilesDir(), "settings.conf").getPath());
        if (size == 0) throw new IllegalStateException("Panel initialization failed");
        panel = new PanelView(size);
        setContentView(panel);
        startForegroundService(new Intent(this, PanelService.class));
    }

    @SuppressWarnings("deprecation")
    @Override public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused);
        if (!focused) return;
        if (Build.VERSION.SDK_INT >= 30) {
            WindowInsetsController bars = getWindow().getInsetsController();
            bars.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            bars.hide(WindowInsets.Type.systemBars());
        } else {
            getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY |
                View.SYSTEM_UI_FLAG_FULLSCREEN | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION);
        }
    }

    @Override protected void onResume() {
        super.onResume();
        panel.postOnAnimation(panel);
    }

    @Override protected void onPause() {
        panel.removeCallbacks(panel);
        panel.cancelTouch();
        super.onPause();
    }

    private final class PanelView extends View implements Runnable {
        private final Bitmap bitmap;
        private final Paint paint = new Paint(Paint.FILTER_BITMAP_FLAG);
        private final Rect square = new Rect();
        private int finger = -1;

        PanelView(int size) {
            super(Panel.this);
            bitmap = Bitmap.createBitmap(size, size, Bitmap.Config.RGB_565);
            setBackgroundColor(Color.BLACK);
        }

        @Override protected void onSizeChanged(int w, int h, int oldW, int oldH) {
            cancelTouch();
            int side = Math.min(w, h);
            int x = (w - side) / 2, y = (h - side) / 2;
            square.set(x, y, x + side, y + side);
        }

        @Override public void run() {
            if (render(bitmap)) invalidate();
            postOnAnimation(this);
        }

        @Override protected void onDraw(Canvas canvas) {
            canvas.drawBitmap(bitmap, null, square, paint);
        }

        void cancelTouch() {
            if (finger != -1) touch(0, 0, false, true);
            finger = -1;
        }

        @Override public boolean onTouchEvent(MotionEvent event) {
            int action = event.getActionMasked();
            if (action == MotionEvent.ACTION_CANCEL) {
                cancelTouch();
                return true;
            }
            if (action == MotionEvent.ACTION_DOWN) {
                if (!square.contains((int)event.getX(), (int)event.getY())) return false;
                finger = event.getPointerId(0);
            }
            int i = event.findPointerIndex(finger);
            if (i < 0 || (action != MotionEvent.ACTION_MOVE && event.getActionIndex() != i)) return true;
            boolean up = action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_POINTER_UP;
            float scale = (float)bitmap.getWidth() / square.width();
            int x = (int)((event.getX(i) - square.left) * scale);
            int y = (int)((event.getY(i) - square.top) * scale);
            if (x < 0 || y < 0 || x >= bitmap.getWidth() || y >= bitmap.getHeight()) {
                cancelTouch();
            } else {
                touch(x, y, !up, false);
                if (up) finger = -1;
            }
            return true;
        }
    }
}
