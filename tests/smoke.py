"""Check the browser-facing API against a real host process using only Python stdlib."""

import concurrent.futures
from contextlib import contextmanager
import hashlib
import http.client
import json
import os
import re
import socket
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from urllib.parse import quote, urlsplit


@contextmanager
def host(executable, root, *options):
    with subprocess.Popen(
        [executable, '--port', '0', '--root', str(root), *options],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
    ) as server:
        try:
            url = server.stdout.readline().removeprefix('Open ').strip()
            port = urlsplit(url).port
            assert port, f'Host did not start: {url!r}'
            code = read_code(server)
            yield port, code, server
        finally:
            server.terminate()
            server.communicate(timeout=5)


def read_code(server):
    for line in server.stdout:
        if line.startswith('Pairing code: '):
            code = line.removeprefix('Pairing code: ').strip()
            assert re.fullmatch('[0-9]{6}', code)
            return code
    raise AssertionError('Host did not print a pairing code')


def requests(port):
    def request(method, path, body=None, headers=None, expected=200):
        client = http.client.HTTPConnection('127.0.0.1', port, timeout=8)
        try:
            client.request(method, path, body, headers or {})
            response = client.getresponse()
            data = response.read()
            assert response.status == expected, (method, path, response.status, data[:200])
            return data, dict(response.getheaders())
        finally:
            client.close()
    return request


def check_transfer(executable, root):
    with host(executable, root) as (port, code, server):
        request = requests(port)
        remembered = run_checks(request, port, code, root)
        initial, _ = request('GET', '/api/preferences', headers=remembered)
        assert json.loads(initial) == {'known': True, 'automatic': True}
        request('POST', '/api/preferences', headers={**remembered, 'X-Auto-Connect': '0'})
        next_code = read_code(server)
        assert next_code != code
        request('POST', '/api/pair', headers={'X-Transfer-Code': code}, expected=401)
        _, headers = request('POST', '/api/pair', headers={'X-Transfer-Code': next_code})
        assert 'Max-Age' not in headers['Set-Cookie']
        temporary = {'Cookie': headers['Set-Cookie'].split(';', 1)[0]}
        request('GET', '/api/files', headers=temporary)
        assert json.loads(request('GET', '/api/browse/personal?path=', headers=temporary)[0]) == []
        request('GET', '/api/download/personal?name=' + quote('只发给我.txt'), headers=temporary, expected=404)

    with host(executable, root) as (port, code, _):
        request = requests(port)
        request('GET', '/api/files', headers=remembered)
        preference, _ = request('GET', '/api/preferences', headers=remembered)
        assert json.loads(preference) == {'known': True, 'automatic': False}
        request('GET', '/api/files', headers=temporary, expected=401)
        request('POST', '/api/forget', headers=remembered, expected=400)
        _, headers = request('POST', '/api/forget', headers={**remembered, 'X-Forget-Device': '1'})
        assert 'Max-Age=0' in headers['Set-Cookie']
        request('GET', '/api/files', headers=remembered, expected=401)
        unknown, _ = request('GET', '/api/preferences', headers=remembered)
        assert not json.loads(unknown)['known']
        for _ in range(5): request('POST', '/api/pair', headers={'X-Transfer-Code': 'wrong'}, expected=401)
        request('POST', '/api/pair', headers={'X-Transfer-Code': code}, expected=429)

    with host(executable, root) as (port, _, _server):
        requests(port)('GET', '/api/files', headers=remembered, expected=401)


def check_bridge(executable, root):
    receive = root.parent / '自选收件夹'
    shared = root.parent / '明确共享目录'
    receive.mkdir()
    shared.mkdir()
    (receive / 'local-only.txt').write_bytes(b'private')
    (shared / 'published.txt').write_bytes(b'shared')
    admin = '1' * 32
    with host(executable, root, '--inbox', str(receive), '--share', str(shared), '--share-write', '1', '--desktop-key', admin) as (port, code, server):
        request = requests(port)
        _, auth = request('POST', '/api/pair', headers={'X-Transfer-Code': code, 'X-Remember-Device': '1'})
        session = {'Cookie': auth['Set-Cookie'].split(';', 1)[0]}
        token = session['Cookie'].split('=', 1)[1]
        device = (root / 'devices' / token).read_text(encoding='utf-8').splitlines()[3]
        desktop = {'X-Desktop-Key': admin, 'X-Paired-Device': device}
        request('GET', '/api/desktop/available', headers=session, expected=403)
        request('GET', '/api/desktop/available', headers=desktop, expected=404)
        request('POST', '/api/upload', b'received', {**session, 'X-File-Name': 'test.txt', 'Content-Type':'application/octet-stream'}, 201)
        assert (receive / 'test.txt').read_bytes() == b'received'
        assert not json.loads(request('GET', '/api/browse/inbox?path=', headers=session)[0])
        assert request('GET', '/api/download/computer?name=published.txt', headers=session)[0] == b'shared'
        request('GET', '/api/download/computer?name=..%2Flocal-only.txt', headers=session, expected=400)
        (shared / '子目录').mkdir()
        upload = {**session, 'X-File-Name':'drag.txt', 'Content-Type':'application/octet-stream'}
        request('POST','/api/upload',b'dragging', {**upload, 'X-Target-Folder':quote('子目录')}, expected=201)
        assert (shared / '子目录' / 'drag.txt').read_bytes() == b'dragging'
        request('POST','/api/upload',b'not overwritten', {**upload, 'X-Target-Folder':quote('子目录')}, expected=409)
        request('POST','/api/upload',b'not outside', {**upload, 'X-Target-Folder':'..'}, expected=404)

        request('GET','/api/mobile/next',headers={**session,'X-Mobile-Browse':'1','X-Mobile-Clipboard':'1'})
        request('GET','/api/desktop/available',headers=desktop)
        for operation, entry, content in [
            ('list', 'root', b'F\t3\tbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\tfixture.txt\n'),
            ('file', 'b'*32, b'abc'),
        ]:
            job = request('POST','/api/desktop/job',headers={**desktop,'X-Mobile-Operation':operation,'X-Mobile-Entry':entry})[0].decode()
            auth_job = {'X-Mobile-Job':job}
            request('GET','/api/desktop/result',headers={**desktop,**auth_job},expected=202)
            commands = request('GET','/api/mobile/next',headers={**session,'X-Mobile-Browse':'1','X-Mobile-Clipboard':'1'})[0].decode()
            assert commands == f'{job} {operation} {entry}'
            request('POST','/api/mobile/reply',content,{**session,**auth_job})
            assert request('GET','/api/desktop/result',headers={**desktop,**auth_job})[0] == content

        text = '自动剪贴板'.encode()
        request('POST','/api/desktop/clipboard',text,{**desktop,'X-Sync-Text':'1'})
        synced, headers = request('GET','/api/mobile/clipboard',headers=session)
        assert synced == text
        request('GET','/api/mobile/clipboard',headers={**session,'X-Clipboard-Revision':headers['X-Clipboard-Revision']},expected=204)
        request('POST','/api/mobile/clipboard',b'reply',{**session,'X-Sync-Text':'1'})
        assert request('GET','/api/desktop/clipboard',headers=desktop)[0] == b'reply'
        import_headers = {**desktop, 'X-Mobile-Name':'fixture%20test.txt', 'X-Mobile-Entry':'root'}
        request('POST','/api/desktop/import',b'drop data',import_headers,expected=503)
        heartbeat = {**session,'X-Mobile-Browse':'1','X-Mobile-Write':'1','X-Mobile-Clipboard':'1'}
        request('GET','/api/mobile/next',headers=heartbeat)
        job = request('POST','/api/desktop/import',b'drop data',import_headers)[0].decode()
        job_header = {'X-Mobile-Job':job}
        request('GET','/api/mobile/payload',headers={**session,**job_header},expected=404)
        assert request('GET','/api/mobile/next',headers=heartbeat)[0].decode() == f'{job} put root'
        payload, payload_headers = request('GET','/api/mobile/payload',headers={**session,**job_header})
        assert payload == b'drop data' and payload_headers['X-Mobile-Name'] == 'fixture%20test.txt'
        request('POST','/api/mobile/reply',b'',{**session,**job_header})
        assert request('GET','/api/desktop/result',headers={**desktop,**job_header})[0] == b'Imported'

        for from_pc, sender, receiver in [(True,desktop,session),(False,session,desktop)]:
            source = 'desktop' if from_pc else 'mobile'
            target = 'mobile' if from_pc else 'desktop'
            content = source.encode() + b' file bytes'
            request('POST',f'/api/{source}/file-clipboard',content,{**sender,'X-Mobile-Name':'a%20b.txt'})
            request('GET',f'/api/{source}/file-clipboard',headers=sender,expected=204)
            actual, attributes = request('GET',f'/api/{target}/file-clipboard',headers=receiver)
            assert actual == content and attributes['X-Mobile-Name'] == 'a%20b.txt'
            request('GET',f'/api/{target}/file-clipboard',headers={**receiver,'X-Clipboard-Revision':attributes['X-Clipboard-Revision']},expected=204)
        request('GET','/api/mobile/next',headers=session)
        request('GET','/api/desktop/clipboard',headers=desktop,expected=204)
        request('GET','/api/desktop/file-clipboard',headers=desktop,expected=204)


def run_checks(request, port, code, root):

    assert b'XMLHttpRequest' in request('GET', '/')[0]
    hostname, headers = request('GET', '/api/host')
    assert headers['X-Near-Transfer'] == '2' and hostname.decode('utf-8').strip()
    request('GET', '/api/files', expected=401)
    request('GET', '/', headers={'Host': f'invalid.example:{port}'}, expected=400)
    request('POST', '/api/pair', headers={'X-Transfer-Code': 'wrong'}, expected=401)
    _, headers = request('POST', '/api/pair', headers={'X-Transfer-Code': code, 'X-Remember-Device': '1',
                         'User-Agent': 'Android NearTransferDevice/' + quote('测试手机 "A"')})
    assert 'Max-Age=15552000' in headers['Set-Cookie']
    session = {'Cookie': headers['Set-Cookie'].split(';', 1)[0]}

    def upload_headers(encoded_name):
        return {**session, 'Content-Type': 'application/octet-stream', 'X-File-Name': encoded_name}

    def upload(name, payload, expected=201):
        return request('POST', '/api/upload', payload, upload_headers(quote(name, safe='')), expected)

    # The payload crosses buffer boundaries and exercises Unicode and URL escaping.
    payload = os.urandom(16 * 1024 * 1024 + 13)
    name = '中文 + 100%.bin'
    upload(name, payload)
    upload(name, b'other contents', expected=409)
    upload('empty.txt', b'')
    upload('.hidden-file', b'hidden')
    for invalid in ('../outside.txt', 'COM1.txt', 'C:\\file.txt', 'a\x00.txt'):
        upload(invalid, b'', expected=400)
    request('POST', '/api/upload', b'', upload_headers('%ff'), expected=400)
    inbox = root / 'inbox'
    outbox = root / 'outbox'
    assert hashlib.sha256((inbox / name).read_bytes()).digest() == hashlib.sha256(payload).digest()
    assert (inbox / 'empty.txt').stat().st_size == 0
    (outbox / name).write_bytes(payload)

    for folder in ('inbox', 'outbox'):
        body, headers = request('GET', f'/api/download/{folder}?name={quote(name)}', headers=session)
        assert hashlib.sha256(body).digest() == hashlib.sha256(payload).digest()
        assert headers['Content-Disposition'].startswith("attachment; filename*=UTF-8''")
    listing = json.loads(request('GET', '/api/files', headers=session)[0])
    assert any(entry['name'] == name and entry['size'] == len(payload) and entry['kind'] == 'file' for entry in listing['outbox'])
    assert any(entry['name'] == 'empty.txt' and entry['size'] == 0 and entry['kind'] == 'text' for entry in listing['inbox'])
    request('GET', '/api/download/outbox?name=..%2Foutside', headers=session, expected=400)

    child = outbox / '资料'
    child.mkdir()
    note = child / '说明.txt'
    note.write_bytes('共享文本'.encode() + b'x' * (128 * 1024))
    (child / 'site.html').write_text('<script>throw Error()</script>', encoding='utf8')
    browse = '/api/browse/outbox?path=' + quote('资料')
    assert any(entry['name'] == note.name for entry in json.loads(request('GET', browse, headers=session)[0]))
    request('GET', '/api/browse/outbox?path=..%2Finbox', headers=session, expected=404)
    nested = quote('资料/说明.txt', safe='')
    preview = '/api/preview/outbox?name=' + nested
    request('GET', preview, expected=401)
    text, headers = request('GET', preview, headers=session)
    assert text == note.read_bytes()[:128 * 1024] and headers['Content-Type'].startswith('text/plain')
    request('GET', '/api/preview/outbox?name=' + quote('资料/site.html', safe=''), headers=session, expected=415)
    download = '/api/download/outbox?name=' + nested
    text, headers = request('GET', download, headers={**session, 'Range': 'bytes=13-29'}, expected=206)
    assert text == note.read_bytes()[13:30] and headers['Content-Range'] == f'bytes 13-29/{note.stat().st_size}'
    assert request('GET', download, headers={**session, 'Range': 'bytes=-20'}, expected=206)[0] == note.read_bytes()[-20:]
    request('GET', download, headers={**session, 'Range': 'bytes=999999999-'}, expected=416)
    assert request('GET', download, headers={**session, 'Range': 'bytes=13-', 'If-Range': '"old"'})[0] == note.read_bytes()
    if os.name == 'nt':
        pixels = b'\xca\x74\x2f' * (400 * 300)
        bitmap = struct.pack('<2sIHHI', b'BM', 54 + len(pixels), 0, 0, 54)
        bitmap += struct.pack('<IiiHHIIiiII', 40, 400, 300, 1, 24, 0, len(pixels), 0, 0, 0, 0) + pixels
        (child / 'fixture.bmp').write_bytes(bitmap)
        thumb, headers = request('GET', '/api/thumbnail/outbox?name=' + quote('资料/fixture.bmp', safe=''), headers=session)
        assert headers['Content-Type'] == 'image/bmp' and thumb[:2] == b'BM'
        assert struct.unpack_from('<ii', thumb, 18) == (128, -96)
        assert len(thumb) < len(bitmap) / 5

    request('GET', '/api/clipboard', expected=401)
    request('POST', '/api/clipboard', b'ignored', session, expected=400)
    clipboard = '跨端文字\n测试'.encode()
    sharing = {**session, 'X-Share-Clipboard': '1'}
    request('POST', '/api/clipboard', clipboard, sharing)
    assert request('GET', '/api/clipboard', headers=session)[0] == clipboard
    request('POST', '/api/clipboard', b'', sharing)
    assert request('GET', '/api/clipboard', headers=session)[0] == b''
    history = json.loads(request('GET', '/api/devices', headers=session)[0])
    assert history == [{'current': True, 'platform': 'Android', 'name': '测试手机 "A"', 'added': history[0]['added']}]
    request('GET', '/api/devices', expected=401)
    assert json.loads(request('GET', '/api/browse/personal?path=', headers=session)[0]) == []
    token = session['Cookie'].split('=', 1)[1]
    device_id = (root / 'devices' / token).read_text(encoding='utf-8').splitlines()[3]
    delivery = root / 'deliveries' / device_id
    delivery.mkdir()
    (delivery / '只发给我.txt').write_text('personal', encoding='utf-8')
    assert json.loads(request('GET', '/api/browse/personal?path=', headers=session)[0])[0]['name'] == '只发给我.txt'
    assert request('GET', '/api/download/personal?name=' + quote('只发给我.txt'), headers=session)[0] == b'personal'

    def race(body):
        client = http.client.HTTPConnection('127.0.0.1', port, timeout=8)
        try:
            client.request('POST', '/api/upload', body, upload_headers('race.txt'))
            response = client.getresponse()
            return response.status, body
        finally:
            client.close()

    with concurrent.futures.ThreadPoolExecutor(2) as executor:
        outcomes = list(executor.map(race, [b'first', b'second']))
    assert sorted(status for status, _ in outcomes) == [201, 409], outcomes
    assert (inbox / 'race.txt').read_bytes() == next(body for status, body in outcomes if status == 201)

    raw = (f'POST /api/upload HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\n'
           'Content-Length: 10000\r\n')
    raw += ''.join(f'{name}: {value}\r\n' for name, value in upload_headers('interrupted.txt').items())
    with socket.create_connection(('127.0.0.1', port), timeout=8) as client:
        client.sendall((raw + '\r\npartial').encode('ascii'))
        client.shutdown(socket.SHUT_WR)
        with client.makefile('rb') as response:
            assert response.readline().startswith(b'HTTP/1.1 400')
    deadline = time.monotonic() + 2
    while any((root / 'staging').iterdir()) and time.monotonic() < deadline:
        time.sleep(.02)
    assert not (inbox / 'interrupted.txt').exists()
    assert not any((root / 'staging').iterdir())
    return session


if __name__ == '__main__':
    executable = str(Path(sys.argv[1]).resolve())
    with tempfile.TemporaryDirectory(dir=Path(executable).parent, prefix='transfer-test-') as directory:
        check_transfer(executable, Path(directory) / '传输')
        check_bridge(executable, Path(directory) / 'bridge')
    print('Host loopback: one-time codes, remembered devices, revocation, rate limits and file transfer passed')
