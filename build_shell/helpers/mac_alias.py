#!/usr/bin/env python3
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path.home() / "defold_test_host"))
import test_host


def is_mac(status):
    return status["os"] == "Darwin"


def mac_alias():
    macs = [status["alias"] for status in test_host.discover(timeout=5.0, wanted=is_mac).values() if is_mac(status)]
    if not macs:
        sys.exit("mac_alias.py: no Mac answered in the LAN (python3 ~/defold_test_host/test_host.py hosts)")
    test_host.refresh_ssh_config()
    subprocess.run(["ssh", "-o", "StrictHostKeyChecking=accept-new", macs[0], "true"], check=True)
    return macs[0]


if __name__ == "__main__":
    print(mac_alias())
