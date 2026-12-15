package org.lanremote.framecheck;

import android.app.Activity;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.os.Bundle;
import android.os.SystemClock;
import android.util.Log;
import android.view.MotionEvent;
import android.view.View;

/** Continuous scrolling background with a touch-only response marker. */
public final class FrameCheck extends Activity {
    @Override public void onCreate(Bundle saved) {
        super.onCreate(saved);
        setContentView(new Pattern());
    }

    private final class Pattern extends View {
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private boolean white;
        private int count;
        private int serial;
        private long start;
        private float offset;
        private boolean right;

        Pattern() {
            super(FrameCheck.this);
            setKeepScreenOn(true);
        }

        @Override public boolean onTouchEvent(MotionEvent event) {
            if (event.getActionMasked() == MotionEvent.ACTION_DOWN) {
                white = !white;
                Log.i("LrFrameCheck", "down ms=" + SystemClock.uptimeMillis());
            }
            offset = event.getY();
            right = event.getRawX() > getResources().getDisplayMetrics().widthPixels * .5f;
            invalidate();
            return true;
        }

        @Override protected void onDraw(Canvas c) {
            int w = getWidth();
            int h = getHeight();
            long now = SystemClock.uptimeMillis();
            if (now - start >= 1000) {
                if (start != 0) Log.i("LrFrameCheck", "draws=" + count + " duration=" + (now - start));
                count = 0;
                start = now;
            }
            ++count;
            c.drawColor(0xff101927);
            float row = h / 12f;
            float travel = (now % 4000) * h / 4000f + offset;
            paint.setTextSize(row * .36f);
            for (int i = 0; i < 14; ++i) {
                float top = (travel + i * row) % (14 * row) - row;
                paint.setColor(0xff203453 + 0x00040402 * i);
                c.drawRoundRect(w*.035f, top, w*.965f, top + row*.92f, row*.15f, row*.15f, paint);
                paint.setColor(0xffe3f2ff);
                c.drawText("LanRemote   /   " + (i + 1) + "    滚动响应测试", w*.075f, top + row*.58f, paint);
            }
            // Side marker changes when a continuous drag crosses the middle of the screen.
            paint.setColor(right ? 0xffeeeeee : 0xff111111);
            c.drawRect(.015f*w,.39f*h,.07f*w,.61f*h,paint);
            // Every distinct source frame has a seven-bit code, independent of the touch marker.
            ++serial;
            for (int bit = 0; bit < 7; ++bit) {
                paint.setColor((serial & (1 << bit)) != 0 ? 0xffededed : 0xff101010);
                c.drawRect((.08f+bit*.02f)*w,.39f*h,(.10f+bit*.02f)*w,.61f*h,paint);
            }
            // Flat near-black swatch and a high-frequency line chart for compression/scale checks.
            paint.setColor(0xff202020);
            c.drawRect(.78f*w,.39f*h,.96f*w,.61f*h,paint);
            paint.setColor(0xffdddddd);
            for (int x = (int) (.87f*w); x < w*.95f; x += 8) {
                c.drawRect(x,.40f*h,x+4,.60f*h,paint);
            }
            // Guard colours never change with the background. Only a DOWN changes the centre.
            paint.setColor(0xff143df0);
            c.drawRect(.24f*w,.35f*h,.40f*w,.65f*h,paint);
            paint.setColor(white ? 0xffffffff : 0xff000000);
            c.drawRect(.40f*w,.35f*h,.60f*w,.65f*h,paint);
            paint.setColor(0xffffdf0c);
            c.drawRect(.60f*w,.35f*h,.76f*w,.65f*h,paint);
            postInvalidateOnAnimation();
        }
    }
}
