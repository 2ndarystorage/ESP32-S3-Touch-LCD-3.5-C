#!/usr/bin/env python3
"""Configure a device's OTA key over USB, or update its binary over local Wi-Fi."""
import argparse
import getpass
import hashlib
import json
import os
from pathlib import Path
import re
import secrets
import struct
import time
import urllib.error
import urllib.parse
import urllib.request

MODEL = 'ESP32-S3-Touch-LCD-3.5-C'
MARKER = b'WS35-OTA-V1:ESP32-S3-Touch-LCD-3.5-C:slots=0,2'
MAX_BYTES = 0x400000


def normalize_mac(value):
    value = value.strip().upper()
    if not re.fullmatch(r'(?:[0-9A-F]{2}:){5}[0-9A-F]{2}', value):
        raise ValueError('MAC must have the form AA:BB:CC:DD:EE:FF')
    return value


def image_info(data):
    if not 288 <= len(data) <= MAX_BYTES:
        raise ValueError('Firmware does not fit a 4 MiB app slot')
    if data[0] != 0xE9 or not 1 <= data[1] <= 16 or struct.unpack_from('<H', data, 12)[0] != 9:
        raise ValueError('Not an ESP32-S3 application image')
    if struct.unpack_from('<I', data, 32)[0] != 0xABCD5432:
        raise ValueError('Missing ESP-IDF application descriptor')
    project = data[80:112].split(b'\0', 1)[0]
    if project != b'muse-gadget' or MARKER not in data:
        raise ValueError('Not an OTA-capable firmware for this Waveshare model')
    return {'version': data[48:80].split(b'\0', 1)[0].decode('ascii'),
            'elf_sha256': data[176:208].hex(), 'sha256': hashlib.sha256(data).hexdigest(),
            'size': len(data)}


def base_url(value):
    if '://' not in value:
        value = 'http://' + value + ('' if ':' in value else ':8080')
    url = urllib.parse.urlsplit(value)
    if url.scheme not in {'http', 'https'} or not url.hostname or url.username or url.password:
        raise ValueError('Use the device HTTP(S) address')
    if url.path not in {'', '/'} or url.query or url.fragment:
        raise ValueError('Use the device address without a path or query')
    return value.rstrip('/')


def request_json(url, *, data=None, headers=None, timeout=20):
    request = urllib.request.Request(url, data=data, headers=headers or {})
    try:
        with urllib.request.urlopen(request, timeout=timeout) as response:
            return json.load(response)
    except urllib.error.HTTPError as error:
        try:
            detail = json.load(error).get('error', str(error.code))
        except (ValueError, OSError):
            detail = str(error.code)
        raise RuntimeError(f'OTA request rejected: {detail}') from None


def checked_status(url, expected_mac):
    state = request_json(url + '/api/status')
    if state.get('model') != MODEL:
        raise ValueError('Device model does not match this project')
    if normalize_mac(state.get('mac', '')) != normalize_mac(expected_mac):
        raise ValueError('Device MAC mismatch; no firmware was sent')
    return state


def update(url, mac, firmware, token, wait=True):
    mac = normalize_mac(mac)
    if not re.fullmatch(r'[0-9a-fA-F]{64}', token):
        raise ValueError('OTA key must contain 64 hexadecimal characters')
    if firmware.stat().st_size > MAX_BYTES:
        raise ValueError('Firmware exceeds 4 MiB')
    data = firmware.read_bytes()
    info = image_info(data)
    url = base_url(url)
    state = checked_status(url, mac)
    if not state.get('layout_ready'):
        raise RuntimeError('Initial USB installation with the OTA partition table is required')
    if not state.get('healthy') or state.get('pending_verify'):
        raise RuntimeError('Wait for the device boot health check to finish')
    if state.get('busy'):
        raise RuntimeError('An update is already running')
    if len(data) > state.get('max_bytes', 0):
        raise ValueError('Image does not fit the reported update slot')
    result = request_json(url + '/api/update', data=data, timeout=600, headers={
        'Content-Type': 'application/octet-stream', 'X-OTA-Token': token,
        'X-OTA-Target': mac, 'X-OTA-SHA256': info['sha256'],
    })
    if not result.get('ok'):
        raise RuntimeError('Update did not complete')
    print(f"Uploaded {info['version']} to {mac}; waiting for restart", flush=True)
    if not wait:
        return info
    deadline = time.monotonic() + 180
    while time.monotonic() < deadline:
        time.sleep(2)
        try:
            state = checked_status(url, mac)
        except (OSError, urllib.error.URLError, RuntimeError):
            continue
        if not state.get('busy') and state.get('healthy') and not state.get('pending_verify'):
            if state.get('elf_sha256') != info['elf_sha256']:
                raise RuntimeError('Device returned to a different/previous firmware')
            print(f"Update verified: {state['version']} ({mac})", flush=True)
            return state
    raise TimeoutError('Could not verify the restarted device; inspect its screen')


def configure(port, expected_mac, key_file):
    import serial
    expected_mac = normalize_mac(expected_mac)
    console = serial.Serial(port=None, baudrate=115200, timeout=.15, write_timeout=5)
    console.port = port; console.dtr = False; console.rts = False
    console.open()
    def command(line, prefix):
        console.write(('>' + line + '\n').encode())
        deadline = time.monotonic() + 12
        while time.monotonic() < deadline:
            answer = console.readline().decode(errors='replace').strip()
            if answer.startswith(prefix):
                return answer[len(prefix):]
        raise TimeoutError('Device did not answer OTA configuration request')
    with console:
        time.sleep(4)
        state = json.loads(command('ota_status', '@ota '))
        if state.get('model') != MODEL or normalize_mac(state.get('mac', '')) != expected_mac:
            raise ValueError('Wrong device; no OTA key was changed')
        token = secrets.token_hex(32)
        if command('ota_token=' + token, '@ota_token ') != 'ok':
            raise RuntimeError('Could not save OTA key')
        key_file.parent.mkdir(parents=True, exist_ok=True)
        payload = {'mac': expected_mac, 'token': token, 'url': state.get('url', '')}
        descriptor = os.open(key_file, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
        with os.fdopen(descriptor, 'w') as file:
            json.dump(payload, file, indent=2)
        key_file.chmod(0o600)
        print(f'OTA key saved locally: {key_file}; device {expected_mac}')
        if state.get('url'):
            print('Update page: ' + state['url'])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest='action', required=True)
    setup = commands.add_parser('configure')
    setup.add_argument('--port', required=True)
    setup.add_argument('--mac', required=True)
    setup.add_argument('--key-file', type=Path, required=True)
    send = commands.add_parser('update')
    send.add_argument('firmware', type=Path)
    send.add_argument('--host')
    send.add_argument('--mac')
    send.add_argument('--key-file', type=Path)
    send.add_argument('--no-wait', action='store_true')
    args = parser.parse_args()
    if args.action == 'configure':
        configure(args.port, args.mac, args.key_file)
    else:
        key = json.loads(args.key_file.read_text()) if args.key_file else {}
        mac = args.mac or key.get('mac')
        host = args.host or key.get('url')
        if not mac or not host:
            parser.error('--mac and --host are required unless present in --key-file')
        if key.get('mac') and normalize_mac(key['mac']) != normalize_mac(mac):
            parser.error('Key file belongs to a different device')
        token = key.get('token') or getpass.getpass('OTA key: ')
        update(host, mac, args.firmware, token, wait=not args.no_wait)


if __name__ == '__main__':
    try:
        main()
    except (ValueError, OSError, RuntimeError) as error:
        raise SystemExit(str(error)) from None
