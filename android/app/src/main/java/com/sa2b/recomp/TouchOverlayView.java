package com.sa2b.recomp;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.RectF;
import android.view.MotionEvent;
import android.view.View;

public class TouchOverlayView extends View {
    // Exact bit masks from extern/aurora/include/dolphin/pad.h
    private static final int PAD_BUTTON_LEFT = 0x0001;
    private static final int PAD_BUTTON_RIGHT = 0x0002;
    private static final int PAD_BUTTON_DOWN = 0x0004;
    private static final int PAD_BUTTON_UP = 0x0008;
    private static final int PAD_TRIGGER_Z = 0x0010;
    private static final int PAD_TRIGGER_R = 0x0020;
    private static final int PAD_TRIGGER_L = 0x0040;
    private static final int PAD_BUTTON_A = 0x0100;
    private static final int PAD_BUTTON_B = 0x0200;
    private static final int PAD_BUTTON_X = 0x0400;
    private static final int PAD_BUTTON_Y = 0x0800;
    private static final int PAD_BUTTON_START = 0x1000;

    private static native void nativeSetTouchState(
            int buttons, int stickX, int stickY, int cStickX, int cStickY, int triggerL, int triggerR);
    private static native void nativeToggleMenu();

    private final Paint fillPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint strokePaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint textPaint = new Paint(Paint.ANTI_ALIAS_FLAG);

    private boolean controlsVisible = true;
    private int lastButtons;
    private int lastStickX, lastStickY, lastCStickX, lastCStickY, lastTrigL, lastTrigR;

    private int stickPointerId = -1;
    private int cStickPointerId = -1;
    private float stickKnobX, stickKnobY;
    private float cStickKnobX, cStickKnobY;

    // Layout geometry (updated in onSizeChanged)
    private float stickCx, stickCy, stickR;
    private float cStickCx, cStickCy, cStickR;
    private float btnACx, btnACy, btnAR;
    private float btnBCx, btnBCy, btnBR;
    private float btnXCx, btnXCy, btnXR;
    private float btnYCx, btnYCy, btnYR;
    private float dpadCx, dpadCy, dpadR;
    private final RectF rectL = new RectF();
    private final RectF rectR = new RectF();
    private final RectF rectZ = new RectF();
    private final RectF rectStart = new RectF();
    private final RectF rectMenu = new RectF();

    public TouchOverlayView(Context context) {
        super(context);
        strokePaint.setStyle(Paint.Style.STROKE);
        strokePaint.setStrokeWidth(3f);
        strokePaint.setColor(Color.argb(170, 64, 216, 255));  // SA2B cyan trim
        textPaint.setColor(Color.argb(225, 235, 245, 255));
        textPaint.setTextAlign(Paint.Align.CENTER);
        textPaint.setFakeBoldText(true);
    }

    public void setControlsVisible(boolean visible) {
        this.controlsVisible = visible;
        if (!visible) {
            stickPointerId = -1;
            cStickPointerId = -1;
            stickKnobX = stickCx;
            stickKnobY = stickCy;
            cStickKnobX = cStickCx;
            cStickKnobY = cStickCy;
            pushState(0, 0, 0, 0, 0, 0, 0);
        }
        invalidate();
    }

    @Override
    protected void onSizeChanged(int w, int h, int oldw, int oldh) {
        super.onSizeChanged(w, h, oldw, oldh);
        float d = getResources().getDisplayMetrics().density;
        float unit = Math.min(w, h);

        stickR = unit * 0.145f;
        stickCx = unit * 0.22f;
        stickCy = h - unit * 0.24f;
        stickKnobX = stickCx;
        stickKnobY = stickCy;

        dpadR = unit * 0.09f;
        dpadCx = unit * 0.22f;
        dpadCy = h - unit * 0.56f;

        btnAR = unit * 0.082f;
        btnACx = w - unit * 0.24f;
        btnACy = h - unit * 0.28f;

        btnBR = unit * 0.060f;
        btnBCx = btnACx - unit * 0.145f;
        btnBCy = btnACy + unit * 0.055f;

        btnXR = unit * 0.058f;
        btnXCx = btnACx + unit * 0.140f;
        btnXCy = btnACy - unit * 0.045f;

        btnYR = unit * 0.058f;
        btnYCx = btnACx - unit * 0.015f;
        btnYCy = btnACy - unit * 0.145f;

        cStickR = unit * 0.092f;
        cStickCx = w - unit * 0.56f;
        cStickCy = h - unit * 0.17f;
        cStickKnobX = cStickCx;
        cStickKnobY = cStickCy;

        float sw = unit * 0.18f;
        float sh = unit * 0.09f;
        rectL.set(unit * 0.05f, unit * 0.05f, unit * 0.05f + sw, unit * 0.05f + sh);
        rectR.set(w - unit * 0.05f - sw, unit * 0.05f, w - unit * 0.05f, unit * 0.05f + sh);
        rectZ.set(rectR.left - sw * 0.72f, unit * 0.05f, rectR.left - unit * 0.02f, unit * 0.05f + sh * 0.85f);

        float mid = w * 0.5f;
        rectStart.set(mid + 6 * d, unit * 0.04f, mid + 80 * d, unit * 0.04f + 34 * d);
        rectMenu.set(mid - 80 * d, unit * 0.04f, mid - 6 * d, unit * 0.04f + 34 * d);
        textPaint.setTextSize(13 * d);
    }

    private void drawCircleBtn(Canvas c, float cx, float cy, float r, int rgb, String label, boolean active) {
        int alpha = active ? 190 : 92;
        fillPaint.setColor(Color.argb(alpha, Color.red(rgb), Color.green(rgb), Color.blue(rgb)));
        c.drawCircle(cx, cy, r, fillPaint);
        c.drawCircle(cx, cy, r, strokePaint);
        c.drawText(label, cx, cy - (textPaint.descent() + textPaint.ascent()) * 0.5f, textPaint);
    }

    private void drawRectBtn(Canvas c, RectF r, String label, boolean active) {
        fillPaint.setColor(active ? Color.argb(190, 30, 144, 255) : Color.argb(105, 16, 36, 98));
        c.drawRoundRect(r, 14f, 14f, fillPaint);
        c.drawRoundRect(r, 14f, 14f, strokePaint);
        c.drawText(label, r.centerX(), r.centerY() - (textPaint.descent() + textPaint.ascent()) * 0.5f, textPaint);
    }

    @Override
    protected void onDraw(Canvas canvas) {
        super.onDraw(canvas);
        // MENU pill stays visible even when virtual controls are Auto-hidden / Off.
        drawRectBtn(canvas, rectMenu, "MENU", false);
        if (!controlsVisible) return;

        // Main analog stick
        fillPaint.setColor(Color.argb(72, 16, 38, 102));
        canvas.drawCircle(stickCx, stickCy, stickR, fillPaint);
        canvas.drawCircle(stickCx, stickCy, stickR, strokePaint);
        fillPaint.setColor(Color.argb(155, 110, 210, 255));
        canvas.drawCircle(stickKnobX, stickKnobY, stickR * 0.42f, fillPaint);

        // C-stick
        fillPaint.setColor(Color.argb(65, 255, 215, 50));
        canvas.drawCircle(cStickCx, cStickCy, cStickR, fillPaint);
        canvas.drawCircle(cStickCx, cStickCy, cStickR, strokePaint);
        fillPaint.setColor(Color.argb(165, 255, 220, 65));
        canvas.drawCircle(cStickKnobX, cStickKnobY, cStickR * 0.46f, fillPaint);

        // D-pad
        drawCircleBtn(canvas, dpadCx, dpadCy - dpadR * 0.65f, dpadR * 0.36f, Color.rgb(34, 68, 155), "U",
                (lastButtons & PAD_BUTTON_UP) != 0);
        drawCircleBtn(canvas, dpadCx, dpadCy + dpadR * 0.65f, dpadR * 0.36f, Color.rgb(34, 68, 155), "D",
                (lastButtons & PAD_BUTTON_DOWN) != 0);
        drawCircleBtn(canvas, dpadCx - dpadR * 0.65f, dpadCy, dpadR * 0.36f, Color.rgb(34, 68, 155), "L",
                (lastButtons & PAD_BUTTON_LEFT) != 0);
        drawCircleBtn(canvas, dpadCx + dpadR * 0.65f, dpadCy, dpadR * 0.36f, Color.rgb(34, 68, 155), "R",
                (lastButtons & PAD_BUTTON_RIGHT) != 0);

        // GameCube face buttons
        drawCircleBtn(canvas, btnACx, btnACy, btnAR, Color.rgb(36, 190, 110), "A", (lastButtons & PAD_BUTTON_A) != 0);
        drawCircleBtn(canvas, btnBCx, btnBCy, btnBR, Color.rgb(220, 65, 65), "B", (lastButtons & PAD_BUTTON_B) != 0);
        drawCircleBtn(canvas, btnXCx, btnXCy, btnXR, Color.rgb(48, 86, 178), "X", (lastButtons & PAD_BUTTON_X) != 0);
        drawCircleBtn(canvas, btnYCx, btnYCy, btnYR, Color.rgb(48, 86, 178), "Y", (lastButtons & PAD_BUTTON_Y) != 0);

        // Shoulders & Start
        drawRectBtn(canvas, rectL, "L", (lastButtons & PAD_TRIGGER_L) != 0);
        drawRectBtn(canvas, rectR, "R", (lastButtons & PAD_TRIGGER_R) != 0);
        drawRectBtn(canvas, rectZ, "Z", (lastButtons & PAD_TRIGGER_Z) != 0);
        drawRectBtn(canvas, rectStart, "START", (lastButtons & PAD_BUTTON_START) != 0);
    }

    private boolean hitCircle(float x, float y, float cx, float cy, float r) {
        float dx = x - cx, dy = y - cy;
        return dx * dx + dy * dy <= r * r;
    }

    private void mapStick(float dx, float dy, float maxR, float[] outKnob, int[] outAxis) {
        float dist = (float) Math.hypot(dx, dy);
        float knobX = dx, knobY = dy;
        if (dist > maxR && dist > 0f) {
            knobX = dx * maxR / dist;
            knobY = dy * maxR / dist;
        }
        outKnob[0] = knobX;
        outKnob[1] = knobY;

        float effR = maxR * 1.2f;
        float normX = dx / effR;
        float normY = -dy / effR;  // GameCube Y+ is UP
        float normDist = (float) Math.hypot(normX, normY);
        final float deadzone = 0.14f;
        if (normDist <= deadzone || normDist == 0f) {
            outAxis[0] = 0;
            outAxis[1] = 0;
            return;
        }
        float scaled = Math.min(1f, (normDist - deadzone) / (1f - deadzone));
        float curved = (float) Math.pow(scaled, 1.8f);
        float scale = (curved / normDist) * 100f;
        outAxis[0] = Math.round(normX * scale);
        outAxis[1] = Math.round(normY * scale);
    }

    private void pushState(int buttons, int sx, int sy, int cx, int cy, int tl, int tr) {
        if (buttons != lastButtons || sx != lastStickX || sy != lastStickY
                || cx != lastCStickX || cy != lastCStickY || tl != lastTrigL || tr != lastTrigR) {
            lastButtons = buttons;
            lastStickX = sx;
            lastStickY = sy;
            lastCStickX = cx;
            lastCStickY = cy;
            lastTrigL = tl;
            lastTrigR = tr;
            nativeSetTouchState(buttons, sx, sy, cx, cy, tl, tr);
            invalidate();
        }
    }

    @Override
    public boolean onTouchEvent(MotionEvent ev) {
        int action = ev.getActionMasked();
        int idx = ev.getActionIndex();
        int pid = ev.getPointerId(idx);

        if (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_POINTER_DOWN) {
            float x = ev.getX(idx), y = ev.getY(idx);
            if (rectMenu.contains(x, y)) {
                nativeToggleMenu();
                return true;
            }
            if (!controlsVisible) return false;
            if (stickPointerId == -1 && hitCircle(x, y, stickCx, stickCy, stickR * 1.45f)) {
                stickPointerId = pid;
            } else if (cStickPointerId == -1 && hitCircle(x, y, cStickCx, cStickCy, cStickR * 1.45f)) {
                cStickPointerId = pid;
            }
        }

        if (!controlsVisible) return false;

        if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_POINTER_UP || action == MotionEvent.ACTION_CANCEL) {
            if (action == MotionEvent.ACTION_CANCEL) {
                stickPointerId = -1;
                cStickPointerId = -1;
            } else {
                if (pid == stickPointerId) stickPointerId = -1;
                if (pid == cStickPointerId) cStickPointerId = -1;
            }
        }

        int buttons = 0, sx = 0, sy = 0, cx = 0, cy = 0, tl = 0, tr = 0;
        stickKnobX = stickCx;
        stickKnobY = stickCy;
        cStickKnobX = cStickCx;
        cStickKnobY = cStickCy;

        int skipIdx = (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_POINTER_UP) ? idx : -1;
        if (action == MotionEvent.ACTION_CANCEL) {
            pushState(0, 0, 0, 0, 0, 0, 0);
            return true;
        }

        for (int i = 0; i < ev.getPointerCount(); i++) {
            if (i == skipIdx) continue;
            int id = ev.getPointerId(i);
            float x = ev.getX(i), y = ev.getY(i);

            if (id == stickPointerId) {
                float[] knob = new float[2];
                int[] axis = new int[2];
                mapStick(x - stickCx, y - stickCy, stickR, knob, axis);
                stickKnobX = stickCx + knob[0];
                stickKnobY = stickCy + knob[1];
                sx = axis[0];
                sy = axis[1];
                continue;
            }
            if (id == cStickPointerId) {
                float[] knob = new float[2];
                int[] axis = new int[2];
                mapStick(x - cStickCx, y - cStickCy, cStickR, knob, axis);
                cStickKnobX = cStickCx + knob[0];
                cStickKnobY = cStickCy + knob[1];
                cx = axis[0];
                cy = axis[1];
                continue;
            }

            if (hitCircle(x, y, btnACx, btnACy, btnAR * 1.35f)) buttons |= PAD_BUTTON_A;
            if (hitCircle(x, y, btnBCx, btnBCy, btnBR * 1.35f)) buttons |= PAD_BUTTON_B;
            if (hitCircle(x, y, btnXCx, btnXCy, btnXR * 1.35f)) buttons |= PAD_BUTTON_X;
            if (hitCircle(x, y, btnYCx, btnYCy, btnYR * 1.35f)) buttons |= PAD_BUTTON_Y;

            if (hitCircle(x, y, dpadCx, dpadCy - dpadR * 0.65f, dpadR * 0.55f)) buttons |= PAD_BUTTON_UP;
            if (hitCircle(x, y, dpadCx, dpadCy + dpadR * 0.65f, dpadR * 0.55f)) buttons |= PAD_BUTTON_DOWN;
            if (hitCircle(x, y, dpadCx - dpadR * 0.65f, dpadCy, dpadR * 0.55f)) buttons |= PAD_BUTTON_LEFT;
            if (hitCircle(x, y, dpadCx + dpadR * 0.65f, dpadCy, dpadR * 0.55f)) buttons |= PAD_BUTTON_RIGHT;

            if (rectL.contains(x, y)) {
                buttons |= PAD_TRIGGER_L;
                tl = 255;
            }
            if (rectR.contains(x, y)) {
                buttons |= PAD_TRIGGER_R;
                tr = 255;
            }
            if (rectZ.contains(x, y)) buttons |= PAD_TRIGGER_Z;
            if (rectStart.contains(x, y)) buttons |= PAD_BUTTON_START;
        }

        pushState(buttons, sx, sy, cx, cy, tl, tr);
        return true;
    }
}
