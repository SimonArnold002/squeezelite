/*
 *  Squeezelite Android - Eversolo helper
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

package org.lyrion.squeezelite.eversolo;

import android.content.BroadcastReceiver;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;

import java.net.HttpURLConnection;
import java.net.URL;
import java.util.Arrays;

/**
 * Passes Android's boot signal on to the player app. The Eversolo force-stops the player early in
 * each boot (its record, 2026-11-01), and Android sends a force-stopped app no BOOT_COMPLETED, so the
 * player's "Start on boot" never ran. A broadcast addressed to the player's own receiver and marked
 * to include stopped packages still reaches it; the player treats it as its boot signal, so its own
 * "Start on boot" setting decides.
 *
 * With no player installed (the Eversolo's own Uninstall removes the player alone, and this app has no
 * entry in its app list), this app removes itself: at boot, when Android reports a player removed, and
 * when the Eversolo opens it from its now playing screen (OpenPlayerActivity).
 */
public class BootReceiver extends BroadcastReceiver {
    private static final String PLAYER_BOOT = "org.lyrion.squeezelite.BOOT";
    private static final String PLAYER_RECEIVER = "org.lyrion.squeezelite.CommandReceiver";

    // The Eversolo's own API (its remote app's): removes an installed app with no prompt
    // (zidoo_control AppControlService; run on the A8 2026-11-13: gone in 2 s, nothing on screen)
    private static final String UNINSTALL = "http://127.0.0.1:9529/ZidooControlCenter/Apps/uninstallApp?packageName=";

    @Override
    public void onReceive(Context context, Intent intent) {
        final boolean boot = Intent.ACTION_BOOT_COMPLETED.equals(intent.getAction());
        if (!boot) {
            // Only a player's removal counts (an update over the top is not reported as one)
            String removed = Intent.ACTION_PACKAGE_FULLY_REMOVED.equals(intent.getAction()) && null != intent.getData()
                    ? intent.getData().getSchemeSpecificPart() : null;
            if (!Arrays.asList(OpenPlayerActivity.PLAYERS).contains(removed)) {
                return;
            }
        }
        HelperLog.open(context);
        boolean player = false;
        for (String name : OpenPlayerActivity.PLAYERS) {
            try {
                context.getPackageManager().getPackageInfo(name, 0);
            } catch (PackageManager.NameNotFoundException e) {
                continue;
            }
            player = true;
            if (boot) {
                HelperLog.line("boot: passed on to " + name);
                context.sendBroadcast(new Intent(PLAYER_BOOT)
                        .setComponent(new ComponentName(name, PLAYER_RECEIVER))
                        .addFlags(Intent.FLAG_INCLUDE_STOPPED_PACKAGES));
            }
        }
        if (!player) {
            removeSelf(context.getPackageName(), goAsync());
        }
    }

    // pending: the broadcast this runs for, or null (OpenPlayerActivity)
    static void removeSelf(final String self, final PendingResult pending) {
        HelperLog.line("no player installed: asking the Eversolo to remove this app");
        new Thread(() -> {
            HttpURLConnection conn = null;
            try {
                conn = (HttpURLConnection) new URL(UNINSTALL + self).openConnection();
                conn.setConnectTimeout(2000);
                conn.setReadTimeout(8000);
                // Not reached when it works: the removal ends this process
                HelperLog.line("remove: the Eversolo answered " + conn.getResponseCode());
            } catch (Exception e) {
                HelperLog.line("remove: failed - " + e);
            } finally {
                if (null != conn) {
                    conn.disconnect();
                }
                if (null != pending) {
                    pending.finish();
                }
            }
        }).start();
    }
}
