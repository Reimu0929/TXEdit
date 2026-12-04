#!/bin/sh
set -eu

cd "$(dirname "$0")/.."
if [ "$#" -ne 1 ] || ! dpkg --validate-version "$1"; then
    echo "Usage: $0 DEBIAN_VERSION" >&2
    exit 2
fi

version=$1
binary=build-i386-ai/txedit
if ! LC_ALL=C readelf -h "$binary" | grep -Eq 'Machine:[[:space:]]+Intel 80386$'; then
    echo "Build the i386 executable with tools/build-i386.sh AI=1 BUILD=build-i386-ai first." >&2
    exit 1
fi
if ! readelf -d "$binary" | grep -Fq '[libcurl.so.4]'; then
    echo "The package requires an AI-enabled build." >&2
    exit 1
fi

output=build-deb
mkdir -p "$output"
staging=$(mktemp -d "$output/.txedit-package.XXXXXXXX")
trap 'rm -rf -- "$staging"' EXIT
package="$staging/root"
install -d -m 755 "$package/DEBIAN" "$package/usr/bin" "$package/usr/share/doc/txedit"
install -m 755 "$binary" "$package/usr/bin/txedit"
strip --strip-unneeded "$package/usr/bin/txedit"
install -m 644 LICENSE "$package/usr/share/doc/txedit/copyright"
cat > "$package/DEBIAN/control" <<EOF
Package: txedit
Version: $version
Section: editors
Priority: optional
Architecture: i386
Maintainer: Reimu Hakurei <158465397+Reimu0929@users.noreply.github.com>
Depends: libc6, libcurl4, libdrm2, libfreetype6, libgcc-s1, libglib2.0-0, libjson-c5, libncursesw6, libpcre2-8-0, libsdl2-2.0-0, libstdc++6, libtinfo6, libxkbcommon0, fonts-noto-cjk
Recommends: dbus, fcitx5, fcitx5-mozc
Homepage: https://github.com/Reimu0929/TXEdit
Description: Lightweight Japanese text editor for the Linux console
 TXEdit edits UTF-8 text and Markdown and provides document recovery.
 It supports Fcitx and Mozc and can connect to a compatible chat API.
EOF

filename="txedit_${version}_i386.deb"
dpkg-deb --build --root-owner-group "$package" "$staging/$filename"
mv -f -- "$staging/$filename" "$output/$filename"
