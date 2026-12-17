# Cœur de P2P Chat sans interface graphique : utilisé par l'application et par les tests (tests/)
!isEmpty(P2P_CORE_PRI): return() # déjà inclus (tests qui chargent aussi app.pri)
P2P_CORE_PRI = 1
QT += network gui qml # gui : QImage (attachment, avatar) ; qml : moteur JavaScript des jeux (QJSEngine)
CONFIG += c++17
# Sources en UTF-8 : sans cette option, MSVC les lit en Windows-1252 et abîme les littéraux larges
# (QStringLiteral, u"…") qui contiennent des accents ou des émojis
win32-msvc*: QMAKE_CXXFLAGS += /utf-8
# Pile du fil principal : 8 Mo, comme sous Linux et macOS (1 Mo par défaut sous Windows). Qt 5 borne les appels
# JavaScript par leur nombre, pas par la place restant sur la pile : un jeu hostile (un tableau très imbriqué changé
# en texte) la dépassait avant d'atteindre la borne, et l'application plantait
win32-msvc*: QMAKE_LFLAGS += /STACK:8388608
else: win32: QMAKE_LFLAGS += -Wl,--stack,8388608
# Un dossier par fonctionnalité (cf. DEVELOPMENT.md, « Source layout ») ; les #include restent sans chemin
CORE_DIRS = crypto files foldersync apps group messages network notifications passwords text app
for(dir, CORE_DIRS) {
    INCLUDEPATH += $$PWD/$$dir
    DEPENDPATH += $$PWD/$$dir
}

SOURCES += \
    $$PWD/messages/attachment.cpp \
    $$PWD/messages/avatar.cpp \
    $$PWD/network/connectionpolicy.cpp \
    $$PWD/group/conversations.cpp \
    $$PWD/group/devicelink.cpp \
    $$PWD/group/devicesync.cpp \
    $$PWD/crypto/crypto.cpp \
    $$PWD/messages/edits.cpp \
    $$PWD/files/filestore.cpp \
    $$PWD/foldersync/folderconfig.cpp \
    $$PWD/foldersync/folderfiles.cpp \
    $$PWD/foldersync/folderindex.cpp \
    $$PWD/foldersync/folderpull.cpp \
    $$PWD/foldersync/folderscanner.cpp \
    $$PWD/foldersync/ignorerules.cpp \
    $$PWD/foldersync/nodetransport.cpp \
    $$PWD/foldersync/syncengine.cpp \
    $$PWD/foldersync/syncengine_pull.cpp \
    $$PWD/foldersync/syncengine_scan.cpp \
    $$PWD/foldersync/syncpath.cpp \
    $$PWD/foldersync/versionvector.cpp \
    $$PWD/apps/dailyboard.cpp \
    $$PWD/apps/appevent.cpp \
    $$PWD/apps/gamerecord.cpp \
    $$PWD/apps/apptable.cpp \
    $$PWD/apps/breaker.cpp \
    $$PWD/apps/library.cpp \
    $$PWD/apps/package.cpp \
    $$PWD/apps/packagetool.cpp \
    $$PWD/apps/script.cpp \
    $$PWD/apps/scriptrules.cpp \
    $$PWD/group/governance.cpp \
    $$PWD/group/groupnode.cpp \
    $$PWD/group/groupnode_files.cpp \
    $$PWD/group/groupnode_governance.cpp \
    $$PWD/group/groupstore.cpp \
    $$PWD/group/history.cpp \
    $$PWD/group/invitation.cpp \
    $$PWD/group/person.cpp \
    $$PWD/app/language.cpp \
    $$PWD/text/links.cpp \
    $$PWD/text/markup.cpp \
    $$PWD/notifications/notifications.cpp \
    $$PWD/text/mentions.cpp \
    $$PWD/network/peerconnection.cpp \
    $$PWD/passwords/browserbridge.cpp \
    $$PWD/passwords/browserhost.cpp \
    $$PWD/passwords/passwordstore.cpp \
    $$PWD/passwords/passwordsync.cpp \
    $$PWD/passwords/passwordtools.cpp \
    $$PWD/network/protocol.cpp \
    $$PWD/messages/reactions.cpp \
    $$PWD/crypto/safetynumber.cpp \
    $$PWD/crypto/vault.cpp \
    $$PWD/app/localname.cpp \
    $$PWD/app/singleinstance.cpp \
    $$PWD/text/spellchecker.cpp \
    $$PWD/network/switchboard.cpp

HEADERS += \
    $$PWD/messages/attachment.h \
    $$PWD/messages/avatar.h \
    $$PWD/network/connectionpolicy.h \
    $$PWD/group/conversations.h \
    $$PWD/group/devicelink.h \
    $$PWD/group/devicesync.h \
    $$PWD/crypto/crypto.h \
    $$PWD/messages/edits.h \
    $$PWD/files/filestore.h \
    $$PWD/foldersync/folderconfig.h \
    $$PWD/foldersync/folderfiles.h \
    $$PWD/foldersync/folderindex.h \
    $$PWD/foldersync/folderpull.h \
    $$PWD/foldersync/folderscanner.h \
    $$PWD/foldersync/ignorerules.h \
    $$PWD/foldersync/nodetransport.h \
    $$PWD/foldersync/syncengine.h \
    $$PWD/foldersync/syncpath.h \
    $$PWD/foldersync/versionvector.h \
    $$PWD/apps/dailyboard.h \
    $$PWD/apps/breaker.h \
    $$PWD/apps/appevent.h \
    $$PWD/apps/gamerecord.h \
    $$PWD/apps/apptable.h \
    $$PWD/apps/library.h \
    $$PWD/apps/package.h \
    $$PWD/apps/packagetool.h \
    $$PWD/apps/script.h \
    $$PWD/apps/scriptrules.h \
    $$PWD/group/governance.h \
    $$PWD/group/groupnode.h \
    $$PWD/group/groupnode_p.h \
    $$PWD/group/groupstore.h \
    $$PWD/group/history.h \
    $$PWD/group/invitation.h \
    $$PWD/group/person.h \
    $$PWD/app/language.h \
    $$PWD/text/links.h \
    $$PWD/text/markup.h \
    $$PWD/notifications/notifications.h \
    $$PWD/text/mentions.h \
    $$PWD/network/peerconnection.h \
    $$PWD/passwords/browserbridge.h \
    $$PWD/passwords/browserhost.h \
    $$PWD/passwords/passwordstore.h \
    $$PWD/passwords/passwordsync.h \
    $$PWD/passwords/passwordtools.h \
    $$PWD/network/protocol.h \
    $$PWD/messages/reactions.h \
    $$PWD/crypto/safetynumber.h \
    $$PWD/crypto/keystore.h \
    $$PWD/crypto/vault.h \
    $$PWD/app/localname.h \
    $$PWD/app/singleinstance.h \
    $$PWD/text/spellchecker.h \
    $$PWD/network/switchboard.h

# Android : OpenSSL compilé par android/build-deps.sh (P2P_ANDROID_DEPS, sinon ~/Android/p2pchat-deps)
android {
    P2P_ANDROID_DEPS = $$(P2P_ANDROID_DEPS)
    isEmpty(P2P_ANDROID_DEPS): P2P_ANDROID_DEPS = $$(HOME)/Android/p2pchat-deps
    P2P_ANDROID_DEPS = $$P2P_ANDROID_DEPS/$$ANDROID_TARGET_ARCH
}

# OpenSSL (libcrypto) : X25519, Ed25519, HKDF, ChaCha20-Poly1305
android {
    INCLUDEPATH += $$P2P_ANDROID_DEPS/include
    LIBS += $$P2P_ANDROID_DEPS/lib/libcrypto.a
} else: macx {
    # Homebrew : /opt/homebrew (Apple Silicon) ou /usr/local (Intel)
    OPENSSL_DIR = $$(OPENSSL_DIR)
    isEmpty(OPENSSL_DIR): exists(/opt/homebrew/opt/openssl@3): OPENSSL_DIR = /opt/homebrew/opt/openssl@3
    isEmpty(OPENSSL_DIR): OPENSSL_DIR = /usr/local/opt/openssl@3
    INCLUDEPATH += $$OPENSSL_DIR/include
    LIBS += -L$$OPENSSL_DIR/lib -lcrypto
} else: win32-msvc* {
    INCLUDEPATH += $$(OPENSSL_DIR)/include
    LIBS += -L$$(OPENSSL_DIR)/lib -llibcrypto
} else {
    LIBS += -lcrypto
}

# Trousseau du système (clé maîtresse du coffre, cf. src/crypto/keystore.h)
macx {
    SOURCES += $$PWD/crypto/keystore_mac.cpp
    LIBS += -framework Security -framework CoreFoundation
} else: win32 {
    SOURCES += $$PWD/crypto/keystore_win.cpp
    LIBS += -lcrypt32 -ladvapi32 # advapi32 : propriétaire d'un tube nommé (cf. app/localname.h)
    LIBS += -lws2_32 # shutdown : fin d'écriture d'une connexion (cf. network/peerconnection.cpp)
} else: android {
    SOURCES += $$PWD/crypto/keystore_unix.cpp # pas encore de Keystore Android : configuration en clair
} else {
    # Linux : libsecret (Secret Service), facultative : sans elle, la configuration reste en clair
    SOURCES += $$PWD/crypto/keystore_unix.cpp
    CONFIG += link_pkgconfig
    packagesExist(libsecret-1) {
        PKGCONFIG += libsecret-1
        DEFINES += P2P_KEYSTORE_LIBSECRET
    } else {
        message("libsecret absente (paquet libsecret-1-dev) : pas de trousseau, configuration en clair")
    }
}

# Hunspell (correcteur orthographique), facultatif : sans lui, l'application se compile sans correction.
# HUNSPELL_DIR (dossier avec include/ et lib/, celui de vcpkg sous Windows), sinon pkg-config (Linux, Homebrew).
HUNSPELL_DIR = $$(HUNSPELL_DIR)
!isEmpty(HUNSPELL_DIR) {
    for(name, $$list(hunspell-1.7 libhunspell hunspell)) {
        isEmpty(HUNSPELL_LIB): exists($$HUNSPELL_DIR/lib/$${name}.lib): HUNSPELL_LIB = $$name
        isEmpty(HUNSPELL_LIB): exists($$HUNSPELL_DIR/lib/lib$${name}.so): HUNSPELL_LIB = $$name
        isEmpty(HUNSPELL_LIB): exists($$HUNSPELL_DIR/lib/lib$${name}.dylib): HUNSPELL_LIB = $$name
    }
    isEmpty(HUNSPELL_LIB) {
        warning("Hunspell introuvable dans $$HUNSPELL_DIR/lib : pas de correcteur orthographique")
    } else {
        INCLUDEPATH += $$HUNSPELL_DIR/include/hunspell
        LIBS += -L$$HUNSPELL_DIR/lib -l$$HUNSPELL_LIB
        DEFINES += P2P_SPELLCHECK
    }
} else:!win32-msvc*:!android { # pkg-config : Linux, Homebrew, MSYS2
    CONFIG += link_pkgconfig
    packagesExist(hunspell) {
        PKGCONFIG += hunspell
        DEFINES += P2P_SPELLCHECK
    } else {
        message("Hunspell absent (paquet libhunspell-dev, ou brew install hunspell) : pas de correcteur orthographique")
    }
}

RESOURCES += $$PWD/apps/packages/packages.qrc # jeux intégrés (cf. apps/package.h)
RESOURCES += $$PWD/../resources/browser-extension.qrc # extension de navigateur (cf. passwords/browserhost.h)
