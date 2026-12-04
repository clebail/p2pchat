package org.p2pchat;

import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.os.Build;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.PowerManager;

import androidx.core.app.ServiceCompat;

// Vérification des messages (cf. Background) : service au premier plan pendant CHECK_MS. Android rend alors le
// réseau à l'appli et cesse de la geler ; le verrou de veille garde le processeur éveillé, écran éteint.
public class CheckService extends Service
{
    private final Handler m_handler = new Handler(Looper.getMainLooper());
    private final Runnable m_stop = this::stopSelf;
    private PowerManager.WakeLock m_lock;

    @Override
    public int onStartCommand(Intent intent, int flags, int startId)
    {
        ServiceCompat.startForeground(this, Background.CHECK_ID, Background.checking(this).build(),
                                      Build.VERSION.SDK_INT >= 29 ? ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC : 0);
        if (m_lock == null) {
            final PowerManager power = (PowerManager) getSystemService(Context.POWER_SERVICE);
            m_lock = power.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "p2pchat:check");
            m_lock.setReferenceCounted(false);
        }
        m_lock.acquire(Background.CHECK_MS + 10_000);
        m_handler.removeCallbacks(m_stop);
        m_handler.postDelayed(m_stop, Background.CHECK_MS);
        if (Background.running)
            Background.checkStarted();
        return START_NOT_STICKY;
    }

    // Android 15 : temps quotidien des services de synchronisation épuisé
    @Override
    public void onTimeout(int startId, int fgsType)
    {
        stopSelf();
    }

    @Override
    public void onDestroy()
    {
        m_handler.removeCallbacks(m_stop);
        if (m_lock != null && m_lock.isHeld())
            m_lock.release();
        super.onDestroy();
    }

    @Override
    public IBinder onBind(Intent intent)
    {
        return null;
    }
}
