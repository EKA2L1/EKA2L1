/*
 * Copyright (c) 2020 EKA2L1 Team
 *
 * This file is part of EKA2L1 project.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <http://www.gnu.org/licenses/>.
 */

package com.github.eka2l1.emu;

public class Keycode {
    public static final int KEY_POUND = 0x7F;
    public static final int KEY_STAR = '*';
    public static final int KEY_NUM0 = '0';
    public static final int KEY_NUM1 = '1';
    public static final int KEY_NUM2 = '2';
    public static final int KEY_NUM3 = '3';
    public static final int KEY_NUM4 = '4';
    public static final int KEY_NUM5 = '5';
    public static final int KEY_NUM6 = '6';
    public static final int KEY_NUM7 = '7';
    public static final int KEY_NUM8 = '8';
    public static final int KEY_NUM9 = '9';

    public static final int KEY_UP = 0x10;
    public static final int KEY_DOWN = 0x11;
    public static final int KEY_LEFT = 0x0E;
    public static final int KEY_RIGHT = 0x0F;
    public static final int KEY_FIRE = 0xA7;
    public static final int KEY_SOFT_LEFT = 0xA4;
    public static final int KEY_SOFT_RIGHT = 0xA5;
    public static final int KEY_CLEAR = 0x01;
    public static final int KEY_SEND = 10;
    public static final int KEY_CALL = 0xB4;
    public static final int KEY_END = 0xB5;
    public static final int KEY_EDIT = 0x12;
    public static final int KEY_A = 'A';
    public static final int KEY_SPACE = 0x05;

    // Not guest scan codes: the emulator handles these itself.
    public static final int HOST_SAVE_STATE = 0x10001;
    public static final int HOST_LOAD_STATE = 0x10002;

    public static boolean isHostKey(int keyCode) {
        return keyCode == HOST_SAVE_STATE || keyCode == HOST_LOAD_STATE;
    }
}
