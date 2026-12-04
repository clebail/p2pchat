#!/usr/bin/env bash
# Dépendances natives de l'appli Android (arm64-v8a), compilées ici depuis leurs sources officielles, signatures
# vérifiées : OpenSSL (libcrypto, pour l'appli et pour Tor), zlib, libevent, puis Tor lui-même (l'exécutable que
# l'appli lance, livré dans l'APK sous le nom libtor.so, cf. android/README.md).
#
#   android/build-deps.sh [dossier]      (par défaut : ~/Android/p2pchat-deps)
#
# Variables : ANDROID_NDK_ROOT (sinon le NDK le plus récent de ~/Android/Sdk/ndk), API (28 : celui de Qt 6.11).
# Résultat : <dossier>/arm64-v8a/{include,lib,bin/tor}. Les sources téléchargées et le trousseau GnuPG de vérification
# (séparé de celui de l'utilisateur) restent dans <dossier>/src et <dossier>/gnupg.
set -euo pipefail

TOR_VERSION=0.4.9.18
OPENSSL_VERSION=3.5.10   # branche à support long
LIBEVENT_VERSION=2.1.13-stable
ZLIB_VERSION=1.4

# Empreintes des clés de signature attendues : une signature d'une autre clé arrête tout
TOR_KEYS="2133BC600AB133E1D826D173FE43009C4607B1FB B74417EDDF22AC9F9E90F49142E86A2A11F48D36 514102454D0A87DB0767A1EBBE6A0531C18A9179"
# Clé de signature des versions (openssl-library.org/source et doc/fingerprints.txt), utilisée par une sous-clé ; puis
# l'ancienne clé, retirée
OPENSSL_KEYS="B146647E45A7B33947AB226B2A2C87D161692D40 BA5473A2B0587B07FB27CF2D216094DFD0CB81EF"
# 2.1.13 : Nick Mathewson (sa clé de Tor, cf. support.torproject.org/little-t-tor/verify-little-t-tor) ; avant : Azat
# Khuzhin
LIBEVENT_KEYS="2133BC600AB133E1D826D173FE43009C4607B1FB 9E3AC83A27974B84D1B3401DB86086848EF8686D"
ZLIB_KEYS="5ED46A6721D365587791E2AA783FCD8E58BCAFBA"

ROOT=${1:-$HOME/Android/p2pchat-deps}
API=${API:-28}
ABI=arm64-v8a
TARGET=aarch64-linux-android
if [ -z "${ANDROID_NDK_ROOT:-}" ]; then
    ANDROID_NDK_ROOT=$(ls -d "$HOME"/Android/Sdk/ndk/* | sort -V | tail -1)
fi
export ANDROID_NDK_ROOT
TOOLCHAIN=$ANDROID_NDK_ROOT/toolchains/llvm/prebuilt/linux-x86_64
export PATH=$TOOLCHAIN/bin:$PATH
export CC=$TOOLCHAIN/bin/$TARGET$API-clang
export AR=$TOOLCHAIN/bin/llvm-ar RANLIB=$TOOLCHAIN/bin/llvm-ranlib STRIP=$TOOLCHAIN/bin/llvm-strip
PREFIX=$ROOT/$ABI
JOBS=$(nproc)
mkdir -p "$ROOT/src" "$PREFIX" "$ROOT/gnupg"
chmod 700 "$ROOT/gnupg"
export GNUPGHOME=$ROOT/gnupg

fetch() { # url fichier
    [ -s "$ROOT/src/$2" ] || curl -fL --retry 3 -o "$ROOT/src/$2" "$1"
}

# Vérifie la signature détachée $2 de $1 et que la clé qui l'a faite est l'une des empreintes $3
verify() {
    local file=$1 sig=$2 keys=$3 status signer
    for k in $keys; do
        gpg --batch --list-keys "$k" >/dev/null 2>&1 \
            || curl -fsL "https://keys.openpgp.org/vks/v1/by-fingerprint/$k" | gpg --batch --import 2>/dev/null \
            || gpg --batch --keyserver hkps://keyserver.ubuntu.com --recv-keys "$k" 2>/dev/null || true
    done
    status=$(gpg --batch --status-fd 1 --verify "$ROOT/src/$sig" "$ROOT/src/$file" 2>/dev/null || true)
    # Une ligne par signature valide : la clé qui a signé (une sous-clé, peut-être) et sa clé principale
    signer=$(echo "$status" | awk '/^\[GNUPG:\] VALIDSIG/ {print $3, $NF}')
    for k in $keys; do
        if echo " $signer " | tr '\n' ' ' | grep -q " $k "; then
            echo "✔ $file : signé par $k"
            return 0
        fi
    done
    echo "✘ $file : signature invalide ou d'une clé inattendue (${signer:-aucune})" >&2
    echo "$status" >&2
    exit 1
}

unpack() { # archive dossier
    rm -rf "$ROOT/build/$2"
    mkdir -p "$ROOT/build"
    tar -xzf "$ROOT/src/$1" -C "$ROOT/build"
}

# ---- Sources et signatures
fetch "https://zlib.net/zlib-$ZLIB_VERSION.tar.gz" "zlib-$ZLIB_VERSION.tar.gz"
fetch "https://zlib.net/zlib-$ZLIB_VERSION.tar.gz.asc" "zlib-$ZLIB_VERSION.tar.gz.asc"
verify "zlib-$ZLIB_VERSION.tar.gz" "zlib-$ZLIB_VERSION.tar.gz.asc" "$ZLIB_KEYS"

fetch "https://github.com/openssl/openssl/releases/download/openssl-$OPENSSL_VERSION/openssl-$OPENSSL_VERSION.tar.gz" \
    "openssl-$OPENSSL_VERSION.tar.gz"
fetch "https://github.com/openssl/openssl/releases/download/openssl-$OPENSSL_VERSION/openssl-$OPENSSL_VERSION.tar.gz.asc" \
    "openssl-$OPENSSL_VERSION.tar.gz.asc"
verify "openssl-$OPENSSL_VERSION.tar.gz" "openssl-$OPENSSL_VERSION.tar.gz.asc" "$OPENSSL_KEYS"

fetch "https://github.com/libevent/libevent/releases/download/release-$LIBEVENT_VERSION/libevent-$LIBEVENT_VERSION.tar.gz" \
    "libevent-$LIBEVENT_VERSION.tar.gz"
fetch "https://github.com/libevent/libevent/releases/download/release-$LIBEVENT_VERSION/libevent-$LIBEVENT_VERSION.tar.gz.asc" \
    "libevent-$LIBEVENT_VERSION.tar.gz.asc"
verify "libevent-$LIBEVENT_VERSION.tar.gz" "libevent-$LIBEVENT_VERSION.tar.gz.asc" "$LIBEVENT_KEYS"

# Tor : la somme SHA-256 est signée, l'archive doit lui correspondre
fetch "https://dist.torproject.org/tor-$TOR_VERSION.tar.gz" "tor-$TOR_VERSION.tar.gz"
fetch "https://dist.torproject.org/tor-$TOR_VERSION.tar.gz.sha256sum" "tor-$TOR_VERSION.tar.gz.sha256sum"
fetch "https://dist.torproject.org/tor-$TOR_VERSION.tar.gz.sha256sum.asc" "tor-$TOR_VERSION.tar.gz.sha256sum.asc"
verify "tor-$TOR_VERSION.tar.gz.sha256sum" "tor-$TOR_VERSION.tar.gz.sha256sum.asc" "$TOR_KEYS"
(cd "$ROOT/src" && sha256sum -c "tor-$TOR_VERSION.tar.gz.sha256sum")

# ---- zlib
unpack "zlib-$ZLIB_VERSION.tar.gz" "zlib-$ZLIB_VERSION"
(cd "$ROOT/build/zlib-$ZLIB_VERSION" && ./configure --static --prefix="$PREFIX" && make -j"$JOBS" && make install)

# ---- OpenSSL : libcrypto et libssl statiques (Tor veut les deux ; l'appli, libcrypto)
unpack "openssl-$OPENSSL_VERSION.tar.gz" "openssl-$OPENSSL_VERSION"
(
    cd "$ROOT/build/openssl-$OPENSSL_VERSION"
    unset CC AR RANLIB # Configure choisit le compilateur du NDK lui-même
    ./Configure android-arm64 -D__ANDROID_API__="$API" no-shared no-tests no-docs no-apps --prefix="$PREFIX" \
        --libdir=lib
    make -j"$JOBS"
    make install_sw
)

# ---- libevent
unpack "libevent-$LIBEVENT_VERSION.tar.gz" "libevent-$LIBEVENT_VERSION"
(
    cd "$ROOT/build/libevent-$LIBEVENT_VERSION"
    ./configure --host=$TARGET --prefix="$PREFIX" --disable-shared --enable-static --disable-openssl \
        --disable-samples --disable-libevent-regress --disable-debug-mode --disable-mbedtls
    make -j"$JOBS"
    make install
)

# ---- Tor : client seul (ni relais ni autorité), tout en statique sauf la libc
unpack "tor-$TOR_VERSION.tar.gz" "tor-$TOR_VERSION"
(
    cd "$ROOT/build/tor-$TOR_VERSION"
    ./configure --host=$TARGET --prefix="$PREFIX" \
        --enable-static-libevent --with-libevent-dir="$PREFIX" \
        --enable-static-openssl --with-openssl-dir="$PREFIX" \
        --enable-static-zlib --with-zlib-dir="$PREFIX" \
        --disable-module-relay --disable-module-dirauth --disable-lzma --disable-zstd --disable-seccomp \
        --disable-asciidoc --disable-manpage --disable-html-manual --disable-unittests --disable-tool-name-check \
        --disable-system-torrc
    make -j"$JOBS"
    mkdir -p "$PREFIX/bin"
    cp src/app/tor "$PREFIX/bin/tor"
    "$STRIP" "$PREFIX/bin/tor"
    cp "$PREFIX/bin/tor" "$PREFIX/bin/libtor.so" # nom exigé par Android pour un fichier du dossier des bibliothèques
)

echo
echo "Prêt : $PREFIX"
file "$PREFIX/bin/tor" 2>/dev/null || true
ls -l "$PREFIX/bin/tor" "$PREFIX/lib/libcrypto.a"
