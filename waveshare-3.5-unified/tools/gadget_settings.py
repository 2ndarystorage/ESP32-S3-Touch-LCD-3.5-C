#!/usr/bin/env python3
"""Waveshare Muse Gadget: set SDK token / Wi-Fi / VOICEVOX in one go
over the USB serial console. Standard library only (no pyserial):
the serial port is driven through termios.

Several Wi-Fi APs can be entered in one run; the firmware keeps up
to 8 saved networks in NVS and joins whichever saved AP is nearby.
The first AP entered becomes the preferred (first) network: the
firmware puts each newly set network first, so they are sent in
reverse entry order.

Non-secret values (SSID list, VOICEVOX URL/speaker) are kept in
gadget_settings.json beside this script and offered as defaults on
the next run. The SDK token and Wi-Fi passwords are read with
hidden input, go only to the device over the serial line, and are
never printed or saved to disk.

With several USB serial ports present, each one is probed with
settings_status and the port whose Muse Gadget console answers is
used automatically; if none answers, the choice falls back to a
manual pick.

Order matters: saving the SDK token reboots the device, so Wi-Fi
and VOICEVOX go first and the token last; the final status read
waits for the reboot.
"""
import glob
import getpass
import json
import os
import select
import socket
import sys
import termios
import time

BAUD = termios.B115200
CONFIG_PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                           "gadget_settings.json")
MAX_APS = 8


def load_config():
    try:
        with open(CONFIG_PATH, encoding="utf-8") as f:
            cfg = json.load(f)
        return cfg if isinstance(cfg, dict) else {}
    except (OSError, ValueError):
        return {}


def save_config(cfg):
    try:
        with open(CONFIG_PATH, "w", encoding="utf-8") as f:
            json.dump(cfg, f, ensure_ascii=False, indent=2)
    except OSError as e:
        print("設定の保持に失敗しました: %s" % e)


def _open_raw(path):
    fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    attrs = termios.tcgetattr(fd)
    attrs[0] = 0                                    # iflag
    attrs[1] = 0                                    # oflag
    attrs[2] = BAUD | termios.CS8 | termios.CREAD | termios.CLOCAL
    attrs[3] = 0                                    # lflag
    attrs[4] = BAUD                                 # ispeed
    attrs[5] = BAUD                                 # ospeed
    attrs[6][termios.VMIN] = 0
    attrs[6][termios.VTIME] = 0
    termios.tcsetattr(fd, termios.TCSANOW, attrs)
    return fd


def _read_some(fd, seconds, until=None):
    buf = b""
    end = time.time() + seconds
    while time.time() < end:
        if until and until in buf:
            break
        r, _, _ = select.select([fd], [], [], 0.25)
        if r:
            try:
                chunk = os.read(fd, 65536)
            except BlockingIOError:
                continue
            if chunk:
                buf += chunk
    return buf


def _probe(path):
    """True when a Muse Gadget console on this port answers
    settings_status. Opening the port resets the device, so the
    boot log is drained first."""
    try:
        fd = _open_raw(path)
    except OSError:
        return False
    try:
        _read_some(fd, 3.0)
        os.write(fd, b">settings_status\n")
        return b"@settings" in _read_some(fd, 6.0, until=b"@settings")
    finally:
        os.close(fd)


def pick_port():
    ports = sorted(glob.glob("/dev/cu.usbmodem*"))
    if not ports:
        print("USBシリアルポートが見つかりません。デバイスを接続してください。")
        sys.exit(1)
    if len(ports) == 1:
        return ports[0]
    print("%d個のポートがあります。Gadgetを探しています..." % len(ports))
    for p in ports:
        print("  確認中: %s" % p)
        if _probe(p):
            print("  -> Gadgetが応答しました: %s" % p)
            return p
    print("応答したGadgetが見つかりませんでした。手動で選んでください。")
    for i, p in enumerate(ports):
        print("  %d: %s" % (i + 1, p))
    while True:
        s = input("番号を入力してください: ").strip()
        if s.isdigit() and 1 <= int(s) <= len(ports):
            return ports[int(s) - 1]


def local_ip():
    try:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.connect(("8.8.8.8", 80))
        ip = s.getsockname()[0]
        s.close()
        return ip
    except OSError:
        return ""


class Serial:
    def __init__(self, path):
        self.fd = _open_raw(path)

    def drain(self, seconds):
        _read_some(self.fd, seconds)

    def send(self, line, expect, timeout=20):
        os.write(self.fd, (line + "\n").encode())
        buf = _read_some(self.fd, timeout, until=expect.encode())
        if expect.encode() in buf:
            return True
        print("  応答がありません (%s)" % expect)
        return False

    def ask_status(self):
        os.write(self.fd, b">settings_status\n")
        buf = _read_some(self.fd, 10, until=b"@settings")
        for line in buf.decode(errors="replace").splitlines():
            if line.startswith("@settings"):
                print(line)

    def close(self):
        os.close(self.fd)


def ask_aps(saved_ssids):
    """Collect (ssid, password) pairs, preferred AP first."""
    print("Wi-Fi APを優先順に入力してください（最大%d件、SSID空欄で終了）" % MAX_APS)
    aps = []
    for i in range(MAX_APS):
        default = saved_ssids[i] if i < len(saved_ssids) else (
            "TP-Link_330Cas" if i == 0 else "")
        prompt = "Wi-Fi SSID %d" % (i + 1)
        if default:
            prompt += " [%s, 空欄でこの値, - で終了]" % default
        else:
            prompt += " [空欄で終了]"
        ssid = input(prompt + ": ").strip() or default
        if not ssid or ssid == "-":
            break
        password = getpass.getpass("  %s のパスワード (非表示): " % ssid)
        aps.append((ssid, password))
    return aps


def main():
    cfg = load_config()
    port = sys.argv[1] if len(sys.argv) > 1 else pick_port()
    print("ポート: %s" % port)

    token = getpass.getpass("SDKトークン (mgst_..., 空欄でスキップ): ")
    aps = ask_aps(cfg.get("ssids") or [])

    ip = local_ip()
    default_url = cfg.get("vv_url") or (
        "http://%s:50021" % ip if ip else "")
    vv_url = input("VOICEVOX URL [%s, 空欄でこの値, - でスキップ]: "
                   % default_url).strip() or default_url
    speaker = ""
    if vv_url != "-":
        default_speaker = str(cfg.get("vv_speaker") or 3)
        speaker = input("VOICEVOX話者ID [%s]: " % default_speaker).strip() \
            or default_speaker

    # Keep the non-secret values for the next run.
    if aps:
        cfg["ssids"] = [ssid for ssid, _ in aps]
    if vv_url != "-":
        cfg["vv_url"] = vv_url
        cfg["vv_speaker"] = int(speaker) if speaker.isdigit() else speaker
    save_config(cfg)

    ser = Serial(port)
    print("デバイスの起動を待っています...")
    ser.drain(3.0)

    ok = True
    # The firmware puts each newly set network first, so send in
    # reverse order to leave the first-entered AP preferred.
    for ssid, password in reversed(aps):
        print("Wi-Fiを設定中: %s" % ssid)
        ok &= ser.send(">wifi_set=" + ssid + "\t" + password, "@wifi_set ok")
    if vv_url != "-":
        print("VOICEVOXを設定中...")
        ok &= ser.send(">vv_url=" + vv_url, "@vv_url ok")
        ok &= ser.send(">vv_speaker=" + speaker, "@vv_speaker ok")
    if token:
        # Saving the token reboots the device; send it last.
        print("SDKトークンを設定中...")
        ok &= ser.send(">sdk_token=" + token, "@sdk_token ok")
        print("再起動を待っています...")
        ser.drain(6.0)

    print("設定状態:")
    ser.ask_status()
    ser.close()
    print("完了" if ok else "一部失敗しました")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
