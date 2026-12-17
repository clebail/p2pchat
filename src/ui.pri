# Composants d'interface de la conversation (vue, saisie, Conversation), sans la fenêtre principale ni Tor :
# utilisés par l'application et par les tests graphiques (tests/)
!isEmpty(P2P_UI_PRI): return() # déjà inclus (tests qui chargent aussi app.pri)
P2P_UI_PRI = 1
QT += widgets
INCLUDEPATH += $$PWD/chat
DEPENDPATH += $$PWD/chat

SOURCES += \
    $$PWD/chat/chatdelegate.cpp \
    $$PWD/chat/chatmodel.cpp \
    $$PWD/chat/chatstyle.cpp \
    $$PWD/chat/chatview.cpp \
    $$PWD/chat/theme.cpp \
    $$PWD/chat/composer.cpp \
    $$PWD/chat/conversation.cpp \
    $$PWD/chat/dailydialog.cpp \
    $$PWD/chat/appinstall.cpp \
    $$PWD/chat/appsession.cpp \
    $$PWD/chat/appsharing.cpp \
    $$PWD/chat/appview.cpp \
    $$PWD/chat/packagedialog.cpp \
    $$PWD/chat/packageapp.cpp \
    $$PWD/chat/plainbox.cpp \
    $$PWD/chat/scriptdailydialog.cpp \
    $$PWD/chat/touchmode.cpp \
    $$PWD/chat/mentioncompleter.cpp \
    $$PWD/passwords/passworddialog.cpp \
    $$PWD/foldersync/folderdialog.cpp

HEADERS += \
    $$PWD/chat/chatdelegate.h \
    $$PWD/chat/chatmodel.h \
    $$PWD/chat/chatstyle.h \
    $$PWD/chat/chatview.h \
    $$PWD/chat/theme.h \
    $$PWD/chat/composer.h \
    $$PWD/chat/conversation.h \
    $$PWD/chat/dailydialog.h \
    $$PWD/chat/appinstall.h \
    $$PWD/chat/appsession.h \
    $$PWD/chat/appsharing.h \
    $$PWD/chat/appview.h \
    $$PWD/chat/packagedialog.h \
    $$PWD/chat/packageapp.h \
    $$PWD/chat/plainbox.h \
    $$PWD/chat/scriptdailydialog.h \
    $$PWD/chat/touchmode.h \
    $$PWD/chat/hoverbar.h \
    $$PWD/chat/mentioncompleter.h \
    $$PWD/passwords/passworddialog.h \
    $$PWD/foldersync/folderdialog.h
