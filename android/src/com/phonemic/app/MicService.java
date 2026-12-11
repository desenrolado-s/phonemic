package com.phonemic.app;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.os.Build;
import android.os.IBinder;
import android.os.PowerManager;

public class MicService extends Service {
    public static final String ACTION_START = "com.phonemic.app.START";
    public static final String ACTION_STOP = "com.phonemic.app.STOP";
    public static final String EXTRA_HOST = "host";
    public static final String EXTRA_PORT = "port";
    public static final String EXTRA_TCP = "tcp";
    public static final String EXTRA_DSP = "dsp";

    private static final String CHANNEL_ID = "phonemic_channel";
    private static final int NOTIF_ID = 101;

    public interface UiObserver {
        void onServiceState(boolean active, String status, String error);
        void onServiceTelemetry(int levelPct, int rttMs);
    }

    private static volatile MicService instance;
    private static volatile UiObserver observer;
    private static volatile boolean active = false;
    private static volatile String lastStatus = "Desconectado";
    private static volatile String lastError = null;
    private static volatile float currentGain = 1.0f;
    private static volatile boolean currentMuted = false;

    private AudioStreamer streamer;
    private PowerManager.WakeLock wakeLock;

    public static void setObserver(UiObserver obs) {
        observer = obs;
        if (obs != null) {
            obs.onServiceState(active, lastStatus, lastError);
        }
    }

    public static boolean isActive() {
        return active;
    }

    public static void setGain(float gain) {
        currentGain = gain;
        MicService s = instance;
        if (s != null && s.streamer != null) {
            s.streamer.setGain(gain);
        }
    }

    public static void setMuted(boolean muted) {
        currentMuted = muted;
        MicService s = instance;
        if (s != null && s.streamer != null) {
            s.streamer.setMuted(muted);
        }
    }

    public static boolean isMuted() {
        return currentMuted;
    }

    @Override
    public void onCreate() {
        super.onCreate();
        instance = this;
        createNotificationChannel();
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        if (intent == null || ACTION_STOP.equals(intent.getAction())) {
            stopStreaming();
            stopSelf();
            return START_NOT_STICKY;
        }

        if (ACTION_START.equals(intent.getAction())) {
            String host = intent.getStringExtra(EXTRA_HOST);
            int port = intent.getIntExtra(EXTRA_PORT, 5555);
            boolean tcp = intent.getBooleanExtra(EXTRA_TCP, false);
            boolean dsp = intent.getBooleanExtra(EXTRA_DSP, true);

            Notification notif = buildNotification("Transmitindo para " + host + ":" + port);
            if (Build.VERSION.SDK_INT >= 30) {
                startForeground(NOTIF_ID, notif, ServiceInfo.FOREGROUND_SERVICE_TYPE_MICROPHONE);
            } else {
                startForeground(NOTIF_ID, notif);
            }

            acquireWakeLock();
            startStreaming(host, port, tcp, dsp);
        }

        return START_NOT_STICKY;
    }

    private void startStreaming(String host, int port, boolean tcp, boolean dsp) {
        stopStreaming();
        streamer = new AudioStreamer(host, port, tcp, dsp, new AudioStreamer.Listener() {
            @Override
            public void onStateChanged(boolean connected, String status, String error) {
                active = connected;
                lastStatus = status;
                lastError = error;
                UiObserver obs = observer;
                if (obs != null) {
                    obs.onServiceState(connected, status, error);
                }
                if (!connected && error != null) {
                    stopSelf();
                }
            }

            @Override
            public void onTelemetry(int levelPct, int rttMs) {
                UiObserver obs = observer;
                if (obs != null) {
                    obs.onServiceTelemetry(levelPct, rttMs);
                }
            }
        });
        streamer.setGain(currentGain);
        streamer.setMuted(currentMuted);
        active = true;
        lastStatus = "Conectando...";
        lastError = null;
        streamer.start();
    }

    private void stopStreaming() {
        if (streamer != null) {
            streamer.stop();
            streamer = null;
        }
        active = false;
        currentMuted = false;
        lastStatus = "Desconectado";
        releaseWakeLock();
        UiObserver obs = observer;
        if (obs != null) {
            obs.onServiceState(false, lastStatus, lastError);
        }
    }

    private void acquireWakeLock() {
        if (wakeLock == null) {
            PowerManager pm = (PowerManager) getSystemService(Context.POWER_SERVICE);
            if (pm != null) {
                wakeLock = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "PhoneMic::MicStreamLock");
                wakeLock.acquire();
            }
        }
    }

    private void releaseWakeLock() {
        if (wakeLock != null && wakeLock.isHeld()) {
            wakeLock.release();
        }
        wakeLock = null;
    }

    private void createNotificationChannel() {
        if (Build.VERSION.SDK_INT >= 26) {
            NotificationChannel ch = new NotificationChannel(
                    CHANNEL_ID,
                    "PhoneMic Transmissão",
                    NotificationManager.IMPORTANCE_LOW);
            NotificationManager nm = getSystemService(NotificationManager.class);
            if (nm != null) nm.createNotificationChannel(ch);
        }
    }

    private Notification buildNotification(String text) {
        Intent openIntent = new Intent(this, MainActivity.class);
        PendingIntent pi = PendingIntent.getActivity(
                this, 0, openIntent,
                PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);

        Notification.Builder b = Build.VERSION.SDK_INT >= 26
                ? new Notification.Builder(this, CHANNEL_ID)
                : new Notification.Builder(this);

        return b.setContentTitle("PhoneMic Ativo")
                .setContentText(text)
                .setSmallIcon(android.R.drawable.ic_btn_speak_now)
                .setContentIntent(pi)
                .setOngoing(true)
                .build();
    }

    @Override
    public void onDestroy() {
        stopStreaming();
        if (instance == this) instance = null;
        super.onDestroy();
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }
}
