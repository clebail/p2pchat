package org.p2pchat;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.util.Log;

import androidx.core.content.ContextCompat;

// Alarme de vérification (cf. Background)
public class CheckReceiver extends BroadcastReceiver
{
    @Override
    public void onReceive(Context context, Intent intent)
    {
        if (!Background.running) { // processus démarré par l'alarme : l'appli n'y tourne pas
            Background.stopped(context);
            return;
        }
        Background.schedule(context);
        if (Background.active)
            return; // à l'écran : déjà en ligne
        if (Background.online) { // connexion permanente : le réseau est là, il suffit de réveiller le processeur
            Background.wake(context);
            return;
        }
        try {
            ContextCompat.startForegroundService(context, new Intent(context, CheckService.class));
        } catch (IllegalStateException e) { // démarrage refusé par Android : la prochaine fois
            Log.w("p2pchat", "vérification impossible : " + e);
        }
    }
}
