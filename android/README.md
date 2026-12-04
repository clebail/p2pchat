# P2P Chat sur Android

L'appli de bureau compilée pour Android (arm64-v8a, Android 9 et plus), avec Tor embarqué et une interface pour
téléphone (cf. src/app/phone.h). L'APK s'installe à la main, sans Play Store.

Pour essayer l'interface téléphone sur un ordinateur : `P2P_PHONE=1 ./p2pchat`.

## Ce qu'il faut

- Qt 6 pour Android (arm64-v8a) et le Qt de bureau correspondant (pour androiddeployqt), par exemple avec
  aqtinstall :

      aqt install-qt linux desktop 6.11.3 linux_gcc_64 -O ~/Qt
      aqt install-qt linux android 6.11.3 android_arm64_v8a -O ~/Qt

- Le SDK Android (~/Android/Sdk) avec platform-tools, une plateforme récente, build-tools et le NDK 28.
- Java 17.

## 1. Dépendances natives : Tor, OpenSSL, libevent, zlib

    android/build-deps.sh            # résultat dans ~/Android/p2pchat-deps/arm64-v8a

Le script télécharge les sources officielles, vérifie leurs signatures (avec son propre trousseau GnuPG, dans
~/Android/p2pchat-deps/gnupg) et compile le tout avec le NDK. Il produit :

- `lib/libcrypto.a` et ses en-têtes, liés à l'appli ;
- `bin/libtor.so` : l'exécutable `tor`, sous ce nom parce qu'Android n'extrait que des fichiers `lib*.so` dans le
  dossier des bibliothèques natives de l'appli, le seul d'où un programme peut être lancé.

Un autre dossier se donne en argument au script et, pour qmake, dans la variable d'environnement `P2P_ANDROID_DEPS`.

## 2. L'APK

    export ANDROID_SDK_ROOT=~/Android/Sdk
    export ANDROID_NDK_ROOT=~/Android/Sdk/ndk/28.2.13676358
    export JAVA_HOME=/usr/lib/jvm/java-17-openjdk-amd64
    mkdir build-android && cd build-android
    ~/Qt/6.11.3/android_arm64_v8a/bin/qmake ../p2pchat.pro
    make -j$(nproc)
    make apk                         # android-build/p2pchat.apk

`make apk` copie libtor.so à côté des bibliothèques de Qt (`INSTALLS` du .pro) : il est empaqueté sans être chargé
dans l'appli. Le manifeste (`android/package`) demande l'extraction des bibliothèques sur le disque, sans quoi Tor ne
pourrait pas être lancé.

L'APK est signé avec la clé de débogage (~/.android/debug.keystore). Une mise à jour doit être signée avec la même
clé que l'appli déjà installée, sinon il faut désinstaller d'abord (et les conversations sont perdues) : garder ce
fichier.

## 3. Installation

Par câble, débogage USB activé sur le téléphone :

    adb install -r android-build/p2pchat.apk

Ou à la main : copier le fichier .apk sur le téléphone, l'ouvrir et autoriser l'installation d'applis de cette
source quand Android le demande.

## Messages en arrière-plan

En arrière-plan, Android coupe le réseau de l'appli et finit par la geler. Toutes les 15 minutes, une alarme lui rend
le réseau pendant 2 minutes (service au premier plan, notification discrète « Vérification des messages… ») : Tor se
reconnecte, les messages en attente arrivent et sont notifiés, les nôtres partent (cf.
`package/src/org/p2pchat/Background.java`). La touche retour met l'appli en arrière-plan sans la quitter.

Il faut que l'appli tourne : si Android ferme son processus (ou si on la balaie des applis récentes), une notification
« Messages non vérifiés » invite à la rouvrir. Pour l'éviter, exclure P2P Chat de l'optimisation de la batterie
(Paramètres > Applications > P2P Chat > Batterie : « Non restreinte »).

## Limites

- Pas de trousseau : la configuration (clés comprises) est en clair dans le dossier privé de l'appli.
- Messages reçus au plus 15 minutes après leur envoi, l'appli en arrière-plan ; aussitôt quand elle est à l'écran.
- Jeux et apps en plein écran ; un appui long vaut un clic droit (le drapeau du démineur), deux doigts zooment et
  déplacent le plateau (Cocoban, go). Cocoban : glisser le doigt fait un pas, ou pousse la caisse. La console partagée
  n'est pas proposée.
- Lettro : la touche d'effacement (⌫) s'affiche comme un carré vide, faute du symbole dans les polices d'Android.
