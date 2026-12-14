#!/usr/bin/env python3
"""One-time USB migration to the three-slot layout. Requires an explicit target MAC."""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import sys
import time
from ota_update import image_info, normalize_mac

OLD_LAYOUT = [
    ('nvs',1,2,0x9000,0xC000), ('otadata',1,0,0x15000,0x2000),
    ('phy_init',1,1,0x17000,0x1000), ('ota_0',0,16,0x20000,0x400000),
    ('ota_1',0,17,0x420000,0x340000), ('assets',1,0x82,0x760000,0x280000),
    ('apps',1,0x83,0x9E0000,0x100000), ('files',1,0x83,0xAE0000,0x100000),
]
NEW_SLOT = ('ota_2',0,18,0xBE0000,0x400000)


def partitions(data):
    entries = []
    raw = bytearray()
    checked = False
    for offset in range(0, min(len(data),0x1000),32):
        item = data[offset:offset+32]
        if len(item)!=32 or item==b'\xff'*32:
            break
        magic = struct.unpack_from('<H',item)[0]
        if magic==0xEBEB:
            if hashlib.md5(raw).digest()!=item[16:32]:
                raise ValueError('Partition-table MD5 mismatch')
            checked=True
            break
        if magic!=0x50AA:
            raise ValueError('Invalid partition table')
        _,kind,subtype,address,size,label,flags=struct.unpack('<HBBII16sI',item)
        if flags:
            raise ValueError('Unexpected encrypted/read-only partition')
        entries.append((label.split(b'\0',1)[0].decode('ascii'),kind,subtype,address,size))
        raw.extend(item)
    if not checked:
        raise ValueError('Partition table has no valid checksum')
    return entries


def validate_tables(current, new):
    if partitions(current)!=OLD_LAYOUT:
        raise ValueError('Device does not have the expected original layout; do not bootstrap it')
    if partitions(new)!=OLD_LAYOUT+[NEW_SLOT]:
        raise ValueError('New table changes existing regions or has an unexpected OTA slot')


def require_gadget(port):
    import serial
    console=serial.Serial(port=None,baudrate=115200,timeout=.15,write_timeout=5)
    console.port=port;console.dtr=False;console.rts=False;console.open()
    with console:
        time.sleep(4)
        console.write(b'>settings_status\n')
        deadline=time.monotonic()+10
        while time.monotonic()<deadline:
            line=console.readline().decode(errors='replace').strip()
            if line.startswith('@settings '):
                state=json.loads(line[len('@settings '):])
                if isinstance(state.get('version'),str) and isinstance(state.get('sdk_token'),bool) and 'wifi_connected' in state:
                    return
                break
    raise RuntimeError('Start the Waveshare Gadget firmware before USB migration')


def install(port, mac, firmware, table, backup_dir, baud=460800):
    mac=normalize_mac(mac)
    data=firmware.read_bytes();info=image_info(data)
    new_table=table.read_bytes()
    if partitions(new_table)!=OLD_LAYOUT+[NEW_SLOT]:
        raise ValueError('Incorrect replacement partition table')
    require_gadget(port)
    common=[sys.executable,'-m','esptool','--chip','esp32s3','-p',port,'-b',str(baud)]
    identity=subprocess.check_output(common+['read-mac'],text=True)
    if not any(line.strip().upper()=='MAC:                '+mac for line in identity.splitlines()):
        # Accept esptool versions with different spacing, but match an entire MAC field.
        import re
        found=re.findall(r'^MAC:\s*([0-9a-f:]{17})\s*$',identity,re.I|re.M)
        if mac not in [normalize_mac(value) for value in found]:
            raise ValueError('USB device MAC mismatch; no flash was changed')
    folder=backup_dir/(mac.replace(':','')+'-'+time.strftime('%Y%m%d-%H%M%S'))
    folder.mkdir(parents=True,exist_ok=False)
    folder.chmod(0o700)
    backup=folder/'before-ota-full-16MB.bin'
    subprocess.run(common+['--after','no-reset','read-flash','0','0x1000000',str(backup)],check=True)
    backup.chmod(0o600)
    before=backup.read_bytes()
    if len(before)!=0x1000000:
        raise ValueError('Incomplete full-flash backup')
    validate_tables(before[0x8000:0x9000],new_table)
    header=before[0x20000:0x20120]
    if (header[0]!=0xE9 or struct.unpack_from('<H',header,12)[0]!=9 or
        struct.unpack_from('<I',header,32)[0]!=0xABCD5432 or
        header[80:112].split(b'\0',1)[0]!=b'muse-gadget'):
        raise ValueError('The original ota_0 image is not the expected ESP32-S3 Gadget')
    # Refuse reuse of the proposed new slot if anything has already been stored there.
    if any(byte!=0xFF for byte in before[0xBE0000:0xFE0000]):
        raise ValueError('Proposed OTA area contains data; flash was not changed')
    # Changing the app count changes the interpretation of ota_seq. An erased
    # OTA data partition selects ota_0 in both the old and new layouts.
    initial_ota=folder/'ota-data-select-slot0.bin'
    initial_ota.write_bytes(b'\xff'*0x2000)
    plan={'model':'ESP32-S3-Touch-LCD-3.5-C','mac':mac,'version':info['version'],
          'backup_sha256':hashlib.sha256(before).hexdigest(),
          'firmware_sha256':info['sha256'],'writes':['ota_0','otadata','partition_table'],
          'preserved':['nvs','phy_init','ota_1','assets','apps','files','SD card']}
    (folder/'migration.json').write_text(json.dumps(plan,indent=2))
    for offset,path in [('0x20000',firmware),('0x15000',initial_ota),('0x8000',table)]:
        subprocess.run(common+['--before','no-reset','--after','no-reset','write-flash',
                               '--flash-mode','dio','--flash-freq','80m','--flash-size','keep',offset,str(path)],check=True)
    subprocess.run(common+['--before','no-reset','--after','watchdog-reset','--no-stub',
                           'write-mem','0x6000812C','0','1'],check=True)
    print(f"Installed {info['version']} for {mac}; full backup: {backup}")


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port',required=True)
    parser.add_argument('--mac',required=True,help='MAC independently confirmed for the intended device')
    parser.add_argument('--firmware',type=Path,default=Path('.local/firmware/muse-gadget.bin'))
    parser.add_argument('--table',type=Path,default=Path('.local/firmware/partition-table.bin'))
    parser.add_argument('--backup-dir',type=Path,default=Path('.local/backups/ota-bootstrap'))
    parser.add_argument('--baud',type=int,default=460800)
    args=parser.parse_args()
    install(args.port,args.mac,args.firmware,args.table,args.backup_dir,args.baud)


if __name__=='__main__':
    try:
        main()
    except (ValueError, OSError, RuntimeError) as error:
        raise SystemExit(str(error)) from None
