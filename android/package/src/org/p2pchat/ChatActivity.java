package org.p2pchat;

import android.os.Bundle;
import android.util.Log;

import org.qtproject.qt.android.QtActivityBase;
import org.qtproject.qt.android.bindings.QtActivity;

import java.lang.reflect.Field;
import java.lang.reflect.Method;

// L'activité de l'appli : celle de Qt, qui survit à sa fenêtre en connexion permanente.
//
// Quand son activité est détruite (appli balayée des applis récentes), Qt arrête l'appli et termine le processus
// (QtActivityBase.onDestroy : terminateQtNativeApplication, puis System.exit), sauf s'il croit à un changement de
// configuration (champ m_retainNonConfigurationInstance). En connexion permanente, on le lui fait croire : Qt, Tor et
// les connexions continuent sans fenêtre, sous la garde d'OnlineService, et les messages sont notifiés.
//
// Une nouvelle activité ne peut pas se rattacher à ce Qt : à la réouverture, Qt relance l'appli (QtActivityBase.onCreate
// trouve un Qt démarré : restartApplication). L'historique est sur le disque, et Tor repart de son cache.
//
// Champs et méthodes privés de Qt (6.11), lus par réflexion : introuvables (autre version de Qt), Qt garde son
// comportement, l'appli s'arrête avec sa fenêtre (cf. OnlineService.onTaskRemoved).
public class ChatActivity extends QtActivity
{
    // L'activité affichée ou en arrière-plan, null quand Qt tourne sans fenêtre
    static volatile ChatActivity current;

    private static final Field RETAIN = retainField();

    // Qt peut survivre à son activité (cf. plus haut)
    static boolean canOutliveWindow()
    {
        return RETAIN != null;
    }

    @Override
    public void onCreate(Bundle savedInstanceState)
    {
        current = this;
        super.onCreate(savedInstanceState);
    }

    @Override
    protected void onDestroy()
    {
        if (current == this)
            current = null;
        if (Background.online && !Background.quitting && !isChangingConfigurations() && RETAIN != null) {
            try {
                RETAIN.setBoolean(this, true);
            } catch (IllegalAccessException e) {
                Log.w("p2pchat", "Qt s'arrête avec sa fenêtre : " + e);
            }
        }
        super.onDestroy();
    }

    // Quitter l'appli (cf. Background.quit), activité détruite : ce que Qt fait à la destruction de son activité
    static void terminateQt()
    {
        try {
            final Method terminate = Class.forName("org.qtproject.qt.android.QtNative")
                                         .getDeclaredMethod("terminateQtNativeApplication");
            terminate.setAccessible(true);
            terminate.invoke(null);
        } catch (ReflectiveOperationException | RuntimeException e) {
            Log.w("p2pchat", "arrêt de Qt impossible : " + e);
        }
        System.exit(0);
    }

    private static Field retainField()
    {
        try {
            final Field field = QtActivityBase.class.getDeclaredField("m_retainNonConfigurationInstance");
            field.setAccessible(true);
            return field;
        } catch (ReflectiveOperationException | RuntimeException e) {
            Log.w("p2pchat", "Qt s'arrêtera avec sa fenêtre : " + e);
            return null;
        }
    }
}
