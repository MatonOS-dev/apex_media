package org.matonos.airplay;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.util.Log;

public final class BootReceiver extends BroadcastReceiver {
    @Override
    public void onReceive(Context context, Intent intent) {
        if (!Intent.ACTION_BOOT_COMPLETED.equals(intent.getAction())) return;
        if (ReceiverService.isEnabled(context)) {
            try {
                context.startForegroundService(new Intent(context, ReceiverService.class));
            } catch (RuntimeException e) {
                Log.e(ReceiverService.TAG, "Could not start enabled AirPlay receiver after boot", e);
                throw e;
            }
        }
    }
}
