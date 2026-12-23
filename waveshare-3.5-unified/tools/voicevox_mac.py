#!/usr/bin/env python3
"""Run an existing VOICEVOX engine for the display as a user login service."""
import argparse
import json
import os
from pathlib import Path
import plistlib
import socket
import shutil
import sys
import subprocess
import time
import urllib.request

STATE = Path.home() / 'Library/Application Support/Waveshare35Voicevox'
LABEL = 'ai.2ndarystorage.waveshare35.voicevox'
PLIST = Path.home() / 'Library/LaunchAgents' / (LABEL + '.plist')
LAN_LABEL = LABEL + '.lan'
LAN_PLIST = PLIST.with_name(LAN_LABEL + '.plist')
DOMAIN = 'gui/' + str(os.getuid())


def health(port):
    with urllib.request.urlopen(f'http://127.0.0.1:{port}/version', timeout=3) as response:
        return json.load(response)


def start(port, engine_port):
    for label, plist in [(LABEL, PLIST), (LAN_LABEL, LAN_PLIST)]:
        subprocess.run(['launchctl', 'bootstrap', DOMAIN, str(plist)], capture_output=True)
        result = subprocess.run(['launchctl', 'kickstart', DOMAIN + '/' + label], capture_output=True)
        if result.returncode:
            raise RuntimeError('Could not start the user service: ' + result.stderr.decode(errors='replace'))
    until = time.monotonic() + 45
    while time.monotonic() < until:
        try:
            health(engine_port)
            print('VOICEVOX ready:', health(port))
            print('LAN port:', port, '(Mac must stay awake)')
            return
        except (OSError, ValueError):
            time.sleep(1)
    raise RuntimeError('Engine did not become ready; inspect ' + str(STATE / 'server.stderr.log'))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action', choices=['install', 'start', 'stop', 'status', 'uninstall'])
    parser.add_argument('--engine', type=Path, help='path to an existing engine run executable')
    parser.add_argument('--port', type=int, default=50021)
    parser.add_argument('--engine-port', type=int, default=50122)
    parser.add_argument('--local-runtime', action='store_true',
                        help='copy an unpacked engine into Application Support for login startup')
    args = parser.parse_args()
    if not 1024 <= args.port <= 65535 or not 1024 <= args.engine_port <= 65535 or args.engine_port == args.port:
        parser.error('Use a port between 1024 and 65535')
    if args.action == 'install':
        if not args.engine or not args.engine.is_file() or not os.access(args.engine, os.X_OK):
            parser.error('--engine must be an existing executable')
        if not PLIST.exists():
            with socket.socket() as probe:
                if probe.connect_ex(('127.0.0.1', args.port)) == 0:
                    raise RuntimeError('Port is already in use; stop that server before installing')
        STATE.mkdir(parents=True, exist_ok=True)
        STATE.chmod(0o700)
        PLIST.parent.mkdir(parents=True, exist_ok=True)
        engine = args.engine.resolve()
        for label in (LAN_LABEL, LABEL):
            subprocess.run(['launchctl', 'bootout', DOMAIN + '/' + label], capture_output=True)
        if args.local_runtime:
            bundled = (engine.parent / '_internal').is_dir() or (
                (engine.parent / 'engine_manifest.json').is_file() and
                (engine.parent / 'libvoicevox_core.dylib').is_file())
            if engine.name != 'run' or not bundled:
                parser.error('--local-runtime requires an unpacked VOICEVOX engine bundle')
            subprocess.run(['launchctl', 'bootout', DOMAIN + '/' + LABEL], capture_output=True)
            local = STATE / 'engine'
            shutil.copytree(engine.parent, local, dirs_exist_ok=True,
                            ignore=shutil.ignore_patterns('._*', '__pycache__'))
            engine = local / engine.name
            print('Login-service runtime:', engine)
        program = [str(engine), '--host', '127.0.0.1', '--port', str(args.engine_port),
                   '--cpu_num_threads', '4', '--disable_mutable_api',
                   '--setting_file', str(STATE / 'settings.yaml'),
                   '--preset_file', str(STATE / 'presets.yaml')]
        record = {'Label': LABEL, 'ProgramArguments': program, 'RunAtLoad': True,
                  'KeepAlive': True, 'ThrottleInterval': 10,
                  'WorkingDirectory': str(STATE),
                  'StandardOutPath': str(STATE / 'server.stdout.log'),
                  'StandardErrorPath': str(STATE / 'server.stderr.log')}
        subprocess.run(['launchctl', 'bootout', DOMAIN + '/' + LABEL], capture_output=True)
        PLIST.write_bytes(plistlib.dumps(record))
        PLIST.chmod(0o600)
        gateway = STATE / 'voicevox_lan.py'
        shutil.copy2(Path(__file__).with_name('voicevox_lan.py'), gateway)
        gateway.chmod(0o600)
        lan = dict(record, Label=LAN_LABEL,
                   ProgramArguments=[sys.executable, str(gateway), '--port', str(args.port),
                                     '--upstream', f'http://127.0.0.1:{args.engine_port}'],
                   StandardOutPath=str(STATE / 'lan.stdout.log'),
                   StandardErrorPath=str(STATE / 'lan.stderr.log'))
        LAN_PLIST.write_bytes(plistlib.dumps(lan))
        LAN_PLIST.chmod(0o600)
        subprocess.run(['plutil', '-lint', str(PLIST)], check=True)
        subprocess.run(['plutil', '-lint', str(LAN_PLIST)], check=True)
        start(args.port, args.engine_port)
    elif args.action == 'start':
        start(args.port, args.engine_port)
    elif args.action == 'stop':
        for label in (LAN_LABEL, LABEL):
            subprocess.run(['launchctl', 'bootout', DOMAIN + '/' + label], capture_output=True)
        print('VOICEVOX service stopped; use start to resume')
    elif args.action == 'uninstall':
        for label in (LAN_LABEL, LABEL):
            subprocess.run(['launchctl', 'bootout', DOMAIN + '/' + label], capture_output=True)
        PLIST.unlink(missing_ok=True)
        LAN_PLIST.unlink(missing_ok=True)
        print('Login service removed; cached engine and logs retained in', STATE)
    else:
        print('VOICEVOX version:', health(args.port))
        with urllib.request.urlopen(f'http://127.0.0.1:{args.port}/speakers', timeout=3) as response:
            speakers = json.load(response)
        for speaker in speakers:
            for style in speaker.get('styles', []):
                print(style['id'], speaker['name'], style['name'])


if __name__ == '__main__':
    try:
        main()
    except (OSError, RuntimeError, ValueError, subprocess.CalledProcessError) as error:
        raise SystemExit(str(error)) from None
