#!/bin/sh
set -e
. ./build.sh

# Assemble a GRUB ISO containing kernel framebuffer variants and boot applications.
mkdir -p isodir
mkdir -p isodir/boot
mkdir -p isodir/boot/grub

cp $SYSROOT/boot/myos.kernel isodir/boot/myos.kernel
mkdir -p isodir/boot/apps
cp "$SYSROOT/boot/apps/desktop.elf" \
   "$SYSROOT/boot/apps/terminal.elf" \
   "$SYSROOT/boot/apps/client.elf" isodir/boot/apps/
python3 - "$SYSROOT/boot/myos.kernel" isodir/boot <<'PY'
import pathlib
import struct
import sys

# Patch the kernel's in-place Multiboot header for each display-menu variant.
source = pathlib.Path(sys.argv[1]).read_bytes()
boot_dir = pathlib.Path(sys.argv[2])
header = source.find(b"\x02\xb0\xad\x1b", 0, 8192)
if header < 0:
    raise SystemExit("iso.sh: Multiboot header was not found.")
flags = struct.unpack_from("<I", source, header + 4)[0]
if not flags & (1 << 2):
    raise SystemExit("iso.sh: kernel does not request framebuffer information.")

modes = {
    "default": (0, 0, 0),
    "800x600": (800, 600, 32),
    "1024x768": (1024, 768, 32),
    "1280x720": (1280, 720, 32),
    "1280x800": (1280, 800, 32),
    "1920x1080": (1920, 1080, 32),
}
for name, (width, height, depth) in modes.items():
    image = bytearray(source)
    struct.pack_into("<III", image, header + 36, width, height, depth)
    (boot_dir / f"myos-{name}.kernel").write_bytes(image)
PY
GRUB_DIR=${GRUB_DIR:-/usr/lib/grub/i386-pc}
if [ ! -f "$GRUB_DIR/boot.img" ]; then
    echo "iso.sh: GRUB BIOS assets were not found in $GRUB_DIR." >&2
    echo "Set GRUB_DIR to the directory containing boot.img and GRUB modules." >&2
    exit 1
fi
mkdir -p isodir/boot/install
cp "$GRUB_DIR/boot.img" isodir/boot/install/boot.img
grub-mkimage -d "$GRUB_DIR" -O i386-pc -C none \
    -p '(hd0,msdos1)/boot/grub' \
    -o isodir/boot/install/core.img \
    biosdisk part_msdos fat multiboot normal configfile
core_bytes=$(wc -c < isodir/boot/install/core.img)
if [ "$core_bytes" -gt 1048064 ]; then
    echo "iso.sh: GRUB core image does not fit in the MBR embedding area." >&2
    exit 1
fi
cat > isodir/boot/grub/grub.cfg << EOF
set default=0
set timeout=10
insmod all_video
insmod gfxterm

menuentry "Naroch (GRUB default mode)" {
	set gfxmode=auto
	terminal_output gfxterm
	set gfxpayload=keep
	multiboot /boot/myos-default.kernel
	module /boot/apps/desktop.elf naroch-desktop
	module /boot/apps/terminal.elf naroch-terminal
	module /boot/apps/client.elf naroch-client
	boot
}

menuentry "Naroch Installer (ERASES primary-master disk)" {
	set gfxmode=auto
	terminal_output gfxterm
	set gfxpayload=keep
	multiboot /boot/myos-default.kernel installer
	module /boot/myos-default.kernel naroch-kernel
	module /boot/install/boot.img naroch-grub-boot
	module /boot/install/core.img naroch-grub-core
	module /boot/apps/desktop.elf naroch-desktop
	module /boot/apps/terminal.elf naroch-terminal
	module /boot/apps/client.elf naroch-client
	boot
}

menuentry "Naroch (text shell)" {
	set gfxmode=auto
	terminal_output gfxterm
	set gfxpayload=keep
	multiboot /boot/myos-default.kernel
	boot
}

menuentry "Naroch (800x600)" {
	set gfxmode=800x600x32
	terminal_output gfxterm
	set gfxpayload=keep
	multiboot /boot/myos-800x600.kernel
	module /boot/apps/desktop.elf naroch-desktop
	module /boot/apps/terminal.elf naroch-terminal
	module /boot/apps/client.elf naroch-client
	boot
}

menuentry "Naroch (1024x768)" {
	set gfxmode=1024x768x32
	terminal_output gfxterm
	set gfxpayload=keep
	multiboot /boot/myos-1024x768.kernel
	module /boot/apps/desktop.elf naroch-desktop
	module /boot/apps/terminal.elf naroch-terminal
	module /boot/apps/client.elf naroch-client
	boot
}

menuentry "Naroch (1280x720)" {
	set gfxmode=1280x720x32
	terminal_output gfxterm
	set gfxpayload=keep
	multiboot /boot/myos-1280x720.kernel
	module /boot/apps/desktop.elf naroch-desktop
	module /boot/apps/terminal.elf naroch-terminal
	module /boot/apps/client.elf naroch-client
	boot
}

menuentry "Naroch (1280x800)" {
	set gfxmode=1280x800x32
	terminal_output gfxterm
	set gfxpayload=keep
	multiboot /boot/myos-1280x800.kernel
	module /boot/apps/desktop.elf naroch-desktop
	module /boot/apps/terminal.elf naroch-terminal
	module /boot/apps/client.elf naroch-client
	boot
}

menuentry "Naroch (1920x1080)" {
	set gfxmode=1920x1080x32
	terminal_output gfxterm
	set gfxpayload=keep
	multiboot /boot/myos-1920x1080.kernel
	module /boot/apps/desktop.elf naroch-desktop
	module /boot/apps/terminal.elf naroch-terminal
	module /boot/apps/client.elf naroch-client
	boot
}

EOF
grub-mkrescue -o myos.iso isodir
