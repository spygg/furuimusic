package cn.furui.music;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.os.Build;
import android.os.IBinder;
import android.os.PowerManager;
import android.util.Log;

/**
 * 升级包下载期间的前台服务 + PARTIAL_WAKE_LOCK。
 *
 * 为什么需要它：下载在后台跑，用户点完「下载更新」往往直接切走甚至锁屏。
 * ColorOS / OPPO 这类 ROM 会把没有前台服务的后台进程冻结（OplusHansManager，
 * scene: LcdOff），CPU 睡眠后网络回调不再到达，QNetworkReply 的空闲超时就会
 * 直接把「切后台」变成「下载失败」，而且切镜像会丢掉已下载字节。
 *
 * Android 14（targetSdk 34）要求 startForeground 带类型，清单里还要声明
 * FOREGROUND_SERVICE_DATA_SYNC 权限，否则抛 MissingForegroundServiceTypeException。
 * 下载结束 / 失败 / 取消都必须 stop()，否则通知会一直挂着。
 */
public class UpdateService extends Service {
    private static final String TAG = "FuruiMusicUpdate";
    private static final String CHANNEL_ID = "furui_update";
    private static final int NOTIFICATION_ID = 1010502;

    private static volatile UpdateService sInstance;
    private static volatile String sText = "";
    private static volatile int sPercent = -1;

    private NotificationManager mNotificationManager;
    private PowerManager.WakeLock mWakeLock;

    /** 开始（或复用）下载前台服务。重复调用无副作用。 */
    public static void start(Context ctx, String text, int percent) {
        setStatus(text, percent);
        if (ctx == null)
            return;
        try {
            Intent intent = new Intent(ctx, UpdateService.class);
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O)
                ctx.startForegroundService(intent);
            else
                ctx.startService(intent);
        } catch (Throwable t) {
            Log.w(TAG, "start failed", t);
        }
        UpdateService service = sInstance;
        if (service != null)
            service.refresh();
    }

    public static void setStatus(String text, int percent) {
        sText = text == null ? "" : text;
        sPercent = percent;
        UpdateService service = sInstance;
        if (service != null)
            service.refresh();
    }

    public static void stop(Context ctx) {
        sText = "";
        sPercent = -1;
        if (ctx != null) {
            try {
                ctx.stopService(new Intent(ctx, UpdateService.class));
            } catch (Throwable t) {
                Log.w(TAG, "stop failed", t);
            }
        }
        UpdateService service = sInstance;
        if (service != null)
            service.shutdown();
    }

    @Override
    public void onCreate() {
        super.onCreate();
        sInstance = this;
        mNotificationManager = (NotificationManager) getSystemService(Context.NOTIFICATION_SERVICE);
        createChannel();

        Notification notification = buildNotification();
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            startForeground(NOTIFICATION_ID, notification,
                    android.content.pm.ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC);
        } else {
            startForeground(NOTIFICATION_ID, notification);
        }
        acquireWakeLock();
        Log.i(TAG, "foreground service started, text=" + sText);
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        refresh();
        return START_NOT_STICKY;
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }

    @Override
    public void onDestroy() {
        shutdown();
        super.onDestroy();
    }

    private void refresh() {
        if (mNotificationManager == null)
            return;
        try {
            mNotificationManager.notify(NOTIFICATION_ID, buildNotification());
        } catch (Throwable t) {
            Log.w(TAG, "notify failed", t);
        }
    }

    private void acquireWakeLock() {
        try {
            if (mWakeLock == null) {
                PowerManager pm = (PowerManager) getSystemService(Context.POWER_SERVICE);
                if (pm != null) {
                    mWakeLock = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK,
                            "FuruiMusic:update");
                    mWakeLock.setReferenceCounted(false);
                }
            }
            if (mWakeLock != null && !mWakeLock.isHeld())
                mWakeLock.acquire();
        } catch (Throwable t) {
            Log.w(TAG, "wake lock failed", t);
        }
    }

    private Notification buildNotification() {
        Notification.Builder builder = Build.VERSION.SDK_INT >= Build.VERSION_CODES.O
                ? new Notification.Builder(this, CHANNEL_ID)
                : new Notification.Builder(this);
        String text = sText.isEmpty() ? "正在下载更新包…" : sText;
        builder.setSmallIcon(android.R.drawable.stat_sys_download)
                .setContentTitle("福瑞音乐 · 正在下载更新")
                .setContentText(text)
                .setContentIntent(launchAppIntent())
                .setOnlyAlertOnce(true)
                .setShowWhen(false)
                .setOngoing(true)
                .setVisibility(Notification.VISIBILITY_PUBLIC);
        if (sPercent >= 0 && sPercent <= 100)
            builder.setProgress(100, sPercent, false);
        else
            builder.setProgress(0, 0, true);
        return builder.build();
    }

    private void createChannel() {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.O || mNotificationManager == null)
            return;
        NotificationChannel channel = new NotificationChannel(CHANNEL_ID, "更新下载",
                NotificationManager.IMPORTANCE_LOW);
        channel.setDescription("下载应用更新包时的后台保活通知");
        channel.setShowBadge(false);
        mNotificationManager.createNotificationChannel(channel);
    }

    private PendingIntent launchAppIntent() {
        Intent intent = getPackageManager().getLaunchIntentForPackage(getPackageName());
        if (intent == null)
            return null;
        intent.addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP | Intent.FLAG_ACTIVITY_CLEAR_TOP);
        int flags = Build.VERSION.SDK_INT >= Build.VERSION_CODES.M
                ? PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE
                : PendingIntent.FLAG_UPDATE_CURRENT;
        return PendingIntent.getActivity(this, 0, intent, flags);
    }

    private void shutdown() {
        if (mWakeLock != null) {
            try {
                if (mWakeLock.isHeld())
                    mWakeLock.release();
            } catch (Throwable ignored) {
            }
            mWakeLock = null;
        }
        if (mNotificationManager != null) {
            try {
                mNotificationManager.cancel(NOTIFICATION_ID);
            } catch (Throwable ignored) {
            }
        }
        sInstance = null;
    }
}
