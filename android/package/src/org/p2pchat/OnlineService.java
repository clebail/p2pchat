package org.p2pchat;

import android.app.Service;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.os.Build;
import android.os.IBinder;

import androidx.core.app.ServiceCompat;

// Connexion permanente (cf. Background) : service au premier plan tant que l'appli tourne, avec sa notification
// discrète. Android garde alors le processus en vie et lui laisse le réseau : Tor reste connecté, les messages
// arrivent dès leur envoi. Le processeur n'est pas tenu éveillé : un paquet reçu le réveille, et l'alarme de
// Background relance les connexions toutes les 15 minutes.
public class OnlineService extends Service
{
    @Override
    public int onStartCommand(Intent intent, int flags, int startId)
    {
        // Relancé par Android après la fin du processus (« service planté ») : l'appli ne tourne pas ici, on le dit
        if (!Background.running) {
            Background.stopped(this);
            stopSelf();
            return START_NOT_STICKY;
        }
        // Android 14 et plus : type « usage particulier » (messagerie sans serveur de notifications). Avant, pas de type.
        ServiceCompat.startForeground(this, Background.ONLINE_ID, Background.online(this).build(),
                                      Build.VERSION.SDK_INT >= 34 ? ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE : 0);
        // Processus fermé par Android malgré tout : pas de redémarrage, l'appli (Qt) ne tournerait pas dedans
        return START_NOT_STICKY;
    }

    // Appli balayée des applis récentes : elle continue sans fenêtre (cf. ChatActivity). Sauf si Qt ne le permet pas :
    // il s'arrête avec sa fenêtre, plus rien n'est reçu. On le dit.
    @Override
    public void onTaskRemoved(Intent rootIntent)
    {
        if (ChatActivity.canOutliveWindow())
            return;
        Background.running = false;
        Background.stopped(this);
        stopSelf();
    }

    @Override
    public IBinder onBind(Intent intent)
    {
        return null;
    }
}
