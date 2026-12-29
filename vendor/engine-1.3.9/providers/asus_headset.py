"""ASUS ROG Delta II (棱镜 2) and same-family headsets on the 2.4 GHz receiver.

Protocol facts from measureer/ROGDeltaTray (MIT), docs/protocol.md, reverse
engineered and verified on a real ROG Delta II (0B05:1AFA). The receiver's
vendor collection (usage page 0xFF00) answers report id 0xCC:

    request   CC 12 07 00 00 ...            battery query
    reply     CC 12 07 00 00 <sleep> <pct> <low-batt> <prompt> ...
                  [1]=0x12 [2]=0x07 command echo
                  [5] sleep timer (minutes)
                  [6] battery percentage (0..100)
                  [7] low-battery warning threshold
                  [8] low-battery voice prompt flag (not charging)

    request   CC 12 08 00 00 ...            charging query (g-helper AsusHeadset)
    reply     ... [5] == 1 while charging

A firmware NAK (FF AA at [1][2], or [5][6]) is the receiver's definitive
"headset is off". A timeout means the same for display purposes. The receiver
pushes asynchronous event reports; reads without the matching echo are skipped.
Queries time out when the headset is off, which is how connection state is
derived. This works only through the 2.4 GHz receiver, not over Bluetooth.

Only the protocol facts and byte positions are used here; the implementation is
written for this app.
"""
from __future__ import annotations

import time
from typing import Dict, List, Optional, Tuple

try:
    import hid
except ImportError:              # pragma: no cover
    hid = None

from . import hidlist
from .base import DeviceStatus, Provider, hexdump, log

VID = 0x0B05
VENDOR_USAGE_PAGE = 0xFF00
REPORT_ID = 0xCC
REPORT_LENGTH = 64
PERCENT_OFFSET = 6
CHARGING_OFFSET = 5

# The engine gives each reader a 7 s query budget; two queries must fit in it.
READ_TIMEOUT_MS = 350
READ_ATTEMPTS = 3
WRITE_ATTEMPTS = 2
DRAIN_READS = 24

BATTERY_COMMAND = (0x12, 0x07)
CHARGING_COMMAND = (0x12, 0x08)

# pid -> model name. 1AFA is the verified ROG Delta II receiver; 1D41 is the
# Kojima edition of the same headset. 1AD3 / 1B84 follow the same command family
# (Cetra SpeedNova per g-helper, Pelta verified byte-for-byte by the Linux
# quickshell implementation) but are not verified with this app yet.
PIDS: Dict[int, str] = {
    0x1AFA: "ROG Delta II",
    0x1D41: "ROG Delta II KJP",
    0x1AD3: "ROG Cetra SpeedNova",
    0x1B84: "ROG Pelta",
}
KNOWN = PIDS

Reading = Tuple[int, bool, bool]     # percent, charging, charging known


def _payload(report: List[int]) -> List[int]:
    """hidapi includes a numbered report's id as the first byte on Windows; a few
    builds leave it out. Normalise so protocol offsets are stable either way."""
    if report and report[0] != REPORT_ID:
        return [REPORT_ID] + report
    return report


def _is_nak(report: List[int]) -> bool:
    if len(report) > 2 and report[1] == 0xFF and report[2] == 0xAA:
        return True
    return len(report) > 6 and report[5] == 0xFF and report[6] == 0xAA


def _has_echo(report: List[int], command: Tuple[int, int]) -> bool:
    return len(report) > 2 and report[1] == command[0] and report[2] == command[1]


class AsusHeadsetProvider(Provider):
    name = "asus_headset"

    def __init__(self):
        self._diag: List[str] = []

    def _query(self, dev, command: Tuple[int, int]) -> Tuple[Optional[List[int]], bool]:
        """Write one command and read until its echo. Returns (reply, nak)."""
        packet = [REPORT_ID, command[0], command[1]] + [0x00] * (REPORT_LENGTH - 3)
        for _ in range(WRITE_ATTEMPTS):
            try:
                dev.write(packet)
            except (OSError, IOError, ValueError) as e:
                self._diag.append(f"    write: {e}")
                return None, False
            for _ in range(READ_ATTEMPTS):
                try:
                    raw = list(dev.read(REPORT_LENGTH, READ_TIMEOUT_MS) or [])
                except (OSError, IOError, ValueError) as e:
                    self._diag.append(f"    read: {e}")
                    return None, False
                if not raw:
                    break                    # timeout: send the request again
                if not any(raw):
                    continue
                report = _payload(raw)
                if report[0] != REPORT_ID:
                    continue
                if _is_nak(report):
                    self._diag.append(f"    reply: NAK {hexdump(report, 12)}")
                    return None, True
                if _has_echo(report, command):
                    return report, False
                # Async event report pushed by the receiver: keep reading.
        self._diag.append("    no reply with the matching echo")
        return None, False

    def _drain(self, dev) -> None:
        try:
            dev.set_nonblocking(True)
            for _ in range(DRAIN_READS):
                if not dev.read(REPORT_LENGTH):
                    break
            dev.set_nonblocking(False)
        except (OSError, IOError, ValueError):
            try:
                dev.set_nonblocking(False)
            except (OSError, IOError, ValueError):
                pass

    def _read(self, path) -> Optional[Reading]:
        dev = hid.device()
        try:
            dev.open_path(path)
        except (OSError, IOError) as e:
            self._diag.append(f"    open: {e}")
            return None
        try:
            self._drain(dev)
            reply, nak = self._query(dev, BATTERY_COMMAND)
            if nak or reply is None:
                return None
            if len(reply) <= PERCENT_OFFSET:
                self._diag.append(f"    short reply: {hexdump(reply, 12)}")
                return None
            percent = reply[PERCENT_OFFSET]
            if percent <= 0 or percent > 100:
                self._diag.append(f"    battery out of range: {percent}")
                return None
            self._diag.append(f"    battery reply: {hexdump(reply, 12)}")

            charging = False
            charging_known = False
            charge_reply, _ = self._query(dev, CHARGING_COMMAND)
            if charge_reply is not None and len(charge_reply) > CHARGING_OFFSET:
                charging = charge_reply[CHARGING_OFFSET] == 1
                charging_known = True
            return percent, charging, charging_known
        finally:
            try:
                dev.close()
            except Exception:
                pass

    def poll(self) -> List[DeviceStatus]:
        self._diag = []
        if hid is None:
            return []
        try:
            infos = hidlist.enumerate(VID)
        except Exception as e:  # pragma: no cover
            log.warning("hid.enumerate(asus_headset): %s", e)
            return []

        seen = set()
        best: Dict[str, DeviceStatus] = {}
        for d in infos:
            pid = d.get("product_id")
            name = PIDS.get(pid)
            if name is None:
                continue
            # The battery query lives on the vendor collection. Other collections
            # of the same receiver (media keys, telephony, RACE) answer nothing.
            if d.get("usage_page") != VENDOR_USAGE_PAGE:
                continue
            path = d.get("path")
            if path in seen:
                continue
            seen.add(path)
            self._diag.append(f"[ASUS HEADSET] {name} pid={pid:04x} "
                              f"usage={d.get('usage_page', 0):04x}:{d.get('usage', 0):04x}")
            reading = self._read(path)
            key = "asus_headset:" + name.lower().replace(" ", "-")
            if reading is None:
                # The receiver is present but the headset is off/asleep. Keep it
                # visible as a disconnected device instead of hiding it.
                candidate = DeviceStatus(key, name, None, False, False, "asus_headset",
                                         kind="headset")
            else:
                percent, charging, charging_known = reading
                self._diag.append(f"  -> {percent}%{' charging' if charging else ''}")
                candidate = DeviceStatus(key, name, percent, charging, True, "asus_headset",
                                         kind="headset", charging_known=charging_known)
            # If a receiver exposes more than one matching collection, keep the
            # best answer: online beats offline, charging beats not charging.
            previous = best.get(key)
            if (previous is None
                    or (candidate.online and not previous.online)
                    or (candidate.online == previous.online and candidate.charging and not previous.charging)):
                best[key] = candidate
        return list(best.values())

    def diagnostics(self) -> List[str]:
        return list(self._diag)
