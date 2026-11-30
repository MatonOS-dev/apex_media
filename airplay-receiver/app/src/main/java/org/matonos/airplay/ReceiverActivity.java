package org.matonos.airplay;

import android.Manifest;
import android.app.Activity;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.os.Bundle;
import android.view.Gravity;
import android.view.ViewGroup;
import android.widget.LinearLayout;
import android.widget.Switch;
import android.widget.TextView;

public final class ReceiverActivity extends Activity {
    private Switch receiverSwitch;
    private TextView status;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        LinearLayout layout = new LinearLayout(this);
        layout.setOrientation(LinearLayout.VERTICAL);
        layout.setPadding(32, 32, 32, 32);
        layout.setGravity(Gravity.CENTER_VERTICAL);

        TextView title = new TextView(this);
        title.setText("AirPlay");
        title.setTextSize(26);
        title.setTextColor(Color.BLACK);
        layout.addView(title, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        receiverSwitch = new Switch(this);
        receiverSwitch.setText("Receive AirPlay audio");
        receiverSwitch.setTextSize(18);
        LinearLayout.LayoutParams switchParams = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        switchParams.topMargin = 28;
        layout.addView(receiverSwitch, switchParams);

        status = new TextView(this);
        status.setTextSize(14);
        status.setTextColor(Color.DKGRAY);
        LinearLayout.LayoutParams statusParams = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        statusParams.topMargin = 16;
        layout.addView(status, statusParams);
        setContentView(layout);

        receiverSwitch.setChecked(ReceiverService.isEnabled(this));
        updateStatus();
        receiverSwitch.setOnCheckedChangeListener((button, enabled) -> {
            if (enabled && checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS)
                    != PackageManager.PERMISSION_GRANTED) {
                receiverSwitch.setOnCheckedChangeListener(null);
                receiverSwitch.setChecked(false);
                receiverSwitch.setOnCheckedChangeListener((view, checked) -> onToggle(checked));
                requestPermissions(new String[]{Manifest.permission.POST_NOTIFICATIONS}, 41);
                return;
            }
            onToggle(enabled);
        });
    }

    private void onToggle(boolean enabled) {
        ReceiverService.setEnabled(this, enabled);
        Intent intent = new Intent(this, ReceiverService.class);
        if (enabled) startForegroundService(intent);
        else stopService(intent);
        updateStatus();
    }

    private void updateStatus() {
        status.setText(ReceiverService.isEnabled(this)
                ? "AirPlay audio can connect to this device."
                : "AirPlay receiving is off.");
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        if (requestCode != 41) return;
        if (grantResults.length == 0 || grantResults[0] != PackageManager.PERMISSION_GRANTED) {
            android.util.Log.e(ReceiverService.TAG,
                    "POST_NOTIFICATIONS permission denied; AirPlay receiver remains off");
            receiverSwitch.setChecked(false);
            updateStatus();
            return;
        }
        receiverSwitch.setChecked(true);
    }
}
