package com.nuvinuttx.btproxy;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.Service;
import android.bluetooth.BluetoothAdapter;
import android.bluetooth.BluetoothDevice;
import android.bluetooth.BluetoothSocket;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.net.ConnectivityManager;
import android.net.LinkProperties;
import android.net.Network;
import android.os.Binder;
import android.os.Build;
import android.os.IBinder;

import java.io.IOException;
import java.lang.reflect.Method;
import java.net.Inet4Address;
import java.net.InetAddress;
import java.text.SimpleDateFormat;
import java.util.ArrayDeque;
import java.util.Date;
import java.util.Deque;
import java.util.Locale;
import java.util.UUID;

/**
 * Foreground service that connects to the Garmin nuvi 1390 (RoadTunes) over
 * Bluetooth Classic SPP (UUID 0x1101) and runs SlipProxyEngine.
 */
public class ProxyService extends Service implements SlipProxyEngine.StatsListener {
    public static final UUID SPP_UUID =
            UUID.fromString("00001101-0000-1000-8000-00805F9B34FB");
    public static final String EXTRA_DEVICE_ADDR = "device_addr";
    public static final String EXTRA_SSH_PORT = "ssh_port";
    /** true = accept SSH from other devices on the Wi-Fi (0.0.0.0); default phone-only (127.0.0.1). */
    public static final String EXTRA_SSH_LAN = "ssh_lan";
    private static final String CHANNEL_ID = "nuvi_bt_proxy";
    private static final int NOTIF_ID = 1390;

    public interface UiCallback {
        void onState(boolean running, String status);
        void onStats(long rxPkts, long txPkts, long rxBytes, long txBytes, int activeTcp, int activeUdp);
    }

    public final class LocalBinder extends Binder {
        public ProxyService getService() {
            return ProxyService.this;
        }
    }

    private final LocalBinder binder = new LocalBinder();
    private volatile UiCallback uiCallback;
    private volatile boolean running;
    private volatile String lastStatus = "Stopped";
    private final Deque<String> recentLog = new ArrayDeque<>();
    private final SimpleDateFormat timeFmt = new SimpleDateFormat("HH:mm:ss", Locale.US);
    private BluetoothSocket btSocket;
    private SlipProxyEngine engine;
    private Thread worker;

    public void setUiCallback(UiCallback cb) {
        this.uiCallback = cb;
        if (cb != null) {
            cb.onState(running, lastStatus);
        }
    }

    public String getRecentLog() {
        StringBuilder sb = new StringBuilder();
        synchronized (recentLog) {
            for (String line : recentLog) {
                if (sb.length() > 0) {
                    sb.append('\n');
                }
                sb.append(line);
            }
        }
        return sb.toString();
    }

    public boolean isRunning() {
        return running;
    }

    public void sendPing() {
        SlipProxyEngine e = engine;
        if (e != null) {
            e.sendPing();
        }
    }

    @Override
    public IBinder onBind(Intent intent) {
        return binder;
    }

    @Override
    public void onCreate() {
        super.onCreate();
        createNotificationChannel();
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        if (intent == null) {
            return START_NOT_STICKY;
        }
        String addr = intent.getStringExtra(EXTRA_DEVICE_ADDR);
        int sshPort = intent.getIntExtra(EXTRA_SSH_PORT, 2222);
        boolean sshLan = intent.getBooleanExtra(EXTRA_SSH_LAN, false);
        if (addr == null || addr.isEmpty()) {
            stopSelf();
            return START_NOT_STICKY;
        }
        Notification notif = buildNotification("Connecting to nuvi 1390...");
        if (Build.VERSION.SDK_INT >= 34) {
            startForeground(NOTIF_ID, notif, ServiceInfo.FOREGROUND_SERVICE_TYPE_CONNECTED_DEVICE);
        } else {
            startForeground(NOTIF_ID, notif);
        }
        startProxy(addr, sshPort, sshLan);
        return START_NOT_STICKY;
    }

    @Override
    public void onDestroy() {
        stopProxy();
        super.onDestroy();
    }

    private void startProxy(String addr, int sshPort, boolean sshLan) {
        stopProxy();
        running = true;
        updateStatus("Connecting SPP...");
        worker = new Thread(() -> {
            try {
                BluetoothAdapter adapter = BluetoothAdapter.getDefaultAdapter();
                if (adapter == null || !adapter.isEnabled()) {
                    throw new IOException("Bluetooth is disabled");
                }
                BluetoothDevice dev = adapter.getRemoteDevice(addr);
                adapter.cancelDiscovery();
                btSocket = connectSpp(dev);

                String dns = detectSystemDns();
                engine = new SlipProxyEngine(
                        btSocket.getInputStream(),
                        btSocket.getOutputStream(),
                        "10.0.0.1",
                        "10.0.0.2",
                        sshLan ? "0.0.0.0" : "127.0.0.1",
                        sshPort,
                        dns,
                        this);
                updateStatus("Connected (SSH " + (sshLan ? "Wi-Fi" : "phone-only") + " :" + sshPort + ", DNS "
                        + (dns != null ? dns : "direct") + ")");
                engine.sendPing();
                engine.run();
            } catch (Throwable t) {
                updateStatus("Error: " + t.getMessage());
            } finally {
                cleanup();
                running = false;
                if (lastStatus.startsWith("Connected")) {
                    updateStatus("Disconnected");
                }
                stopForeground(true);
                stopSelf();
            }
        }, "nuvi-bt-proxy");
        worker.start();
    }

    public void stopProxy() {
        running = false;
        cleanup();
    }

    private void cleanup() {
        if (engine != null) {
            engine.stop();
            engine = null;
        }
        if (btSocket != null) {
            try {
                btSocket.close();
            } catch (IOException ignored) {
            }
            btSocket = null;
        }
    }

    private String detectSystemDns() {
        try {
            ConnectivityManager cm = (ConnectivityManager) getSystemService(CONNECTIVITY_SERVICE);
            if (cm != null) {
                Network active = cm.getActiveNetwork();
                if (active != null) {
                    LinkProperties lp = cm.getLinkProperties(active);
                    if (lp != null) {
                        for (InetAddress a : lp.getDnsServers()) {
                            if (a instanceof Inet4Address) {
                                return a.getHostAddress();
                            }
                        }
                    }
                }
            }
        } catch (Throwable ignored) {
        }
        return null;
    }

    private BluetoothSocket connectSpp(BluetoothDevice dev) throws IOException {
        try {
            BluetoothSocket s = dev.createRfcommSocketToServiceRecord(SPP_UUID);
            s.connect();
            return s;
        } catch (IOException e1) {
            updateStatus("Secure SPP failed, trying insecure...");
            try {
                BluetoothSocket s = dev.createInsecureRfcommSocketToServiceRecord(SPP_UUID);
                s.connect();
                return s;
            } catch (IOException e2) {
                updateStatus("Insecure SPP failed, trying channel 3...");
                try {
                    Method m = dev.getClass().getMethod("createRfcommSocket", int.class);
                    BluetoothSocket s = (BluetoothSocket) m.invoke(dev, 3);
                    s.connect();
                    return s;
                } catch (Exception e3) {
                    throw new IOException("All SPP connect methods failed: " + e1.getMessage(), e1);
                }
            }
        }
    }

    private void updateStatus(String s) {
        lastStatus = s;
        String ts;
        synchronized (timeFmt) {
            ts = timeFmt.format(new Date());
        }
        synchronized (recentLog) {
            if (recentLog.size() >= 20) {
                recentLog.removeFirst();
            }
            recentLog.addLast(ts + " " + s);
        }
        NotificationManager nm = (NotificationManager) getSystemService(NOTIFICATION_SERVICE);
        if (nm != null && running) {
            nm.notify(NOTIF_ID, buildNotification(s));
        }
        UiCallback cb = uiCallback;
        if (cb != null) {
            cb.onState(running, s);
        }
    }

    @Override
    public void onEvent(String message) {
        updateStatus(message);
    }

    @Override
    public void onStats(long rxPkts, long txPkts, long rxBytes, long txBytes, int activeTcp, int activeUdp) {
        UiCallback cb = uiCallback;
        if (cb != null) {
            cb.onStats(rxPkts, txPkts, rxBytes, txBytes, activeTcp, activeUdp);
        }
    }

    private void createNotificationChannel() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            NotificationChannel ch = new NotificationChannel(
                    CHANNEL_ID, "nuvi BT Proxy", NotificationManager.IMPORTANCE_LOW);
            NotificationManager nm = (NotificationManager) getSystemService(NOTIFICATION_SERVICE);
            if (nm != null) {
                nm.createNotificationChannel(ch);
            }
        }
    }

    private Notification buildNotification(String text) {
        Notification.Builder b = Build.VERSION.SDK_INT >= Build.VERSION_CODES.O
                ? new Notification.Builder(this, CHANNEL_ID)
                : new Notification.Builder(this);
        return b.setContentTitle("nuvi BT Proxy")
                .setContentText(text)
                .setSmallIcon(android.R.drawable.stat_sys_data_bluetooth)
                .setOngoing(true)
                .build();
    }
}
