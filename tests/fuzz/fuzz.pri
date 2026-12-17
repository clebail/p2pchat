# Cibles communes à tests/fuzz et tests/tst_fuzz (cf. fuzztargets.h)
INCLUDEPATH += $$PWD
SOURCES += $$PWD/fuzztargets.cpp
HEADERS += $$PWD/fuzztargets.h
# Console partagée : hors de core.pri et ui.pri
FUZZ_TERMINAL = $$PWD/../../src/terminal
INCLUDEPATH += $$FUZZ_TERMINAL
SOURCES += $$FUZZ_TERMINAL/terminalsession.cpp
HEADERS += $$FUZZ_TERMINAL/terminalsession.h
win32: SOURCES += $$FUZZ_TERMINAL/terminalsession_win.cpp
else: SOURCES += $$FUZZ_TERMINAL/terminalsession_unix.cpp
linux: LIBS += -lutil
linux {
    DEFINES += P2P_FUZZ_WRAP
    LIBS += -Wl,--wrap=_ZN7Ed255196verifyERK10QByteArrayS2_S2_ -Wl,--wrap=_ZN13SecureChannel7decryptERK10QByteArrayRS0_
}
