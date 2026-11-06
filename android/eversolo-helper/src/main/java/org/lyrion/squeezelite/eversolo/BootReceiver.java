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

/**
 * Passes Android's boot signal on to the player app. The Eversolo force-stops the player early in
 * each boot (its record, 2026-11-01), and Android sends a force-stopped app no BOOT_COMPLETED, so the
 * player's "Start on boot" never ran. A broadcast addressed to the player's own receiver and marked
 * to include stopped packages still reaches it; the player treats it as its boot signal, so its own
 * "Start on boot" setting decides.
 */
public class BootReceiver extends BroadcastReceiver {
    private static final String PLAYER_BOOT = "org.lyrion.squeezelite.BOOT";
    private static final String PLAYER_RECEIVER = "org.lyrion.squeezelite.CommandReceiver";

    @Override
    public void onReceive(Context context, Intent intent) {
        if (!Intent.ACTION_BOOT_COMPLETED.equals(intent.getAction())) {
            return;
        }
        HelperLog.open(context);
        for (String player : OpenPlayerActivity.PLAYERS) {
            try {
                context.getPackageManager().getPackageInfo(player, 0);
            } catch (PackageManager.NameNotFoundException e) {
                continue;
            }
            HelperLog.line("boot: passed on to " + player);
            context.sendBroadcast(new Intent(PLAYER_BOOT)
                    .setComponent(new ComponentName(player, PLAYER_RECEIVER))
                    .addFlags(Intent.FLAG_INCLUDE_STOPPED_PACKAGES));
        }
    }
}
