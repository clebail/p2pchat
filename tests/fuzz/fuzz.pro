# Fuzzing (libFuzzer : clang, Linux), hors de tests.pro : cf. DEVELOPMENT.md
#   qmake -spec linux-clang ../tests/fuzz/fuzz.pro && make
TARGET = fuzz
CONFIG += console force_debug_info
CONFIG -= app_bundle
include($$PWD/../../src/core.pri)
include($$PWD/../../src/ui.pri)
include($$PWD/fuzz.pri)
SOURCES += $$PWD/fuzz.cpp
# Accès hors limites de QByteArray, QString, QList…, std::optional vide : le programme s'arrête
DEFINES += QT_FORCE_ASSERTS _GLIBCXX_ASSERTIONS
SANITIZE = -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer
QMAKE_CXXFLAGS += -fsanitize=fuzzer-no-link $$SANITIZE
QMAKE_LFLAGS += -fsanitize=fuzzer $$SANITIZE
