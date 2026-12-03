# Réglages communs à chaque test (un exécutable par fichier tst_*.cpp)
# Le cœur (et, avec P2P_USES = ui, les composants d'interface) vient de la bibliothèque p2plib, compilée une seule
# fois (cf. p2plib/p2plib.pro) : on garde ici les réglages de core.pri et ui.pri (modules Qt, chemins, bibliothèques,
# DEFINES, ressources), pas leurs sources. P2P_USES = app : la fenêtre principale en plus (app.pri), compilée dans le
# test.
QT += testlib
QT -= gui
CONFIG += testcase console no_testcase_installs
CONFIG -= app_bundle
include($$PWD/../src/core.pri)
contains(P2P_USES, ui|app): include($$PWD/../src/ui.pri)
SOURCES =
HEADERS =
P2P_LIB_DIR = $$clean_path($$OUT_PWD/../p2plib)
LIBS = -L$$P2P_LIB_DIR -lp2plib $$LIBS
win32-msvc*: PRE_TARGETDEPS += $$P2P_LIB_DIR/p2plib.lib
else: PRE_TARGETDEPS += $$P2P_LIB_DIR/libp2plib.a
contains(P2P_USES, app): include($$PWD/../src/app.pri) # core.pri et ui.pri déjà inclus : seulement la fenêtre
