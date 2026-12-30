package com.reshade.android;

import android.app.Activity;
import android.app.Application;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Typeface;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.widget.FrameLayout;

import java.lang.ref.WeakReference;
import java.lang.reflect.Field;
import java.lang.reflect.InvocationHandler;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;
import java.util.Map;
import java.util.WeakHashMap;

/**
 * Java side of the ReShade Android overlay.
 *
 * The class is loaded from an embedded DEX file and its native methods are
 * registered by the native library before install() is called. It adds a small
 * floating button to the current activity and wraps the window callback so
 * three-finger swipes can toggle the ImGui menu without stealing normal game
 * touches. While the menu is open, touches are forwarded to the native ImGui
 * layer and consumed before the game sees them.
 */
public final class OverlayController {
    private static native boolean nativeToggleMenu();
    private static native boolean nativeIsMenuVisible();
    private static native void nativeTouch(int action, int pointerId, float nx, float ny);
    private static native void nativeClearTouches();

    private static final int ACTION_DOWN = 0;
    private static final int ACTION_UP = 1;
    private static final int ACTION_MOVE = 2;
    private static final int ACTION_CANCEL = 3;
    private static final int ACTION_POINTER_DOWN = 5;
    private static final int ACTION_POINTER_UP = 6;
    private static final String TAG = "ReShadeAndroid";

    private static boolean installed = false;
    private static Handler mainHandler = null;
    private static volatile boolean menuOpen = false;
    private static float density = 1.0f;

    private static WeakReference<Activity> attachedActivity = new WeakReference<Activity>(null);
    private static WeakReference<FrameLayout> buttonParent = new WeakReference<FrameLayout>(null);
    private static FloatingButton floatingButton = null;
    private static final Map<Window, Window.Callback> originalCallbacks = new WeakHashMap<Window, Window.Callback>();

    private static float gestureBaseX = 0.0f;
    private static float gestureBaseY = 0.0f;
    private static boolean multiTouchTracking = false;
    private static boolean swipeHandled = false;

    private OverlayController() {}

    /** Posted to the main thread by native code once the Application object exists. */
    public static void install(final Application app) {
        if (app == null) return;
        Looper mainLooper = Looper.getMainLooper();
        if (mainLooper == null) return;
        Handler handler = new Handler(mainLooper);
        handler.post(new Runnable() {
            @Override
            public void run() {
                installOnMain(app);
            }
        });
    }

    private static void installOnMain(Application app) {
        if (installed) return;
        installed = true;
        try {
            density = app.getResources().getDisplayMetrics().density;
            if (density <= 0.0f) density = 1.0f;
        } catch (Throwable ignored) {
            density = 1.0f;
        }

        mainHandler = new Handler(Looper.getMainLooper());
        app.registerActivityLifecycleCallbacks(new Application.ActivityLifecycleCallbacks() {
            @Override
            public void onActivityCreated(Activity activity, Bundle savedInstanceState) {}

            @Override
            public void onActivityStarted(Activity activity) {}

            @Override
            public void onActivityResumed(Activity activity) {
                attachToActivity(activity);
                syncMenuState();
            }

            @Override
            public void onActivityPaused(Activity activity) {}

            @Override
            public void onActivityStopped(Activity activity) {}

            @Override
            public void onActivitySaveInstanceState(Activity activity, Bundle outState) {}

            @Override
            public void onActivityDestroyed(Activity activity) {
                detachFromActivity(activity);
            }
        });

        Activity existing = findCurrentActivity();
        Log.i(TAG, "OverlayController installed, existingActivity=" + existing
                + " density=" + density);
        if (existing != null) attachToActivity(existing);

        mainHandler.postDelayed(new Runnable() {
            @Override
            public void run() {
                syncMenuState();
                if (mainHandler != null) mainHandler.postDelayed(this, 80);
            }
        }, 80);
    }

    private static void syncMenuState() {
        boolean nativeOpen;
        try {
            nativeOpen = nativeIsMenuVisible();
        } catch (Throwable t) {
            return;
        }
        if (nativeOpen != menuOpen) {
            menuOpen = nativeOpen;
            if (!menuOpen) nativeClearTouches();
            resetGesture();
        }
    }

    private static Activity findCurrentActivity() {
        // Best-effort for late injection (standalone .so loaded after the activity
        // already resumed). Standard Zygisk injection registers callbacks before
        // any activity is created, so this is only a fallback.
        try {
            Class<?> activityThreadClass = Class.forName("android.app.ActivityThread");
            Method current = activityThreadClass.getMethod("currentActivityThread");
            Object thread = current.invoke(null);
            if (thread == null) return null;
            Field activitiesField = activityThreadClass.getDeclaredField("mActivities");
            activitiesField.setAccessible(true);
            Object activities = activitiesField.get(thread);
            if (activities instanceof Map) {
                for (Object record : ((Map<?, ?>) activities).values()) {
                    if (record == null) continue;
                    try {
                        Field activityField = record.getClass().getDeclaredField("activity");
                        activityField.setAccessible(true);
                        Object activity = activityField.get(record);
                        if (activity instanceof Activity) return (Activity) activity;
                    } catch (Throwable ignored) {
                    }
                }
            }
        } catch (Throwable ignored) {
        }
        return null;
    }

    private static void attachToActivity(final Activity activity) {
        if (activity == null || activity.isFinishing() || activity.isDestroyed()) return;
        Activity previous = attachedActivity.get();
        if (previous == activity && floatingButton != null && floatingButton.getParent() != null) {
            return;
        }
        if (previous != null && previous != activity) {
            detachFromActivity(previous);
        }
        attachedActivity = new WeakReference<Activity>(activity);

        Window window = activity.getWindow();
        if (window != null) {
            Window.Callback original = window.getCallback();
            if (original != null && !isTouchProxy(original)) {
                originalCallbacks.put(window, original);
                TouchInvocationHandler invocationHandler = new TouchInvocationHandler(original, activity);
                try {
                    Window.Callback proxy = (Window.Callback) Proxy.newProxyInstance(
                            Window.Callback.class.getClassLoader(),
                            new Class<?>[] { Window.Callback.class },
                            invocationHandler);
                    window.setCallback(proxy);
                } catch (Throwable ignored) {
                }
            }
        }

        View contentView = activity.findViewById(android.R.id.content);
        if (contentView instanceof FrameLayout) {
            FrameLayout content = (FrameLayout) contentView;
            removeFloatingButton();
            FloatingButton button = new FloatingButton(activity);
            int size = Math.round(48.0f * density);
            int margin = Math.round(16.0f * density);
            FrameLayout.LayoutParams params = new FrameLayout.LayoutParams(size, size);
            params.gravity = Gravity.TOP | Gravity.END;
            params.topMargin = margin * 2;
            params.rightMargin = margin;
            try {
                content.addView(button, params);
                floatingButton = button;
                buttonParent = new WeakReference<FrameLayout>(content);
                Log.i(TAG, "OverlayController attached FX button to " + activity.getClass().getName());
            } catch (Throwable t) {
                Log.w(TAG, "OverlayController failed to add FX button", t);
            }
        }
    }

    private static void detachFromActivity(Activity activity) {
        if (activity == null) return;
        Activity attached = attachedActivity.get();
        if (attached == activity) {
            removeFloatingButton();
            attachedActivity = new WeakReference<Activity>(null);
        }
    }

    private static void removeFloatingButton() {
        FrameLayout parent = buttonParent.get();
        FloatingButton button = floatingButton;
        floatingButton = null;
        buttonParent = new WeakReference<FrameLayout>(null);
        if (button != null) {
            try {
                if (button.getParent() instanceof ViewGroup) {
                    ((ViewGroup) button.getParent()).removeView(button);
                } else if (parent != null) {
                    parent.removeView(button);
                }
            } catch (Throwable ignored) {
            }
        }
    }

    private static boolean isTouchProxy(Window.Callback callback) {
        if (!Proxy.isProxyClass(callback.getClass())) return false;
        InvocationHandler handler = Proxy.getInvocationHandler(callback);
        return handler instanceof TouchInvocationHandler;
    }

    private static boolean toggleMenuState() {
        boolean open;
        try {
            open = nativeToggleMenu();
        } catch (Throwable t) {
            Log.w(TAG, "OverlayController nativeToggleMenu failed", t);
            return menuOpen;
        }
        Log.i(TAG, "OverlayController toggled menu: open=" + open);
        menuOpen = open;
        if (!menuOpen) nativeClearTouches();
        return open;
    }

    private static void toggleMenuFromJava() {
        toggleMenuState();
        resetGesture();
    }

    private static void resetGesture() {
        multiTouchTracking = false;
        swipeHandled = false;
        gestureBaseX = 0.0f;
        gestureBaseY = 0.0f;
    }

    private static float screenWidth(Activity activity) {
        if (activity != null && activity.getWindow() != null) {
            View decor = activity.getWindow().getDecorView();
            if (decor != null && decor.getWidth() > 0) return decor.getWidth();
        }
        return 1.0f;
    }

    private static float screenHeight(Activity activity) {
        if (activity != null && activity.getWindow() != null) {
            View decor = activity.getWindow().getDecorView();
            if (decor != null && decor.getHeight() > 0) return decor.getHeight();
        }
        return 1.0f;
    }

    private static void forwardTouchToNative(MotionEvent ev, Activity activity) {
        int masked = ev.getActionMasked();
        int index = ev.getActionIndex();
        if (index < 0 || index >= ev.getPointerCount()) index = 0;

        if (masked == ACTION_DOWN || masked == ACTION_POINTER_DOWN) {
            nativeTouch(0, ev.getPointerId(index),
                    ev.getX(index) / screenWidth(activity),
                    ev.getY(index) / screenHeight(activity));
        } else if (masked == ACTION_MOVE) {
            // Feed the primary pointer to ImGui (mouse emulation).
            nativeTouch(2, ev.getPointerId(0),
                    ev.getX(0) / screenWidth(activity),
                    ev.getY(0) / screenHeight(activity));
        } else if (masked == ACTION_UP || masked == ACTION_POINTER_UP) {
            nativeTouch(1, ev.getPointerId(index),
                    ev.getX(index) / screenWidth(activity),
                    ev.getY(index) / screenHeight(activity));
        } else if (masked == ACTION_CANCEL) {
            nativeClearTouches();
        }
    }

    private static float pointerCentroidX(MotionEvent ev, int count) {
        float sum = 0.0f;
        for (int i = 0; i < count; ++i) sum += ev.getX(i);
        return sum / count;
    }

    private static float pointerCentroidY(MotionEvent ev, int count) {
        float sum = 0.0f;
        for (int i = 0; i < count; ++i) sum += ev.getY(i);
        return sum / count;
    }

    private static void sendCancelToGame(Window.Callback original, MotionEvent ev) {
        if (original == null) return;
        try {
            MotionEvent cancel = MotionEvent.obtain(
                    ev.getDownTime(), ev.getEventTime(), ACTION_CANCEL,
                    ev.getX(), ev.getY(), ev.getMetaState());
            original.dispatchTouchEvent(cancel);
            cancel.recycle();
        } catch (Throwable ignored) {
        }
    }

    private static boolean isTouchOnFloatingButton(Activity activity, MotionEvent ev) {
        FloatingButton button = floatingButton;
        if (button == null || button.getParent() == null || activity == null) return false;
        if (activity.getWindow() == null) return false;
        View decor = activity.getWindow().getDecorView();
        if (decor == null) return false;
        int[] buttonLoc = new int[2];
        int[] decorLoc = new int[2];
        try {
            button.getLocationOnScreen(buttonLoc);
            decor.getLocationOnScreen(decorLoc);
        } catch (Throwable ignored) {
            return false;
        }
        int index = ev.getActionIndex();
        if (index < 0 || index >= ev.getPointerCount()) index = 0;
        float sx = decorLoc[0] + ev.getX(index);
        float sy = decorLoc[1] + ev.getY(index);
        return sx >= buttonLoc[0] && sx < buttonLoc[0] + button.getWidth()
                && sy >= buttonLoc[1] && sy < buttonLoc[1] + button.getHeight();
    }

    /** Returns true when the event must not reach the game. */
    private static boolean interceptTouch(MotionEvent ev, Activity activity, Window.Callback original) {
        syncMenuState();
        int masked = ev.getActionMasked();
        int count = ev.getPointerCount();

        if (masked == ACTION_DOWN) {
            if (menuOpen) {
                forwardTouchToNative(ev, activity);
                return true;
            }
            resetGesture();
            return false;
        }

        if (!multiTouchTracking && count >= 3) {
            multiTouchTracking = true;
            swipeHandled = false;
            gestureBaseX = pointerCentroidX(ev, 3);
            gestureBaseY = pointerCentroidY(ev, 3);
            if (menuOpen) {
                // Drop any partial single-finger ImGui interaction before the
                // three-finger gesture closes the menu.
                nativeClearTouches();
            } else {
                sendCancelToGame(original, ev);
            }
            return true;
        }

        if (multiTouchTracking) {
            if (masked == ACTION_MOVE && count >= 3 && !swipeHandled) {
                float cx = pointerCentroidX(ev, 3);
                float cy = pointerCentroidY(ev, 3);
                float dx = cx - gestureBaseX;
                float dy = cy - gestureBaseY;
                float width = screenWidth(activity);
                float height = screenHeight(activity);
                float threshold = Math.max(48.0f * density, 0.08f * Math.min(width, height));
                if (Math.abs(dx) >= threshold || Math.abs(dy) >= threshold) {
                    swipeHandled = true;
                    // Toggle once per gesture; keep multiTouchTracking active so
                    // remaining MOVE/pointer events are swallowed until all
                    // pointers are lifted.
                    toggleMenuState();
                    // Consume the rest of this gesture so the game does not see
                    // a partial touch sequence.
                    return true;
                }
            }
            if (masked == ACTION_UP || masked == ACTION_CANCEL) {
                multiTouchTracking = false;
                swipeHandled = false;
            }
            return true;
        }

        if (menuOpen) {
            forwardTouchToNative(ev, activity);
            return true;
        }

        return false;
    }

    private static final class TouchInvocationHandler implements InvocationHandler {
        private final Window.Callback original;
        private final WeakReference<Activity> activityRef;
        private boolean buttonTouchActive = false;

        TouchInvocationHandler(Window.Callback original, Activity activity) {
            this.original = original;
            this.activityRef = new WeakReference<Activity>(activity);
        }

        private Object forwardToOriginal(Method method, Object[] args) throws Throwable {
            try {
                return method.invoke(original, args);
            } catch (InvocationTargetException e) {
                throw e.getCause();
            }
        }

        @Override
        public Object invoke(Object proxy, Method method, Object[] args) throws Throwable {
            if ("dispatchTouchEvent".equals(method.getName()) && args != null && args.length == 1
                    && args[0] instanceof MotionEvent) {
                MotionEvent ev = (MotionEvent) args[0];
                Activity activity = activityRef.get();
                try {
                    if (activity != null) {
                        int masked = ev.getActionMasked();
                        if (buttonTouchActive) {
                            if (masked == ACTION_UP || masked == ACTION_CANCEL) {
                                buttonTouchActive = false;
                            }
                            // The floating button is an Android View above the
                            // GL surface and must keep receiving its own touch
                            // stream even while the ImGui menu is open.
                            return forwardToOriginal(method, args);
                        }
                        if (masked == ACTION_DOWN && isTouchOnFloatingButton(activity, ev)) {
                            buttonTouchActive = true;
                            return forwardToOriginal(method, args);
                        }
                        if (interceptTouch(ev, activity, original)) {
                            return Boolean.TRUE;
                        }
                    }
                } catch (Throwable ignored) {
                }
            }
            return forwardToOriginal(method, args);
        }
    }

    private static final class FloatingButton extends View {
        private final Paint circlePaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint borderPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint textPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private boolean pressed = false;

        FloatingButton(Activity activity) {
            super(activity);
            setClickable(true);
            setFocusable(false);
            circlePaint.setColor(Color.argb(190, 16, 24, 38));
            borderPaint.setStyle(Paint.Style.STROKE);
            borderPaint.setStrokeWidth(Math.max(2.0f, 2.0f * density));
            borderPaint.setColor(Color.argb(220, 90, 190, 245));
            textPaint.setColor(Color.rgb(235, 247, 255));
            textPaint.setTextAlign(Paint.Align.CENTER);
            textPaint.setTypeface(Typeface.create(Typeface.DEFAULT, Typeface.BOLD));
            textPaint.setTextSize(15.0f * density);
            setContentDescription("ReShade menu");
        }

        @Override
        protected void onDraw(Canvas canvas) {
            super.onDraw(canvas);
            float cx = getWidth() * 0.5f;
            float cy = getHeight() * 0.5f;
            float radius = Math.min(cx, cy) - borderPaint.getStrokeWidth();
            int alpha = pressed ? 255 : 190;
            circlePaint.setAlpha(alpha);
            canvas.drawCircle(cx, cy, radius, circlePaint);
            canvas.drawCircle(cx, cy, radius, borderPaint);
            Paint.FontMetrics fm = textPaint.getFontMetrics();
            float baseline = cy - (fm.ascent + fm.descent) * 0.5f;
            canvas.drawText("FX", cx, baseline, textPaint);
        }

        @Override
        public boolean onTouchEvent(MotionEvent event) {
            switch (event.getActionMasked()) {
                case ACTION_DOWN:
                    pressed = true;
                    invalidate();
                    return true;
                case ACTION_MOVE: {
                    boolean inside = event.getX() >= 0.0f && event.getY() >= 0.0f
                            && event.getX() < getWidth() && event.getY() < getHeight();
                    if (inside != pressed) {
                        pressed = inside;
                        invalidate();
                    }
                    return true;
                }
                case ACTION_UP: {
                    boolean inside = event.getX() >= 0.0f && event.getY() >= 0.0f
                            && event.getX() < getWidth() && event.getY() < getHeight();
                    pressed = false;
                    invalidate();
                    if (inside) toggleMenuFromJava();
                    return true;
                }
                case ACTION_CANCEL:
                    pressed = false;
                    invalidate();
                    return true;
                default:
                    return super.onTouchEvent(event);
            }
        }
    }
}
