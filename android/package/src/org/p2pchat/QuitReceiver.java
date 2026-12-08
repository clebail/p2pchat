package org.p2pchat;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;

// Bouton « Quitter » de la notification de connexion permanente (cf. Background.quit)
public class QuitReceiver extends BroadcastReceiver
{
    @Override
    public void onReceive(Context context, Intent intent)
    {
        Background.quit(context);
    }
}
