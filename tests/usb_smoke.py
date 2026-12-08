"""Exercise the real host and an ADB-connected Android device over USB reverse."""

import argparse
import hashlib
import os
import pathlib
import shlex
import subprocess
import tempfile
import time
from urllib.parse import urlsplit


def run(executable, adb, wifi):
    def command(*args):
        return subprocess.check_output([adb, *args], text=True, timeout=50).strip()

    def shell(*args):
        return command('shell', shlex.join(args))

    assert command('get-state') == 'device', 'Connect and authorize one Android device'
    with tempfile.TemporaryDirectory(dir=pathlib.Path(executable).parent, prefix='usb-test-') as folder:
        root = pathlib.Path(folder)
        with subprocess.Popen([executable, '--listen', wifi or '127.0.0.1', '--port', '0', '--root', folder], stdout=subprocess.PIPE, text=True) as host:
            try:
                url = host.stdout.readline().removeprefix('Open ').strip()
                port = urlsplit(url).port
                assert port, 'The Windows host failed to start'
                code = host.stdout.readline().removeprefix('Pairing code: ').strip()
                assert len(code) == 6 and code.isdigit()
                test_files(command, shell, port, code, root, wifi)
            finally:
                host.terminate()
                host.wait(timeout=5)


def test_files(command, shell, port, code, root, wifi):
    remote = f'tcp:{port}'
    if not wifi:
        command('reverse', '--no-rebind', remote, remote)
    phone_dir = None
    try:
        phone_dir = shell('mktemp', '-d', '/data/local/tmp/lan-transfer.XXXXXXXX')
        assert phone_dir.startswith('/data/local/tmp/lan-transfer.')
        curl = ('curl', '-fSs', '--connect-timeout', '5', '--max-time', '35')
        base = f'http://{wifi or "127.0.0.1"}:{port}'
        cookies = f'{phone_dir}/cookies'
        shell(*curl, '-X', 'POST', '-H', f'X-Transfer-Code: {code}', '-c', cookies, base + '/api/pair')
        phone_upload = f'{phone_dir}/phone.bin'
        shell('dd', 'if=/dev/urandom', f'of={phone_upload}', 'bs=1048576', 'count=32', 'status=none')
        phone_hash = shell('sha256sum', phone_upload).split()[0]
        start = time.monotonic()
        rate = shell(*curl, '-o', '/dev/null', '-w', '%{speed_upload}', '-b', cookies, '-H',
                     'Content-Type: application/octet-stream', '-H', 'X-File-Name: phone.bin',
                     '--data-binary', '@' + phone_upload, base + '/api/upload')
        elapsed = time.monotonic() - start
        assert hashlib.sha256((root / 'inbox' / 'phone.bin').read_bytes()).hexdigest() == phone_hash
        print(f'Android -> Windows: 32 MiB, SHA-256 matched, {float(rate)/1048576:.1f} MiB/s ({elapsed:.2f} s)', flush=True)

        payload = os.urandom(32 * 1024 * 1024)
        (root / 'outbox' / 'windows.bin').write_bytes(payload)
        phone_download = f'{phone_dir}/windows.bin'
        start = time.monotonic()
        rate = shell(*curl, '-o', phone_download, '-w', '%{speed_download}', '-b', cookies,
                     base + '/api/download/outbox?name=windows.bin')
        elapsed = time.monotonic() - start
        assert shell('sha256sum', phone_download).split()[0] == hashlib.sha256(payload).hexdigest()
        print(f'Windows -> Android: 32 MiB, SHA-256 matched, {float(rate)/1048576:.1f} MiB/s ({elapsed:.2f} s)', flush=True)
    finally:
        try:
            if phone_dir and phone_dir.startswith('/data/local/tmp/lan-transfer.'):
                shell('rm', '-f', f'{phone_dir}/phone.bin', f'{phone_dir}/windows.bin', f'{phone_dir}/cookies')
                shell('rmdir', phone_dir)
        finally:
            if not wifi:
                command('reverse', '--remove', remote)


if __name__ == '__main__':
    arguments = argparse.ArgumentParser(description=__doc__)
    arguments.add_argument('executable', type=pathlib.Path)
    arguments.add_argument('adb', nargs='?', default='adb')
    arguments.add_argument('--wifi', metavar='WINDOWS_IPV4', help='use the given WLAN address without ADB reverse')
    options = arguments.parse_args()
    run(str(options.executable.resolve()), options.adb, options.wifi)
