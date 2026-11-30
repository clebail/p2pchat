include(../tests.pri)
TARGET = tst_terminalsession
R = $$PWD/../../src/terminal
INCLUDEPATH += $$R
# terminalclient : l'exécutable de test joue aussi la fenêtre de console (`--terminal`)
SOURCES += tst_terminalsession.cpp $$R/terminalsession.cpp $$R/terminalsession_unix.cpp $$R/terminalclient_unix.cpp
HEADERS += $$R/terminalsession.h $$R/terminalclient.h
linux: LIBS += -lutil
