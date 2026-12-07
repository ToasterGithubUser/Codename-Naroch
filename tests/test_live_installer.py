#!/usr/bin/env python3

import os
import pathlib
import socket
import subprocess
import tempfile
import time


def fail(message, log=""):
    raise SystemExit("test_live_installer.py: " + message +
                     ("\n" + log[-4000:] if log else ""))


def wait_for(predicate, timeout, description):
    """Poll a VM-visible condition until it succeeds or its deadline expires."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        value = predicate()
        if value:
            return value
        time.sleep(0.1)
    fail("timed out waiting for " + description)


def main():
    """Boot the ISO, install to a blank disk, reboot, and verify startup persistence."""
    root = pathlib.Path(__file__).resolve().parents[1]
    target_arch = subprocess.check_output(
        [str(root / "target-triplet-to-arch.sh"),
         os.environ.get("HOST", "i686-elf")],
        cwd=root, text=True
    ).strip()
    qemu = "qemu-system-" + target_arch
    if not (root / "myos.iso").is_file():
        fail("myos.iso is missing; build it with ./iso.sh first")

    with tempfile.TemporaryDirectory(prefix="naroch-live-install-") as temp:
        temp = pathlib.Path(temp)
        disk = temp / "target.img"
        with disk.open("wb") as stream:
            stream.truncate(128 * 1024 * 1024)
        serial_log = temp / "installer-serial.log"
        monitor_path = temp / "monitor.sock"
        installer = subprocess.Popen(
            [
                qemu, "-boot", "order=d", "-cdrom", str(root / "myos.iso"),
                "-drive", f"file={disk},format=raw,if=ide,index=0",
                "-M", "pc", "-m", "2G", "-display", "none",
                "-serial", f"file:{serial_log}", "-monitor",
                f"unix:{monitor_path},server,nowait", "-no-reboot"
            ],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL
        )
        try:
            def connect_monitor():
                # Monitor readiness precedes the guest shell appearing on serial.
                try:
                    monitor = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                    monitor.connect(str(monitor_path))
                    return monitor
                except OSError:
                    return None

            monitor = wait_for(connect_monitor, 15, "QEMU monitor")
            monitor.settimeout(4)

            def read_monitor_prompt():
                """Drain QEMU monitor output only as far as its prompt."""
                response = bytearray()
                while b"(qemu) " not in response:
                    chunk = monitor.recv(4096)
                    if not chunk:
                        fail("QEMU monitor disconnected")
                    response.extend(chunk)
                return bytes(response)

            read_monitor_prompt()
            time.sleep(2)
            monitor.sendall(b"sendkey down 150\n")
            read_monitor_prompt()
            time.sleep(0.2)
            monitor.sendall(b"sendkey ret 150\n")
            read_monitor_prompt()

            def serial_text():
                """Read the guest console even before its log file has been created."""
                if not serial_log.exists():
                    return ""
                return serial_log.read_text(encoding="utf-8", errors="replace")

            wait_for(lambda: "naroch:/" in serial_text(), 20,
                     "installer shell")

            def send_command(command):
                """Type through sendkey because the serial console is not stdin."""
                for character in command:
                    key = {
                        " ": "spc", "/": "slash", ".": "dot",
                        "-": "minus"
                    }.get(character, character)
                    monitor.sendall(("sendkey " + key + "\n").encode())
                    read_monitor_prompt()
                    time.sleep(0.04)
                monitor.sendall(b"sendkey ret\n")
                read_monitor_prompt()
                time.sleep(0.15)

            send_command("install")
            if "Type 'install yes' to confirm." not in serial_text():
                fail("installer did not require explicit confirmation",
                     serial_text())
            send_command("install yes")
            try:
                wait_for(lambda: "Installer: Naroch installed." in serial_text(),
                         900, "installation completion")
            except SystemExit:
                fail("installer did not complete", serial_text())
            monitor.close()
        finally:
            if installer.poll() is None:
                installer.terminate()
                installer.wait(timeout=5)

        boot_log = temp / "disk-boot.log"
        boot_monitor_path = temp / "disk-monitor.sock"
        installed = subprocess.Popen(
            [
                qemu, "-boot", "order=c",
                "-drive", f"file={disk},format=raw,if=ide,index=0",
                "-M", "pc", "-m", "2G", "-display", "none",
                "-serial", f"file:{boot_log}", "-monitor",
                f"unix:{boot_monitor_path},server,nowait", "-no-reboot"
            ],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL
        )
        try:
            def disk_log():
                """Return the currently accumulated output from the installed disk boot."""
                if not boot_log.exists():
                    return ""
                return boot_log.read_text(encoding="utf-8", errors="replace")

            try:
                wait_for(lambda: "GUI_TERMINAL_READY" in disk_log(), 35,
                         "installed desktop and GUI terminal")
            except SystemExit:
                fail("installed desktop and GUI terminal did not start",
                     disk_log())
            if "FAT32: Mounted partition" not in disk_log():
                fail("installed OS did not mount its FAT32 partition",
                     disk_log())

            def connect_boot_monitor():
                # Separate monitor socket prevents mixing disk and installer VM state.
                try:
                    monitor = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                    monitor.connect(str(boot_monitor_path))
                    return monitor
                except OSError:
                    return None

            boot_monitor = wait_for(connect_boot_monitor, 15,
                                    "installed-system QEMU monitor")
            boot_monitor.settimeout(4)

            def read_boot_monitor_prompt():
                """Consume boot-monitor output until the prompt is ready for sendkey."""
                response = bytearray()
                while b"(qemu) " not in response:
                    chunk = boot_monitor.recv(4096)
                    if not chunk:
                        fail("installed-system QEMU monitor disconnected")
                    response.extend(chunk)

            read_boot_monitor_prompt()
            time.sleep(1)
            for character in "startup shell":
                key = "spc" if character == " " else character
                boot_monitor.sendall(
                    ("sendkey " + key + "\n").encode())
                read_boot_monitor_prompt()
                time.sleep(0.05)
            boot_monitor.sendall(b"sendkey ret\n")
            read_boot_monitor_prompt()
            time.sleep(1)
            boot_monitor.close()
        finally:
            if installed.poll() is None:
                installed.terminate()
                installed.wait(timeout=5)

        shell_log = temp / "shell-boot.log"
        shell_boot = subprocess.Popen(
            [
                qemu, "-boot", "order=c",
                "-drive", f"file={disk},format=raw,if=ide,index=0",
                "-M", "pc", "-m", "2G", "-display", "none",
                "-serial", f"file:{shell_log}", "-no-reboot"
            ],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL
        )
        try:
            def shell_text():
                """Read the next boot log used to verify startup.cfg persistence."""
                if not shell_log.exists():
                    return ""
                return shell_log.read_text(encoding="utf-8", errors="replace")

            wait_for(lambda: "naroch:/" in shell_text(), 25,
                     "text shell selected for next boot")
            time.sleep(3)
            if "GUI_TERMINAL_READY" in shell_text():
                fail("startup shell setting did not persist",
                     "Installed desktop boot:\n" + disk_log() +
                     "\nText-shell boot:\n" + shell_text())
        finally:
            if shell_boot.poll() is None:
                shell_boot.terminate()
                shell_boot.wait(timeout=5)

    print("PASS: live installer, desktop boot, and persistent shell startup.")


if __name__ == "__main__":
    main()
