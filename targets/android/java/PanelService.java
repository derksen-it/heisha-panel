package org.heisha.panel;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Intent;
import android.os.IBinder;
import android.os.Handler;
import android.os.Looper;
import android.widget.Toast;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

public final class PanelService extends Service {
    private static final ExecutorService workers = Executors.newSingleThreadExecutor();
    private ScreenshotServer screenshots;
    private static final String CHANNEL = "heat_pump";

    @Override public void onCreate() {
        super.onCreate();
        getSystemService(NotificationManager.class).createNotificationChannel(
            new NotificationChannel(CHANNEL, "Heat pump connection", NotificationManager.IMPORTANCE_LOW));
        PendingIntent open = PendingIntent.getActivity(this, 0, new Intent(this, Panel.class),
                                                       PendingIntent.FLAG_IMMUTABLE);
        startForeground(1, new Notification.Builder(this, CHANNEL)
            .setSmallIcon(android.R.drawable.stat_notify_sync)
            .setContentTitle("Heisha Panel")
            .setContentText("Panel running. Remove it from Recents to stop.")
            .setContentIntent(open).setOngoing(true).build());
        screenshots = new ScreenshotServer();
        screenshots.start();
        workers.execute(() -> {
            if (!Panel.start()) new Handler(Looper.getMainLooper()).post(() -> {
                Toast.makeText(this, "Cannot start panel workers", Toast.LENGTH_LONG).show();
                stopSelf();
            });
        });
    }

    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        return START_NOT_STICKY;
    }

    @Override public IBinder onBind(Intent intent) { return null; }

    @Override public void onDestroy() {
        if (screenshots != null) screenshots.close();
        workers.execute(Panel::stop);
        super.onDestroy();
    }
}
