#!/usr/bin/env python3
"""Minimal BLE probe for the notifier (ESP32-S3-Matrix or ESP32-C3 single LED).

The daemon owns the BLE link, so stop it first::

    python daemon/notifierd.py --stop
    python tools/matrix_probe.py status
    python tools/matrix_probe.py pattern corners
    python tools/matrix_probe.py pattern blocks
    python tools/matrix_probe.py pattern scan

This tool talks the same NUS protocol directly to the board.  It is meant for
bring-up (checking the 64-pixel chain order and four slot rectangles on the
matrix, or red/green/blue/idle on the C3's single LED), not for day-to-day
use: the daemon will reconnect automatically afterwards.
"""

from __future__ import annotations

import argparse
import asyncio
import json
import sys

RX = "6e400002-b5a3-f393-e0a9-e50e24dcca9e"
TX = "6e400003-b5a3-f393-e0a9-e50e24dcca9e"


async def run(device: str, actions: list[str], listen: float) -> int:
    from bleak import BleakClient, BleakScanner

    print(f"scanning for {device} ...", file=sys.stderr)
    found = await BleakScanner.discover(timeout=8.0, return_adv=True)
    target = None
    for candidate, adv in found.values():
        names = {candidate.name, adv.local_name}
        if device in names or (device.upper() in (candidate.address or "").upper()):
            target = candidate
            break
    if target is None:
        print(f"not found: {device}", file=sys.stderr)
        return 1
    print(f"connecting to {target.name} ({target.address})", file=sys.stderr)

    lines: list[dict] = []
    buf = bytearray()

    def on_notify(_char: object, data: bytearray) -> None:
        buf.extend(data)
        while b"\n" in buf:
            raw, _, rest = bytes(buf).partition(b"\n")
            buf[:] = rest
            text = raw.decode("utf-8", "replace").strip()
            if not text:
                continue
            try:
                lines.append(json.loads(text))
            except json.JSONDecodeError:
                print(f"non-JSON: {text}", file=sys.stderr)

    async with BleakClient(target) as client:
        await client.start_notify(TX, on_notify)
        await asyncio.sleep(1.0)

        for action in actions:
            parts = action.split()
            if parts[0] == "status":
                payload = {"cmd": "status"}
            elif parts[0] == "pattern" and len(parts) == 2:
                payload = {"cmd": "pattern", "name": parts[1]}
            elif parts[0] == "frame" and len(parts) >= 2:
                modes = [int(x) for x in parts[1].split(",")]
                payload = {"cmd": "frame", "m": modes}
            else:
                print(f"unknown action: {action}", file=sys.stderr)
                return 2
            await client.write_gatt_char(
                RX, (json.dumps(payload, separators=(",", ":")) + "\n").encode(), response=True
            )
            await asyncio.sleep(listen)

        if not lines:
            await asyncio.sleep(1.0)

    for line in lines:
        print(json.dumps(line, ensure_ascii=False))
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("actions", nargs="+", help="status | 'pattern NAME' | 'frame 2,0,0,0'")
    parser.add_argument("--device", default="AgentNotifier", help="BLE name or address")
    parser.add_argument("--listen", type=float, default=1.5, help="seconds to listen per action")
    args = parser.parse_args()
    return asyncio.run(run(args.device, args.actions, args.listen))


if __name__ == "__main__":
    raise SystemExit(main())
