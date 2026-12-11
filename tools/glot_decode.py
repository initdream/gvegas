#!/usr/bin/env python3
"""Decode a glot-events-var.jsonl capture into a readable report.
Usage:
    python3 tools/glot_decode.py [capture.jsonl] [--out report.json]
"""

from __future__ import annotations

import argparse
import base64
import json
import struct
import sys
from pathlib import Path

TYPE_NAMES = {
    51913: "session-start",
    51903: "session-info",
    51904: "session-token",
    51858: "session-time",
    51810: "purchase-begin",
    51806: "purchase-complete",
    51838: "activity-numeric-a",
    155639: "activity-numeric-b",
    100064: "timer-heartbeat",
    168904: "timestamp-counters",
}


def decode_value(v):
    if isinstance(v, str):
        return v
    if not isinstance(v, dict):
        return v
    tag = v.get("tag")
    if tag == 7:
        return ""
    if tag == 1:
        return None
    if tag == 2:
        w0 = v.get("w0", 0) & 0xFFFFFFFF
        w1 = v.get("w1", 0) & 0xFFFFFFFF
        bits = w0 | (w1 << 32)
        as_double = struct.unpack("<d", struct.pack("<Q", bits))[0]
        exp = (w1 >> 4) & 0x7FF
        if 0 < exp < 0x7FF and as_double == as_double and 1e-9 < abs(as_double) < 1e15:
            return round(as_double, 6)
        return w0 - (1 << 32) if w0 >= (1 << 31) else w0
    return v


def decode_event(obj: dict) -> dict:
    vals = [decode_value(v) for v in obj.get("vals", [])]
    while vals and (vals[-1] is None or vals[-1] == ""):
        vals.pop()
    return {"type": obj.get("type"), "name": TYPE_NAMES.get(obj.get("type"), "unknown"),
            "vals": vals}


def decode_token(s: str) -> str:
    try:
        raw = base64.b64decode(s)
    except Exception:
        return s
    text = raw[:32].decode("utf-8", "replace")
    tail = raw[32:]
    return text + ("..." if tail else "")


def purchase_records(events):
    records = []
    begins = [e for e in events if e["type"] == 51810]
    completes = [e for e in events if e["type"] == 51806]
    for i, comp in enumerate(completes):
        vals = comp["vals"]
        sku = next((v for v in vals if isinstance(v, str) and v.startswith("com.gameloft.")), None)
        price = vals[4] if len(vals) > 4 and isinstance(vals[4], int) else None
        if price is None:
            price = next((v for v in vals if isinstance(v, int) and 0 < v < 10**7), None)
        currency = vals[0] if vals and isinstance(vals[0], str) else None
        token = next((v for v in vals if isinstance(v, str) and v.startswith("android:")), None)
        records.append({
            "sku": sku,
            "price_cents": price,
            "currency": currency,
            "token": decode_token(token[8:]) if token else None,
            "begin_seen": i < len(begins),
        })
    return records


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("capture", nargs="?", default="data/glot-events-var.jsonl",
                    help="capture JSONL (default: %(default)s)")
    ap.add_argument("--out", default=None, help="also write decoded JSON here")
    args = ap.parse_args()

    path = Path(args.capture)
    if not path.is_file():
        print(f"capture not found: {path}", file=sys.stderr)
        return 1
    events = []
    for line in path.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line:
            continue
        try:
            events.append(decode_event(json.loads(line)))
        except json.JSONDecodeError:
            continue

    counts: dict[int, int] = {}
    for e in events:
        counts[e["type"]] = counts.get(e["type"], 0) + 1

    print(f"capture: {path}")
    print(f"events: {len(events)}")
    print("\nby type:")
    for t, n in sorted(counts.items(), key=lambda kv: -kv[1]):
        print(f"  {t:>7}  {n:>4}x  {TYPE_NAMES.get(t, 'unknown')}")

    purchases = purchase_records(events)
    if purchases:
        print("\npurchases:")
        for p in purchases:
            price = p["price_cents"]
            disp = f"${price / 100:.2f}" if isinstance(price, int) else "?"
            print(f"  {p['sku']}  {disp} ({p['currency']})  token={p['token']!r}")

    print("\nsession tokens:")
    for e in events:
        if e["type"] == 51904:
            for v in e["vals"]:
                if isinstance(v, str) and len(v) > 20:
                    print(f"  {decode_token(v)!r}")

    print("\nchronology:")
    for i, e in enumerate(events):
        print(f"  {i:>3}. [{e['type']}] {e['name']}: {e['vals']}")

    if args.out:
        decoded = {
            "counts": {str(k): v for k, v in counts.items()},
            "purchases": purchases,
            "events": events,
        }
        Path(args.out).write_text(json.dumps(decoded, indent=1, ensure_ascii=False),
                                   encoding="utf-8")
        print(f"\nwrote {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
