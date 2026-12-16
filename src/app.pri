# Fenêtre principale, Tor, notifications natives, console partagée : tout l'application sauf main.cpp.
# Utilisé par p2pchat.pro et par le test de la fenêtre (tests/tst_mainwindow).
include($$PWD/core.pri)
include($$PWD/ui.pri)
QT += widgets network
INCLUDEPATH += $$PWD/app $$PWD/network $$PWD/notifications
RESOURCES += $$PWD/../resources/resources.qrc # icône de l'application (fenêtre, page d'accueil)

SOURCES += $$PWD/app/mainwindow.cpp $$PWD/app/mainwindow_ui.cpp $$PWD/app/mainwindow_dialogs.cpp \
           $$PWD/app/mainwindow_link.cpp $$PWD/app/mainwindow_sync.cpp $$PWD/app/mainwindow_files.cpp \
           $$PWD/app/mainwindow_apps.cpp \
           $$PWD/app/appstyle.cpp $$PWD/app/phone.cpp $$PWD/network/torservice.cpp
HEADERS += $$PWD/app/mainwindow.h $$PWD/app/appstyle.h $$PWD/app/phone.h $$PWD/notifications/notifier.h $$PWD/network/torservice.h

# Notifications natives
macx {
    OBJECTIVE_SOURCES += $$PWD/notifications/notifier_mac.mm
    QMAKE_OBJECTIVE_CFLAGS += -fobjc-arc
    LIBS += -framework AppKit -framework UserNotifications
} else {
    SOURCES += $$PWD/notifications/notifier.cpp
    unix:!android: QT += dbus
}

# Console partagée : pseudo-terminal + fenêtre de terminal (Linux, macOS), ConPTY + console Windows
INCLUDEPATH += $$PWD/terminal
SOURCES += $$PWD/terminal/terminalsession.cpp $$PWD/terminal/terminalsharing.cpp
HEADERS += $$PWD/terminal/terminalsession.h $$PWD/terminal/terminalsharing.h $$PWD/terminal/terminalclient.h \
           $$PWD/terminal/terminalframe.h $$PWD/terminal/terminalfilter.h
unix {
    SOURCES += $$PWD/terminal/terminalsession_unix.cpp $$PWD/terminal/terminalclient_unix.cpp
    linux:!android: LIBS += -lutil   # forkpty (glibc < 2.34) ; macOS : dans la libc
}
win32 {
    SOURCES += $$PWD/terminal/terminalsession_win.cpp $$PWD/terminal/terminalclient_win.cpp
    LIBS += -lshell32 -luser32   # CommandLineToArgvW, MessageBoxW
}
# lupdate (lancé sous Linux ou macOS) doit aussi voir les textes propres à Windows
lupdate_only: SOURCES += $$PWD/terminal/terminalsession_win.cpp
