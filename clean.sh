#!/bin/sh
set -e
. ./config.sh

# Remove project artifacts and generated boot or ISO output.
for PROJECT in $PROJECTS; do
  (cd $PROJECT && $MAKE clean)
done

rm -rf sysroot
rm -rf isodir
rm -rf myos.iso
