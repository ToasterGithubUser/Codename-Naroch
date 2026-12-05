#!/bin/sh
set -e
. ./iso.sh

# Launch the generated ISO through the QEMU target for the configured architecture.
qemu-system-$(./target-triplet-to-arch.sh $HOST) -boot order=d -cdrom myos.iso -drive file=fat16.img,format=raw,if=ide,index=0 -M pc -m 2G -netdev user,id=net0 -device e1000,netdev=net0
