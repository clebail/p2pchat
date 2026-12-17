include(../tests.pri)
TARGET = tst_attachment
SOURCES += tst_attachment.cpp
DEFINES += QT_STATICPLUGIN # décodeur espion, dans le test lui-même
