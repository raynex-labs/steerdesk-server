#!/usr/bin/env python3
"""Deploy SteerDesk Server on a systemd Linux host."""
import argparse
import grp
import os
from pathlib import Path
import re
import shutil
import socket
import subprocess
import sys
import tempfile

BUNDLE = Path(__file__).resolve().parent
UNITS = Path("/etc/systemd/system")


def run(*args):
    subprocess.run(args, check=True)


def output(*args):
    return subprocess.check_output(args, text=True).strip()


def install(path, data, mode):
    path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as f:
        tmp = Path(f.name)
        try:
            f.write(data)
            f.flush()
            os.fchmod(f.fileno(), mode)
            os.replace(tmp, path)
        finally:
            if tmp.exists():
                tmp.unlink()


def native_service(port):
    name = "steerdesk-server.service"
    if not (BUNDLE / "steerdesk_server").is_file() or not (BUNDLE / "admin/index.html").is_file():
        raise ValueError("Extract the full native Linux release package before installation")
    if output("systemctl", "show", name, "--property=LoadState", "--value") == "not-found":
        with socket.socket() as probe:
            if probe.connect_ex(("127.0.0.1", port)) == 0:
                raise ValueError(f"Stop the unmanaged listener on port {port} before installing the signaling service")
    binary = Path("/usr/local/bin/steerdesk_server")
    install(binary, (BUNDLE / "steerdesk_server").read_bytes(), 0o755)
    web = Path("/usr/share/steerdesk/admin")
    if web.exists():
        shutil.rmtree(web)
    run("install", "-d", "-m", "0755", web.parent)
    with tempfile.TemporaryDirectory(dir=web.parent) as folder:
        staged = Path(folder) / "admin"
        shutil.copytree(BUNDLE / "admin", staged)
        for p in staged.iterdir():
            p.chmod(0o644)
        staged.chmod(0o755)
        staged.rename(web)
    install(UNITS / name, f"""[Unit]
Description=SteerDesk signaling server
After=network.target

[Service]
User=steerdesk
Group=steerdesk
EnvironmentFile=/etc/steerdesk/server.env
ExecStart=/usr/local/bin/steerdesk_server {port}
Restart=on-failure
RestartSec=3
LimitNOFILE=32768
UMask=0027

[Install]
WantedBy=multi-user.target
""".encode(), 0o644)
    run("systemctl", "daemon-reload")
    run("systemctl", "enable", "--now", name)
    run("systemctl", "is-active", name)
    print(f"SteerDesk Server is running on port {port}.")


def deploy(args):
    directory = args.deployment.resolve()
    os.chdir(directory)
    if args.mode == "systemd":
        port = args.port or 9090
        if not 1 <= port <= 65535:
            raise ValueError("Invalid signaling port")
        if not Path("/var/lib/steerdesk/certs/steerdesk.hrids.com_bundle.crt").is_file():
            raise ValueError("Configure the native signaling certificate before deployment")
        native_service(port)
        return
    run("docker", "compose", "--env-file", ".env", "config", "-q")
    run("docker", "compose", "--env-file", ".env", "pull")
    run("docker", "compose", "--env-file", ".env", "up", "-d", "--no-build")
    print("SteerDesk Server Compose services started.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode", choices=("compose", "systemd"))
    parser.add_argument("--deployment", type=Path, default=Path.cwd())
    parser.add_argument("--port", type=int, help="Native signaling port (default: 9090)")
    args = parser.parse_args()
    if sys.platform != "linux" or os.geteuid() != 0:
        parser.error("Run on the Linux systemd host as root")
    if args.port is not None and (args.mode != "systemd" or not 1 <= args.port <= 65535):
        parser.error("--port is a native signaling port in the range 1-65535")
    try:
        deploy(args)
    except (ValueError, OSError, KeyError, subprocess.CalledProcessError) as error:
        sys.exit(str(error))
