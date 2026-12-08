"""Run the T1 native dependency probe on Windows and a USB-connected phone."""

import argparse
import subprocess
import uuid
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path


def run(adb, windows_probe, android_probe):
    def invoke(*args):
        return subprocess.check_output([adb, *args], text=True, timeout=30).strip()

    assert invoke("get-state") == "device", "Connect and authorize an Android phone"
    remote = "/data/local/tmp/near-t1-" + uuid.uuid4().hex
    try:
        invoke("push", str(android_probe), remote)
        invoke("shell", "chmod", "700", remote)
        print(invoke("shell", remote), flush=True)
        with ThreadPoolExecutor(max_workers=1) as executor:
            with subprocess.Popen([str(windows_probe), "server"], stdout=subprocess.PIPE, text=True) as server:
                mapping = None
                try:
                    port = executor.submit(server.stdout.readline).result(timeout=10).strip()
                    assert port.isdecimal() and 0 < int(port) <= 65535, "Probe did not publish a TCP port"
                    endpoint = "tcp:" + port
                    invoke("reverse", "--no-rebind", endpoint, endpoint)
                    mapping = endpoint
                    print("Android:", invoke("shell", remote, "client", port), flush=True)
                    assert server.wait(timeout=10) == 0, "Windows probe did not finish pairing"
                    print("Windows:", server.stdout.read().strip(), flush=True)
                finally:
                    if server.poll() is None:
                        server.terminate()
                    if mapping:
                        invoke("reverse", "--remove", mapping)
    finally:
        invoke("shell", "rm", "-f", remote)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("windows_probe", type=Path)
    parser.add_argument("android_probe", type=Path)
    parser.add_argument("adb", nargs="?", default="adb")
    args = parser.parse_args()
    run(args.adb, args.windows_probe.resolve(strict=True), args.android_probe.resolve(strict=True))
