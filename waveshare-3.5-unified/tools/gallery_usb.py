#!/usr/bin/env python3
"""Prepare native-size JPEGs and import them over USB with per-file CRC checks."""
import argparse
import base64
import hashlib
import io
import json
from pathlib import Path
import re
import time
import zlib


def prepare(folders, output):
    from PIL import Image, ImageOps
    output.mkdir(parents=True, exist_ok=True)
    images = []
    counts = {'landscape': 0, 'portrait': 0, 'square': 0}
    for folder in folders:
        if not folder.is_dir():
            raise ValueError(f'Missing directory: {folder}')
        for source in sorted(folder.rglob('*')):
            if source.name.startswith('._') or source.suffix.lower() not in {'.png', '.jpg', '.jpeg'}:
                continue
            with Image.open(source) as opened:
                image = ImageOps.exif_transpose(opened).convert('RGB')
                w, h = image.size
                kind = 'landscape' if w > h else 'portrait' if h > w else 'square'
                counts[kind] += 1
                image.thumbnail((480, 320) if kind == 'landscape' else (320, 480), Image.Resampling.LANCZOS)
                buffer = io.BytesIO()
                image.save(buffer, format='JPEG', quality=88, optimize=True, subsampling=2)
                data = buffer.getvalue()
                stem = re.sub(r'[^A-Za-z0-9_.-]', '_', folder.name + '__' + source.stem)[:95]
                name = f'{stem}_{hashlib.sha256(data).hexdigest()[:8]}.jpg'
                (output / name).write_bytes(data)
                images.append({'source': str(source), 'name': name, 'width': image.width,
                               'height': image.height, 'size': len(data), 'crc': zlib.crc32(data)})
    if len(images) > 512:
        raise ValueError('At most 512 photos are supported')
    if len({v['name'] for v in images}) != len(images):
        raise ValueError('Duplicate output names; use distinct source folder names')
    (output / 'catalog.tsv').write_text(''.join(f"{v['width']}\t{v['height']}\t{v['name']}\n" for v in images))
    manifest = {'images': images, 'orientation': counts, 'bytes': sum(v['size'] for v in images)}
    (output / 'manifest.json').write_text(json.dumps(manifest, ensure_ascii=False, indent=2))
    print(json.dumps({'images': len(images), 'orientation': counts, 'bytes': manifest['bytes']}))


class UsbGallery:
    def __init__(self, port):
        import serial
        self.serial = serial.Serial(port=None, baudrate=115200, timeout=.15, write_timeout=5)
        self.serial.port = port
        self.serial.dtr = False
        self.serial.rts = False
        self.serial.open()

    def command(self, line, timeout=20):
        self.serial.write(('>' + line + '\n').encode())
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            answer = self.serial.readline().decode(errors='replace').strip()
            if answer.startswith('@gallery '):
                if answer.startswith('@gallery error'):
                    raise RuntimeError(answer)
                return answer
        raise TimeoutError(f'No response to {line.split("=", 1)[0]}')

    def send_file(self, file):
        data = file.read_bytes()
        crc = zlib.crc32(data)
        reply = self.command(f'gallery_begin={file.name}\t{len(data)}\t{crc:08x}')
        if reply == '@gallery skip':
            return 'skip'
        if reply != '@gallery ready':
            raise RuntimeError(reply)
        for offset in range(0, len(data), 672):
            block = data[offset:offset + 672]
            encoded = base64.b64encode(block).decode()
            reply = self.command(f'gallery_data={offset}\t{encoded}')
            if reply != f'@gallery offset {offset + len(block)}':
                raise RuntimeError(reply)
        expected = f'@gallery saved {len(data)} {crc:08x}'
        reply = self.command('gallery_commit', timeout=60)
        if reply != expected:
            raise RuntimeError(f'{file.name}: {reply}')
        return 'saved'


def upload(port, output):
    manifest = json.loads((output / 'manifest.json').read_text())
    gallery = UsbGallery(port)
    start = time.monotonic()
    try:
        # USB opens may reset a board. Wait for firmware initialization.
        time.sleep(4)
        gallery.serial.write(b'>camera_close\n')
        time.sleep(1)
        gallery.command('gallery_abort')
        for index, item in enumerate(manifest['images'], 1):
            outcome = gallery.send_file(output / item['name'])
            print(json.dumps({'file': index, 'total': len(manifest['images']), 'name': item['name'],
                              'result': outcome, 'elapsed_s': round(time.monotonic() - start, 1)}), flush=True)
        gallery.send_file(output / 'catalog.tsv')
        # Re-read every completed SD file through the device's CRC check.
        for index, item in enumerate(manifest['images'], 1):
            if gallery.send_file(output / item['name']) != 'skip':
                raise RuntimeError('Read-back verification unexpectedly rewrote a file')
            if index % 50 == 0:
                print(json.dumps({'verified': index, 'total': len(manifest['images'])}), flush=True)
        print(json.dumps({'verified': len(manifest['images'])}), flush=True)
        print(gallery.command('gallery_show=10'), flush=True)
        time.sleep(2)
        first = gallery.command('gallery_status')
        print(first, flush=True)
        time.sleep(12)
        second = gallery.command('gallery_status')
        print(second, flush=True)
        if first == second:
            raise RuntimeError('Slideshow did not advance during the 12 second check')
        print(json.dumps({'complete': True, 'files': len(manifest['images']),
                          'elapsed_s': round(time.monotonic() - start, 1)}), flush=True)
    finally:
        gallery.serial.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest='action', required=True)
    prep = sub.add_parser('prepare')
    prep.add_argument('folders', type=Path, nargs='+')
    prep.add_argument('--output', type=Path, default=Path('.local/gallery'))
    send = sub.add_parser('upload')
    send.add_argument('--port', required=True)
    send.add_argument('--directory', type=Path, default=Path('.local/gallery'))
    args = parser.parse_args()
    if args.action == 'prepare':
        prepare(args.folders, args.output)
    else:
        upload(args.port, args.directory)


if __name__ == '__main__':
    main()
