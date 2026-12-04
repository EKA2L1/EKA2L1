/*
 * Copyright 2012 Kulikov Dmitriy
 * Copyright 2017-2018 Nikita Shakarun
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

package com.github.eka2l1.emu.overlay;

import android.content.Context;
import android.content.res.Configuration;
import android.content.res.Resources;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.PointF;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.graphics.drawable.Drawable;
import android.util.Log;
import android.util.TypedValue;
import android.view.View;

import androidx.annotation.NonNull;
import androidx.appcompat.content.res.AppCompatResources;
import com.github.eka2l1.R;

import com.github.eka2l1.emu.Emulator;
import com.github.eka2l1.emu.Keycode;

import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;


public class VirtualKeyboard implements Overlay, Runnable {

    private static final String TAG = VirtualKeyboard.class.getName();
    private static final String ARROW_LEFT = "\u2190";
    private static final String ARROW_UP = "\u2191";
    private static final String ARROW_RIGHT = "\u2192";
    private static final String ARROW_DOWN = "\u2193";
    private static final String ARROW_UP_LEFT = "\u2196";
    private static final String ARROW_UP_RIGHT = "\u2197";
    private static final String ARROW_DOWN_LEFT = "\u2199";
    private static final String ARROW_DOWN_RIGHT = "\u2198";

    public interface LayoutListener {
        void layoutChanged(VirtualKeyboard vk);
    }

    // Keys that act on the emulator instead of the guest, run when released over the key.
    public interface HostKeyListener {
        void hostKeyReleased(int keyCode);
    }

    protected class VirtualKey {

        private RectF rect;
        private int keyCode, secondKeyCode;
        private final String label;
        private boolean selected;
        private boolean visible;
        private boolean opaque = true;
        private int corners = 0;
        private Drawable icon;
        private int iconColor;

        VirtualKey(int keyCode, String label) {
            this.keyCode = keyCode;
            this.label = label;
            this.visible = true;
            rect = new RectF();
        }

        VirtualKey(int keyCode, int secondKeyCode, String label) {
            this(keyCode, label);
            this.secondKeyCode = secondKeyCode;
        }

        // Drawn in place of the label, which still names the key in the settings.
        void setIcon(Drawable icon, int color) {
            this.icon = icon == null ? null : icon.mutate();
            this.iconColor = color;
        }

        int getKeyCode() {
            return keyCode;
        }

        int getSecondKeyCode() {
            return secondKeyCode;
        }

        boolean isHostKey() {
            return Keycode.isHostKey(keyCode);
        }

        void setSelected(boolean flag) {
            selected = flag;
        }

        public void setVisible(boolean flag) {
            visible = flag;
        }

        public boolean isVisible() {
            return visible;
        }

        public RectF getRect() {
            return rect;
        }

        void resize(float width, float height) {
            rect.right = rect.left + width;
            rect.bottom = rect.top + height;
        }

        public boolean contains(float x, float y) {
            return visible && rect.contains(x, y);
        }

        public void paint(Canvas g) {
            int bgColor;
            int fgColor;
            if (selected) {
                bgColor = colors[BACKGROUND_SELECTED];
                fgColor = colors[FOREGROUND_SELECTED];
            } else {
                bgColor = colors[BACKGROUND];
                fgColor = colors[FOREGROUND];
            }
            int olColor = colors[OUTLINE];
            if (opaque) {
                bgColor |= 0xFF000000;
                fgColor |= 0xFF000000;
                olColor |= 0xFF000000;
            }
            fillPaint.setColor(bgColor);
            textPaint.setColor(fgColor);
            drawPaint.setColor(olColor);

            switch (shape) {
                case ROUND_RECT_SHAPE:
                    g.drawRoundRect(rect, corners, corners, fillPaint);
                    g.drawRoundRect(rect, corners, corners, drawPaint);
                    break;
                case RECT_SHAPE:
                    g.drawRect(rect, fillPaint);
                    g.drawRect(rect, drawPaint);
                    break;
                case OVAL_SHAPE:
                    g.drawArc(rect, 0, 360, false, fillPaint);
                    g.drawArc(rect, 0, 360, false, drawPaint);
                    break;
            }
            if (icon != null) {
                int half = (int) (Math.min(rect.width(), rect.height()) * 0.3f);
                int cx = (int) rect.centerX();
                int cy = (int) rect.centerY();
                icon.setBounds(cx - half, cy - half, cx + half, cy + half);
                icon.setTint(iconColor == 0 ? fgColor : (fgColor & 0xFF000000) | (iconColor & 0x00FFFFFF));
                icon.draw(g);
            } else {
                g.drawText(label, rect.centerX(), rect.centerY() - textCenterOffset, textPaint);
            }
        }

        public String getLabel() {
            return label;
        }

        @NonNull
        public String toString() {
            return "[" + label + ": " + rect.left + ", " + rect.top + ", " + rect.right + ", " + rect.bottom + "]";
        }

        public int hashCode() {
            final int prime = 31;
            int result = 1;
            result = prime * result + keyCode;
            result = prime * result + secondKeyCode;
            return result;
        }
    }

    private static final int KEYBOARD_SIZE = 57;
    static final int SCREEN = -1;

    static final int KEY_NUM1 = 0;
    static final int KEY_NUM2 = 1;
    static final int KEY_NUM3 = 2;
    static final int KEY_NUM4 = 3;
    static final int KEY_NUM5 = 4;
    static final int KEY_NUM6 = 5;
    static final int KEY_NUM7 = 6;
    static final int KEY_NUM8 = 7;
    static final int KEY_NUM9 = 8;
    static final int KEY_NUM0 = 9;
    static final int KEY_STAR = 10;
    static final int KEY_POUND = 11;
    static final int KEY_SOFT_LEFT = 12;
    static final int KEY_SOFT_RIGHT = 13;
    static final int KEY_DIAL = 14;
    static final int KEY_CANCEL = 15;
    static final int KEY_UP_LEFT = 16;
    static final int KEY_UP = 17;
    static final int KEY_UP_RIGHT = 18;
    static final int KEY_LEFT = 19;
    static final int KEY_RIGHT = 20;
    static final int KEY_DOWN_LEFT = 21;
    static final int KEY_DOWN = 22;
    static final int KEY_DOWN_RIGHT = 23;
    static final int KEY_FIRE = 24;
    static final int KEY_CALL = 25;
    static final int KEY_END = 26;
    static final int KEY_EDIT = 27;
    static final int KEY_A = 28;
    static final int KEY_SPACE = KEY_A + 26;
    static final int KEY_SAVE_STATE = KEY_SPACE + 1;
    static final int KEY_LOAD_STATE = KEY_SPACE + 2;

    // The letter keys, listed apart from the phone keys.
    private static final int LETTER_KEYS_START = KEY_A;
    private static final int LETTER_KEYS_END = KEY_SPACE + 1;
    private static final String[] LETTER_ROWS = {"QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM"};
    private static final int SPACE_KEY_COLUMNS = 4;

    private static final int LAYOUT_SIGNATURE = 0x564B4C00;
    private static final int LAYOUT_OLD_VERSION = 1;
    private static final int LAYOUT_VERSION = 2;

    private static final int NUM_VARIANTS = 4;

    public static final int LAYOUT_EOF = -1;
    public static final int LAYOUT_KEYS = 0;
    public static final int LAYOUT_SCALES = 1;
    public static final int LAYOUT_COLORS = 2;

    private int delay = -1;
    protected int shape;

    public static final int CUSTOMIZABLE_TYPE = 0;
    public static final int PHONE_DIGITS_TYPE = 1;
    public static final int PHONE_ARROWS_TYPE = 2;

    public static final int OVAL_SHAPE = 0;
    public static final int RECT_SHAPE = 1;
    public static final int ROUND_RECT_SHAPE = 2;

    public static final int BACKGROUND = 0;
    public static final int FOREGROUND = 1;
    public static final int BACKGROUND_SELECTED = 2;
    public static final int FOREGROUND_SELECTED = 3;
    public static final int OUTLINE = 4;

    private int[] colors = {
            0xD0D0D0,
            0x000080,
            0x000080,
            0xFFFFFF,
            0xFFFFFF
    };

    private static final int SCALE_JOYSTICK = 0;
    private static final int SCALE_SOFT_KEYS = 1;
    private static final int SCALE_DIAL_KEYS = 2;
    private static final int SCALE_DIGITS = 3;
    private static final int SCALE_FIRE_KEY = 4;
    private static final int SCALE_LETTERS = 5;

    private static final float SCALE_SNAP_RADIUS = 0.05f;

    private float[] keyScales = {
            1,
            1,
            1,
            0.75f,
            1.5f,
            0.6f
    };

    private int[][] keyScaleGroups = {
            {
                    KEY_UP_LEFT,
                    KEY_UP,
                    KEY_UP_RIGHT,
                    KEY_LEFT,
                    KEY_RIGHT,
                    KEY_DOWN_LEFT,
                    KEY_DOWN,
                    KEY_DOWN_RIGHT
            },
            {
                    KEY_SOFT_LEFT,
                    KEY_SOFT_RIGHT
            },
            {
                    KEY_DIAL,
                    KEY_CANCEL,
                    KEY_CALL,
                    KEY_END,
                    KEY_EDIT,
                    KEY_SAVE_STATE,
                    KEY_LOAD_STATE,
            },
            {
                    KEY_NUM1,
                    KEY_NUM2,
                    KEY_NUM3,
                    KEY_NUM4,
                    KEY_NUM5,
                    KEY_NUM6,
                    KEY_NUM7,
                    KEY_NUM8,
                    KEY_NUM9,
                    KEY_NUM0,
                    KEY_STAR,
                    KEY_POUND
            },
            {
                    KEY_FIRE
            },
            new int[LETTER_KEYS_END - LETTER_KEYS_START]
    };

    private View overlayView;
    private boolean landscape;
    private boolean obscuresVirtualScreen;
    private boolean feedback;
    private boolean forceOpacity;
    private static final int FEEDBACK_DURATION = 50;

    private boolean visible, hiding, skip;
    private final Object waiter = new Object();
    private Thread hider;

    private int[] snapOrigins;
    private int[] snapModes;
    private PointF[] snapOffsets;
    protected boolean[] snapValid;
    private int[] snapStack;

    private int layoutEditMode;
    private int editedIndex;
    private float offsetX, offsetY;
    private float prevScale;

    protected RectF screen;
    protected RectF virtualScreen;
    private float keySize;
    private float snapRadius;

    protected VirtualKey[] keypad;
    private VirtualKey[] associatedKeys;

    protected LayoutListener listener;
    private HostKeyListener hostKeyListener;

    private Paint drawPaint = new Paint();
    private Paint fillPaint = new Paint();
    private Paint textPaint = new Paint();
    private float textCenterOffset;

    public VirtualKeyboard(Context context) {
        this(context, 1);
    }

    public VirtualKeyboard(Context context, int variant) {
        keypad = new VirtualKey[KEYBOARD_SIZE];
        landscape = context.getResources().getConfiguration().orientation == Configuration.ORIENTATION_LANDSCAPE;
        associatedKeys = new VirtualKey[10]; // the average user usually has no more than 10 fingers...

        for (int i = KEY_NUM1; i < 9; i++) {
            keypad[i] = new VirtualKey(Keycode.KEY_NUM1 + i, Integer.toString(1 + i));
        }

        keypad[KEY_NUM0] = new VirtualKey(Keycode.KEY_NUM0, "0");
        keypad[KEY_STAR] = new VirtualKey(Keycode.KEY_STAR, "*");
        keypad[KEY_POUND] = new VirtualKey(Keycode.KEY_POUND, "#");

        // The phone keys carry symbols, which leaves every letter to the letter keys.
        keypad[KEY_SOFT_LEFT] = new VirtualKey(Keycode.KEY_SOFT_LEFT, context.getString(R.string.virtual_key_soft_left));
        keypad[KEY_SOFT_LEFT].setIcon(AppCompatResources.getDrawable(context, R.drawable.ic_vk_soft_left), 0);
        keypad[KEY_SOFT_RIGHT] = new VirtualKey(Keycode.KEY_SOFT_RIGHT, context.getString(R.string.virtual_key_soft_right));
        keypad[KEY_SOFT_RIGHT].setIcon(AppCompatResources.getDrawable(context, R.drawable.ic_vk_soft_right), 0);

        // Retired, never shown. It keeps its slot because saved layouts name snap origins by index.
        keypad[KEY_DIAL] = new VirtualKey(Keycode.KEY_SEND, "");
        keypad[KEY_DIAL].setVisible(false);
        keypad[KEY_CANCEL] = new VirtualKey(Keycode.KEY_CLEAR, context.getString(R.string.virtual_key_clear));
        keypad[KEY_CANCEL].setIcon(AppCompatResources.getDrawable(context, R.drawable.ic_vk_clear), 0);

        keypad[KEY_UP_LEFT] = new VirtualKey(Keycode.KEY_UP, Keycode.KEY_LEFT, ARROW_UP_LEFT);
        keypad[KEY_UP] = new VirtualKey(Keycode.KEY_UP, ARROW_UP);
        keypad[KEY_UP_RIGHT] = new VirtualKey(Keycode.KEY_UP, Keycode.KEY_RIGHT, ARROW_UP_RIGHT);

        keypad[KEY_LEFT] = new VirtualKey(Keycode.KEY_LEFT, ARROW_LEFT);
        keypad[KEY_RIGHT] = new VirtualKey(Keycode.KEY_RIGHT, ARROW_RIGHT);

        keypad[KEY_DOWN_LEFT] = new VirtualKey(Keycode.KEY_DOWN, Keycode.KEY_LEFT, ARROW_DOWN_LEFT);
        keypad[KEY_DOWN] = new VirtualKey(Keycode.KEY_DOWN, ARROW_DOWN);
        keypad[KEY_DOWN_RIGHT] = new VirtualKey(Keycode.KEY_DOWN, Keycode.KEY_RIGHT, ARROW_DOWN_RIGHT);

        keypad[KEY_FIRE] = new VirtualKey(Keycode.KEY_FIRE, context.getString(R.string.virtual_key_ok));
        keypad[KEY_FIRE].setIcon(AppCompatResources.getDrawable(context, R.drawable.ic_vk_ok), 0);

        keypad[KEY_CALL] = new VirtualKey(Keycode.KEY_CALL, "Call");
        keypad[KEY_CALL].setIcon(AppCompatResources.getDrawable(context, R.drawable.ic_vk_call), 0x34C759);
        keypad[KEY_END] = new VirtualKey(Keycode.KEY_END, "End");
        keypad[KEY_END].setIcon(AppCompatResources.getDrawable(context, R.drawable.ic_vk_call_end), 0xFF3B30);
        keypad[KEY_EDIT] = new VirtualKey(Keycode.KEY_EDIT, context.getString(R.string.virtual_key_edit));
        keypad[KEY_EDIT].setIcon(AppCompatResources.getDrawable(context, R.drawable.ic_vk_edit), 0);

        for (int i = 0; i < 26; i++) {
            keypad[KEY_A + i] = new VirtualKey(Keycode.KEY_A + i, String.valueOf((char) ('A' + i)));
        }
        keypad[KEY_SPACE] = new VirtualKey(Keycode.KEY_SPACE, context.getString(R.string.virtual_key_space));
        keypad[KEY_SPACE].setIcon(AppCompatResources.getDrawable(context, R.drawable.ic_vk_space), 0);
        keypad[KEY_SAVE_STATE] = new VirtualKey(Keycode.HOST_SAVE_STATE, context.getString(R.string.save_state));
        keypad[KEY_SAVE_STATE].setIcon(AppCompatResources.getDrawable(context, R.drawable.ic_vk_save_state), 0);
        keypad[KEY_LOAD_STATE] = new VirtualKey(Keycode.HOST_LOAD_STATE, context.getString(R.string.load_state));
        keypad[KEY_LOAD_STATE].setIcon(AppCompatResources.getDrawable(context, R.drawable.ic_vk_load_state), 0);
        for (int i = LETTER_KEYS_START; i < LETTER_KEYS_END; i++) {
            keyScaleGroups[SCALE_LETTERS][i - LETTER_KEYS_START] = i;
        }

        snapOrigins = new int[keypad.length];
        snapModes = new int[keypad.length];
        snapOffsets = new PointF[keypad.length];
        snapValid = new boolean[keypad.length];
        snapStack = new int[keypad.length];

        drawPaint.setStyle(Paint.Style.STROKE);
        fillPaint.setStyle(Paint.Style.FILL);
        Resources res = context.getResources();
        Typeface typeface = Typeface.createFromAsset(res.getAssets(), "Roboto-Regular.ttf");
        textPaint.setTypeface(typeface);
        float size = TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_SP, 22, res.getDisplayMetrics());
        textPaint.setTextAlign(Paint.Align.CENTER);
        textPaint.setTextSize(size);
        float ascent = textPaint.ascent();
        float descent = textPaint.descent();
        textCenterOffset = (descent + ascent) / 2;

        resetLayout(variant);
        layoutEditMode = LAYOUT_EOF;
        visible = true;
        hider = new Thread(this, "MIDletVirtualKeyboard");
        hider.start();
    }

    protected void resetLayout(int variant) {
        switch (variant) {
            case 0:
                keyScales[SCALE_JOYSTICK] = 1;
                keyScales[SCALE_SOFT_KEYS] = 1;
                keyScales[SCALE_DIAL_KEYS] = 1;
                keyScales[SCALE_DIGITS] = 1;
                keyScales[SCALE_FIRE_KEY] = 1;

                setSnap(KEY_DOWN_RIGHT, SCREEN, RectSnap.INT_SOUTHEAST);
                setSnap(KEY_DOWN, KEY_DOWN_RIGHT, RectSnap.EXT_WEST);
                setSnap(KEY_DOWN_LEFT, KEY_DOWN, RectSnap.EXT_WEST);
                setSnap(KEY_LEFT, KEY_DOWN_LEFT, RectSnap.EXT_NORTH);
                setSnap(KEY_RIGHT, KEY_DOWN_RIGHT, RectSnap.EXT_NORTH);
                setSnap(KEY_UP_RIGHT, KEY_RIGHT, RectSnap.EXT_NORTH);
                setSnap(KEY_UP, KEY_UP_RIGHT, RectSnap.EXT_WEST);
                setSnap(KEY_UP_LEFT, KEY_UP, RectSnap.EXT_WEST);
                setSnap(KEY_FIRE, KEY_DOWN_RIGHT, RectSnap.EXT_NORTHWEST);
                setSnap(KEY_SOFT_LEFT, KEY_UP_LEFT, RectSnap.EXT_NORTH);
                setSnap(KEY_SOFT_RIGHT, KEY_UP_RIGHT, RectSnap.EXT_NORTH);

                setSnap(KEY_STAR, SCREEN, RectSnap.INT_SOUTHWEST);
                setSnap(KEY_NUM0, KEY_STAR, RectSnap.EXT_EAST);
                setSnap(KEY_POUND, KEY_NUM0, RectSnap.EXT_EAST);
                setSnap(KEY_NUM7, KEY_STAR, RectSnap.EXT_NORTH);
                setSnap(KEY_NUM8, KEY_NUM7, RectSnap.EXT_EAST);
                setSnap(KEY_NUM9, KEY_NUM8, RectSnap.EXT_EAST);
                setSnap(KEY_NUM4, KEY_NUM7, RectSnap.EXT_NORTH);
                setSnap(KEY_NUM5, KEY_NUM4, RectSnap.EXT_EAST);
                setSnap(KEY_NUM6, KEY_NUM5, RectSnap.EXT_EAST);
                setSnap(KEY_NUM1, KEY_NUM4, RectSnap.EXT_NORTH);
                setSnap(KEY_NUM2, KEY_NUM1, RectSnap.EXT_EAST);
                setSnap(KEY_NUM3, KEY_NUM2, RectSnap.EXT_EAST);
                setSnap(KEY_DIAL, KEY_NUM1, RectSnap.EXT_NORTH);
                setSnap(KEY_CANCEL, KEY_NUM3, RectSnap.EXT_NORTH);

                for (int i = KEY_NUM1; i < KEYBOARD_SIZE; i++) {
                    keypad[i].setVisible(true);
                }
                keypad[KEY_DIAL].setVisible(false);
                keypad[KEY_CANCEL].setVisible(false);
                resetOptionalKeys();
                break;
            case 1:
                keyScales[SCALE_JOYSTICK] = 1;
                keyScales[SCALE_SOFT_KEYS] = 1;
                keyScales[SCALE_DIAL_KEYS] = 1;
                keyScales[SCALE_DIGITS] = 1;
                keyScales[SCALE_FIRE_KEY] = 1;

                setSnap(KEY_DOWN_LEFT, SCREEN, RectSnap.INT_SOUTHWEST);
                setSnap(KEY_DOWN, KEY_DOWN_LEFT, RectSnap.EXT_EAST);
                setSnap(KEY_DOWN_RIGHT, KEY_DOWN, RectSnap.EXT_EAST);
                setSnap(KEY_LEFT, KEY_DOWN_LEFT, RectSnap.EXT_NORTH);
                setSnap(KEY_RIGHT, KEY_DOWN_RIGHT, RectSnap.EXT_NORTH);
                setSnap(KEY_UP_RIGHT, KEY_RIGHT, RectSnap.EXT_NORTH);
                setSnap(KEY_UP, KEY_UP_RIGHT, RectSnap.EXT_WEST);
                setSnap(KEY_UP_LEFT, KEY_UP, RectSnap.EXT_WEST);
                setSnap(KEY_FIRE, KEY_DOWN_RIGHT, RectSnap.EXT_NORTHWEST);
                setSnap(KEY_SOFT_LEFT, KEY_UP_LEFT, RectSnap.EXT_NORTH);
                setSnap(KEY_SOFT_RIGHT, KEY_UP_RIGHT, RectSnap.EXT_NORTH);

                setSnap(KEY_POUND, SCREEN, RectSnap.INT_SOUTHEAST);
                setSnap(KEY_NUM0, KEY_POUND, RectSnap.EXT_WEST);
                setSnap(KEY_STAR, KEY_NUM0, RectSnap.EXT_WEST);
                setSnap(KEY_NUM7, KEY_STAR, RectSnap.EXT_NORTH);
                setSnap(KEY_NUM8, KEY_NUM7, RectSnap.EXT_EAST);
                setSnap(KEY_NUM9, KEY_NUM8, RectSnap.EXT_EAST);
                setSnap(KEY_NUM4, KEY_NUM7, RectSnap.EXT_NORTH);
                setSnap(KEY_NUM5, KEY_NUM4, RectSnap.EXT_EAST);
                setSnap(KEY_NUM6, KEY_NUM5, RectSnap.EXT_EAST);
                setSnap(KEY_NUM1, KEY_NUM4, RectSnap.EXT_NORTH);
                setSnap(KEY_NUM2, KEY_NUM1, RectSnap.EXT_EAST);
                setSnap(KEY_NUM3, KEY_NUM2, RectSnap.EXT_EAST);
                setSnap(KEY_DIAL, KEY_NUM1, RectSnap.EXT_NORTH);
                setSnap(KEY_CANCEL, KEY_NUM3, RectSnap.EXT_NORTH);

                for (int i = KEY_NUM1; i < KEYBOARD_SIZE; i++) {
                    keypad[i].setVisible(true);
                }
                keypad[KEY_DIAL].setVisible(false);
                keypad[KEY_CANCEL].setVisible(false);
                resetOptionalKeys();
                break;
            case 2:
                keyScales[SCALE_JOYSTICK] = 1;
                keyScales[SCALE_SOFT_KEYS] = 1;
                keyScales[SCALE_DIAL_KEYS] = 1;
                keyScales[SCALE_DIGITS] = 1;
                keyScales[SCALE_FIRE_KEY] = 1;

                setSnap(KEY_DOWN, SCREEN, RectSnap.INT_SOUTH);
                setSnap(KEY_DOWN_RIGHT, KEY_DOWN, RectSnap.EXT_EAST);
                setSnap(KEY_DOWN_LEFT, KEY_DOWN, RectSnap.EXT_WEST);
                setSnap(KEY_LEFT, KEY_DOWN_LEFT, RectSnap.EXT_NORTH);
                setSnap(KEY_RIGHT, KEY_DOWN_RIGHT, RectSnap.EXT_NORTH);
                setSnap(KEY_UP_RIGHT, KEY_RIGHT, RectSnap.EXT_NORTH);
                setSnap(KEY_UP, KEY_UP_RIGHT, RectSnap.EXT_WEST);
                setSnap(KEY_UP_LEFT, KEY_UP, RectSnap.EXT_WEST);
                setSnap(KEY_FIRE, KEY_DOWN_RIGHT, RectSnap.EXT_NORTHWEST);
                setSnap(KEY_SOFT_LEFT, KEY_UP_LEFT, RectSnap.EXT_WEST);
                setSnap(KEY_SOFT_RIGHT, KEY_UP_RIGHT, RectSnap.EXT_EAST);

                for (int i = KEY_NUM1; i < KEY_SOFT_LEFT; i++) {
                    keypad[i].setVisible(false);
                }
                for (int i = KEY_SOFT_LEFT; i < KEYBOARD_SIZE; i++) {
                    keypad[i].setVisible(true);
                }
                keypad[KEY_DIAL].setVisible(false);
                keypad[KEY_CANCEL].setVisible(false);
                resetOptionalKeys();
                break;
            case 3:
                keyScales[SCALE_JOYSTICK] = 1;
                keyScales[SCALE_SOFT_KEYS] = 1;
                keyScales[SCALE_DIAL_KEYS] = 1;
                keyScales[SCALE_DIGITS] = 1;
                keyScales[SCALE_FIRE_KEY] = 1;

                setSnap(KEY_SOFT_LEFT, KEY_NUM1, RectSnap.EXT_WEST);
                setSnap(KEY_SOFT_RIGHT, KEY_NUM3, RectSnap.EXT_EAST);

                setSnap(KEY_STAR, KEY_NUM0, RectSnap.EXT_WEST);
                setSnap(KEY_NUM0, SCREEN, RectSnap.INT_SOUTH);
                setSnap(KEY_POUND, KEY_NUM0, RectSnap.EXT_EAST);
                setSnap(KEY_NUM7, KEY_STAR, RectSnap.EXT_NORTH);
                setSnap(KEY_NUM8, KEY_NUM7, RectSnap.EXT_EAST);
                setSnap(KEY_NUM9, KEY_NUM8, RectSnap.EXT_EAST);
                setSnap(KEY_NUM4, KEY_NUM7, RectSnap.EXT_NORTH);
                setSnap(KEY_NUM5, KEY_NUM4, RectSnap.EXT_EAST);
                setSnap(KEY_NUM6, KEY_NUM5, RectSnap.EXT_EAST);
                setSnap(KEY_NUM1, KEY_NUM4, RectSnap.EXT_NORTH);
                setSnap(KEY_NUM2, KEY_NUM1, RectSnap.EXT_EAST);
                setSnap(KEY_NUM3, KEY_NUM2, RectSnap.EXT_EAST);

                for (int i = KEY_NUM1; i < KEY_DIAL; i++) {
                    keypad[i].setVisible(true);
                }
                for (int i = KEY_DIAL; i < KEYBOARD_SIZE; i++) {
                    keypad[i].setVisible(false);
                }
                resetOptionalKeys();
                break;
        }
    }

    protected void resetOptionalKeys() {
        setSnap(KEY_CALL, KEY_SOFT_LEFT, RectSnap.EXT_NORTH);
        setSnap(KEY_END, KEY_SOFT_RIGHT, RectSnap.EXT_NORTH);
        keypad[KEY_CALL].setVisible(false);
        keypad[KEY_END].setVisible(false);
        setSnap(KEY_EDIT, KEY_CALL, RectSnap.EXT_NORTH);
        keypad[KEY_EDIT].setVisible(false);
        resetHostKeys(KEY_EDIT, RectSnap.EXT_NORTH, KEY_SAVE_STATE, RectSnap.EXT_EAST);
        resetLetterKeys();
    }

    // Off by default.
    protected void resetHostKeys(int saveAnchor, int saveSnap, int loadAnchor, int loadSnap) {
        setSnap(KEY_SAVE_STATE, saveAnchor, saveSnap);
        setSnap(KEY_LOAD_STATE, loadAnchor, loadSnap);
        keypad[KEY_SAVE_STATE].setVisible(false);
        keypad[KEY_LOAD_STATE].setVisible(false);
    }

    private static int letterKey(char letter) {
        return KEY_A + letter - 'A';
    }

    // A QWERTY block with every key switched off. It hangs from the middle of the left edge
    // in portrait and from the top centre in landscape, where the phone keys fill both sides.
    protected void resetLetterKeys() {
        keyScales[SCALE_LETTERS] = 0.6f;
        int anchor = landscape ? LETTER_ROWS[0].length() / 2 : 0;
        for (int row = 0; row < LETTER_ROWS.length; row++) {
            String letters = LETTER_ROWS[row];
            int first = row == 0 ? anchor : 0;
            if (row == 0) {
                setSnap(letterKey(letters.charAt(first)), SCREEN, landscape ? RectSnap.INT_NORTH : RectSnap.INT_WEST);
            } else {
                // The third row starts under S, which centres it under the second.
                setSnap(letterKey(letters.charAt(0)), letterKey(LETTER_ROWS[row - 1].charAt(row - 1)), RectSnap.EXT_SOUTH);
            }
            for (int i = first - 1; i >= 0; i--) {
                setSnap(letterKey(letters.charAt(i)), letterKey(letters.charAt(i + 1)), RectSnap.EXT_WEST);
            }
            for (int i = first + 1; i < letters.length(); i++) {
                setSnap(letterKey(letters.charAt(i)), letterKey(letters.charAt(i - 1)), RectSnap.EXT_EAST);
            }
        }
        setSnap(KEY_SPACE, letterKey('V'), RectSnap.EXT_SOUTH);
        for (int i = LETTER_KEYS_START; i < LETTER_KEYS_END; i++) {
            keypad[i].setVisible(false);
        }
    }

    protected int getLayoutNum() {
        return NUM_VARIANTS;
    }

    public String[] getLayoutNames() {
        int num = getLayoutNum();
        String[] names = new String[num];
        for (int i = 0; i < num; i++) {
            names[i] = String.valueOf(i + 1);
        }
        return names;
    }

    public void setLayout(int layoutVariant) {
        resetLayout(layoutVariant);
        for (int group = 0; group < keyScaleGroups.length; group++) {
            resizeKeyGroup(group);
        }
        snapKeys();
        repaint();
        listener.layoutChanged(this);
    }

    public void writeLayout(DataOutputStream dos) throws IOException {
        dos.writeInt(LAYOUT_SIGNATURE);
        dos.writeInt(LAYOUT_VERSION);
        dos.writeInt(LAYOUT_KEYS);
        dos.writeInt(keypad.length * 20 + 4);
        dos.writeInt(keypad.length);
        for (int i = 0; i < keypad.length; i++) {
            dos.writeInt(keypad[i].hashCode());
            dos.writeBoolean(keypad[i].isVisible());
            dos.writeInt(snapOrigins[i]);
            dos.writeInt(snapModes[i]);
            dos.writeFloat(snapOffsets[i].x);
            dos.writeFloat(snapOffsets[i].y);
        }
        dos.writeInt(LAYOUT_SCALES);
        dos.writeInt(keyScales.length * 4 + 4);
        dos.writeInt(keyScales.length);
        for (float keyScale : keyScales) {
            dos.writeFloat(keyScale);
        }
        dos.writeInt(LAYOUT_COLORS);
        dos.writeInt(colors.length * 4 + 4);
        dos.writeInt(colors.length);
        for (int color : colors) {
            dos.writeInt(color);
        }
        dos.writeInt(LAYOUT_EOF);
        dos.writeInt(0);
    }

    public void readLayout(DataInputStream dis) throws IOException {
        if (dis.readInt() != LAYOUT_SIGNATURE) {
            throw new IOException("file signature not found");
        }
        int version = dis.readInt();
        if (version != LAYOUT_VERSION && version != LAYOUT_OLD_VERSION) {
            throw new IOException("incompatible file version");
        }
        while (true) {
            int block = dis.readInt();
            int length = dis.readInt();
            if (block == LAYOUT_EOF) {
                break;
            }
            int count;
            switch (block) {
                case LAYOUT_KEYS:
                    count = dis.readInt();
                    int hash;
                    boolean found;
                    for (int i = 0; i < count; i++) {
                        hash = dis.readInt();
                        found = false;
                        for (int key = 0; key < keypad.length; key++) {
                            if (keypad[key].hashCode() == hash) {
                                if (version == LAYOUT_VERSION) {
                                    keypad[key].setVisible(dis.readBoolean());
                                }
                                snapOrigins[key] = dis.readInt();
                                snapModes[key] = dis.readInt();
                                snapOffsets[key].x = dis.readFloat();
                                snapOffsets[key].y = dis.readFloat();
                                found = true;
                                break;
                            }
                        }
                        if (!found) {
                            dis.skip(16);
                        }
                    }
                    break;
                case LAYOUT_SCALES:
                    count = dis.readInt();
                    // Layouts saved before a scale group was added keep the groups they have.
                    for (int i = 0; i < count; i++) {
                        float scale = dis.readFloat();
                        if (i < keyScales.length) {
                            keyScales[i] = scale;
                        }
                    }
                    break;
                case LAYOUT_COLORS:
                    count = dis.readInt();
                    if (count == colors.length) {
                        for (int i = 0; i < count; i++) {
                            colors[i] = dis.readInt();
                        }
                    } else {
                        dis.skip(count * 4);
                    }
                    break;
                default:
                    dis.skip(length);
                    break;
            }
        }
        keypad[KEY_DIAL].setVisible(false);
    }

    private static final int PHONE_KEY_COUNT = LETTER_KEYS_START - 1 + KEYBOARD_SIZE - LETTER_KEYS_END;

    // The phone keys in the order they are listed, which leaves the retired key and the letter keys out.
    private static int phoneKey(int id) {
        if (id >= LETTER_KEYS_START - 1) {
            return id - (LETTER_KEYS_START - 1) + LETTER_KEYS_END;
        }
        return id < KEY_DIAL ? id : id + 1;
    }

    public String[] getKeyNames() {
        String[] names = new String[PHONE_KEY_COUNT];
        for (int i = 0; i < names.length; i++) {
            names[i] = keypad[phoneKey(i)].getLabel();
        }
        return names;
    }

    public boolean[] getKeyVisibility() {
        boolean[] states = new boolean[PHONE_KEY_COUNT];
        for (int i = 0; i < states.length; i++) {
            states[i] = !keypad[phoneKey(i)].isVisible();
        }
        return states;
    }

    public void setPhoneKeyHidden(int id, boolean hidden) {
        setKeyVisibility(phoneKey(id), hidden);
    }

    public String[] getLetterKeyNames() {
        String[] names = new String[LETTER_KEYS_END - LETTER_KEYS_START];
        for (int i = 0; i < names.length; i++) {
            names[i] = keypad[LETTER_KEYS_START + i].getLabel();
        }
        return names;
    }

    public boolean[] getLetterKeysShown() {
        boolean[] states = new boolean[LETTER_KEYS_END - LETTER_KEYS_START];
        for (int i = 0; i < states.length; i++) {
            states[i] = keypad[LETTER_KEYS_START + i].isVisible();
        }
        return states;
    }

    public void setLetterKeyShown(int id, boolean shown) {
        setKeyVisibility(LETTER_KEYS_START + id, !shown);
    }

    private void setKeyVisibility(int id, boolean hidden) {
        if (hidden) {
            releaseKey(keypad[id]);
        }
        keypad[id].setVisible(!hidden);
        snapKeys();
        repaint();
        listener.layoutChanged(this);
    }

    public void setLayoutListener(LayoutListener listener) {
        this.listener = listener;
    }

    public void setHostKeyListener(HostKeyListener listener) {
        hostKeyListener = listener;
    }

    private static void sendKey(VirtualKey key, int state) {
        if (key.isHostKey()) {
            return;
        }
        Emulator.pressKey(key.getKeyCode(), state);
        if (key.getSecondKeyCode() != 0) {
            Emulator.pressKey(key.getSecondKeyCode(), state);
        }
    }

    protected void releaseKey(VirtualKey key) {
        for (int i = 0; i < associatedKeys.length; i++) {
            if (associatedKeys[i] == key) {
                sendKey(key, 1);
                associatedKeys[i] = null;
            }
        }
        key.setSelected(false);
    }

    public void releaseKeys() {
        for (VirtualKey key : keypad) {
            releaseKey(key);
        }
        repaint();
    }

    protected void setSnap(int key, int origin, int mode) {
        snapOrigins[key] = origin;
        snapModes[key] = mode;
        snapOffsets[key] = new PointF();
        snapValid[key] = false;
    }

    private boolean findSnap(int target, int origin) {
        snapModes[target] = RectSnap.getSnap(keypad[target].getRect(), keypad[origin].getRect(), snapRadius, RectSnap.COARSE_MASK, true);
        if (snapModes[target] != RectSnap.NO_SNAP) {
            snapOrigins[target] = origin;
            snapOffsets[target].set(0, 0);
            for (VirtualKey aKeypad : keypad) {
                origin = snapOrigins[origin];
                if (origin == SCREEN) {
                    return true;
                }
            }
        }
        return false;
    }

    private void snapKey(int key, int level) {
        if (level >= snapStack.length) {
            Log.d(TAG, "Snap loop detected: ");
            for (int i = 1; i < snapStack.length; i++) {
                System.out.print(snapStack[i]);
                System.out.print(", ");
            }
            Log.d(TAG, String.valueOf(key));
            return;
        }
        snapStack[level] = key;
        if (snapOrigins[key] == SCREEN) {
            RectSnap.snap(keypad[key].getRect(), screen, snapModes[key], snapOffsets[key]);
            snapValid[key] = true;
        } else {
            if (!snapValid[snapOrigins[key]]) {
                snapKey(snapOrigins[key], level + 1);
            }
            RectSnap.snap(keypad[key].getRect(), keypad[snapOrigins[key]].getRect(), snapModes[key], snapOffsets[key]);
            snapValid[key] = true;
        }
    }

    protected void snapKeys() {
        obscuresVirtualScreen = false;
        for (int i = 0; i < keypad.length; i++) {
            snapKey(i, 0);
            VirtualKey key = keypad[i];
            if (key.isVisible() && RectF.intersects(key.getRect(), virtualScreen)) {
                obscuresVirtualScreen = true;
                key.opaque = false;
            } else {
                key.opaque = true;
            }
            key.corners = (int) (Math.min(key.getRect().width(), key.getRect().height()) * 0.25F);
        }
        for (VirtualKey key : keypad) {
            key.opaque &= !obscuresVirtualScreen || forceOpacity;
        }
    }

    private void highlightGroup(int group) {
        for (VirtualKey aKeypad : keypad) {
            aKeypad.setSelected(false);
        }
        if (group >= 0) {
            for (int key = 0; key < keyScaleGroups[group].length; key++) {
                keypad[keyScaleGroups[group][key]].setSelected(true);
            }
        }
    }

    public void setLayoutEditMode(int mode) {
        if ((layoutEditMode != LAYOUT_EOF) && (mode == LAYOUT_EOF) && listener != null) {
            listener.layoutChanged(this);
        }
        layoutEditMode = mode;
        switch (mode) {
            case LAYOUT_SCALES:
                editedIndex = 0;
                highlightGroup(0);
                break;
            default:
                highlightGroup(-1);
                break;
        }
        show();
    }

    private void resizeKey(int key, float size) {
        keypad[key].resize(key == KEY_SPACE ? size * SPACE_KEY_COLUMNS : size, size);
        snapValid[key] = false;
    }

    private void resizeKeyGroup(int group) {
        float size = keySize * keyScales[group];
        for (int key = 0; key < keyScaleGroups[group].length; key++) {
            resizeKey(keyScaleGroups[group][key], size);
        }
    }

    @Override
    public void resize(RectF screen, RectF virtualScreen) {
        this.screen = screen;
        this.virtualScreen = virtualScreen;
        float width = screen.width();
        float height = screen.height();
        landscape = width > height;
        float maxSize = Math.max(screen.width(), screen.height());
        float minSize = Math.min(screen.width(), screen.height());
        boolean nonWide = maxSize / minSize < 2;
        snapRadius = keyScales[0];
        // The letter keys are small; they stay out so the other keys keep their snap distance.
        for (int i = 1; i < SCALE_LETTERS; i++) {
            if (keyScales[i] < snapRadius) {
                snapRadius = keyScales[i];
            }
        }
        if (nonWide || landscape) {
            keySize = maxSize / 12F;
        } else {
            keySize = minSize / 6.5F;
        }
        snapRadius = keySize * snapRadius / 4;
        for (int group = 0; group < keyScaleGroups.length; group++) {
            resizeKeyGroup(group);
        }
        snapKeys();
        repaint();
    }

    public void paint(Canvas canvas) {
        if (visible) {
            for (VirtualKey key : keypad) {
                if (key.visible) {
                    key.paint(canvas);
                }
            }
        }
    }

    protected void repaint() {
        // Keys are configured before the keyboard is attached to its view.
        if (overlayView != null) {
            overlayView.postInvalidate();
        }
    }

    /**
     * Check if we have processed the pointer touch.
     * <p>
     * The pointer touch is not processed if it is on the virtual screen:
     * in this case, it will be handled by the midlet.
     * But clicking outside the virtual screen is not transmitted
     * to the midlet for optimization purposes.
     *
     * @param x the touch coordinates
     * @param y the touch coordinates
     * @return true, if the touch point is on the virtual screen
     */
    private boolean checkPointerHandled(float x, float y) {
        return !virtualScreen.contains(x, y);
    }

    @Override
    public boolean pointerPressed(int pointer, float x, float y) {
        if (skip) {
            return checkPointerHandled(x, y);
        }

        switch (layoutEditMode) {
            case LAYOUT_EOF:
                if (pointer > associatedKeys.length) {
                    return checkPointerHandled(x, y);
                }
                for (VirtualKey aKeypad : keypad) {
                    if (aKeypad.contains(x, y)) {
                        vibrate();
                        associatedKeys[pointer] = aKeypad;
                        aKeypad.setSelected(true);
                        sendKey(associatedKeys[pointer], 0);
                        repaint();
                        return true;
                    }
                }
                break;
            case LAYOUT_KEYS:
                editedIndex = -1;
                for (int i = 0; i < keypad.length; i++) {
                    if (keypad[i].contains(x, y)) {
                        editedIndex = i;
                        RectF rect = keypad[i].getRect();
                        offsetX = x - rect.left;
                        offsetY = y - rect.top;
                        break;
                    }
                }
                break;
            case LAYOUT_SCALES:
                int index = -1;
                for (int group = 0; group < keyScaleGroups.length && index < 0; group++) {
                    for (int key = 0; key < keyScaleGroups[group].length && index < 0; key++) {
                        if (keypad[keyScaleGroups[group][key]].contains(x, y)) {
                            index = group;
                        }
                    }
                }
                if (index >= 0) {
                    editedIndex = index;
                    highlightGroup(index);
                    repaint();
                }
                offsetX = x;
                offsetY = y;
                prevScale = keyScales[editedIndex];
                break;
        }
        return checkPointerHandled(x, y);
    }

    @Override
    public boolean pointerDragged(int pointer, float x, float y) {
        if (skip) {
            return checkPointerHandled(x, y);
        }
        switch (layoutEditMode) {
            case LAYOUT_EOF:
                if (pointer > associatedKeys.length) {
                    return checkPointerHandled(x, y);
                }
                if (associatedKeys[pointer] == null) {
                    return pointerPressed(pointer, x, y);
                } else if (!associatedKeys[pointer].contains(x, y)) {
                    sendKey(associatedKeys[pointer], 1);
                    associatedKeys[pointer].setSelected(false);
                    associatedKeys[pointer] = null;
                    repaint();
                    pointerPressed(pointer, x, y);

                    return true;
                }
                break;
            case LAYOUT_KEYS:
                if (editedIndex >= 0) {
                    RectF rect = keypad[editedIndex].getRect();
                    rect.offsetTo(x - offsetX, y - offsetY);
                    snapModes[editedIndex] = RectSnap.NO_SNAP;
                    for (int i = 0; i < keypad.length; i++) {
                        if (i != editedIndex && keypad[i].isVisible() && findSnap(editedIndex, i)) {
                            break;
                        }
                    }
                    if (snapModes[editedIndex] == RectSnap.NO_SNAP) {
                        snapModes[editedIndex] = RectSnap.getSnap(rect, screen, snapOffsets[editedIndex]);
                        snapOrigins[editedIndex] = SCREEN;
                        if (Math.abs(snapOffsets[editedIndex].x) <= snapRadius) {
                            snapOffsets[editedIndex].x = 0;
                        }
                        if (Math.abs(snapOffsets[editedIndex].y) <= snapRadius) {
                            snapOffsets[editedIndex].y = 0;
                        }
                    }
                    snapKey(editedIndex, 0);
                    snapKeys();
                    repaint();
                }
                break;
            case LAYOUT_SCALES:
                float dx = x - offsetX;
                float dy = offsetY - y;
                float delta;
                if (Math.abs(dx) > Math.abs(dy)) {
                    delta = dx;
                } else {
                    delta = dy;
                }
                float scale = prevScale + delta / Math.max(screen.width(), screen.height());
                if (Math.abs(1 - scale) <= SCALE_SNAP_RADIUS) {
                    scale = 1;
                } else {
                    for (int i = 0; i < keyScales.length; i++) {
                        if (i != editedIndex && Math.abs(keyScales[i] - scale) <= SCALE_SNAP_RADIUS) {
                            scale = keyScales[i];
                            break;
                        }
                    }
                }
                keyScales[editedIndex] = scale;
                resizeKeyGroup(editedIndex);
                snapKeys();
                repaint();
                break;
        }
        return checkPointerHandled(x, y);
    }

    @Override
    public boolean pointerReleased(int pointer, float x, float y) {
        if (skip) {
            skip = false;
            return checkPointerHandled(x, y);
        }
        if (layoutEditMode == LAYOUT_EOF) {
            if (pointer > associatedKeys.length) {
                return checkPointerHandled(x, y);
            }
            if (associatedKeys[pointer] != null) {
                sendKey(associatedKeys[pointer], 1);
                if (associatedKeys[pointer].isHostKey() && hostKeyListener != null) {
                    hostKeyListener.hostKeyReleased(associatedKeys[pointer].getKeyCode());
                }
                associatedKeys[pointer].setSelected(false);
                associatedKeys[pointer] = null;
                repaint();

                return true;
            }
        } else if (layoutEditMode == LAYOUT_KEYS) {
            editedIndex = -1;
        }
        return checkPointerHandled(x, y);
    }

    @Override
    public void show() {
        synchronized (waiter) {
            if (hiding) {
                hider.interrupt();
            }
        }
        visible = true;
        repaint();
    }

    @Override
    public void hide() {
        if (delay > 0 && obscuresVirtualScreen) {
            synchronized (waiter) {
                waiter.notifyAll();
            }
        }
    }

    @Override
    public void run() {
        try {
            while (true) {
                synchronized (waiter) {
                    hiding = false;
                    waiter.notifyAll();
                    waiter.wait();
                    hiding = true;
                }
                try {
                    if (delay > 0) {
                        Thread.sleep(delay);
                    }
                    visible = false;
                    skip = true;
                    repaint();
                } catch (InterruptedException ie) {
                    ie.printStackTrace();
                }
            }
        } catch (InterruptedException ie) {
            ie.printStackTrace();
        }
    }

    @Override
    public boolean keyPressed(int keyCode) {
        for (VirtualKey aKeypad : keypad) {
            if (aKeypad.getKeyCode() == keyCode && aKeypad.getSecondKeyCode() == 0) {
                aKeypad.setSelected(true);
                repaint();
                break;
            }
        }
        return false;
    }

    @Override
    public boolean keyRepeated(int keyCode) {
        return false;
    }

    @Override
    public boolean keyReleased(int keyCode) {
        for (VirtualKey aKeypad : keypad) {
            if (aKeypad.getKeyCode() == keyCode && aKeypad.getSecondKeyCode() == 0) {
                aKeypad.setSelected(false);
                repaint();
                break;
            }
        }
        return false;
    }

    private void vibrate() {
        if (feedback) Emulator.vibrate(FEEDBACK_DURATION);
    }

    public void setHideDelay(int delay) {
        this.delay = delay;
    }

    public void setColor(int color, int value) {
        colors[color] = value;
    }

    public void setHasHapticFeedback(boolean feedback) {
        this.feedback = feedback;
    }

    public void setButtonShape(int shape) {
        this.shape = shape;
    }

    public void setView(View view) {
        overlayView = view;
    }

}
