"""Verify the visible 0.7 Windows and isolated Android app entry points over USB."""

import argparse
import ctypes
import http.client
import re
import shutil
import subprocess
import tempfile
import time
import uuid
import xml.etree.ElementTree as ET
from contextlib import closing
from ctypes import wintypes as W
from pathlib import Path


PACKAGE = "local.lantransfer.test"
ACTIVITY = PACKAGE + "/local.lantransfer.client.TransferActivity"
XML = "/data/local/tmp/near-baseline-" + uuid.uuid4().hex + ".xml"
PHONE_PORT = "tcp:8765"
USER = ctypes.WinDLL("user32", use_last_error=True)
USER.FindWindowExW.argtypes = [W.HWND, W.HWND, W.LPCWSTR, W.LPCWSTR]
USER.FindWindowExW.restype = W.HWND
USER.GetWindowThreadProcessId.argtypes = [W.HWND, ctypes.POINTER(W.DWORD)]
USER.GetDlgItem.argtypes = [W.HWND, ctypes.c_int]
USER.GetDlgItem.restype = W.HWND
USER.SendMessageW.argtypes = [W.HWND, W.UINT, W.WPARAM, W.LPARAM]
USER.SendMessageW.restype = W.LPARAM
USER.IsWindowVisible.argtypes = [W.HWND]


def adb(*args):
    return subprocess.check_output([ADB, *args], encoding="utf-8", timeout=20).strip()


def window(process):
    for _ in range(40):
        current = None
        while current := USER.FindWindowExW(None, current, "LanTransferDesktop", None):
            pid = W.DWORD()
            USER.GetWindowThreadProcessId(current, ctypes.byref(pid))
            if pid.value == process.pid and USER.IsWindowVisible(current):
                return current
        if process.poll() is not None:
            raise AssertionError(f"Windows App exited during launch: {process.returncode}")
        time.sleep(.1)
    raise AssertionError("Visible Windows window for the isolated build was not found")


def edit_contents(hwnd):
    current = None
    while current := USER.FindWindowExW(hwnd, current, "Edit", None):
        buffer = ctypes.create_unicode_buffer(256)
        USER.SendMessageW(current, 0x000D, len(buffer), ctypes.addressof(buffer))
        yield buffer.value


def snapshot():
    for attempt in range(4):
        try:
            adb("shell", "uiautomator", "dump", XML)
            xml = ET.fromstring(adb("exec-out", "cat", XML))
            return [node for node in xml.iter("node") if node.get("package") == PACKAGE]
        except (subprocess.CalledProcessError, ET.ParseError):
            if attempt == 3:
                raise
            time.sleep(1)


def find(predicate, name, attempts=3):
    for _ in range(attempts):
        screen = snapshot()
        hits = [node for node in screen if predicate(node)]
        if hits:
            return hits[0]
    visible = [node.get("text") for node in screen if node.get("text")
               and not (node.get("text") or "").isdigit()]
    raise AssertionError("Missing Android control: " + name + " | visible labels: " + repr(visible))


def label(value, attempts=3):
    return find(lambda node: value in (node.get("text"), node.get("content-desc")), value, attempts)


def tap(node):
    left, top, right, bottom = map(int, re.findall(r"\d+", node.get("bounds")))
    adb("shell", "input", "tap", str((left + right) // 2), str((top + bottom) // 2))


def check_app(hwnd):
    print("Windows: rebuilt executable opened its visible native window.", flush=True)
    mapping = False
    try:
        USER.SendMessageW(hwnd, 0x111, 111, 0)  # USB control's WM_COMMAND.
        code = None
        for _ in range(60):
            time.sleep(.12)
            code = next((text.replace(" ", "") for text in edit_contents(hwnd)
                         if re.fullmatch(r"\d{3} \d{3}", text)), None)
            if code:
                break
        assert code, "Windows App did not start its USB host or render a temporary code"
        with closing(http.client.HTTPConnection("127.0.0.1", 8765, timeout=2)) as connection:
            connection.request("GET", "/api/host")
            assert connection.getresponse().status == 200
        adb("reverse", "--no-rebind", PHONE_PORT, "tcp:8765")
        mapping = True
        adb("shell", "curl", "-fSs", "--max-time", "4", "http://127.0.0.1:8765/api/host")
        adb("shell", "input", "keyevent", "KEYCODE_WAKEUP")
        adb("shell", "am", "start", "-W", "-n", ACTIVITY)
        time.sleep(1)
        def code_field(node):
            return node.get("class") == "android.widget.EditText" and node.get("content-desc") != "主机地址"

        entry = find(lambda node: code_field(node) or node.get("text") in ("电脑文件", "USB"), "pairing or workspace")
        if entry.get("text") == "USB":
            tap(entry)
            entry = find(lambda node: code_field(node) or node.get("text") == "电脑文件", "pairing or workspace")
        if code_field(entry):
            tap(entry)
            adb("shell", "input", "text", code)
            adb("shell", "input", "keyevent", "KEYCODE_BACK")
            buttons = [node for node in snapshot() if node.get("text") == "连接"]
            assert buttons
            tap(buttons[-1])
        label("电脑文件")
        print("Android: installed App entered paired workspace through its USB and code controls.", flush=True)
        tap(label("电脑文件"))
        tap(find(lambda node: "旅行" in node.get("text", "") or "旅行" in node.get("content-desc", ""), "旅行"))
        find(lambda node: "行程.txt" in node.get("text", "") or "行程.txt" in node.get("content-desc", ""), "行程.txt")
        print("Android: opened the Chinese subdirectory in the standalone Windows share.", flush=True)
    finally:
        if mapping:
            adb("reverse", "--remove", PHONE_PORT)
        adb("shell", "rm", "-f", XML)
        USER.SendMessageW(hwnd, 0x0010, 0, 0)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build_directory", type=Path, help="Directory containing the two Windows executables")
    parser.add_argument("adb", nargs="?", default="adb")
    args = parser.parse_args()
    ADB = args.adb
    build_directory = args.build_directory.resolve()
    with tempfile.TemporaryDirectory(dir=build_directory, prefix="app-entry-") as directory:
        root = Path(directory)
        for filename in ("lan-transfer-app.exe", "lan-transfer.exe"):
            shutil.copyfile(build_directory / filename, root / filename)
        shared = root / "共享根"
        (shared / "旅行").mkdir(parents=True)
        (shared / "旅行" / "行程.txt").write_text("明天九点见\n", encoding="utf-8")
        received = root / "独立收件夹"
        received.mkdir()
        config = root / "data"
        config.mkdir()
        (config / "share-path.txt").write_text(str(shared), encoding="utf-8")
        (config / "receive-path.txt").write_text(str(received), encoding="utf-8")
        with subprocess.Popen([str(root / "lan-transfer-app.exe")]) as process:
            try:
                check_app(window(process))
            finally:
                if process.poll() is None:
                    try:
                        process.wait(timeout=2)
                    except subprocess.TimeoutExpired:
                        process.terminate()
