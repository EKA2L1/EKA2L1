/*
 * Copyright (c) 2020 EKA2L1 Team
 * Copyright (c) 2012- PPSSPP Project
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

import static com.github.eka2l1.emu.Constants.PREF_EMULATOR_DIR;
import static com.github.eka2l1.emu.Constants.PREF_VIBRATION;

import android.Manifest;
import android.annotation.SuppressLint;
import android.app.Activity;
import android.content.ContentResolver;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.database.Cursor;
import android.graphics.Bitmap;
import android.net.Uri;
import android.net.wifi.WifiManager;
import android.os.Build;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.os.ParcelFileDescriptor;
import android.os.Process;
import android.os.Vibrator;
import android.provider.DocumentsContract;
import android.view.Surface;
import android.view.ViewGroup;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.TextView;

import androidx.annotation.RequiresApi;
import androidx.appcompat.app.AlertDialog;
import androidx.core.app.ActivityCompat;
import androidx.core.content.PermissionChecker;
import androidx.documentfile.provider.DocumentFile;

import com.github.eka2l1.BuildConfig;
import com.github.eka2l1.R;
import com.github.eka2l1.applist.AppItem;
import com.github.eka2l1.settings.AppDataStore;
import com.github.eka2l1.util.FileUtils;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;
import java.io.FileWriter;
import java.io.IOException;
import java.io.InputStream;
import java.util.ArrayList;

import io.reactivex.Completable;
import io.reactivex.Single;

public class Emulator {
    public static final String APP_CONFIG_FILE = "/config.json";
    public static final String APP_KEY_LAYOUT_FILE = "/VirtualKeyboardLayout";
    public static final String APP_BACKGROUND_IMAGE_FILE = "/background";

    public static final int INSTALL_DEVICE_ERROR_NONE = 0;
    public static final int INSTALL_DEVICE_ERROR_NOT_EXIST = 1;
    public static final int INSTALL_DEVICE_ERROR_INSUFFICENT = 2;
    public static final int INSTALL_DEVICE_ERROR_RPKG_CORRUPT = 3;
    public static final int INSTALL_DEVICE_ERROR_DETERMINE_PRODUCT_FAIL = 4;
    public static final int INSTALL_DEVICE_ERROR_ALREADY_EXIST = 5;
    public static final int INSTALL_DEVICE_ERROR_GENERAL_FAILURE = 6;
    public static final int INSTALL_DEVICE_ERROR_ROM_FAIL_TO_COPY = 7;
    public static final int INSTALL_DEVICE_ERROR_VPL_FILE_INVALID = 8;
    public static final int INSTALL_DEVICE_ERROR_ROFS_CORRUPTED = 9;
    public static final int INSTALL_DEVICE_ERROR_ROM_CORRUPTED = 10;
    public static final int INSTALL_DEVICE_ERROR_FPSX_CORRUPTED = 11;

    private static final int STORAGE_ERROR_SUCCESS = 0;
    private static final int STORAGE_ERROR_UNKNOWN = -1;
    private static final int STORAGE_ERROR_NOT_FOUND = -2;
    private static final int STORAGE_ERROR_DISK_FULL = -3;
    private static final int STORAGE_ERROR_ALREADY_EXISTS = -4;

    public static final int INSTALL_NG_GAME_ERROR_NONE = 0;
    public static final int INSTALL_NG_GAME_ERROR_NO_GAME_DATA_FOLDER = 1;
    public static final int INSTALL_NG_GAME_ERROR_MORE_THAN_ONE_DATA_FOLDER = 2;
    public static final int INSTALL_NG_GAME_ERROR_NO_GAME_REGISTERATION_INFO = 3;
    public static final int INSTALL_NG_GAME_ERROR_REGISTERATION_CORRUPTED = 4;
    public static final int INSTALL_NG_GAME_ERROR_GENERAL = 5;


    private static final String[] columns = new String[] {
        DocumentsContract.Document.COLUMN_DISPLAY_NAME,
        DocumentsContract.Document.COLUMN_SIZE,
        DocumentsContract.Document.COLUMN_FLAGS,
        DocumentsContract.Document.COLUMN_MIME_TYPE,  // check for MIME_TYPE_DIR
        DocumentsContract.Document.COLUMN_LAST_MODIFIED
    };

    @SuppressLint("StaticFieldLeak")
    private static Context context;
    private static boolean phoneSessionActive;
    private static boolean vibrationEnabled;
    private static Vibrator vibrator;
    private static WifiManager.MulticastLock multicastLock;
    private static AlertDialog inputDialog;

    private static AlertDialog questionDialog;
    private static long questionDialogId;

    private static String emulatorDir;
    private static String persistentDataDir;
    private static String compatDir;
    private static String configsDir;
    private static String profilesDir;
    private static String scriptsDir;
    private static String screenshotDir;
    private static boolean init;
    private static int debugControlPort;
    private static java.lang.ref.WeakReference<android.app.Activity> debugHost = new java.lang.ref.WeakReference<>(null);
    private static java.lang.ref.WeakReference<android.app.Activity> debugScreen = new java.lang.ref.WeakReference<>(null);

    public static void configureDebugControl(android.app.Activity activity, Intent intent) {
        if (intent.hasExtra("debug_control_port")) {
            int port = intent.getIntExtra("debug_control_port", 0);
            if (port < 1 || port > 65535) throw new IllegalArgumentException("debug_control_port must be 1..65535");
            if (init && port != debugControlPort) throw new IllegalStateException("Restart the app to change the control port");
            debugControlPort = port;
        }
        if (activity instanceof EmulatorActivity) debugScreen = new java.lang.ref.WeakReference<>(activity);
        else debugHost = new java.lang.ref.WeakReference<>(activity);
    }

    public static boolean isDebugControlEnabled() { return debugControlPort != 0; }

    @SuppressLint("unused")
    public static void debugLaunchApp(long uid) {
        new Handler(Looper.getMainLooper()).post(() -> {
            android.app.Activity host = debugHost.get();
            if (host == null) host = debugScreen.get();
            if (host == null) return;
            Intent intent = new Intent(host, EmulatorActivity.class);
            intent.putExtra(Constants.KEY_APP_UID, uid);
            intent.putExtra(Constants.KEY_APP_NAME, String.format("0x%08X", uid));
            intent.putExtra("debug_control_port", debugControlPort);
            host.startActivity(intent);
        });
    }

    @SuppressLint("unused")
    public static void debugCloseApp() {
        android.app.Activity screen = debugScreen.get();
        new Handler(Looper.getMainLooper()).post(() -> {
            if (debugScreen.get() == screen) debugScreen.clear();
            if (screen != null) screen.finish();
        });
    }

    @SuppressLint("unused")
    public static void debugContentChanged() {
        new Handler(Looper.getMainLooper()).post(() -> {
            android.app.Activity host = debugHost.get();
            if (host != null && debugScreen.get() == null) host.recreate();
        });
    }

    private static boolean load;

    static {
        System.loadLibrary("native-lib");
    }

    public static void initializePath(Context context) {
        Emulator.context = context;

        final String defaultEmulatorDir = FileUtils.isExternalStorageLegacy()
                ? Environment.getExternalStorageDirectory() + "/EKA2L1/"
                : context.getExternalFilesDir(null).getPath() + "/";

        // Order is important :) The settings store holds the working directory
        // override, so it stays in the default directory, which is always reachable.
        persistentDataDir = defaultEmulatorDir;

        final String customDir = AppDataStore.getAndroidStore().getString(PREF_EMULATOR_DIR, null);
        emulatorDir = FileUtils.isUsableWorkingDir(customDir)
                ? FileUtils.ensureTrailingSeparator(customDir)
                : defaultEmulatorDir;

        compatDir = emulatorDir + "compat/";
        configsDir = emulatorDir + "android/configs/";
        profilesDir = emulatorDir + "android/profiles/";
        scriptsDir = emulatorDir + "scripts/";
        screenshotDir = Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_PICTURES) + "/EKA2L1/";

        vibrationEnabled = AppDataStore.getAndroidStore().getBoolean(PREF_VIBRATION, true);
    }

    public static void initializeFolders() {
        File folder = new File(emulatorDir);
        if (!folder.exists()) {
            folder.mkdirs();
        }
        File nomedia = new File(emulatorDir, ".nomedia");
        if (!nomedia.exists()) {
            try {
                nomedia.createNewFile();
            } catch (IOException e) {
                e.printStackTrace();
            }
        }

        File configsFolder = new File(configsDir);
        if (!configsFolder.exists()) {
            configsFolder.mkdirs();
        }
        File profilesFolder = new File(profilesDir);
        if (!profilesFolder.exists()) {
            profilesFolder.mkdirs();
        }
        File scriptsFolder = new File(scriptsDir);
        if (!scriptsFolder.exists()) {
            scriptsFolder.mkdirs();
        }
        File screenshotFolder = new File(screenshotDir);
        if (!screenshotFolder.exists()) {
            screenshotFolder.mkdirs();
        }

        boolean shouldUpdate = checkUpdate();
        updateFolder("resources", shouldUpdate);
        updateFolder("patch", shouldUpdate);
        copyFolder("compat", shouldUpdate);
        copyFolder("scripts", shouldUpdate);

        setDirectory(emulatorDir);
    }

    private static boolean checkUpdate() {
        boolean result = false;
        File versionFile = new File(emulatorDir, "version");
        String version = FileUtils.readFromFile(versionFile);
        if (!version.equals(BuildConfig.GIT_HASH)) {
            result = true;
            FileUtils.writeToFile(BuildConfig.GIT_HASH, versionFile);
        }
        return result;
    }

    private static void updateFolder(String folderName, boolean shouldUpdate) {
        File patchFolder = new File(emulatorDir, folderName);
        if (shouldUpdate || !patchFolder.exists()) {
            if (patchFolder.exists()) {
                FileUtils.deleteDirectory(patchFolder);
            }
            FileUtils.copyAssetFolder(context, folderName, emulatorDir + folderName);
        }
    }

    private static void copyFolder(String folderName, boolean shouldUpdate) {
        File patchFolder = new File(emulatorDir, folderName);
        if (shouldUpdate || !patchFolder.exists()) {
            FileUtils.copyAssetFolder(context, folderName, emulatorDir + folderName);
        }
    }

    public static String getEmulatorDir() {
        return emulatorDir;
    }
    public static String getPersistentDataDir() { return persistentDataDir; }

    public static String getCompatDir() {
        return compatDir;
    }

    public static String getProfilesDir() {
        return profilesDir;
    }

    public static String getConfigsDir() {
        return configsDir;
    }
    public static String getScreenshotDir() {
        return screenshotDir;
    }

    public static Single<ArrayList<AppItem>> getAppsList() {
        return Single.create(emitter -> {
            checkInit();
            String[] apps = getApps();
            ArrayList<AppItem> items = new ArrayList<>();
            for (int i = 0; i < apps.length; i += 2) {
                long appUid = Long.parseLong(apps[i]);
                Bitmap finalIcon = getAppIcon(appUid);

                AppItem item = new AppItem(appUid, 0, apps[i + 1], finalIcon);
                items.add(item);
            }
            emitter.onSuccess(items);
        });
    }

    public static ArrayList<AppItem> getPackagesList() {
        String[] packages = getPackages();
        ArrayList<AppItem> items = new ArrayList<>();
        for (int i = 0; i < packages.length; i += 3) {
            AppItem item = new AppItem(Long.parseLong(packages[i]), Long.parseLong(packages[i + 1]), packages[i + 2], null);
            items.add(item);
        }
        return items;
    }

    public static Completable subscribeInstallDevice(String rpkgPath, String romPath, boolean installRPKG,
                                                     boolean isolateDrives) {
        return Completable.create(emitter -> {
            int installResult = installDevice(rpkgPath, romPath, installRPKG, isolateDrives);

            if (installResult == 0) {
                emitter.onComplete();
            } else {
                emitter.onError(new IOException(Integer.toString(installResult)));
            }
        });
    }

    public static Completable subscribeInstallApp(String path) {
        return Completable.create(emitter -> {
            int installResult = installApp(path);

            if (installResult == 0) {
                emitter.onComplete();
            } else {
                emitter.onError(new IOException(Integer.toString(installResult)));
            }
        });
    }

    private static void checkInit() {
        if (!init && load) {
            throw new IllegalStateException("Emulator is not initialized");
        }
        if (!init) {
            init = startNative(debugControlPort);
            load = true;
            if (!init) {
                throw new IllegalStateException("Emulator is not initialized");
            }
        }
    }

    public static void initializeForShortcutLaunch(Context context) {
        initializePath(context);
        initializeFolders();

        checkInit();
    }

    public static void setContext(Context context) {
        Emulator.context = context;
    }

    public static void setVibration(boolean vibrationEnabled) {
        Emulator.vibrationEnabled = vibrationEnabled;
    }

    @SuppressLint("unused")
    public static boolean vibrate(int duration) {
        if (!vibrationEnabled) {
            return false;
        }
        if (vibrator == null) {
            vibrator = (Vibrator) context.getSystemService(Context.VIBRATOR_SERVICE);
        }
        if (vibrator == null || !vibrator.hasVibrator()) {
            return false;
        }
        vibrator.vibrate(duration);
        return true;
    }

    @SuppressLint("unused")
    public static void stopVibrate() {
        if (vibrator != null) {
            vibrator.cancel();
        }
    }

    @SuppressLint("unused")
    public static synchronized void setMulticastLock(boolean held) {
        if (multicastLock == null) {
            if (context == null) {
                return;
            }
            WifiManager wifiManager = (WifiManager) context.getApplicationContext().getSystemService(Context.WIFI_SERVICE);
            if (wifiManager == null) {
                return;
            }
            multicastLock = wifiManager.createMulticastLock("EKA2L1 netplay");
            multicastLock.setReferenceCounted(false);
        }
        if (held) {
            multicastLock.acquire();
        } else if (multicastLock.isHeld()) {
            multicastLock.release();
        }
    }

    @SuppressLint("unused")
    public static ClassLoader getAppClassLoader() {
        return context.getClassLoader();
    }

    public static int openContentUri(String uriString, String mode) {
        try {
            Uri uri = Uri.parse(uriString);
            ParcelFileDescriptor filePfd = context.getContentResolver().openFileDescriptor(uri, mode);
            if (filePfd == null) {
                return -1;
            }
            return filePfd.detachFd();
        } catch (Exception e) {
            e.printStackTrace();
            return -1;
        }
    }

    public static int contentUriCreateDirectory(String rootTreeUri, String dirName) {
        try {
            Uri uri = Uri.parse(rootTreeUri);
            DocumentFile documentFile = DocumentFile.fromTreeUri(context, uri);
            if (documentFile != null) {
                DocumentFile createdDir = documentFile.createDirectory(dirName);
                return createdDir != null ? STORAGE_ERROR_SUCCESS : STORAGE_ERROR_UNKNOWN;
            } else {
                return STORAGE_ERROR_UNKNOWN;
            }
        } catch (Exception e) {
            e.printStackTrace();
            return STORAGE_ERROR_UNKNOWN;
        }
    }

    public static int contentUriCreateFile(String rootTreeUri, String fileName) {
        try {
            Uri uri = Uri.parse(rootTreeUri);
            DocumentFile documentFile = DocumentFile.fromTreeUri(context, uri);
            if (documentFile != null) {
                // TODO: Check the file extension and choose MIME type appropriately.
                DocumentFile createdFile = documentFile.createFile("application/octet-stream", fileName);
                return createdFile != null ? STORAGE_ERROR_SUCCESS : STORAGE_ERROR_UNKNOWN;
            } else {
                return STORAGE_ERROR_UNKNOWN;
            }
        } catch (Exception e) {
            e.printStackTrace();
            return STORAGE_ERROR_UNKNOWN;
        }
    }

    // NOTE: The destination is the parent directory! This means that contentUriCopyFile
    // cannot rename things as part of the operation.
    @RequiresApi(api = Build.VERSION_CODES.N)
    public static int contentUriMoveFile(String srcFileUri, String srcParentDirUri, String dstParentDirUri) {
        try {
            Uri srcUri = Uri.parse(srcFileUri);
            Uri srcParentUri = Uri.parse(srcParentDirUri);
            Uri dstParentUri = Uri.parse(dstParentDirUri);
            return DocumentsContract.moveDocument(context.getContentResolver(), srcUri,
                    srcParentUri, dstParentUri) != null ? STORAGE_ERROR_SUCCESS : STORAGE_ERROR_UNKNOWN;
        } catch (Exception e) {
            e.printStackTrace();
            return STORAGE_ERROR_UNKNOWN;
        }
    }

    @RequiresApi(api = Build.VERSION_CODES.N)
    public static int contentUriCopyFile(String srcFileUri, String dstParentDirUri) {
        try {
            Uri srcUri = Uri.parse(srcFileUri);
            Uri dstParentUri = Uri.parse(dstParentDirUri);
            return DocumentsContract.copyDocument(context.getContentResolver(), srcUri,
                    dstParentUri) != null ? STORAGE_ERROR_SUCCESS : STORAGE_ERROR_UNKNOWN;
        } catch (Exception e) {
            e.printStackTrace();
            return STORAGE_ERROR_UNKNOWN;
        }
    }

    public static int contentUriRemoveFile(String fileName) {
        try {
            Uri uri = Uri.parse(fileName);
            DocumentFile documentFile = DocumentFile.fromSingleUri(context, uri);
            if (documentFile != null) {
                return documentFile.delete() ? STORAGE_ERROR_SUCCESS : STORAGE_ERROR_UNKNOWN;
            } else {
                return STORAGE_ERROR_UNKNOWN;
            }
        } catch (Exception e) {
            e.printStackTrace();
            return STORAGE_ERROR_UNKNOWN;
        }
    }

    public static int contentUriRenameFileTo(String fileUri, String newName) {
        try {
            Uri uri = Uri.parse(fileUri);
            // Due to a design flaw, we can't use DocumentFile.renameTo().
            // Instead we use the DocumentsContract API directly.
            // See https://stackoverflow.com/questions/37168200/android-5-0-new-sd-card-access-api-documentfile-renameto-unsupportedoperation.
            Uri newUri = DocumentsContract.renameDocument(context.getContentResolver(), uri, newName);
            return STORAGE_ERROR_SUCCESS;
        } catch (Exception e) {
            // TODO: More detailed exception processing.
            e.printStackTrace();
            return STORAGE_ERROR_UNKNOWN;
        }
    }

    private static String cursorToString(Cursor c) {
        final int flags = c.getInt(2);
        // Filter out any virtual or partial nonsense.
        // There's a bunch of potentially-interesting flags here btw,
        // to figure out how to set access flags better, etc.
        if ((flags & (DocumentsContract.Document.FLAG_PARTIAL |
                DocumentsContract.Document.FLAG_VIRTUAL_DOCUMENT)) != 0) {
            return null;
        }

        final String mimeType = c.getString(3);
        final boolean isDirectory = mimeType.equals(DocumentsContract.Document.MIME_TYPE_DIR);
        final String documentName = c.getString(0);
        final long size = c.getLong(1);
        final long lastModified = c.getLong(4);

        String str = "F|";
        if (isDirectory) {
            str = "D|";
        }
        return str + size + "|" + documentName + "|" + lastModified;
    }

    public static String contentUriGetFileInfo(String fileName) {
        Cursor c = null;
        try {
            Uri uri = Uri.parse(fileName);
            final ContentResolver resolver = context.getContentResolver();
            c = resolver.query(uri, columns, null, null, null);
            if (c.moveToNext()) {
                String str = cursorToString(c);
                return str;
            } else {
                return null;
            }
        } catch (Exception e) {
            e.printStackTrace();
            return null;
        } finally {
            if (c != null) {
                c.close();
            }
        }
    }

    private static void closeQuietly(AutoCloseable closeable) {
        if (closeable != null) {
            try {
                closeable.close();
            } catch (RuntimeException rethrown) {
                throw rethrown;
            } catch (Exception ignored) {
            }
        }
    }

    public static boolean contentUriFileExists(String fileUri) {
        Cursor c = null;
        try {
            Uri uri = Uri.parse(fileUri);
            c = context.getContentResolver().query(uri, new String[]
                    { DocumentsContract.Document.COLUMN_DOCUMENT_ID },
                    null, null, null);
            return c.getCount() > 0;
        } catch (Exception e) {
            // Log.w(TAG, "Failed query: " + e);
            return false;
        } finally {
            closeQuietly(c);
        }
    }

    public static boolean isExternalStoragePreservedLegacy() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            // In 29 and later, we can check whether we got preserved storage legacy.
            return Environment.isExternalStorageLegacy();
        } else {
            // In 28 and earlier, we won't call this - we'll still request an exception.
            return false;
        }
    }

    // TODO: Maybe add a cheaper version that doesn't extract all the file information?
    // TODO: Replace with a proper query:
    // * https://stackoverflow.com/questions/42186820/documentfile-is-very-slow
    public static String[] listContentUriDir(String uriString) {
        Cursor c = null;
        try {
            Uri uri = Uri.parse(uriString);
            final ContentResolver resolver = context.getContentResolver();
            final Uri childrenUri = DocumentsContract.buildChildDocumentsUriUsingTree(
                    uri, DocumentsContract.getDocumentId(uri));
            final ArrayList<String> listing = new ArrayList<>();
            c = resolver.query(childrenUri, columns, null, null, null);
            while (c.moveToNext()) {
                String str = cursorToString(c);
                if (str != null) {
                    listing.add(str);
                }
            }
            // Is ArrayList weird or what?
            String[] strings = new String[listing.size()];
            return listing.toArray(strings);
        }
        catch (IllegalArgumentException e) {
            // Due to sloppy exception handling in resolver.query, we get this wrapping
            // a FileNotFoundException if the directory doesn't exist.
            return new String[]{};
        }
        catch (Exception e) {
            e.printStackTrace();
            return new String[]{};
        } finally {
            if (c != null) {
                c.close();
            }
        }
    }

    public static void showInputDialog(String initialText, int maxLen) {
        new Handler(Looper.getMainLooper()).post(() -> {
            if (inputDialog == null) {
                EditText editText = new EditText(context);
                editText.setLines(3);
                editText.setText(initialText);
                float density = context.getResources().getDisplayMetrics().density;
                LinearLayout linearLayout = new LinearLayout(context);
                LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                        ViewGroup.LayoutParams.WRAP_CONTENT);
                int margin = (int) (density * 20);
                params.setMargins(margin, 0, margin, 0);
                linearLayout.addView(editText, params);
                int paddingVertical = (int) (density * 16);
                int paddingHorizontal = (int) (density * 8);
                editText.setPadding(paddingHorizontal, paddingVertical, paddingHorizontal, paddingVertical);
                AlertDialog.Builder builder = new AlertDialog.Builder(context)
                        .setTitle(R.string.enter_text)
                        .setView(linearLayout)
                        .setPositiveButton(android.R.string.ok, (dialogInterface, i) -> {
                            Emulator.submitInput(editText.getText().toString());
                            inputDialog = null;
                        })
                        .setNegativeButton(android.R.string.cancel, (dialogInterface, i) -> {
                            Emulator.submitInput("");
                            inputDialog = null;
                        });
                inputDialog = builder.create();
                inputDialog.show();
            }
        });
    }

    private static void finishQuestionDialog(long id, int result) {
        if (questionDialog != null && questionDialogId == id) {
            questionDialog = null;
            submitQuestionDialogResponse(id, result);
        }
    }

    public static void showQuestionDialog(long id, String text, String yesText, String noText) {
        new Handler(Looper.getMainLooper()).post(() -> {
            if (questionDialog == null) {
                LinearLayout linearLayout = new LinearLayout(context);
                LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                        ViewGroup.LayoutParams.WRAP_CONTENT);

                float density = context.getResources().getDisplayMetrics().density;
                int margin = (int) (density * 20);
                params.setMargins(margin, 0, margin, 0);

                TextView textView = new TextView(context);
                textView.setText(text);

                linearLayout.addView(textView, params);

                AlertDialog.Builder builder = new AlertDialog.Builder(context)
                        .setTitle(R.string.notify_dialog_title)
                        .setView(linearLayout);

                if ((yesText == null) || (yesText.length() == 0)) {
                    builder = builder.setPositiveButton(android.R.string.ok, (dialogInterface, i) -> {
                        finishQuestionDialog(id, 0);
                    });
                } else {
                    builder = builder.setPositiveButton(yesText, (dialogInterface, i) -> {
                        finishQuestionDialog(id, 0);
                    });
                }

                if (noText != null && !noText.isEmpty()) {
                    builder = builder.setNegativeButton(noText, (dialogInterface, i) -> {
                        finishQuestionDialog(id, 1);
                    });
                }

                questionDialog = builder.create();
                questionDialogId = id;
                questionDialog.setOnCancelListener(dialog -> finishQuestionDialog(id, -1));
                questionDialog.show();
            }
        });
    }

    public static void closeQuestionDialog(long id) {
        new Handler(Looper.getMainLooper()).post(() -> {
            if (questionDialog != null && questionDialogId == id) {
                questionDialog.dismiss();
                questionDialog = null;
            }
        });
    }

    public static void closeInputDialog() {
        new Handler(Looper.getMainLooper()).post(() -> {
            if (inputDialog != null) {
                Emulator.submitInput("");
                inputDialog.dismiss();
                inputDialog = null;
            }
        });
    }

    private static native void debugCloseNative();

    public static void exitInstance() {
        if (isDebugControlEnabled()) { debugCloseNative(); debugCloseApp(); return; }
        Process.killProcess(Process.myPid());
    }

    @SuppressLint("unused")
    public static boolean prepareAudioRecord() {
        if (ActivityCompat.checkSelfPermission(context, Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED) {
            return true;
        }
        if (context instanceof EmulatorActivity && !isPhoneBootConfigured()) {
            // Never block the emulator's OS thread on an Android permission dialog.
            // Phone boot does not need the microphone, so do not cover the shell
            // with a permission prompt there. In normal mode the user can grant it
            // and the next input stream open will use the mic.
            ((EmulatorActivity) context).requestPermissionsNoWait(new String[] { Manifest.permission.RECORD_AUDIO });
        }
        return false;
    }

    @SuppressLint("unused")
    public static boolean openWebPage(String url) {
        Uri webpage = Uri.parse(url);
        Intent intent = new Intent(Intent.ACTION_VIEW, webpage);

        try {
            context.startActivity(intent);
            return true;
        } catch (Exception ex) {
            ex.printStackTrace();
            return false;
        }
    }

    public static boolean isInitialized() {
        return init;
    }

    public static boolean isPhoneSessionActive() {
        return phoneSessionActive;
    }

    public static void setPhoneSessionActive(boolean active) {
        phoneSessionActive = active;
    }

    public static void clearPhoneBootConfigured() {
        if (isPhoneBootConfigured()) {
            setPhoneBootConfigured(false);
        }
    }

    /**
     * The native phone boot flag is persisted in config.yml because it must be
     * known before the first set_device(): service registration happens during
     * that reset and the ROM shell owns the UI service names.
     */
    public static boolean isPhoneBootConfigured() {
        File config = new File(emulatorDir, "config.yml");
        if (!config.isFile()) {
            return false;
        }
        boolean enabled = false;
        boolean entryPhone = false;
        try (BufferedReader reader = new BufferedReader(new FileReader(config))) {
            String line;
            while ((line = reader.readLine()) != null) {
                line = line.trim();
                if (line.startsWith("boot-startup-sequence:")) {
                    enabled = line.substring(line.indexOf(':') + 1).trim().equalsIgnoreCase("true");
                } else if (line.startsWith("boot-startup-entry:")) {
                    entryPhone = line.substring(line.indexOf(':') + 1).trim().equalsIgnoreCase("phone");
                }
            }
        } catch (IOException e) {
            return false;
        }
        return enabled && entryPhone;
    }

    public static void setPhoneBootConfigured(boolean enabled) {
        File config = new File(emulatorDir, "config.yml");
        StringBuilder content = new StringBuilder();
        boolean sawSequence = false;
        boolean sawEntry = false;
        if (config.isFile()) {
            try (BufferedReader reader = new BufferedReader(new FileReader(config))) {
                String line;
                while ((line = reader.readLine()) != null) {
                    String trimmed = line.trim();
                    if (trimmed.startsWith("boot-startup-sequence:")) {
                        line = "boot-startup-sequence: " + (enabled ? "true" : "false");
                        sawSequence = true;
                    } else if (trimmed.startsWith("boot-startup-entry:")) {
                        line = "boot-startup-entry: " + (enabled ? "phone" : "sysstart.exe");
                        sawEntry = true;
                    }
                    content.append(line).append('\n');
                }
            } catch (IOException e) {
                return;
            }
        }
        if (!sawSequence) {
            content.append("boot-startup-sequence: ").append(enabled ? "true" : "false").append('\n');
        }
        if (!sawEntry) {
            content.append("boot-startup-entry: ").append(enabled ? "phone" : "sysstart.exe").append('\n');
        }
        try (FileWriter writer = new FileWriter(config, false)) {
            writer.write(content.toString());
        } catch (IOException ignored) {
        }
    }

    private static native void setDirectory(String path);

    private static native boolean startNative(int debugControlPort);

    private static native String[] getApps();

    public static native void launchApp(int uid);

    public static native void bootPhone();

    public static native void surfaceChanged(Surface surface, int width, int height);

    public static native void surfaceDestroyed();

    public static native void surfaceRedrawNeeded();

    public static native void pressKey(int key, int keyState);

    public static native void touchScreen(int x, int y, int z, int action, int id);

    public static native int installApp(String path);

    public static native String[] getDevices();

    public static native String[] getDeviceFirmwareCodes();

    public static native void setCurrentDevice(int id, boolean isTemporary);

    public static native void setDeviceName(int id, String newName);

    public static native void rescanDevices();

    public static native boolean deleteDevice(int id);

    public static native int getCurrentDevice();

    // Falls back to the current device when the code is null or unknown.
    public static native boolean isTouchScreenDevice(String firmwareCode);

    public static native int installDevice(String rpkgPath, String romPath, boolean installRPKG, boolean isolateDrives);

    public static native boolean doesRomNeedRPKG(String romPath);

    public static native String[] getPackages();

    public static native void uninstallPackage(int uid, int extIndex);

    public static native void mountSdCard(String path);

    public static native int installNGageGame(String path);

    public static native void loadConfig();

    public static native boolean validHostMapping(String hostname, String target);

    public static native void setLanguage(int languageId);

    public static native void setRtosLevel(int level);

    public static native void updateAppSetting(int uid);

    public static native int[] getScreenModeSizes();

    public static native Bitmap getAppIcon(long uid);

    public static native String[] getLanguageIds();

    public static native String[] getLanguageNames();

    public static native void setScreenParams(int backgroundColor, int scaleRatio, int scaleType, int gravity, String bgImgPath, float bgImgOpacity, boolean bgImgKeepAspect);

    public static native boolean runTest(String testName);

    public static native void submitInput(String text);


    public static native void submitQuestionDialogResponse(long id, int value);

    public static native String[] getSuccessInstalledLicenseGames();
    public static native String[] getFailedInstalledLicenseGames();
    public static native boolean installNG2Licenses(String content);
    public static native void setCurrentMMCID(String newMMCID);
    public static native boolean saveScreenshotTo(String filePath);
}
