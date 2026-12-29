"""Cooler Master MM712 / MM731 wireless mice.

Protocol facts from syntactical-spice/coolermaster-usb-protocol and
riVFerd/MM731-Controller, as collected by Battery Hub (MIT). MM712 was checked on
hardware there; MM731 shares the same receiver family.

    request   00 46 81 00
    reply     47 81 <model> ... <level at 10> <charging at 11>
    no reply  46 81 ff ff ff (receiver cannot reach the mouse)

Windows hidapi may leave out report id 0; both offsets are accepted.
"""
from __future__ import annotations

from typing import Dict, List, Optional, Tuple

try:
    import hid
except ImportError:              # pragma: no cover
    hid = None

from . import hidlist
from .base import DeviceStatus, Provider, hexdump

VID = 0x2516
PIDS = {
    0x01B7: "Cooler Master MM712 Wireless",
    0x0169: "Cooler Master MM731 Wireless",
    0x0167: "Cooler Master MM731 Wireless",
}
USAGE_PAGE = 0xFF0A
REQUEST = [0x00, 0x46, 0x81, 0x00]
READ_TIMEOUT_MS = 400
READ_ATTEMPTS = 8
REPLY_LENGTH = 65


def parse_reply(frame: List[int]) -> Optional[Tuple[int, bool]]:
    """(level, charging) or None when this is not a battery reply."""
    offset = -1
    if len(frame) > 2 and frame[0] == 0x47 and frame[1] == 0x81:
        offset = 0
    elif len(frame) > 3 and frame[0] == 0x00 and frame[1] == 0x47 and frame[2] == 0x81:
        offset = 1
    if offset < 0 or len(frame) < offset + 12:
        return None
    level = frame[offset + 10]
    if not 1 <= level <= 100:
        return None
    return level, frame[offset + 11] != 0


class CoolerMasterProvider(Provider):
    name = "coolermaster"

    def __init__(self):
        self._diag: List[str] = []

    def _read(self, path) -> Optional[Tuple[int, bool]]:
        dev = hid.device()
        try:
            dev.open_path(path)
        except (OSError, IOError) as error:
            self._diag.append(f"open failed: {type(error).__name__}")
            return None
        try:
            try:
                dev.set_nonblocking(True)
                for _ in range(16):
                    if not dev.read(REPLY_LENGTH):
                        break
                dev.set_nonblocking(False)
            except (OSError, IOError, ValueError):
                pass
            try:
                dev.write(REQUEST)
            except (OSError, IOError, ValueError) as error:
                self._diag.append(f"write failed: {type(error).__name__}")
                return None
            for _ in range(READ_ATTEMPTS):
                frame = list(dev.read(REPLY_LENGTH, READ_TIMEOUT_MS) or [])
                if not frame:
                    break
                parsed = parse_reply(frame)
                if parsed is not None:
                    return parsed
                self._diag.append(f"ignored reply: {hexdump(frame, 16)}")
            return None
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
        except Exception as error:  # pragma: no cover
            self._diag.append(f"enumerate failed: {type(error).__name__}")
            return []

        groups: Dict[str, List[dict]] = {}
        for info in infos:
            if info.get("product_id") not in PIDS:
                continue
            if info.get("usage_page") != USAGE_PAGE:
                continue
            if info.get("interface_number") != 3:
                continue
            physical = info.get("physical_id", "")
            if not physical:
                continue
            groups.setdefault(physical, []).append(info)

        out: List[DeviceStatus] = []
        for physical, members in groups.items():
            info = members[0]
            self._diag.append(
                f"[CoolerMaster] pid={info['product_id']:04x} "
                f"usage={info.get('usage_page', 0):04x}:{info.get('usage', 0):04x}")
            reading = self._read(info["path"])
            if reading is None:
                continue
            level, charging = reading
            out.append(DeviceStatus(
                "coolermaster:" + physical,
                PIDS[info["product_id"]], level, charging, True, self.name,
                kind="mouse", physical_id=physical, connection_known=True,
                charging_known=True))
        return out

    def diagnostics(self) -> List[str]:
        return list(self._diag)
