package com.nuvinuttx.btproxy;

import android.Manifest;
import android.app.Activity;
import android.bluetooth.BluetoothAdapter;
import android.bluetooth.BluetoothDevice;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.graphics.Typeface;
import android.os.Build;
import android.os.Bundle;
import android.os.IBinder;
import android.text.InputType;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.Spinner;
import android.widget.TextView;
import android.widget.Toast;

import java.net.Inet4Address;
import java.net.InetAddress;
import java.net.NetworkInterface;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Set;

/**
 * Simple UI for the unrooted Android Bluetooth SPP SLIP proxy for nuvi 1390.
 */
public class MainActivity extends Activity implements ProxyService.UiCallback {
    private static final int REQ_PERMS = 1001;

    private Spinner deviceSpinner;
    private EditText portInput;
    private CheckBox lanCheck;
    private Button toggleBtn;
    private Button pingBtn;
    private TextView statusText;
    private TextView sshHintText;
    private TextView statsText;
    private TextView logText;
    private String lastSshCmd = "";

    private final List<String> deviceAddrs = new ArrayList<>();
    private ProxyService service;
    private boolean bound;

    private final ServiceConnection conn = new ServiceConnection() {
        @Override
        public void onServiceConnected(ComponentName name, IBinder binder) {
            service = ((ProxyService.LocalBinder) binder).getService();
            service.setUiCallback(MainActivity.this);
            logText.setText(service.getRecentLog());
            bound = true;
        }

        @Override
        public void onServiceDisconnected(ComponentName name) {
            service = null;
            bound = false;
        }
    };

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        ScrollView scroll = new ScrollView(this);
        scroll.setBackgroundColor(Color.parseColor("#15191d"));

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(Color.parseColor("#15191d"));
        int pad = dp(20);
        root.setPadding(pad, pad * 2, pad, pad);

        TextView title = label("nuvi 1390 BT Proxy", 24, Color.WHITE);
        root.addView(title);

        root.addView(spacer(16));
        root.addView(label("Paired Bluetooth Device", 14, Color.parseColor("#8a96a3")));
        deviceSpinner = new Spinner(this);
        root.addView(deviceSpinner);

        Button refreshBtn = new Button(this);
        refreshBtn.setText("Refresh Devices");
        refreshBtn.setOnClickListener(v -> refreshDevices());
        root.addView(refreshBtn);

        root.addView(spacer(12));
        root.addView(label("SSH Forward Port (TCP -> 10.0.0.2:22)", 14, Color.parseColor("#8a96a3")));
        portInput = new EditText(this);
        portInput.setInputType(InputType.TYPE_CLASS_NUMBER);
        portInput.setText("2222");
        portInput.setTextColor(Color.WHITE);
        root.addView(portInput);

        lanCheck = new CheckBox(this);
        lanCheck.setText("Allow SSH from other devices on this Wi-Fi");
        lanCheck.setTextColor(Color.WHITE);
        lanCheck.setChecked(false);
        lanCheck.setOnCheckedChangeListener((b, on) -> updateSshHint());
        root.addView(lanCheck);

        root.addView(spacer(14));
        toggleBtn = new Button(this);
        toggleBtn.setText("Start Proxy");
        toggleBtn.setOnClickListener(v -> onToggle());
        root.addView(toggleBtn);

        pingBtn = new Button(this);
        pingBtn.setText("Send Ping");
        pingBtn.setEnabled(false);
        pingBtn.setOnClickListener(v -> {
            if (service != null) {
                service.sendPing();
            }
        });
        root.addView(pingBtn);

        root.addView(spacer(14));
        statusText = label("Stopped", 16, Color.parseColor("#4ad67a"));
        root.addView(statusText);

        root.addView(spacer(10));
        sshHintText = label("", 14, Color.parseColor("#70b0f0"));
        root.addView(sshHintText);

        Button copyBtn = new Button(this);
        copyBtn.setText("Copy SSH Command");
        copyBtn.setOnClickListener(v -> {
            if (!lastSshCmd.isEmpty()) {
                ClipboardManager cm = (ClipboardManager) getSystemService(CLIPBOARD_SERVICE);
                if (cm != null) {
                    cm.setPrimaryClip(ClipData.newPlainText("ssh", lastSshCmd));
                    Toast.makeText(this, "Copied: " + lastSshCmd, Toast.LENGTH_SHORT).show();
                }
            }
        });
        root.addView(copyBtn);

        root.addView(spacer(10));
        statsText = label("RX 0 pkts (0 B)  TX 0 pkts (0 B)", 14, Color.parseColor("#a8b4c0"));
        root.addView(statsText);

        root.addView(spacer(14));
        root.addView(label("Recent Events", 14, Color.parseColor("#8a96a3")));
        logText = label("", 12, Color.parseColor("#c8d2dc"));
        logText.setTypeface(Typeface.MONOSPACE);
        root.addView(logText);

        scroll.addView(root);
        setContentView(scroll);
        requestNeededPermissions();
        refreshDevices();
        updateSshHint();
    }

    @Override
    protected void onStart() {
        super.onStart();
        Intent i = new Intent(this, ProxyService.class);
        bindService(i, conn, Context.BIND_AUTO_CREATE);
    }

    @Override
    protected void onResume() {
        super.onResume();
        updateSshHint();
    }

    @Override
    protected void onStop() {
        if (bound) {
            if (service != null) {
                service.setUiCallback(null);
            }
            unbindService(conn);
            bound = false;
        }
        super.onStop();
    }

    private void onToggle() {
        if (service != null && service.isRunning()) {
            service.stopProxy();
            stopService(new Intent(this, ProxyService.class));
            return;
        }
        if (!hasBtConnect()) {
            statusText.setText("Grant Bluetooth permission first");
            requestNeededPermissions();
            return;
        }
        int idx = deviceSpinner.getSelectedItemPosition();
        if (idx < 0 || idx >= deviceAddrs.size()) {
            statusText.setText("Pair RoadTunes (PIN 1234) in Bluetooth settings first");
            return;
        }
        int port = parsePort();
        Intent i = new Intent(this, ProxyService.class);
        i.putExtra(ProxyService.EXTRA_DEVICE_ADDR, deviceAddrs.get(idx));
        i.putExtra(ProxyService.EXTRA_SSH_PORT, port);
        i.putExtra(ProxyService.EXTRA_SSH_LAN, lanCheck.isChecked());
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            startForegroundService(i);
        } else {
            startService(i);
        }
        updateSshHint();
    }

    private int parsePort() {
        try {
            int p = Integer.parseInt(portInput.getText().toString().trim());
            return (p >= 1 && p <= 65535) ? p : 2222;
        } catch (NumberFormatException e) {
            return 2222;
        }
    }

    private void updateSshHint() {
        String ip = getLocalIpv4();
        int port = parsePort();
        if (lanCheck != null && lanCheck.isChecked()) {
            lastSshCmd = "ssh -p " + port + " nuvi@" + ip;
            sshHintText.setText("From a PC on the same Wi-Fi (anyone on it can reach the login):\n" + lastSshCmd);
        } else {
            lastSshCmd = "ssh -p " + port + " nuvi@127.0.0.1";
            sshHintText.setText("SSH from this phone only (e.g. Termux):\n" + lastSshCmd);
        }
    }

    private void refreshDevices() {
        deviceAddrs.clear();
        List<String> labels = new ArrayList<>();
        int pick = 0;
        BluetoothAdapter adapter = BluetoothAdapter.getDefaultAdapter();
        if (adapter != null && hasBtConnect()) {
            Set<BluetoothDevice> bonded = adapter.getBondedDevices();
            if (bonded != null) {
                for (BluetoothDevice d : bonded) {
                    String name = d.getName();
                    if (name == null || name.isEmpty()) {
                        name = "Unknown";
                    }
                    if (name.toLowerCase().contains("roadtunes")) {
                        pick = labels.size();
                    }
                    labels.add(name + " (" + d.getAddress() + ")");
                    deviceAddrs.add(d.getAddress());
                }
            }
        }
        ArrayAdapter<String> aa = new ArrayAdapter<>(
                this, android.R.layout.simple_spinner_dropdown_item, labels);
        deviceSpinner.setAdapter(aa);
        if (!labels.isEmpty()) {
            deviceSpinner.setSelection(pick);
        }
    }

    private boolean hasBtConnect() {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.S) {
            return true;
        }
        return checkSelfPermission(Manifest.permission.BLUETOOTH_CONNECT)
                == PackageManager.PERMISSION_GRANTED;
    }

    private void requestNeededPermissions() {
        List<String> perms = new ArrayList<>();
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            if (checkSelfPermission(Manifest.permission.BLUETOOTH_CONNECT)
                    != PackageManager.PERMISSION_GRANTED) {
                perms.add(Manifest.permission.BLUETOOTH_CONNECT);
            }
            if (checkSelfPermission(Manifest.permission.BLUETOOTH_SCAN)
                    != PackageManager.PERMISSION_GRANTED) {
                perms.add(Manifest.permission.BLUETOOTH_SCAN);
            }
        }
        if (Build.VERSION.SDK_INT >= 33
                && checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS)
                != PackageManager.PERMISSION_GRANTED) {
            perms.add(Manifest.permission.POST_NOTIFICATIONS);
        }
        if (!perms.isEmpty()) {
            requestPermissions(perms.toArray(new String[0]), REQ_PERMS);
        }
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] results) {
        super.onRequestPermissionsResult(requestCode, permissions, results);
        if (requestCode == REQ_PERMS) {
            refreshDevices();
        }
    }

    @Override
    public void onState(boolean running, String status) {
        runOnUiThread(() -> {
            statusText.setText(status);
            toggleBtn.setText(running ? "Stop Proxy" : "Start Proxy");
            pingBtn.setEnabled(running);
            if (service != null) {
                logText.setText(service.getRecentLog());
            }
        });
    }

    @Override
    public void onStats(long rxPkts, long txPkts, long rxBytes, long txBytes, int activeTcp, int activeUdp) {
        runOnUiThread(() -> statsText.setText(
                "RX " + rxPkts + " pkts (" + rxBytes + " B)  "
                        + "TX " + txPkts + " pkts (" + txBytes + " B)\n"
                        + "Active TCP: " + activeTcp + "  UDP: " + activeUdp));
    }

    private static String getLocalIpv4() {
        String nonCell = null;
        String cellFallback = null;
        try {
            for (NetworkInterface nif : Collections.list(NetworkInterface.getNetworkInterfaces())) {
                if (!nif.isUp() || nif.isLoopback()) {
                    continue;
                }
                String name = nif.getName().toLowerCase();
                boolean isWifi = name.startsWith("wlan") || name.startsWith("wifi");
                boolean isCell = name.startsWith("rmnet") || name.startsWith("ccmni") || name.startsWith("tun");
                for (InetAddress addr : Collections.list(nif.getInetAddresses())) {
                    if (addr instanceof Inet4Address && !addr.isLoopbackAddress()) {
                        String ip = addr.getHostAddress();
                        if (isWifi) {
                            return ip;
                        }
                        if (!isCell && nonCell == null) {
                            nonCell = ip;
                        } else if (cellFallback == null) {
                            cellFallback = ip;
                        }
                    }
                }
            }
        } catch (Throwable ignored) {
        }
        if (nonCell != null) {
            return nonCell;
        }
        return cellFallback != null ? cellFallback : "<phone-wifi-ip>";
    }

    private TextView label(String text, float sp, int color) {
        TextView tv = new TextView(this);
        tv.setText(text);
        tv.setTextSize(sp);
        tv.setTextColor(color);
        return tv;
    }

    private TextView spacer(int heightDp) {
        TextView tv = new TextView(this);
        tv.setHeight(dp(heightDp));
        return tv;
    }

    private int dp(int v) {
        return Math.round(v * getResources().getDisplayMetrics().density);
    }
}
