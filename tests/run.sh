#!/bin/sh
# Linux only (usbfs). CC=musl-gcc works too, without the sanitizers: SAN= CC=musl-gcc sh tests/run.sh   SPDX-License-Identifier: MIT
set -eu
cd "$(dirname "$0")/.."
out=$(mktemp -d); trap 'rm -rf "$out"' EXIT
F="-std=c11 -D_DEFAULT_SOURCE -O2 -g -Wall -Wextra -Wconversion -Wno-sign-conversion -Werror"
${CC:-cc} $F -c usb_dac.c -o "$out/usb_dac.o"
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Werror ${SAN--fsanitize=address,undefined -fno-sanitize-recover=all} tests/test_usb_dac.c -o "$out/t"
"$out/t"
