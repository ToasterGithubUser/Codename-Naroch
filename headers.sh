#!/bin/sh
set -e
. ./config.sh

# Populate the sysroot before compiling programs against the OS headers.
mkdir -p "$SYSROOT"

for PROJECT in $SYSTEM_HEADER_PROJECTS; do
  (cd $PROJECT && DESTDIR="$SYSROOT" $MAKE install-headers)
done
