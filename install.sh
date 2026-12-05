#!/bin/sh
set -eu

# Install or create a BIOS/MBR disk while refusing unsafe overwrite conditions.
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
cd "$ROOT"

usage() {
    cat <<'EOF'
Usage:
  sudo ./install.sh --image PATH [SIZE_MiB]
  sudo ./install.sh --disk DEVICE

Creates a BIOS/MBR bootable disk with one FAT32 partition. Image mode refuses
to overwrite an existing file. Disk mode erases the selected whole disk and
requires typing its exact device path as confirmation.
EOF
}

if [ "$#" -eq 1 ] && [ "$1" = "--help" ]; then
    usage
    exit 0
fi

if [ "$#" -lt 2 ] || [ "$#" -gt 3 ]; then
    usage >&2
    exit 2
fi

mode=$1
target=$2
case "$target" in
    -*)
        echo "install.sh: target paths must not start with '-'; use ./PATH." >&2
        exit 2
        ;;
esac
size_mib=${3:-2048}
case "$mode" in
    --image)
        case "$size_mib" in
            ''|*[!0-9]*)
                echo "install.sh: image size must be a positive MiB integer." >&2
                exit 2
                ;;
        esac
        if [ "$size_mib" -lt 64 ]; then
            echo "install.sh: FAT32 images must be at least 64 MiB." >&2
            exit 2
        fi
        if [ -e "$target" ]; then
            echo "install.sh: refusing to overwrite existing image: $target" >&2
            exit 1
        fi
        ;;
    --disk)
        if [ "$#" -ne 2 ]; then
            usage >&2
            exit 2
        fi
        ;;
    *)
        usage >&2
        exit 2
        ;;
esac

if [ "$(id -u)" -ne 0 ]; then
    echo "install.sh: run as root (for example, sudo ./install.sh ...)." >&2
    exit 1
fi

if [ ! -f sysroot/boot/myos.kernel ] ||
    [ ! -f sysroot/boot/apps/desktop.elf ] ||
    [ ! -f sysroot/boot/apps/terminal.elf ] ||
    [ ! -f sysroot/boot/apps/client.elf ]; then
    echo "install.sh: OS or desktop apps not built; run ./build.sh first." >&2
    exit 1
fi

for tool in sfdisk mkfs.fat losetup lsblk mount umount grub-install; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "install.sh: required tool not found: $tool" >&2
        exit 1
    fi
done

disk=
loop_device=
mount_dir=
mounted=0
cleanup() {
    # Cleanup is best-effort so a failed mount or partition step cannot leak devices.
    if [ "$mounted" -eq 1 ]; then
        umount "$mount_dir" || true
    fi
    if [ -n "$loop_device" ]; then
        losetup -d "$loop_device" || true
    fi
    if [ -n "$mount_dir" ]; then
        rmdir "$mount_dir" 2>/dev/null || true
    fi
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM

if [ "$mode" = "--image" ]; then
    truncate -s "${size_mib}M" -- "$target"
    loop_device=$(losetup --find --show --partscan "$target")
    disk=$loop_device
else
    if [ ! -b "$target" ] ||
        [ "$(lsblk -dnro TYPE -- "$target")" != "disk" ]; then
        echo "install.sh: target must be a whole-disk block device." >&2
        exit 1
    fi
    if lsblk -nrpo MOUNTPOINT -- "$target" | awk 'NF { found=1 } END { exit !found }'; then
        echo "install.sh: refusing to modify a disk with mounted filesystems." >&2
        exit 1
    fi
    printf "This will ERASE all data on %s. Type 'ERASE %s' to continue: " \
        "$target" "$target"
    IFS= read -r answer
    if [ "$answer" != "ERASE $target" ]; then
        echo "install.sh: confirmation did not match; no disk changes made." >&2
        exit 1
    fi
    disk=$target
fi

sfdisk --wipe always "$disk" <<'EOF'
label: dos
unit: sectors

start=2048, type=c, bootable
EOF
if command -v partprobe >/dev/null 2>&1; then
    partprobe "$disk" || true
fi
if command -v udevadm >/dev/null 2>&1; then
    udevadm settle || true
fi

partition=$(lsblk -nrpo NAME,TYPE -- "$disk" |
    awk '$2 == "part" { print $1; exit }')
if [ -z "$partition" ]; then
    echo "install.sh: the FAT32 partition device did not appear." >&2
    exit 1
fi
mkfs.fat -F 32 -n NAROCH "$partition"
mount_dir=$(mktemp -d "${TMPDIR:-/tmp}/naroch-install.XXXXXX")
mount "$partition" "$mount_dir"
mounted=1

mkdir -p "$mount_dir/boot/grub" "$mount_dir/Applications"
cp sysroot/boot/myos.kernel "$mount_dir/boot/myos.kernel"
cp sysroot/boot/apps/desktop.elf "$mount_dir/Applications/desktop.elf"
cp sysroot/boot/apps/terminal.elf "$mount_dir/Applications/terminal.elf"
cp sysroot/boot/apps/client.elf "$mount_dir/Applications/client.elf"
printf 'desktop\n' > "$mount_dir/boot/startup.cfg"
cat > "$mount_dir/boot/grub/grub.cfg" <<'EOF'
set default=0
set timeout=3

menuentry "Naroch" {
    set root=(hd0,msdos1)
    multiboot /boot/myos.kernel
    boot
}
EOF
grub-install --target=i386-pc --boot-directory="$mount_dir/boot" \
    --recheck --no-floppy "$disk"
sync
umount "$mount_dir"
mounted=0
if [ -n "$loop_device" ]; then
    losetup -d "$loop_device"
    loop_device=
fi
rmdir "$mount_dir"
mount_dir=
echo "Naroch installed. Boot in Legacy BIOS mode; Secure Boot is not supported."
