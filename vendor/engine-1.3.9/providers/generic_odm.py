"""通用 ODM 模板：Compx 17 字节只读电量查询。

首批只收官方驱动/开源实现已给出精确 VID:PID 的型号，且这些 VID 目前
没有专门的 provider 覆盖。查询帧固定为 ``08 04`` + 0 填充 + 0x55 减和
校验，只读取，不进入配置模式。

被动监听优先：先读一小段 Input Report，命中合法 Compx 帧就不发写请求；
没有命中才发一次查询。这样不会为了发现电量主动打扰正在休眠的接收器。
"""
from __future__ import annotations

import time
from typing import Dict, List, Optional, Tuple

import hid

from . import hidlist
from .base import DeviceStatus, Provider

# (vendor, product) -> (品牌, 型号)。只列精确 PID，未验证型号不放进来自动探测。
ROWS: Dict[Tuple[int, int], Tuple[str, str]] = {
    (0x25A7, 0xFA7C): ("Pulsar", "Pulsar X2 / Xlite"),
    (0x25A7, 0xFA7B): ("Pulsar", "Pulsar X2 / Xlite (Wired)"),
    (0x3537, 0x2106): ("ATK/VXE", "VXE R1 Wireless"),
    (0x35BB, 0xD3FB): ("HECATE", "HECATE G3M PRO / ULTRA"),
    (0x35BB, 0xD013): ("HECATE", "HECATE G5M PRO"),
    (0x35BB, 0xD017): ("HECATE", "HECATE G5M ULTRA"),
    (0x35BB, 0xD011): ("HECATE", "HECATE G2M PRO"),
}
COLLECTIONS = {(0xFF02, 0x0002), (0xFF04, 0x0002)}
REPORT_LENGTH = 17
READ_TIMEOUT_MS = 120
READ_ATTEMPTS = 4
PASSIVE_WINDOW_MS = 120
NEGATIVE_TTL = 60.0


def crc_compx(frame16: bytes) -> int:
    return (0x55 - (sum(frame16) & 0xFF)) & 0xFF


def build_request() -> bytes:
    frame = bytearray(REPORT_LENGTH)
    frame[0] = 0x08
    frame[1] = 0x04
    frame[16] = crc_compx(bytes(frame[:16]))
    return bytes(frame)


def parse_reply(raw: bytes) -> Optional[Tuple[int, bool, int]]:
    """返回 (电量, 充电中, 电压 mV)；只接受带校验的完整 17 字节帧。"""
    frame = raw
    if len(frame) >= 18 and frame[0] == 0x00 and frame[1] in (0x08, 0x09):
        frame = frame[1:]
    if len(frame) < REPORT_LENGTH:
        return None
    frame = frame[:REPORT_LENGTH]
    if frame[0] not in (0x08, 0x09) or frame[1] != 0x04:
        return None
    expected = crc_compx(frame[:16])
    alt = bytearray(frame[:16])
    alt[0] = 0x08
    allowed = {expected, crc_compx(bytes(alt)), (expected + frame[0]) & 0xFF}
    if frame[16] not in allowed:
        return None
    level = frame[6]
    if level > 100:
        return None
    charging = frame[7] != 0
    voltage = (frame[8] << 8) | frame[9]
    return level, charging, voltage


def _path_of(info: dict) -> str:
    path = info.get("path")
    return path.decode("utf-8", "replace") if isinstance(path, bytes) else str(path or "")


class GenericOdmProvider(Provider):
    name = "generic_odm"

    def __init__(self):
        self._negative: Dict[str, float] = {}
        self._diag: List[str] = []
        self.candidate_count = 0

    def diagnostics(self) -> List[str]:
        return list(self._diag[-8:])

    def poll(self) -> List[DeviceStatus]:
        self._diag = []
        self.candidate_count = 0
        try:
            inventory = hidlist.enumerate()
        except OSError:
            self._diag.append("HID enumeration failed")
            return []
        groups: Dict[str, List[dict]] = {}
        for info in inventory:
            key = (int(info.get("vendor_id") or 0), int(info.get("product_id") or 0))
            if key not in ROWS:
                continue
            if (info.get("usage_page"), info.get("usage")) not in COLLECTIONS:
                continue
            path = _path_of(info)
            if not path:
                continue
            physical = str(info.get("physical_id") or path)
            groups.setdefault(physical, []).append(info)
        self.candidate_count = len(groups)
        results: List[DeviceStatus] = []
        now = time.monotonic()
        for physical, infos in groups.items():
            info = next((d for d in infos if _path_of(d)), None)
            if info is None:
                continue
            path = _path_of(info)
            if now - self._negative.get(path, 0.0) < NEGATIVE_TTL:
                continue
            reading = self._read(info, path)
            if reading is None:
                self._negative[path] = now
                continue
            self._negative.pop(path, None)
            level, charging, _voltage = reading
            vid, pid = int(info["vendor_id"]), int(info["product_id"])
            brand, model = ROWS[(vid, pid)]
            product = str(info.get("product_string") or "").strip()
            name = product if product and "receiver" not in product.casefold() else model
            results.append(DeviceStatus(
                key=f"odm:{vid:04x}:{pid:04x}:{physical}",
                name=name or model,
                level=level,
                charging=charging,
                online=True,
                source=self.name,
                kind="mouse",
                charging_known=True,
                unit_id=physical))
        return results

    def _read(self, info: dict, path: str) -> Optional[Tuple[int, bool, int]]:
        dev = hid.device()
        try:
            dev.open_path(path)
            # 先被动听一小段；命中推送就不再写。
            for _ in range(READ_ATTEMPTS):
                raw = dev.read(REPORT_LENGTH, PASSIVE_WINDOW_MS if _ == 0 else 1)
                if not raw:
                    break
                parsed = parse_reply(bytes(raw))
                if parsed is not None:
                    return parsed
            if dev.write(build_request()) <= 0:
                self._diag.append("write rejected; no measurement")
                return None
            for _ in range(READ_ATTEMPTS):
                raw = dev.read(REPORT_LENGTH, READ_TIMEOUT_MS)
                if not raw:
                    continue
                parsed = parse_reply(bytes(raw))
                if parsed is not None:
                    return parsed
            self._diag.append("no matching Compx reply")
            return None
        except (OSError, ValueError):
            self._diag.append("HID open/read failed; no measurement")
            return None
        finally:
            try:
                dev.close()
            except OSError:
                pass
