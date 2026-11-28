/*
 *  Squeezelite Android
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
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 *
 */

package org.lyrion.squeezelite;

import android.app.Activity;
import android.app.PendingIntent;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.PackageInfo;
import android.content.pm.PackageInstaller;
import android.content.pm.PackageManager;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;

import androidx.core.content.ContextCompat;

import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;

/**
 * Installs the Squeezelite Eversolo helper app from the copy carried in this APK
 * (assets/eversolo-helper.apk, app/build.gradle), so an Eversolo needs one download. The helper stays
 * its own package: the Eversolo force-stops the playing app by package name (EversoloHelperLink).
 * Android asks the user to confirm; the Eversolo's own API has an uninstall call but no install one.
 */
public class EversoloHelperInstall {
    private static final String ASSET = "eversolo-helper.apk";
    private static final String RESULT = "org.lyrion.squeezelite.HELPER_INSTALL_RESULT";
    // Asked once per run of the app: a refusal is not asked again until the app is next opened
    private static boolean asked = false;

    // On an Eversolo with its now playing screen chosen: the helper is missing, or older than the
    // copy carried here
    public static boolean needed(Context context) {
        if (asked || !Utils.useEversoloNowPlaying(context)) {
            return false;
        }
        File apk = extract(context);
        if (null == apk) {
            return false;
        }
        PackageManager pm = context.getPackageManager();
        PackageInfo carried = pm.getPackageArchiveInfo(apk.getAbsolutePath(), 0);
        if (null == carried) {
            Utils.warn("Eversolo helper: the carried copy is not readable");
            return false;
        }
        try {
            PackageInfo installed = pm.getPackageInfo(Utils.EVERSOLO_HELPER_PACKAGE, 0);
            return version(installed) < version(carried);
        } catch (PackageManager.NameNotFoundException e) {
            return true;
        }
    }

    private static long version(PackageInfo info) {
        return Build.VERSION.SDK_INT >= Build.VERSION_CODES.P ? info.getLongVersionCode() : info.versionCode;
    }

    private static File extract(Context context) {
        File apk = new File(context.getCacheDir(), ASSET);
        try (InputStream in = context.getAssets().open(ASSET); OutputStream out = new FileOutputStream(apk)) {
            copy(in, out);
            return apk;
        } catch (Exception e) {
            Utils.warn("Eversolo helper: no copy carried in this app - " + e);
            return null;
        }
    }

    private static void copy(InputStream in, OutputStream out) throws java.io.IOException {
        byte[] buf = new byte[65536];
        int n;
        while ((n = in.read(buf)) > 0) {
            out.write(buf, 0, n);
        }
    }

    // Hands the carried copy to Android's installer, which asks the user. done runs on the main
    // thread once Android reports the outcome, whatever it is
    public static void install(final Activity activity, final Runnable done) {
        asked = true;
        final Context app = activity.getApplicationContext();
        final Handler main = new Handler(Looper.getMainLooper());
        final BroadcastReceiver result = new BroadcastReceiver() {
            @Override
            public void onReceive(Context c, Intent intent) {
                int status = intent.getIntExtra(PackageInstaller.EXTRA_STATUS, PackageInstaller.STATUS_FAILURE);
                if (PackageInstaller.STATUS_PENDING_USER_ACTION == status) {
                    Intent prompt = intent.getParcelableExtra(Intent.EXTRA_INTENT);
                    if (null != prompt && !activity.isFinishing()) {
                        activity.startActivity(prompt);
                    }
                    return;
                }
                Utils.info("Eversolo helper install: status " + status + " "
                           + intent.getStringExtra(PackageInstaller.EXTRA_STATUS_MESSAGE));
                app.unregisterReceiver(this);
                done.run();
            }
        };
        ContextCompat.registerReceiver(app, result, new IntentFilter(RESULT), ContextCompat.RECEIVER_NOT_EXPORTED);
        new Thread(() -> {
            try {
                PackageInstaller installer = app.getPackageManager().getPackageInstaller();
                PackageInstaller.SessionParams params = new PackageInstaller.SessionParams(PackageInstaller.SessionParams.MODE_FULL_INSTALL);
                params.setAppPackageName(Utils.EVERSOLO_HELPER_PACKAGE);
                int id = installer.createSession(params);
                try (PackageInstaller.Session session = installer.openSession(id)) {
                    try (InputStream in = app.getAssets().open(ASSET); OutputStream out = session.openWrite(ASSET, 0, -1)) {
                        copy(in, out);
                        session.fsync(out);
                    }
                    // Mutable: Android adds the status to it
                    int flags = PendingIntent.FLAG_UPDATE_CURRENT | (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S ? PendingIntent.FLAG_MUTABLE : 0);
                    PendingIntent sender = PendingIntent.getBroadcast(app, 1, new Intent(RESULT).setPackage(app.getPackageName()), flags);
                    Utils.info("Eversolo helper install: asked");
                    session.commit(sender.getIntentSender());
                }
            } catch (Exception e) {
                Utils.error("Eversolo helper install: failed", e);
                main.post(() -> {
                    try {
                        app.unregisterReceiver(result);
                    } catch (IllegalArgumentException ignored) {
                    }
                    done.run();
                });
            }
        }).start();
    }
}
