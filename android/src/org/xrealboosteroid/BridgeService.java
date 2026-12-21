package org.xrealboosteroid;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.ServiceInfo;
import android.os.Build;
import android.os.IBinder;
import android.util.Log;

import java.io.IOException;

/**
 * Foreground service that keeps the lightweight glasses bridge (TCP :27196 + UDP :27195)
 * alive and unfrozen by Android 14/15 even when the phone screen is dimmed or off.
 */
public final class BridgeService extends Service {
    static final String PREFS = "xreal_boosteroid";
    static final String ACTION_STOP = "org.xrealboosteroid.STOP_BRIDGE";
    private static final String CHANNEL_ID = "xreal_boosteroid_bridge";
    private static final String TAG = "XrealBoosteroidSvc";

    private static volatile GlassesBridge sBridge;

    static GlassesBridge bridge() {
        return sBridge;
    }

    static void ensureStarted(Context ctx) {
        Intent i = new Intent(ctx, BridgeService.class);
        try {
            ctx.startForegroundService(i);
        } catch (RuntimeException e) {
            Log.w(TAG, "Cannot start foreground service: " + e.getMessage());
        }
    }

    @Override
    public void onCreate() {
        super.onCreate();
        startForegroundCompat();
        if (sBridge == null) {
            GlassesBridge b = new GlassesBridge(this::buildSyncJson);
            try {
                b.start();
                sBridge = b;
            } catch (IOException e) {
                Log.e(TAG, "Failed to start bridge: " + e.getMessage());
            }
        }
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        if (intent != null && ACTION_STOP.equals(intent.getAction())) {
            stopSelf();
            return START_NOT_STICKY;
        }
        startForegroundCompat();
        return START_STICKY;
    }

    @Override
    public void onDestroy() {
        GlassesBridge b = sBridge;
        sBridge = null;
        if (b != null) b.close();
        super.onDestroy();
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }

    private void startForegroundCompat() {
        NotificationManager nm = getSystemService(NotificationManager.class);
        if (nm != null && nm.getNotificationChannel(CHANNEL_ID) == null) {
            NotificationChannel ch = new NotificationChannel(
                    CHANNEL_ID, "Мост XREAL Boosteroid", NotificationManager.IMPORTANCE_LOW);
            ch.setSound(null, null);
            nm.createNotificationChannel(ch);
        }
        Intent open = new Intent(this, MainActivity.class);
        PendingIntent pi = PendingIntent.getActivity(this, 0, open,
                PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);
        Intent stop = new Intent(this, BridgeService.class).setAction(ACTION_STOP);
        PendingIntent stopPi = PendingIntent.getService(this, 1, stop,
                PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);

        Notification n = new Notification.Builder(this, CHANNEL_ID)
                .setSmallIcon(android.R.drawable.ic_media_play)
                .setContentTitle("XREAL Boosteroid")
                .setContentText("Мост авторизации и геймпада для очков активен")
                .setContentIntent(pi)
                .addAction(new Notification.Action.Builder((android.graphics.drawable.Icon) null, "Остановить", stopPi).build())
                .setOngoing(true)
                .build();

        if (Build.VERSION.SDK_INT >= 34) {
            startForeground(1, n, ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK);
        } else {
            startForeground(1, n);
        }
    }

    private String buildSyncJson(boolean isLaunch) {
        SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
        boolean fullHd = p.getBoolean("res_1080", true);
        boolean fps60 = p.getBoolean("fps_60", true);
        boolean audioOn = p.getBoolean("audio_on", true);
        int bitrateKbps = p.getInt("bitrate_mbps", 0) * 1000;
        return Json.stringify(Json.obj(
                "access_token", p.getString("access_token", ""),
                "refresh_token", p.getString("refresh_token", ""),
                "user_data", p.getString("user_data", ""),
                "device_id", p.getString("device_id", ""),
                "user_id", p.getString("user_id", ""),
                "email", p.getString("email", ""),
                "app_id", p.getInt("selected_app_id", 0),
                "width", fullHd ? 1920 : 1280,
                "height", fullHd ? 1080 : 720,
                "fps", fps60 ? 60 : 30,
                "bitrate", bitrateKbps,
                "audio", audioOn ? 1 : 0));
    }
}
