#!/usr/bin/env python3
"""
win98-audio-sync.py - Bidirectional Host PipeWire <-> Win98SE viosnd9 IVSHMEM Audio Bridge

Populates the dedicated 4 KB Audio Control Page at offset 0x00F01000 inside the
16 MB IVSHMEM shared memory (/dev/shm/win98-portal-9898.shm) with every active
host PipeWire audio output device (real hardware names, live volume/balance/mute),
and executes Win98 volume, balance, mute, default-device-switch, and Linux-apps-fader
commands directly against PipeWire/WirePlumber in real time.

Usage:
  win98-audio-sync.py [--shm /dev/shm/win98-portal-9898.shm] [--once]
"""
import argparse
import json
import math
import mmap
import os
import signal
import struct
import subprocess
import sys
import time

SHM_OFFSET     = 0x00F01000
SHM_MAGIC      = 0x534E4439  # 'SND9'
SHM_VERSION    = 1
MAX_SINKS      = 8
CMD_RING_SIZE  = 8

SINK_F_DEFAULT = 0x0001
SINK_F_MUTED   = 0x0002
SINK_F_ACTIVE  = 0x0004

CMD_NONE        = 0
CMD_SET_MASTER  = 1
CMD_SET_DEFAULT = 2
CMD_SET_APPS    = 3

# Exact binary layout matching drivers/viosnd9x/viosnd_shm.h
HDR_FMT   = "<IIIIIHHHHII"  # 0x000..0x023 (36 bytes)
CMD_OFF   = 0x044
CMD_FMT   = "<IIHHHH"       # 16 bytes
SINK_OFF  = 0x0C4
SINK_FMT  = "<IHHHH32s64s"  # 108 bytes

assert struct.calcsize(HDR_FMT) == 0x24
assert struct.calcsize(CMD_FMT) == 16
assert struct.calcsize(SINK_FMT) == 108

g_stop = False
def _on_sig(signum, frame):
    global g_stop
    g_stop = True

def spa_to_win16(spa_v):
    """PipeWire cubic SPA channelVolume (0..1+) -> Win98 linear 0..65535."""
    if spa_v <= 0.0:
        return 0
    lin = min(1.0, max(0.0, spa_v ** (1.0 / 3.0)))
    return int(round(lin * 65535.0))

def win16_to_lin(v16):
    return max(0.0, min(1.0, float(v16) / 65535.0))

def win16_to_spa(v16):
    lin = win16_to_lin(v16)
    return lin * lin * lin

def clean_cp1252(s, max_len):
    out = []
    for ch in s:
        o = ord(ch)
        if 0x20 <= o <= 0x7E:
            out.append(ch)
        elif ch in ("\u2013", "\u2014"):
            out.append("-")
        elif 0xA0 <= o <= 0xFF:
            out.append(ch)
    res = " ".join("".join(out).split())
    return res[:max_len].encode("cp1252", "ignore")

def format_sink_names(props, dev_props):
    """Build crisp <=31-char Win98 device name and <=63-char long description."""
    nick  = (props.get("node.nick") or "").strip()
    desc  = (props.get("node.description") or "").strip()
    mixer = (props.get("alsa.mixer_name") or "").strip()
    ddesc = (dev_props.get("device.description") or "").strip() if dev_props else ""

    short = ""
    # Combine vendor + nick cleanly when ALSA gives e.g. mixer="Realtek ALC1220", nick="ALC1220 Digital"
    if mixer and nick:
        m_words = mixer.split()
        if len(m_words) >= 2 and nick.lower().startswith(m_words[-1].lower()):
            short = f"{m_words[0]} {nick}"
        elif nick.lower() not in mixer.lower():
            short = nick
        else:
            short = mixer
    elif nick:
        short = nick
    elif desc:
        short = desc
    elif ddesc:
        short = ddesc
    else:
        short = "Host Audio Output"

    # Trim verbose Pulse/PipeWire suffixes if > 31 chars
    if len(short) > 31:
        for suf in (" Digital Stereo (IEC958)", " Digital Stereo (HDMI)",
                    " Analog Stereo", " Digital Stereo", " Audio Controller",
                    " Controller", " Output"):
            if len(short) > 31 and suf in short:
                short = short.replace(suf, "").strip()
    if len(short) > 31:
        short = short[:31].rstrip()

    long_desc = desc or short
    if mixer and "Built-in Audio" in long_desc:
        long_desc = long_desc.replace("Built-in Audio", mixer)
    if len(long_desc) > 63:
        long_desc = long_desc[:63].rstrip()

    return clean_cp1252(short or "Host Audio", 31), clean_cp1252(long_desc or short, 63)

def run_pw_dump():
    try:
        out = subprocess.check_output(
            ["pw-dump"],
            stderr=subprocess.DEVNULL,
            timeout=2.0,
        )
        return json.loads(out)
    except Exception:
        return None

def query_pipewire():
    """Return (sinks_list, default_idx, apps_info, stream_ids, route_map)."""
    objs = run_pw_dump()
    if not objs:
        return None

    default_sink_name = None
    devices_by_id = {}
    device_routes = {}  # (device_id, card_profile_device) -> (route_idx, dev_port, vol_l, vol_r, mute)
    raw_sinks = []
    app_streams = []

    for o in objs:
        otype = o.get("type", "")
        if otype == "PipeWire:Interface:Metadata":
            if o.get("props", {}).get("metadata.name") == "default":
                for m in o.get("metadata", []):
                    if m.get("key") == "default.audio.sink":
                        val = m.get("value")
                        if isinstance(val, dict):
                            default_sink_name = val.get("name")
                        elif isinstance(val, str):
                            default_sink_name = val
        info = o.get("info") or {}
        props = info.get("props") or {}
        mc = props.get("media.class", "")
        if mc == "Audio/Device":
            did = o.get("id")
            devices_by_id[did] = props
            for r in info.get("params", {}).get("Route", []):
                if r.get("direction") == "Output":
                    rprops = r.get("props") or {}
                    cvols = rprops.get("channelVolumes") or []
                    mute = bool(rprops.get("mute", False))
                    vl = spa_to_win16(cvols[0]) if len(cvols) >= 1 else None
                    vr = spa_to_win16(cvols[1]) if len(cvols) >= 2 else vl
                    device_routes[(did, r.get("device"))] = (
                        r.get("index"), r.get("device"), vl, vr, mute
                    )
        elif mc == "Audio/Sink":
            raw_sinks.append((o.get("id"), props, info.get("params") or {}))
        elif mc == "Stream/Output/Audio":
            app_name = (props.get("application.name") or props.get("node.name") or "").lower()
            # Exclude QEMU (Win98 itself) from "Linux Portal Apps" fader
            if "qemu" not in app_name:
                vol_l, vol_r, mute = 65535, 65535, False
                for pr in info.get("params", {}).get("Props", []):
                    if "channelVolumes" in pr and pr["channelVolumes"]:
                        cv = pr["channelVolumes"]
                        vol_l = spa_to_win16(cv[0])
                        vol_r = spa_to_win16(cv[1] if len(cv) > 1 else cv[0])
                    if "mute" in pr:
                        mute = bool(pr["mute"])
                app_streams.append({
                    "id": o.get("id"),
                    "vol_l": vol_l,
                    "vol_r": vol_r,
                    "mute": mute,
                })

    sinks = []
    route_map = {}  # pw_id -> (device_id, route_idx, card_dev)
    for pw_id, props, params in raw_sinks:
        node_name = props.get("node.name") or ""
        is_def = (default_sink_name is not None and node_name == default_sink_name)
        dev_id = props.get("device.id")
        card_dev = props.get("card.profile.device")
        try:
            dev_id = int(dev_id) if dev_id is not None else None
        except Exception:
            dev_id = None
        try:
            card_dev = int(card_dev) if card_dev is not None else None
        except Exception:
            card_dev = None

        vol_l = vol_r = None
        mute = False

        # Prefer active ALSA Device Route volume/mute (exact WirePlumber hardware state)
        if dev_id is not None and card_dev is not None and (dev_id, card_dev) in device_routes:
            ridx, rdev, rvl, rvr, rmute = device_routes[(dev_id, card_dev)]
            route_map[pw_id] = (dev_id, ridx, rdev)
            if rvl is not None:
                vol_l, vol_r, mute = rvl, rvr, rmute

        # Fallback to Node Props channelVolumes/mute
        if vol_l is None:
            for pr in params.get("Props", []):
                if "channelVolumes" in pr and pr["channelVolumes"]:
                    cv = pr["channelVolumes"]
                    vol_l = spa_to_win16(cv[0])
                    vol_r = spa_to_win16(cv[1] if len(cv) > 1 else cv[0])
                if "mute" in pr:
                    mute = bool(pr["mute"])
        if vol_l is None:
            vol_l = vol_r = 65535

        short_b, long_b = format_sink_names(props, devices_by_id.get(dev_id))
        sinks.append({
            "pw_id": int(pw_id),
            "node_name": node_name,
            "is_default": is_def,
            "vol_l": int(vol_l),
            "vol_r": int(vol_r),
            "mute": bool(mute),
            "short_b": short_b,
            "long_b": long_b,
        })

    if not sinks:
        return [], 0, (65535, 65535, 0, 0), [], {}

    # Put default sink first so Win98 taskbar volume (Device 0) matches host default at boot
    sinks.sort(key=lambda x: (0 if x["is_default"] else 1, x["pw_id"]))
    sinks = sinks[:MAX_SINKS]
    default_idx = 0
    for idx, sk in enumerate(sinks):
        if sk["is_default"]:
            default_idx = idx
            break
    else:
        sinks[0]["is_default"] = True

    if app_streams:
        al = max(st["vol_l"] for st in app_streams)
        ar = max(st["vol_r"] for st in app_streams)
        am = 1 if all(st["mute"] for st in app_streams) else 0
        apps_info = (al, ar, am, len(app_streams))
    else:
        apps_info = (None, None, None, 0)

    return sinks, default_idx, apps_info, [st["id"] for st in app_streams], route_map

class AudioSyncBridge:
    def __init__(self, shm_path):
        self.shm_path = shm_path
        fd = os.open(shm_path, os.O_RDWR | os.O_CREAT, 0o666)
        st = os.fstat(fd)
        if st.st_size < SHM_OFFSET + 4096:
            os.ftruncate(fd, 16 * 1024 * 1024)
        self.mm = mmap.mmap(fd, 4096, mmap.MAP_SHARED, mmap.PROT_READ | mmap.PROT_WRITE, offset=SHM_OFFSET)
        os.close(fd)

        self.host_seq = 1
        self.boot_sinks = []   # Stable slot->pw_id order once published
        self.sinks = []
        self.default_idx = 0
        self.route_map = {}
        self.app_stream_ids = []
        self.apps_vol_l = 65535
        self.apps_vol_r = 65535
        self.apps_mute  = 0
        self.apps_count = 0
        self.last_guest_cmd_ts = 0.0
        self.last_snapshot_sig = None

        # Preserve existing cmd_write/read indices if already initialized
        cur_magic = struct.unpack_from("<I", self.mm, 0)[0]
        if cur_magic != SHM_MAGIC:
            self.mm[:4096] = b"\x00" * 4096
            self.cmd_read_idx = 0
        else:
            self.host_seq = struct.unpack_from("<I", self.mm, 0x008)[0] + 1
            self.cmd_read_idx = struct.unpack_from("<I", self.mm, 0x01C)[0]
            struct.pack_into("<I", self.mm, 0x020, self.cmd_read_idx)

    def write_shm_state(self, bump_seq=True):
        sinks = self.sinks
        if not sinks:
            # Safe fallback entry if PipeWire isn't up yet
            sinks = [{
                "pw_id": 0, "is_default": True, "vol_l": 65535, "vol_r": 65535,
                "mute": False, "short_b": b"Host PipeWire Audio", "long_b": b"Host PipeWire Audio Output",
            }]
        sc = min(len(sinks), MAX_SINKS)
        for i in range(MAX_SINKS):
            off = SINK_OFF + i * 108
            if i < sc:
                sk = sinks[i]
                fl = (SINK_F_ACTIVE if sk["pw_id"] else 0)
                if i == self.default_idx:
                    fl |= SINK_F_DEFAULT
                if sk["mute"]:
                    fl |= SINK_F_MUTED
                struct.pack_into(
                    SINK_FMT, self.mm, off,
                    sk["pw_id"], fl, sk["vol_l"], sk["vol_r"], 0,
                    sk["short_b"].ljust(32, b"\x00")[:32],
                    sk["long_b"].ljust(64, b"\x00")[:64],
                )
            else:
                self.mm[off:off + 108] = b"\x00" * 108

        if bump_seq:
            self.host_seq += 1
        cmd_w = struct.unpack_from("<I", self.mm, 0x01C)[0]
        struct.pack_into(
            HDR_FMT, self.mm, 0,
            SHM_MAGIC, SHM_VERSION, self.host_seq, sc, self.default_idx,
            self.apps_vol_l, self.apps_vol_r, self.apps_mute, self.apps_count,
            cmd_w, self.cmd_read_idx,
        )

    def refresh_from_pipewire(self, initial=False):
        res = query_pipewire()
        if res is None:
            if initial:
                self.write_shm_state(bump_seq=True)
            return
        pw_sinks, pw_def_idx, apps_info, app_ids, route_map = res
        self.route_map = route_map
        self.app_stream_ids = app_ids
        al, ar, am, ac = apps_info
        self.apps_count = ac
        if al is not None and (time.monotonic() - self.last_guest_cmd_ts) > 0.6:
            self.apps_vol_l = al
            self.apps_vol_r = ar
            self.apps_mute  = am

        if not pw_sinks:
            if initial:
                self.write_shm_state(bump_seq=True)
            return

        if not self.boot_sinks or len(self.boot_sinks) == 1:
            # At boot (or single-sink hotplug tracking), slot 0 follows live default sink
            self.sinks = pw_sinks
            self.default_idx = pw_def_idx
            if not self.boot_sinks:
                self.boot_sinks = [sk["pw_id"] for sk in pw_sinks]
        else:
            # Preserve stable slot indices for multi-sink setups so Win98 IDs don't jump
            by_id = {sk["pw_id"]: sk for sk in pw_sinks}
            ordered = []
            for pid in self.boot_sinks:
                if pid in by_id:
                    ordered.append(by_id.pop(pid))
            for sk in pw_sinks:
                if sk["pw_id"] in by_id:
                    ordered.append(by_id.pop(sk["pw_id"]))
            self.sinks = ordered[:MAX_SINKS]
            self.default_idx = 0
            for idx, sk in enumerate(self.sinks):
                if sk["is_default"]:
                    self.default_idx = idx
                    break

        sig = (
            tuple((s["pw_id"], s["vol_l"], s["vol_r"], s["mute"], s["short_b"]) for s in self.sinks),
            self.default_idx, self.apps_vol_l, self.apps_vol_r, self.apps_mute, self.apps_count,
        )
        if initial or sig != self.last_snapshot_sig:
            self.last_snapshot_sig = sig
            self.write_shm_state(bump_seq=True)
            if initial:
                names = ", ".join(f"{i}:{s['short_b'].decode('cp1252')}(id={s['pw_id']},vol={s['vol_l']*100//65535}%)" for i, s in enumerate(self.sinks))
                print(f"[win98-audio-sync] Ready ({len(self.sinks)} host sink(s)): {names}", flush=True)

    def apply_sink_volume(self, pw_id, vol_l, vol_r, mute):
        if not pw_id:
            return
        # If stereo balance is skewed (vol_l != vol_r) and we have the ALSA device route, set exact channelVolumes
        if vol_l != vol_r and pw_id in self.route_map:
            dev_id, ridx, rdev = self.route_map[pw_id]
            sl = win16_to_spa(vol_l)
            sr = win16_to_spa(vol_r)
            mstr = "true" if mute else "false"
            arg = f"{{ index: {ridx}, device: {rdev}, props: {{ channelVolumes: [ {sl:.6f}, {sr:.6f} ], mute: {mstr} }}, save: true }}"
            subprocess.run(["pw-cli", "set-param", str(dev_id), "Route", arg],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=1.0)
            return

        # Symmetric volume + mute via wpctl (works uniformly on ALSA, USB, HDMI, Bluetooth!)
        lin = win16_to_lin(max(vol_l, vol_r))
        subprocess.run(["wpctl", "set-volume", str(pw_id), f"{lin:.4f}"],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=1.0)
        subprocess.run(["wpctl", "set-mute", str(pw_id), "1" if mute else "0"],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=1.0)

    def apply_apps_volume(self, vol_l, vol_r, mute):
        self.apps_vol_l = vol_l
        self.apps_vol_r = vol_r
        self.apps_mute  = 1 if mute else 0
        lin = win16_to_lin(max(vol_l, vol_r))
        for sid in list(self.app_stream_ids):
            try:
                subprocess.run(["wpctl", "set-volume", str(sid), f"{lin:.4f}"],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=1.0)
                subprocess.run(["wpctl", "set-mute", str(sid), "1" if mute else "0"],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=1.0)
            except Exception:
                pass

    def drain_guest_cmds(self):
        cmd_w = struct.unpack_from("<I", self.mm, 0x01C)[0]
        if cmd_w == self.cmd_read_idx:
            return False

        # Coalesce bursts cleanly (keep latest master cmd per sink, latest apps cmd, latest default cmd)
        latest_master = {}
        latest_default = None
        latest_apps = None

        while self.cmd_read_idx != cmd_w:
            slot = self.cmd_read_idx % CMD_RING_SIZE
            cmd, sink_idx, vol_l, vol_r, mute, _ = struct.unpack_from(CMD_FMT, self.mm, CMD_OFF + slot * 16)
            self.cmd_read_idx = (self.cmd_read_idx + 1) & 0xFFFFFFFF
            if cmd == CMD_SET_MASTER:
                latest_master[sink_idx] = (vol_l, vol_r, mute)
            elif cmd == CMD_SET_DEFAULT:
                latest_default = sink_idx
            elif cmd == CMD_SET_APPS:
                latest_apps = (vol_l, vol_r, mute)

        struct.pack_into("<I", self.mm, 0x020, self.cmd_read_idx)
        self.last_guest_cmd_ts = time.monotonic()

        if latest_default is not None and latest_default < len(self.sinks):
            pw_id = self.sinks[latest_default]["pw_id"]
            if pw_id:
                try:
                    subprocess.run(["wpctl", "set-default", str(pw_id)],
                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=1.0)
                    self.default_idx = latest_default
                    print(f"[win98-audio-sync] Win98 switched default sink -> {latest_default} (pw_id={pw_id})", flush=True)
                except Exception:
                    pass

        for sidx, (vl, vr, mu) in latest_master.items():
            if sidx < len(self.sinks):
                sk = self.sinks[sidx]
                sk["vol_l"] = vl
                sk["vol_r"] = vr
                sk["mute"]  = bool(mu)
                try:
                    self.apply_sink_volume(sk["pw_id"], vl, vr, bool(mu))
                except Exception:
                    pass

        if latest_apps is not None:
            vl, vr, mu = latest_apps
            self.apply_apps_volume(vl, vr, bool(mu))

        # Mirror accepted state immediately back to SHM (without bumping host_seq so guest doesn't echo)
        self.write_shm_state(bump_seq=False)
        return True

    def run(self, once=False):
        self.refresh_from_pipewire(initial=True)
        if once:
            return
        last_poll = time.monotonic()
        while not g_stop:
            did_cmd = self.drain_guest_cmds()
            now = time.monotonic()
            # Refresh PipeWire -> Win98 every 3.0s (avoids 2 Hz pw-dump fork hitches during 3D!)
            if now - last_poll >= 3.0 and (now - self.last_guest_cmd_ts) >= 0.5:
                self.refresh_from_pipewire(initial=False)
                last_poll = now
            # Tight 25 ms polling only while guest volume slider is active; 60 ms idle
            time.sleep(0.025 if (did_cmd or (now - self.last_guest_cmd_ts) < 2.0) else 0.060)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--shm", default=os.environ.get("PORTAL_SHM_PATH", "/dev/shm/win98-portal-9898.shm"))
    ap.add_argument("--once", action="store_true")
    args = ap.parse_args()

    signal.signal(signal.SIGINT, _on_sig)
    signal.signal(signal.SIGTERM, _on_sig)

    bridge = AudioSyncBridge(args.shm)
    bridge.run(once=args.once)

if __name__ == "__main__":
    main()
