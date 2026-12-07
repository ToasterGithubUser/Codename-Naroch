#!/bin/sh
set -eu

# Run the in-VM integration suite, then verify the live installer from a fresh disk.
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
cd "$ROOT"
PATH="$HOME/opt/cross/bin:$PATH"
export PATH
. ./config.sh

./iso.sh
# Keep all generated disks and ELF fixtures private to this test invocation.
tmpdir=$(mktemp -d)
qemu_pid=
cleanup() {
    if [ -n "$qemu_pid" ]; then
        kill "$qemu_pid" 2>/dev/null || true
        wait "$qemu_pid" 2>/dev/null || true
    fi
    rm -rf "$tmpdir"
}
trap cleanup EXIT HUP INT TERM

python3 tests/create_fat32.py "$tmpdir/fat32.img"
# Build one ELF fixture for every API and process behavior exercised below.
./compile-elf.sh -o "$tmpdir/gfxcheck.elf" tests/graphics_input_test.c
./compile-elf.sh -o "$tmpdir/child.elf" tests/elf_child.c
./compile-elf.sh -o "$tmpdir/desktop.elf" examples/classic_desktop.c
./compile-elf.sh -o "$tmpdir/terminal.elf" examples/gui_terminal.c
./compile-elf.sh -o "$tmpdir/client.elf" examples/window_client.c
./compile-elf.sh -o "$tmpdir/wparent.elf" \
    tests/window_parent_test.c
./compile-elf.sh -o "$tmpdir/guishell.elf" \
    tests/gui_shell_test.c
./compile-elf.sh -o "$tmpdir/guichild.elf" \
    tests/gui_shell_child.c
./compile-elf.sh -o "$tmpdir/uitest.elf" tests/ui_api_test.c
printf 'not an ELF executable' > "$tmpdir/bad.elf"
python3 tests/install_fat32.py "$tmpdir/fat32.img" \
    gfxcheck.elf="$tmpdir/gfxcheck.elf" \
    desktop.elf="$tmpdir/desktop.elf" \
    terminal.elf="$tmpdir/terminal.elf" \
    client.elf="$tmpdir/client.elf" \
    wparent.elf="$tmpdir/wparent.elf" \
    guishell.elf="$tmpdir/guishell.elf" \
    guichild.elf="$tmpdir/guichild.elf" \
    uitest.elf="$tmpdir/uitest.elf" \
    child.elf="$tmpdir/child.elf" \
    bad.elf="$tmpdir/bad.elf"
qemu_system="qemu-system-$(./target-triplet-to-arch.sh "$HOST")"
serial_log="$tmpdir/serial.log"
monitor_socket="$tmpdir/monitor.sock"

"$qemu_system" \
    -boot order=d -cdrom myos.iso \
    -drive "file=$tmpdir/fat32.img,format=raw,if=ide,index=0" \
    -M pc -m 2G -netdev user,id=net0 -device e1000,netdev=net0 \
    -display none -serial "file:$serial_log" \
    -monitor "unix:$monitor_socket,server,nowait" -no-reboot &
qemu_pid=$!

python3 - "$monitor_socket" "$serial_log" <<'PY'
import socket
import sys
import time

# QEMU's monitor socket is asynchronous, so wait briefly for it to accept commands.
monitor_path, serial_path = sys.argv[1:]
deadline = time.monotonic() + 40
monitor = None
while time.monotonic() < deadline:
    try:
        monitor = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        monitor.connect(monitor_path)
        break
    except OSError:
        if monitor:
            monitor.close()
        monitor = None
        time.sleep(0.1)
if monitor is None:
    raise SystemExit("test.sh: QEMU monitor did not become available.")

monitor.settimeout(3)

def read_prompt():
    response = bytearray()
    while b"(qemu) " not in response:
        chunk = monitor.recv(4096)
        if not chunk:
            raise RuntimeError("QEMU monitor disconnected.")
        response.extend(chunk)
    return bytes(response)

read_prompt()
time.sleep(2)

# Select the text-shell GRUB entry; the desktop remains the normal default.
monitor.sendall(b"sendkey down\n")
read_prompt()
monitor.sendall(b"sendkey down\n")
read_prompt()
monitor.sendall(b"sendkey ret\n")
read_prompt()

def send_key(key):
    monitor.sendall(("sendkey " + key + "\n").encode())
    read_prompt()
    time.sleep(0.08)

def send_quick_key(key):
    monitor.sendall(("sendkey " + key + " 20\n").encode())
    read_prompt()
    time.sleep(0.02)

def log_text():
    try:
        with open(serial_path, encoding="utf-8", errors="replace") as stream:
            return stream.read()
    except FileNotFoundError:
        return ""

def run_command(command, tab_after=None):
    before = log_text().count("naroch:")
    for character in command:
        send_key({
            " ": "spc", ".": "dot", "-": "minus", "/": "slash"
        }.get(character, character))
    if tab_after is not None:
        send_key("tab")
    send_key("ret")

    deadline = time.monotonic() + 15
    while time.monotonic() < deadline:
        if log_text().count("naroch:") > before:
            return
        time.sleep(0.1)
    raise RuntimeError("Timed out waiting for the shell after: " + command +
                       "\n" + log_text()[-5000:])

def run_interactive_graphics_test():
    # Held-key and queue-burst stages deliberately exercise Ring-3 input semantics.
    before = log_text().count("naroch:")
    for character in "./gfxcheck.elf":
        send_key({
            " ": "spc", ".": "dot", "-": "minus", "/": "slash"
        }.get(character, character))
    send_key("ret")

    deadline = time.monotonic() + 15
    while time.monotonic() < deadline and "KEY_READY" not in log_text():
        time.sleep(0.05)
    if "KEY_READY" not in log_text():
        raise RuntimeError(
            "graphics test ELF did not start its keyboard test:\n" +
            log_text()[-5000:])

    monitor.sendall(b"sendkey a 1000\n")
    read_prompt()
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline and "KEY_BURST_READY" not in log_text():
        time.sleep(0.05)
    if "KEY_BURST_READY" not in log_text():
        raise RuntimeError("graphics test ELF did not recognize the held key")

    burst_keys = "bcdefghijklmnopqrstuvwxyz1234567890"
    for key in burst_keys:
        send_quick_key(key)

    deadline = time.monotonic() + 20
    while time.monotonic() < deadline:
        output = log_text()
        if "Graphics, input, process, and memory tests passed" in output:
            break
        if output.count("naroch:") > before:
            raise RuntimeError(
                "graphics/process test ELF exited early:\n" + output[-5000:])
        time.sleep(0.1)
    else:
        raise RuntimeError("graphics/process test ELF timed out")
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline and log_text().count("naroch:") <= before:
        time.sleep(0.05)
    if log_text().count("naroch:") <= before:
        raise RuntimeError("graphics/process test ELF did not return to the shell")
    run_command("help")

def run_window_api_test():
    # Window focus and Escape handling are checked through a parent/child ELF pair.
    before = log_text().count("naroch:")
    for character in "./wparent.elf":
        send_key({
            " ": "spc", ".": "dot", "-": "minus", "/": "slash"
        }.get(character, character))
    send_key("ret")

    deadline = time.monotonic() + 15
    while time.monotonic() < deadline and \
            "WINDOW_CLIENT_READY" not in log_text():
        time.sleep(0.05)
    if "WINDOW_CLIENT_READY" not in log_text():
        raise RuntimeError("child window process did not become ready:\n" +
                           log_text()[-5000:])
    send_key("esc")
    deadline = time.monotonic() + 15
    while time.monotonic() < deadline and \
            "WINDOW_PARENT_READY" not in log_text():
        time.sleep(0.05)
    if "WINDOW_PARENT_READY" not in log_text():
        raise RuntimeError("focus was not restored to the parent window:\n" +
                           log_text()[-5000:])
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline and log_text().count("naroch:") <= before:
        time.sleep(0.05)
    if log_text().count("naroch:") <= before:
        raise RuntimeError("window parent test did not return to the shell")

    before = log_text().count("naroch:")
    for character in "./desktop.elf":
        send_key({
            " ": "spc", ".": "dot", "-": "minus", "/": "slash"
        }.get(character, character))
    send_key("ret")

    deadline = time.monotonic() + 15
    while time.monotonic() < deadline and "CLASSIC_DESKTOP_READY" not in log_text():
        time.sleep(0.05)
    if "CLASSIC_DESKTOP_READY" not in log_text():
        raise RuntimeError("classic desktop ELF did not create its window:\n" +
                           log_text()[-5000:])

    deadline = time.monotonic() + 10
    while time.monotonic() < deadline and "GUI_TERMINAL_READY" not in log_text():
        time.sleep(0.05)
    if "GUI_TERMINAL_READY" not in log_text():
        raise RuntimeError("desktop did not launch its GUI terminal:\n" +
                           log_text()[-5000:])

    for character in "gfx-test":
        send_key({"-": "minus"}.get(character, character))
    send_key("ret")
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline and \
            "GUI_GFX_TEST_PASSED" not in log_text():
        time.sleep(0.05)
    if "GUI_GFX_TEST_PASSED" not in log_text():
        raise RuntimeError("GUI graphics test did not complete:\n" +
                           log_text()[-5000:])

    send_key("esc")
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline and \
            "DESKTOP_SHORTCUTS_READY" not in log_text():
        time.sleep(0.05)
    if "DESKTOP_SHORTCUTS_READY" not in log_text():
        raise RuntimeError("desktop did not remain open after terminal exit")
    send_key("esc")
    deadline = time.monotonic() + 15
    while time.monotonic() < deadline:
        output = log_text()
        if "Classic desktop window closed." in output:
            break
        if output.count("naroch:") > before:
            raise RuntimeError("classic desktop ELF exited early:\n" +
                               output[-5000:])
        time.sleep(0.05)
    else:
        raise RuntimeError("classic desktop ELF did not respond to Escape:\n" +
                           log_text()[-5000:])

    deadline = time.monotonic() + 10
    while time.monotonic() < deadline and log_text().count("naroch:") <= before:
        time.sleep(0.05)
    if log_text().count("naroch:") <= before:
        raise RuntimeError("classic desktop ELF did not return to the shell")

def run_ui_api_test():
    before = log_text().count("naroch:")
    for character in "./uitest.elf":
        send_key({
            " ": "spc", ".": "dot", "-": "minus", "/": "slash"
        }.get(character, character))
    send_key("ret")

    deadline = time.monotonic() + 15
    while time.monotonic() < deadline and \
            "UI_ERROR_DIALOG_READY" not in log_text():
        time.sleep(0.05)
    if "UI_ERROR_DIALOG_READY" not in log_text():
        raise RuntimeError("public error-dialog API did not open")
    send_key("ret")
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline and \
            "UI_ERROR_DIALOG_CLOSED" not in log_text():
        time.sleep(0.05)
    if "UI_ERROR_DIALOG_CLOSED" not in log_text():
        raise RuntimeError("public error-dialog API did not complete")

    deadline = time.monotonic() + 10
    while time.monotonic() < deadline and "UI_DESKTOP_READY" not in log_text():
        time.sleep(0.05)
    if "UI_DESKTOP_READY" not in log_text():
        raise RuntimeError("public desktop shortcut API did not complete")
    send_key("esc")

    deadline = time.monotonic() + 10
    while time.monotonic() < deadline and "UI_API_TEST_PASSED" not in log_text():
        time.sleep(0.05)
    if "UI_API_TEST_PASSED" not in log_text():
        raise RuntimeError("UI API test did not close cleanly:\n" +
                           log_text()[-5000:])
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline and log_text().count("naroch:") <= before:
        time.sleep(0.05)
    if log_text().count("naroch:") <= before:
        raise RuntimeError("UI API test did not return to the shell")

deadline = time.monotonic() + 40
while time.monotonic() < deadline and "naroch:" not in log_text():
    time.sleep(0.1)
if "naroch:" not in log_text():
    print(log_text()[-6000:], file=sys.stderr)
    raise SystemExit("test.sh: kernel did not reach the shell.")

prompt_count = log_text().count("naroch:")
send_key("f2")
deadline = time.monotonic() + 10
while time.monotonic() < deadline and log_text().count("naroch:") <= prompt_count:
    time.sleep(0.1)
if log_text().count("naroch:") <= prompt_count:
    raise SystemExit("test.sh: first terminal switch did not show a shell prompt.")

run_command("dis", tab_after=True)
run_command("help")
run_command("version")
run_command("display")
run_command("devices")
run_command("lspci")
run_command("ls")
run_command("write regression.txt regression-data")
run_command("cat regression.txt")
run_command("rm regression.txt")
run_command("mkdir regression-dir")
run_command("rmdir regression-dir")
run_command("gfx-test")
run_command("install")
run_command("install yes")
run_interactive_graphics_test()
run_window_api_test()
run_command("./guishell.elf")
run_ui_api_test()
run_command("format fat16")
run_command("format fat16 yes")
run_command("ls")
run_command("write formatted.txt filesystem-ready")
run_command("cat formatted.txt")
run_command("format")
run_command("format yes")
run_command("ls")
run_command("write formatted.txt fat32-ready")
run_command("cat formatted.txt")

output = log_text()
required = [
    "Available commands:",
    "reboot  - Restart the system",
    "shutdown - Power off (if supported by the machine)",
    "Architecture: i386 User Mode (Ring 3)",
    "Storage:",
    "regression-data",
    "Removed file: regression.txt",
    "Removed directory: regression-dir",
    "Graphics test passed: framebuffer color pattern displayed.",
    "Installer payload unavailable",
    "Graphics, input, process, and memory tests passed",
    "Classic desktop window closed.",
    "GUI_SHELL_COMMAND_PASSED",
    "GUI_GFX_TEST_PASSED",
    "Type 'format fat16 yes' to confirm.",
    "FAT16 format completed and mounted.",
    "filesystem-ready",
    "FAT32: Formatted",
    "FAT32 format completed and mounted.",
    "fat32-ready",
]
missing = [text for text in required if text not in output]
if "Framebuffer:" not in output:
    missing.append("active framebuffer mode")
if missing:
    print(output[-6000:], file=sys.stderr)
    raise SystemExit("test.sh: missing expected output: " + ", ".join(missing))

mode_line = next(line.strip() for line in output.splitlines()
                 if "Framebuffer:" in line)
print("Detected " + mode_line)
print("PASS: shell, FAT16/FAT32, display, device, PCI, and Ring 3 tests.")
monitor.close()
PY

kill "$qemu_pid" 2>/dev/null || true
wait "$qemu_pid" 2>/dev/null || true
qemu_pid=
python3 tests/test_live_installer.py
