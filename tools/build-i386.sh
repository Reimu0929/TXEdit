#!/bin/sh
set -eu

cd "$(dirname "$0")/.."
image=txedit-build:debian12-i386

docker build --platform linux/386 -t "$image" -f tools/Dockerfile.debian12-i386 .
if [ "${1:-}" = "--probe-only" ]; then
    shift
    set -- rgb565-probe "$@"
else
    set -- all test "$@"
fi

docker run --rm --platform linux/386 --user "$(id -u):$(id -g)" \
    -v "$PWD:/work" -w /work "$image" \
    make ARCH=i686 BUILD=build-i386 "$@"
