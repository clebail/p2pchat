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
import android.net.Uri;
import android.os.Build;
import android.os.PowerManager;
import android.os.SystemClock;
import android.provider.Settings;
import android.service.notification.StatusBarNotification;
import android.util.Log;

import androidx.core.app.NotificationCompat;
import androidx.core.content.ContextCompat;

// Vérification périodique des messages, l'appli en arrière-plan.
//
// Android coupe le réseau d'une appli en arrière-plan, puis la gèle. Toutes les 15 minutes, une alarme démarre
// CheckService : un service au premier plan, qui rend le réseau à l'appli pendant 2 minutes (Tor se reconnecte, les
// messages en attente chez les correspondants arrivent, ceux à leur intention partent).
//
// Connexion permanente (réglage de l'appli, activé par défaut) : OnlineService, un service au premier plan tant que
// l'appli tourne, lui garde le réseau et empêche Android de la fermer. Les messages arrivent alors dès leur envoi ;
// l'alarme ne fait plus que réveiller le processeur un moment pour relancer les connexions, sans CheckService.
// L'exclusion de l'optimisation de la batterie est demandée une fois (sans elle, certains fabricants ferment quand
// même l'appli). L'appli balayée des applis récentes continue sans fenêtre (cf. ChatActivity) ; « Quitter » (menu de
// l'appli) l'arrête pour de bon. La notification du service peut être balayée (Android 13 et plus), ou masquée pour de
// bon en coupant son canal (cf. openOnlineChannel).
//
// Seulement si l'appli tourne encore : sans elle (processus fermé par Android, ou appli balayée des applis récentes
// sans connexion permanente), rien ne peut être vérifié, et une notification invite à la rouvrir.
//
// Appelé par l'appli (src/app/phone.cpp, src/notifications/notifier.cpp).
public final class Background
{
    static final long INTERVAL_MS = 15 * 60 * 1000L;
    static final long CHECK_MS = 2 * 60 * 1000L;

    // Processeur éveillé à chaque alarme, en connexion permanente : le temps que Tor relance les connexions
    static final long WAKE_MS = 60 * 1000L;

    static final String MESSAGES = "messages", CHECKS = "checks", ONLINE = "online";
    static final String MESSAGE_TAG = "message";
    static final int CHECK_ID = 1, STOPPED_ID = 2, ONLINE_ID = 3;

    private static final String PREFS = "background";

    // L'appli (Qt) tourne dans ce processus. Faux dans un processus démarré par l'alarme seule.
    static volatile boolean running;
    // L'appli est à l'écran : pas besoin de vérifier
    static volatile boolean active = true;
    // Connexion permanente : OnlineService tourne
    static volatile boolean online;
    // Notification de message affichée depuis le dernier retour à l'écran (effacée d'elle-même si on l'a touchée)
    private static volatile boolean notified;
    // L'utilisateur quitte l'appli (cf. quit) : Qt s'arrête avec sa fenêtre
    static volatile boolean quitting;

    private Background() {}

    // Une vérification commence (cf. phone.cpp)
    static native void checkStarted();

    // Au démarrage de l'appli. texts : nom du canal des messages, nom du canal des vérifications, texte de la
    // notification pendant une vérification, titre et texte de celle qui invite à rouvrir l'appli, nom du canal de la
    // connexion permanente et texte de sa notification (traduits par l'appli, gardés pour un processus sans elle).
    public static void start(Context context, String[] texts)
    {
        final Context app = context.getApplicationContext();
        final SharedPreferences.Editor prefs = app.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit();
        final String[] keys = {"messagesChannel", "checksChannel", "checking", "stoppedTitle", "stoppedText",
                               "onlineChannel", "online"};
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
    // true si la demande est faite.
    public static boolean requestNotifications(Context context)
    {
        if (Build.VERSION.SDK_INT >= 33 && context instanceof Activity
            && context.checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS)
                   != PackageManager.PERMISSION_GRANTED) {
            final Activity activity = (Activity) context;
            activity.runOnUiThread(() -> activity.requestPermissions(
                new String[] {Manifest.permission.POST_NOTIFICATIONS}, 1));
            return true;
        }
        return false;
    }

    // Connexion permanente, ou non (choix de l'appli, à son démarrage et quand il change, l'appli à l'écran : Android
    // refuse de démarrer un service au premier plan depuis l'arrière-plan)
    public static void setOnline(Context context, boolean on)
    {
        final Context app = context.getApplicationContext();
        final Intent intent = new Intent(app, OnlineService.class);
        if (!on) {
            online = false;
            app.stopService(intent);
            return;
        }
        try {
            ContextCompat.startForegroundService(app, intent);
            online = true;
        } catch (IllegalStateException e) { // refusé par Android : vérifications périodiques seulement
            Log.w("p2pchat", "connexion permanente impossible : " + e);
        }
    }

    // Fenêtre d'Android « Autoriser l'appli à toujours s'exécuter en arrière-plan ? », si ce n'est pas déjà le cas.
    // true si elle est affichée.
    public static boolean requestBatteryExemption(Context context)
    {
        final PowerManager power = (PowerManager) context.getSystemService(Context.POWER_SERVICE);
        if (Build.VERSION.SDK_INT < 23 || power.isIgnoringBatteryOptimizations(context.getPackageName()))
            return false;
        final Intent intent = new Intent(Settings.ACTION_REQUEST_IGNORE_BATTERY_OPTIMIZATIONS,
                                         Uri.parse("package:" + context.getPackageName()));
        if (!(context instanceof Activity))
            intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        try {
            context.startActivity(intent);
            return true;
        } catch (RuntimeException e) { // fenêtre absente chez certains fabricants
            Log.w("p2pchat", "exclusion de l'optimisation de la batterie impossible à demander : " + e);
            return false;
        }
    }

    // Alarme en connexion permanente : processeur éveillé un moment, connexions relancées (cf. phone.cpp)
    static void wake(Context context)
    {
        final PowerManager power = (PowerManager) context.getSystemService(Context.POWER_SERVICE);
        final PowerManager.WakeLock lock = power.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "p2pchat:wake");
        lock.setReferenceCounted(false);
        lock.acquire(WAKE_MS);
        checkStarted();
    }

    // « Quitter » (menu de l'appli, cf. phone.cpp) : l'appli s'arrête, fenêtre comprise, et les vérifications avec
    // (pas de notification « Messages non vérifiés » : c'est voulu). Sur le fil principal d'Android.
    public static void quit(Context context)
    {
        quitting = true;
        online = false;
        running = false;
        final Context app = context.getApplicationContext();
        ((AlarmManager) app.getSystemService(Context.ALARM_SERVICE)).cancel(checkIntent(app));
        manager(app).cancel(STOPPED_ID);
        // Arrêté avant le processus : sinon Android le relance (« service planté »), sans l'appli
        app.stopService(new Intent(app, OnlineService.class));
        final ChatActivity activity = ChatActivity.current;
        if (activity != null)
            activity.finishAndRemoveTask(); // Qt s'arrête dans sa destruction, le processus avec
        else
            ChatActivity.terminateQt();
    }

    // Réglages d'Android du canal de la connexion permanente : le couper masque sa notification pour de bon, le
    // service continue
    public static void openOnlineChannel(Context context)
    {
        final Intent intent = Build.VERSION.SDK_INT >= 26
            ? new Intent(Settings.ACTION_CHANNEL_NOTIFICATION_SETTINGS)
                  .putExtra(Settings.EXTRA_APP_PACKAGE, context.getPackageName())
                  .putExtra(Settings.EXTRA_CHANNEL_ID, ONLINE)
            : new Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS, Uri.parse("package:" + context.getPackageName()));
        if (!(context instanceof Activity))
            intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        try {
            context.startActivity(intent);
        } catch (RuntimeException e) {
            Log.w("p2pchat", "réglages de la notification inaccessibles : " + e);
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
        final PendingIntent intent = checkIntent(context);
        final long at = SystemClock.elapsedRealtime() + INTERVAL_MS;
        // Alarme exacte : seule à autoriser le démarrage d'un service au premier plan depuis l'arrière-plan
        if (Build.VERSION.SDK_INT < 31 || alarms.canScheduleExactAlarms())
            alarms.setExactAndAllowWhileIdle(AlarmManager.ELAPSED_REALTIME_WAKEUP, at, intent);
        else
            alarms.setAndAllowWhileIdle(AlarmManager.ELAPSED_REALTIME_WAKEUP, at, intent);
    }

    private static PendingIntent checkIntent(Context context)
    {
        return PendingIntent.getBroadcast(context, 0, new Intent(context, CheckReceiver.class),
                                          PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);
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

    // Notification de la connexion permanente (obligatoire pour un service au premier plan). Pas « en cours » : Android
    // 13 et plus la laissent balayer (elle revient au prochain démarrage de l'appli), le service continue.
    static NotificationCompat.Builder online(Context context)
    {
        createChannels(context);
        return new NotificationCompat.Builder(context, ONLINE)
            .setSmallIcon(R.drawable.ic_notify)
            .setContentTitle(context.getSharedPreferences(PREFS, Context.MODE_PRIVATE).getString("online", "P2P Chat"))
            .setPriority(NotificationCompat.PRIORITY_MIN)
            .setSilent(true)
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
        manager.createNotificationChannel(new NotificationChannel(
            ONLINE, prefs.getString("onlineChannel", "P2P Chat"), NotificationManager.IMPORTANCE_MIN));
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
