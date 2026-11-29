/*
 * Copyright (c) 2021 EKA2L1 Team
 * Copyright (c) 2020 Yury Kharchenko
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

public class Constants {
    public static final String ACTION_EDIT = "config.edit";
    public static final String ACTION_EDIT_PROFILE = "config.edit.profile";
    public static final String ACTION_LAUNCH_GAME = "emu.launch";
    public static final String KEY_ACTION = "action";

    public static final String KEY_RESTART = "restart";
    public static final String KEY_RESTART_IMMEDIATELY = "restartImmediately";

    public static final String KEY_CONFIG_PATH = "configPath";
    public static final String KEY_PROFILE_NAME = "profileName";
    public static final String KEY_PROFILE_CREATE = "profileCreate";
    public static final String KEY_PROFILE_CHANGED = "profileChanged";
    public static final String KEY_PROFILE_CREATED = "profileCreated";
    public static final String KEY_PROFILE_LOADED = "profileLoaded";
    public static final String KEY_NAME = "name";
    public static final String KEY_ID = "id";
    public static final String KEY_ADDRESS = "address";
    public static final String KEY_PORT = "port";
    public static final String KEY_ADDRESS_CHANGED = "addressChanged";

    public static final String KEY_APP_UID = "appUid";
    public static final String KEY_APP_NAME = "appName";
    public static final String KEY_DEVICE_CODE = "appDeviceCode";
    public static final String KEY_APP_IS_SHORTCUT = "appIsShortcut";
    public static final String KEY_PHONE_BOOT = "phoneBoot";

    public static final String PREF_DEFAULT_PROFILE = "default_profile";
    public static final String PREF_STORAGE_WARNING_SHOWN = "storage-warning-shown";
    public static final String PREF_PENDING_PHONE_BOOT_AT = "pending-phone-boot-at";
    public static final String PREF_KEEP_SCREEN = "enable-wakelock";
    public static final String PREF_STATUSBAR = "enable-statusbar";
    public static final String PREF_THEME = "theme";
    public static final String PREF_ACTIONBAR = "enable-actionbar";
    public static final String PREF_VIBRATION = "enable-vibration";
    public static final String PREF_EMULATOR_DIR = "emulator-dir";
    public static final String PREF_LANGUAGE = "language";
    public static final String PREF_RTOS_LEVEL = "rtos-level";
    public static final String PREF_ANDROID = "pref_android";
    public static final String PREF_GENERAL = "pref_general";
    public static final String PREF_SYSTEM= "pref_system";
    public static final String PREF_BT_NETPLAY = "pref_bt_netplay";
    public static final String PREF_BT_NETPLAY_DIRECT_IP_MAN = "pref_bt_netplay_direct_ips_manager";
    public static final String PREF_BT_NETPLAY_PORT_OFFSET = "btnet-port-offset";
    public static final String PREF_BT_NETPLAY_PASSWORD = "btnet-password";
    public static final String PREF_GRID_APP_LIST = "grid-applist";
    public static final String PREF_LAUNCH_FILE_DIR = "launch-file-dir";
}
