# P2P Chat on Android

The desktop app built for Android (arm64-v8a, Android 9 and later), with Tor embedded and a phone interface
(cf. src/app/phone.h). The APK is installed by hand, without the Play Store.

To try the phone interface on a computer: `P2P_PHONE=1 ./p2pchat`.

## Requirements

- Qt 6 for Android (arm64-v8a) and the matching desktop Qt (for androiddeployqt), for instance with aqtinstall:

      aqt install-qt linux desktop 6.11.3 linux_gcc_64 -O ~/Qt
      aqt install-qt linux android 6.11.3 android_arm64_v8a -O ~/Qt

- The Android SDK (~/Android/Sdk) with platform-tools, a recent platform, build-tools and NDK 28.
- Java 17.

## 1. Native dependencies: Tor, OpenSSL, libevent, zlib

    android/build-deps.sh            # output in ~/Android/p2pchat-deps/arm64-v8a

The script downloads the official sources, checks their signatures (with its own GnuPG keyring, in
~/Android/p2pchat-deps/gnupg) and builds everything with the NDK. It produces:

- `lib/libcrypto.a` and its headers, linked into the app;
- `bin/libtor.so`: the `tor` executable, under that name because Android only extracts `lib*.so` files into the
  app's native library folder, the only one a program can be started from.

Another folder can be given as the script's argument and, for qmake, in the `P2P_ANDROID_DEPS` environment variable.

## 2. The APK

    export ANDROID_SDK_ROOT=~/Android/Sdk
    export ANDROID_NDK_ROOT=~/Android/Sdk/ndk/28.2.13676358
    export JAVA_HOME=/usr/lib/jvm/java-17-openjdk-amd64
    mkdir build-android && cd build-android
    ~/Qt/6.11.3/android_arm64_v8a/bin/qmake ../p2pchat.pro
    make -j$(nproc)
    make apk                         # android-build/p2pchat.apk

`make apk` copies libtor.so next to Qt's libraries (`INSTALLS` in the .pro): it is packaged without being loaded
into the app. The manifest (`android/package`) asks for the libraries to be extracted to disk, otherwise Tor could
not be started.

The APK is signed with the debug key (~/.android/debug.keystore). An update must be signed with the same key as the
installed app, otherwise it has to be uninstalled first (and the conversations are lost): keep that file.

## 3. Installing

With a cable, USB debugging enabled on the phone:

    adb install -r android-build/p2pchat.apk

Or by hand: copy the .apk file to the phone, open it and allow installing apps from that source when Android asks.

## Messages in the background

By default, the app stays connected in the background: a foreground service, with its discreet notification
“Connected: messages arrive as soon as they are sent”, keeps Android from closing it and keeps its network access.
Android requires that notification, but it can be swiped away (Android 13 and later; it comes back when the app
restarts), or hidden for good: ⋮ > Notifications > “Hide the connection notification…” opens its Android settings,
where turning it off leaves the service running.
Tor stays connected, messages arrive and are notified at once, as in a server-based messenger (which is woken up by
Google's notifications: impossible without a server). On first launch, the app also asks to be exempted from
battery optimization. Every 15 minutes, an alarm wakes the processor for a minute to restart the connections
(cf. `package/src/org/p2pchat/Background.java`).

The setting is turned off in ⋮ > Notifications > “Stay connected in the background” (less battery). The app then
goes back to checks: every 15 minutes, the alarm gives it the network for 2 minutes (notification “Checking for
messages…”); Tor reconnects, waiting messages arrive, ours leave.

The back key moves the app to the background without quitting it. With the permanent connection, swiping it away
from the recent apps only closes its window: the app keeps running and receiving messages (cf.
`package/src/org/p2pchat/ChatActivity.java`), and reopening it restarts the interface (a few seconds, for Tor). ⋮ >
Notifications > “Quit” really stops it. Without the permanent connection, swiping
it away stops it: a “Messages not checked” notification then invites you to reopen it (likewise if Android closes
its process). Some
manufacturers (Xiaomi, Samsung, Huawei…) have their own power-saving settings, to adjust as well for P2P Chat
(dontkillmyapp.com describes them, brand by brand).

Samsung (One UI): Settings > Battery > Background usage limits > Never sleeping apps > add P2P Chat. Also check that
Settings > Apps > P2P Chat > Battery is set to “Unrestricted” (which accepting the first-launch request does).

## Limitations

- No keyring: the configuration (keys included) is stored unencrypted in the app's private folder. The password
  vault (⋮ → *Passwords…*) stays encrypted all the same: this device's key is sealed by its master password.
- Passwords: no browser extension and no autofill in other apps yet; copy a username or password from the window
  (cleared from the clipboard after 30 seconds).
- Without the permanent connection, messages are received at most 15 minutes after they were sent while the app is
  in the background.
- Games and apps full screen; a long press is a right click (the Minesweeper flag), two fingers zoom and pan the
  board (Cocoban, Go). Cocoban: sliding a finger takes a step, or pushes the crate. The shared console is not
  offered.
