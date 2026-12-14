#!/usr/bin/env python3
"""Hydrate the SDK snapshot on a native filesystem, overlay this project, build."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tarfile
import tempfile

SDK_REV = "5e77fdf9b6ea5b27133ad8864170d6f7ede9ee48"
ROOT = Path(__file__).resolve().parents[2]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk-root", required=True, type=Path,
                        help="local Git checkout of 2ndarystorage/muse-gadget-mosaico")
    parser.add_argument("--work-dir", type=Path,
                        help="native APFS/ext4 working directory; defaults to a new temp directory")
    parser.add_argument("--signing-key", type=Path,
                        help="development signing key; generates a local key if omitted")
    parser.add_argument("--prepare-only", action="store_true",
                        help="hydrate and check source without running the IDF build")
    args = parser.parse_args()
    work = args.work_dir.resolve() if args.work_dir else Path(tempfile.mkdtemp(prefix="waveshare35-"))
    work.mkdir(parents=True, exist_ok=True)
    source = work / "sdk"
    if source.exists():
        parser.error(f"{source} already exists; choose a new work directory")
    source.mkdir()
    # Use committed source, excluding another board's local credentials/settings.
    with tempfile.TemporaryFile() as archive:
        subprocess.run(["git", "-C", str(args.sdk_root.resolve()), "archive", SDK_REV,
                        "esp32", "protocols", "LICENSE"], stdout=archive, check=True)
        archive.seek(0)
        with tarfile.open(fileobj=archive) as tar:
            tar.extractall(source, filter="data")
    # The Mosaico SDK bundles an IDF-master camera override. On IDF 6.0.3
    # use IDF's driver; this board's OV5640 uses esp32-camera instead.
    for component in ("esp_driver_cam", "muse_photo_storage"):
        override = source / "esp32/components" / component
        if override.exists():
            shutil.rmtree(override)
    shutil.copytree(ROOT / "esp32", source / "esp32", dirs_exist_ok=True,
                    ignore=shutil.ignore_patterns("._*", "build*", "managed_components",
                                                 "__pycache__", "sdkconfig", "sdkconfig.old"))
    # Keep project tools beside the hydrated SDK for the host OTA tests.
    shutil.copytree(ROOT / "waveshare-3.5-unified", source / "waveshare-3.5-unified",
                    dirs_exist_ok=True, ignore=shutil.ignore_patterns("._*", "__pycache__", "*.pyc"))
    for name in ("partitions_unified.csv", "sdkconfig.unified-overlay"):
        shutil.copy2(ROOT / "waveshare-3.5-unified" / name, source / "esp32" / name)
    key = source / "esp32/dev_signing_key.pem"
    if args.signing_key:
        shutil.copy2(args.signing_key, key)
    else:
        stable_key = ROOT / ".local/signing/dev_signing_key.pem"
        stable_key.parent.mkdir(parents=True, exist_ok=True)
        if not stable_key.exists():
            subprocess.run(["espsecure", "generate-signing-key", "--version", "2", str(stable_key)], check=True)
            stable_key.chmod(0o600)
        shutil.copy2(stable_key, key)
    if args.prepare_only:
        print(f"Prepared: {source}\nSDK source: {SDK_REV}")
        return
    env = dict(os.environ, COPYFILE_DISABLE="1")
    defaults = "sdkconfig.defaults;devices/sdkconfig.muse;devices/sdkconfig.muse-waveshare-s3-lcd-35;sdkconfig.unified-overlay"
    subprocess.run(["idf.py", "-C", str(source / "esp32"), "-B", str(work / "build"),
                    "-DIDF_TARGET=esp32s3", f"-DSDKCONFIG_DEFAULTS={defaults}", "build"],
                   env=env, check=True)
    output = ROOT / ".local/firmware"
    output.mkdir(parents=True, exist_ok=True)
    for name in ("muse-gadget.bin", "muse-gadget.elf", "sdkconfig"):
        shutil.copy2(work / "build" / name, output / name)
    shutil.copy2(source / "esp32/dependencies.lock", output / "dependencies.lock")
    shutil.copy2(work / "build/partition_table/partition-table.bin", output / "partition-table.bin")
    digest = hashlib.sha256((output / "muse-gadget.bin").read_bytes()).hexdigest()
    table_digest = hashlib.sha256((output / "partition-table.bin").read_bytes()).hexdigest()
    (output / "SHA256SUMS").write_text(f"{digest}  muse-gadget.bin\n{table_digest}  partition-table.bin\n")
    (output / "ota-manifest.json").write_text(json.dumps({
        "model": "ESP32-S3-Touch-LCD-3.5-C",
        "version": (ROOT / "esp32/version.txt").read_text().strip(),
        "size": (output / "muse-gadget.bin").stat().st_size,
        "sha256": digest, "partition_table_sha256": table_digest, "sdk_revision": SDK_REV,
    }, indent=2) + "\n")
    print(f"Firmware: {output / 'muse-gadget.bin'}\nSDK source: {SDK_REV}\nWork: {work}")


if __name__ == "__main__":
    main()
