package org.p2pchat;

import android.Manifest;
import android.app.Activity;
import android.app.AlarmManager;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.os.Build;
import android.os.SystemClock;
import android.service.notification.StatusBarNotification;

import androidx.core.app.NotificationCompat;

// Vérification périodique des messages, l'appli en arrière-plan.
//
// Android coupe le réseau d'une appli en arrière-plan, puis la gèle. Toutes les 15 minutes, une alarme démarre
// CheckService : un service au premier plan, qui rend le réseau à l'appli pendant 2 minutes (Tor se reconnecte, les
// messages en attente chez les correspondants arrivent, ceux à leur intention partent).
//
// Seulement si l'appli tourne encore : sans elle (processus fermé par Android, ou appli balayée des applis récentes),
// rien ne peut être vérifié, et une notification invite à la rouvrir.
//
// Appelé par l'appli (src/app/phone.cpp, src/notifications/notifier.cpp).
public final class Background
{
    static final long INTERVAL_MS = 15 * 60 * 1000L;
    static final long CHECK_MS = 2 * 60 * 1000L;

    static final String MESSAGES = "messages", CHECKS = "checks";
    static final String MESSAGE_TAG = "message";
    static final int CHECK_ID = 1, STOPPED_ID = 2;

    private static final String PREFS = "background";

    // L'appli (Qt) tourne dans ce processus. Faux dans un processus démarré par l'alarme seule.
    static volatile boolean running;
    // L'appli est à l'écran : pas besoin de vérifier
    static volatile boolean active = true;
    // Notification de message affichée depuis le dernier retour à l'écran (effacée d'elle-même si on l'a touchée)
    private static volatile boolean notified;

    private Background() {}

    // Une vérification commence (cf. phone.cpp)
    static native void checkStarted();

    // Au démarrage de l'appli. texts : nom du canal des messages, nom du canal des vérifications, texte de la
    // notification pendant une vérification, titre et texte de celle qui invite à rouvrir l'appli (traduits par
    // l'appli, gardés pour un processus sans elle).
    public static void start(Context context, String[] texts)
    {
        final Context app = context.getApplicationContext();
        final SharedPreferences.Editor prefs = app.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit();
        final String[] keys = {"messagesChannel", "checksChannel", "checking", "stoppedTitle", "stoppedText"};
        for (int i = 0; i < keys.length && i < texts.length; ++i)
            prefs.putString(keys[i], texts[i]);
        prefs.apply();
        createChannels(app);
        manager(app).cancel(STOPPED_ID);
        running = true;
        schedule(app);
    }

    // Android 13 et plus : les notifications doivent être autorisées. Demandé une fois la fenêtre de l'appli affichée,
    // plutôt que pendant son démarrage. (Juste après, la première ouverture du clavier ne rapetisse pas la fenêtre : il
    // suffit de le refermer et de le rouvrir.)
    public static void requestNotifications(Context context)
    {
        if (Build.VERSION.SDK_INT >= 33 && context instanceof Activity
            && context.checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS)
                   != PackageManager.PERMISSION_GRANTED) {
            final Activity activity = (Activity) context;
            activity.runOnUiThread(() -> activity.requestPermissions(
                new String[] {Manifest.permission.POST_NOTIFICATIONS}, 1));
        }
    }

    public static void setActive(boolean value)
    {
        active = value;
    }

    // Prochaine vérification dans INTERVAL_MS
    static void schedule(Context context)
    {
        final AlarmManager alarms = (AlarmManager) context.getSystemService(Context.ALARM_SERVICE);
        final PendingIntent intent = PendingIntent.getBroadcast(
            context, 0, new Intent(context, CheckReceiver.class),
            PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);
        final long at = SystemClock.elapsedRealtime() + INTERVAL_MS;
        // Alarme exacte : seule à autoriser le démarrage d'un service au premier plan depuis l'arrière-plan
        if (Build.VERSION.SDK_INT < 31 || alarms.canScheduleExactAlarms())
            alarms.setExactAndAllowWhileIdle(AlarmManager.ELAPSED_REALTIME_WAKEUP, at, intent);
        else
            alarms.setAndAllowWhileIdle(AlarmManager.ELAPSED_REALTIME_WAKEUP, at, intent);
    }

    // Message reçu, l'appli pas sous les yeux. Une notification par titre (auteur), remplacée au fil des messages.
    public static void notify(Context context, String title, String text)
    {
        final Context app = context.getApplicationContext();
        final NotificationCompat.Builder n = new NotificationCompat.Builder(app, MESSAGES)
            .setSmallIcon(R.drawable.ic_notify)
            .setContentTitle(title)
            .setContentText(text)
            .setStyle(new NotificationCompat.BigTextStyle().bigText(text))
            .setCategory(NotificationCompat.CATEGORY_MESSAGE)
            .setPriority(NotificationCompat.PRIORITY_HIGH)
            .setAutoCancel(true)
            .setContentIntent(openApp(app));
        post(app, MESSAGE_TAG, title.hashCode(), n);
        notified = true;
    }

    // L'appli revient à l'écran : ses notifications de messages n'ont plus lieu d'être. true s'il y en a eu depuis le
    // dernier retour (l'appli montre alors la conversation du dernier message notifié).
    public static boolean clearMessages(Context context)
    {
        final NotificationManager manager = manager(context);
        for (StatusBarNotification n : manager.getActiveNotifications())
            if (MESSAGE_TAG.equals(n.getTag()))
                manager.cancel(n.getTag(), n.getId());
        final boolean any = notified;
        notified = false;
        return any;
    }

    // Alarme sans l'appli : les vérifications s'arrêtent jusqu'à sa réouverture, on le dit
    static void stopped(Context context)
    {
        final SharedPreferences prefs = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
        createChannels(context);
        final String text = prefs.getString("stoppedText", "");
        post(context, null, STOPPED_ID, new NotificationCompat.Builder(context, MESSAGES)
            .setSmallIcon(R.drawable.ic_notify)
            .setContentTitle(prefs.getString("stoppedTitle", "P2P Chat"))
            .setContentText(text)
            .setStyle(new NotificationCompat.BigTextStyle().bigText(text))
            .setAutoCancel(true)
            .setContentIntent(openApp(context)));
    }

    // Notification affichée pendant une vérification (obligatoire pour un service au premier plan)
    static NotificationCompat.Builder checking(Context context)
    {
        createChannels(context);
        return new NotificationCompat.Builder(context, CHECKS)
            .setSmallIcon(R.drawable.ic_notify)
            .setContentTitle(context.getSharedPreferences(PREFS, Context.MODE_PRIVATE).getString("checking", "P2P Chat"))
            .setPriority(NotificationCompat.PRIORITY_MIN)
            .setSilent(true)
            .setOngoing(true)
            .setContentIntent(openApp(context));
    }

    private static NotificationManager manager(Context context)
    {
        return (NotificationManager) context.getSystemService(Context.NOTIFICATION_SERVICE);
    }

    private static void createChannels(Context context)
    {
        if (Build.VERSION.SDK_INT < 26)
            return;
        final SharedPreferences prefs = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
        final NotificationManager manager = manager(context);
        manager.createNotificationChannel(new NotificationChannel(
            MESSAGES, prefs.getString("messagesChannel", "Messages"), NotificationManager.IMPORTANCE_HIGH));
        manager.createNotificationChannel(new NotificationChannel(
            CHECKS, prefs.getString("checksChannel", "P2P Chat"), NotificationManager.IMPORTANCE_MIN));
    }

    private static PendingIntent openApp(Context context)
    {
        final Intent intent = context.getPackageManager().getLaunchIntentForPackage(context.getPackageName());
        return PendingIntent.getActivity(context, 0, intent,
                                         PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);
    }

    private static void post(Context context, String tag, int id, NotificationCompat.Builder n)
    {
        try {
            manager(context).notify(tag, id, n.build());
        } catch (SecurityException e) {
            // Notifications refusées par l'utilisateur
        }
    }
}
