/*
 *  Squeezelite Android
 *
 *  (c) Craig Drummond 2025-2026 <craig.p.drummond@gmail.com>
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

import android.Manifest;
import android.app.ActivityManager;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.bluetooth.BluetoothDevice;
import android.bluetooth.BluetoothManager;
import android.content.Context;
import android.content.pm.PackageManager;
import android.os.Build;
import android.util.Log;

import androidx.annotation.RequiresPermission;
import androidx.core.app.ActivityCompat;
import androidx.core.app.NotificationManagerCompat;

import java.lang.reflect.Method;
import java.util.Set;


public class Utils {
    public static final String LOG_TAG = "SqueezeliteUI";

    static public boolean notificationAllowed(Context context, String channelId) {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            debug("Check if notif permission granted");
            if (ActivityCompat.checkSelfPermission(context, Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED) {
                debug("No notif permission");
                return false;
            }
        }
        if (!NotificationManagerCompat.from(context).areNotificationsEnabled()) {
            debug("Notifs are disabled");
            return false;
        }
        if (channelId != null && android.os.Build.VERSION.SDK_INT >= android.os.Build.VERSION_CODES.O) {
            NotificationManager mgr = (NotificationManager) context.getSystemService(Context.NOTIFICATION_SERVICE);
            NotificationChannel channel = mgr.getNotificationChannel(channelId);
            if (null!=channel) {
                debug("Channel " + channelId + " importance " + channel.getImportance());
                return channel.getImportance() != NotificationManager.IMPORTANCE_NONE;
            }
        }
        debug("Notifs are allowed");
        return true;
    }

    // An Eversolo player (the DMP-A8): its firmware has Eversolo's audio sink, the route the native
    // player plays DSD through there (android.c es_init)
    public static boolean isEversolo() {
        return new java.io.File("/system/lib64/libaudiosink.so").exists() ||
               new java.io.File("/system/lib/libaudiosink.so").exists();
    }

    // The user chose the Eversolo's own now playing screen (Prefs.EVERSOLO_NOW_PLAYING_KEY): this app
    // then shows none of its own
    public static boolean useEversoloNowPlaying(Context context) {
        return isEversolo() && Prefs.get(context).getBoolean(Prefs.EVERSOLO_NOW_PLAYING_KEY, Prefs.DEFAULT_EVERSOLO_NOW_PLAYING);
    }

    // The Squeezelite Eversolo helper app (the eversolo-helper module): it holds the media session the
    // Eversolo's own now playing screen shows, so that the Eversolo closes it, not this player, when
    // another source takes its DAC (EversoloHelperLink)
    public static final String EVERSOLO_HELPER_PACKAGE = "org.lyrion.squeezelite.eversolo";

    public static boolean isEversoloHelperInstalled(Context context) {
        try {
            context.getPackageManager().getPackageInfo(EVERSOLO_HELPER_PACKAGE, 0);
            return true;
        } catch (PackageManager.NameNotFoundException e) {
            return false;
        }
    }

    // Starts the helper for a moment (MainActivity, each time the app is opened), whatever the now
    // playing setting. Android sends nothing to an app that has not run since it was installed or was
    // force-stopped, and the helper removes itself on a signal: the player's removal, or a boot with no
    // player (its BootReceiver; left behind on the A8 2026-11-13 when it had never been started)
    public static void wakeEversoloHelper(Context context) {
        if (!isEversolo() || !isEversoloHelperInstalled(context)) {
            return;
        }
        final Context app = context.getApplicationContext();
        final android.content.ServiceConnection connection = new android.content.ServiceConnection() {
            @Override public void onServiceConnected(android.content.ComponentName name, android.os.IBinder service) { }
            @Override public void onServiceDisconnected(android.content.ComponentName name) { }
        };
        try {
            app.bindService(new android.content.Intent().setComponent(new android.content.ComponentName(
                                EVERSOLO_HELPER_PACKAGE, EVERSOLO_HELPER_PACKAGE + ".NowPlayingService")),
                            connection, Context.BIND_AUTO_CREATE);
        } catch (SecurityException e) {
            warn("Eversolo helper: start refused - " + e);
        }
        // Unbound whatever bindService returned, as Android asks
        new android.os.Handler(android.os.Looper.getMainLooper()).postDelayed(() -> {
            try {
                app.unbindService(connection);
            } catch (IllegalArgumentException ignored) {
            }
        }, 3000);
    }

    // The Eversolo's own now playing screen chosen, with the helper there to show it
    public static boolean useEversoloHelper(Context context) {
        return useEversoloNowPlaying(context) && isEversoloHelperInstalled(context);
    }

    public static boolean isPlayerRunning(Context context) {
        ActivityManager manager = (ActivityManager) context.getSystemService(Context.ACTIVITY_SERVICE);
        for (ActivityManager.RunningServiceInfo service : manager.getRunningServices(Integer.MAX_VALUE)) {
            // Android Auto may hold the service bound without a player, so only a started one counts
            if (service.started && service.service.getClassName().equals(PlayerService.class.getCanonicalName())) {
                return true;
            }
        }
        return false;
    }

    public static boolean isEmpty(String str) {
        return null==str || str.isEmpty();
    }

    public static int toInt(String str, int def) {
        try {
            return Integer.parseInt(str);
        } catch (NumberFormatException ignored) {
            return def;
        }
    }

    public static class BtDevice implements Comparable {
        public BtDevice(String name, String mac) {
            this.name = name;
            this.mac = mac;
        }
        public String name;
        public String mac;

        @Override
        public int compareTo(Object o) {
            if (null==name) { // Should never happen, but...
                if (null==mac) {
                    return -1;
                }
                return mac.compareTo(((BtDevice)o).mac);
            }
            return name.compareTo(((BtDevice)o).name);
        }
    }

    @RequiresPermission(Manifest.permission.BLUETOOTH_CONNECT)
    public static String getName(BluetoothDevice dev) {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            String alias = dev.getAlias();
            if (!isEmpty(alias)) {
                return alias;
            }
        }

        String name = dev.getName();
        if (!isEmpty(name)) {
            return name;
        }

        String mac = dev.getAddress();
        if (!isEmpty(mac)) {
            return mac;
        }
        return "?";
    }

    public static BtDevice getConnectedDevice(Context context) {
        return getConnectedDevice(context, null, null);
    }

    // First connected device whose MAC is in macs (any, if null), other than exceptMac
    public static BtDevice getConnectedDevice(Context context, Set<String> macs, String exceptMac) {
        BluetoothManager btManager = (BluetoothManager) context.getSystemService(Context.BLUETOOTH_SERVICE);
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.S || ActivityCompat.checkSelfPermission(context, Manifest.permission.BLUETOOTH_CONNECT) == PackageManager.PERMISSION_GRANTED) {
            Method isConnectedMethod;
            try {
                isConnectedMethod = BluetoothDevice.class.getDeclaredMethod("isConnected", (Class[]) null);
                isConnectedMethod.setAccessible(true);
            } catch (Exception e) {
                Utils.error("Failed to get BluetoothDevice.isConnected method", e);
                return null;
            }
            Set<BluetoothDevice> bonded = btManager.getAdapter().getBondedDevices();
            for (BluetoothDevice dev: bonded) {
                String mac = dev.getAddress();
                if ((null!=macs && !macs.contains(mac)) || (null!=exceptMac && exceptMac.equals(mac))) {
                    continue;
                }
                try {
                    if ((boolean) isConnectedMethod.invoke(dev, (Object[]) null)) {
                        return new BtDevice(getName(dev), dev.getAddress());
                    }
                } catch (Exception ignored) {
                }
            }
        }
        return null;
    }

    private static String logPrefix() {
        StackTraceElement[] st = Thread.currentThread().getStackTrace();
        if (st.length>4) {
            // Remove org.lyrion.squeezelite.
            return "["+st[4].getClassName().substring(23)+"."+st[4].getMethodName()+"] ";
        }
        return "";
    }

    public static void verbose(String message) {
        if (BuildConfig.DEBUG) {
            Log.v(LOG_TAG, logPrefix() + message);
        }
    }

    public static void debug(String message) {
        if (BuildConfig.DEBUG) {
            Log.d(LOG_TAG, logPrefix() + message);
        }
    }

    public static void info(String message) {
        if (BuildConfig.DEBUG) {
            Log.i(LOG_TAG, logPrefix() + message);
        }
    }

    public static void warn(String message) {
        if (BuildConfig.DEBUG) {
            Log.w(LOG_TAG, logPrefix() + message);
        }
    }

    public static void warn(String message, Throwable t) {
        if (BuildConfig.DEBUG) {
            Log.w(LOG_TAG, logPrefix() + message, t);
        }
    }

    public static void error(String message) {
        if (BuildConfig.DEBUG) {
            Log.e(LOG_TAG, logPrefix() + message);
        }
    }

    public static void error(String message, Throwable t) {
        if (BuildConfig.DEBUG) {
            Log.e(LOG_TAG, logPrefix() + message, t);
        }
    }
}
