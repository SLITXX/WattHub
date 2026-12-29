"""VIA/QMK 自定义电量读取（只读，channel 0 / value 7）。

很多国产三模键盘在 0xFF60:0x61 的 VIA raw HID 集合上沿用同一套
``00 08 00 07`` 自定义取值：第一字节是 Report ID 0，随后是
``0x08 0x00 0x07``，回复以 ``0x08 0x00 0x07 <电量>`` 开头。
这条查询只读，不会进入 VIA 配置模式，也不会写灯效/按键映射。

没有实机验证的键盘可能不支持该命令；失败只做负缓存，不影响其它 provider。
"""
from __future__ import annotations

import time
from typing import Dict, List

import hid

from . import hidlist
from .base import DeviceStatus, Provider

USAGE = (0xFF60, 0x0061)
REPORT_LENGTH = 33
READ_TIMEOUT_MS = 150
READ_ATTEMPTS = 4
# 失败后 60 秒内不再打扰同一路径；手动刷新会绕过引擎的常规节流。
NEGATIVE_TTL = 60.0


def build_request() -> bytes:
    request = bytearray(REPORT_LENGTH)
    request[0] = 0x00                 # Report ID
    request[1] = 0x08                 # VIA custom get
    request[2] = 0x00                 # channel 0
    request[3] = 0x07                 # value 7 = battery
    return bytes(request)


def parse_reply(raw: bytes) -> int | None:
    """只接受严格匹配的回复，避免把其它 VIA 数据当电量。"""
    if not raw:
        return None
    frame = raw
    if len(frame) >= 4 and frame[0] == 0x00 and frame[1] == 0x08:
        frame = frame[1:]
    if len(frame) < 4:
        return None
    if frame[0] != 0x08 or frame[1] != 0x00 or frame[2] != 0x07:
        return None
    level = frame[3]
    if not 1 <= level <= 100:
        return None
    return level


def _path_of(info: dict) -> str:
    path = info.get("path")
    return path.decode("utf-8", "replace") if isinstance(path, bytes) else str(path or "")


class ViaQmkProvider(Provider):
    name = "via_qmk"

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
            if (info.get("usage_page"), info.get("usage")) != USAGE:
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
            # 同一物理设备可能暴露多个 VIA 集合；只取第一个可读路径。
            info = next((d for d in infos if _path_of(d)), None)
            if info is None:
                continue
            path = _path_of(info)
            if now - self._negative.get(path, 0.0) < NEGATIVE_TTL:
                continue
            level = self._read(info, path)
            if level is None:
                self._negative[path] = now
                continue
            self._negative.pop(path, None)
            vid = int(info.get("vendor_id") or 0)
            pid = int(info.get("product_id") or 0)
            name = str(info.get("product_string") or "").strip() or "VIA keyboard"
            results.append(DeviceStatus(
                key=f"via:{vid:04x}:{pid:04x}:{physical}",
                name=name,
                level=level,
                charging=False,
                online=True,
                source=self.name,
                kind="keyboard",
                charging_known=False,
                unit_id=physical))
        return results

    def _read(self, info: dict, path: str) -> int | None:
        dev = hid.device()
        try:
            dev.open_path(path)
            written = dev.write(build_request())
            if written <= 0:
                self._diag.append("write rejected; no measurement")
                return None
            for _ in range(READ_ATTEMPTS):
                raw = dev.read(REPORT_LENGTH, READ_TIMEOUT_MS)
                if not raw:
                    continue
                level = parse_reply(bytes(raw))
                if level is not None:
                    return level
            self._diag.append("no matching VIA battery reply")
            return None
        except (OSError, ValueError):
            self._diag.append("HID open/read failed; no measurement")
            return None
        finally:
            try:
                dev.close()
            except OSError:
                pass
