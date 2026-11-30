include(../tests.pri)
TARGET = tst_terminalsharing
R = $$PWD/../../src/terminal
INCLUDEPATH += $$R
SOURCES += tst_terminalsharing.cpp $$R/terminalsession.cpp $$R/terminalsharing.cpp
HEADERS += $$R/terminalsession.h $$R/terminalsharing.h
unix: SOURCES += $$R/terminalsession_unix.cpp
win32: SOURCES += $$R/terminalsession_win.cpp
linux: LIBS += -lutil
