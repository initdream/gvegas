#!/usr/bin/env python3
"""Regenerate the port's data tree from a Gangstar Vegas distribution.

Usage:
    python3 tools/regen_data.py <distribution.zip|folder>
    python3 tools/regen_data.py --out /tmp/gv-data <input>
    python3 tools/regen_data.py --dry-run <input>
"""

from __future__ import annotations

import argparse
import hashlib
import io
import json
import os
import re
import shutil
import sys
import time
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_OUT = ROOT / "data"
DEFAULT_IAP_HEADER = ROOT / "src" / "iap_products.h"
CHUNK = 1 << 20


def human(n: int) -> str:
    for unit in ("B", "KiB", "MiB", "GiB", "TiB"):
        if abs(n) < 1024 or unit == "TiB":
            return f"{n:.1f} {unit}" if unit != "B" else f"{n} B"
        n /= 1024.0
    return f"{n} B"


def safe_rel(name: str) -> Path:
    purge = Path(name)
    if purge.is_absolute() or ".." in purge.parts or ":" in purge.parts[0]:
        raise RuntimeError(f"unsafe output path: {name!r}")
    return purge


class Stats:
    def __init__(self) -> None:
        self.rows: dict[str, list[int]] = {}

    def add(self, source: str, n: int = 1, size: int = 0) -> None:
        row = self.rows.setdefault(source, [0, 0])
        row[0] += n
        row[1] += size

    def report(self) -> None:
        print("\nsummary by source:")
        for source in sorted(self.rows):
            n, size = self.rows[source]
            print(f"  {source:16s} {n:5d} files  {human(size)}")


class Extractor:
    def __init__(self, out: Path, dry: bool, manifest: Path | None):
        self.out = out
        self.dry = dry
        self.manifest = manifest
        self.stats = Stats()
        self.collisions: list[tuple[str, str, str]] = []
        self.manifest_lines: list[str] = []

    def _dest(self, rel: str) -> Path:
        return self.out / safe_rel(rel)

    def _crc_copy(self, src, dst: Path):
        h = hashlib.sha256()
        size = 0
        with open(dst, "wb") as f:
            while True:
                buf = src.read(CHUNK)
                if not buf:
                    break
                f.write(buf)
                h.update(buf)
                size += len(buf)
        return size, h.hexdigest()

    def _note(self, rel: str, size: int, digest: str, source: str) -> None:
        self.manifest_lines.append(f"{digest}  {size:>12}  {rel}  ({source})")
        self.stats.add(source, 1, size)

    def write_zip_entry(self, zf: zipfile.ZipFile, info: zipfile.ZipInfo, rel: str,
                        source: str) -> None:
        dest = self._dest(rel)
        if self.dry:
            self.stats.add(source, 1, info.file_size)
            return
        if dest.exists():
            self.collisions.append((rel, "overwritten by", source))
        dest.parent.mkdir(parents=True, exist_ok=True)
        if info.is_dir():
            return
        with zf.open(info) as src:  # CRC is verified at EOF
            size, digest = self._crc_copy(src, dest)
        if size != info.file_size:
            raise RuntimeError(f"short read for {rel}: {size} != {info.file_size}")
        try:
            mtime = time.mktime(info.date_time + (0, 0, -1))
            os.utime(dest, (mtime, mtime))
        except (OverflowError, ValueError):
            pass
        self._note(rel, size, digest, source)

    def copy_file(self, src_path: Path, rel: str, source: str) -> None:
        dest = self._dest(rel)
        if self.dry:
            self.stats.add(source, 1, src_path.stat().st_size)
            return
        if dest.exists():
            self.collisions.append((rel, "overwritten by", source))
        dest.parent.mkdir(parents=True, exist_ok=True)
        with open(src_path, "rb") as src:
            size, digest = self._crc_copy(src, dest)
        shutil.copystat(src_path, dest)
        self._note(rel, size, digest, source)

    def apk_assets_zip(self, apk_path: Path) -> None:
        with zipfile.ZipFile(apk_path) as apk:
            n = 0
            for info in apk.infolist():
                if info.is_dir() or not info.filename.startswith("assets/"):
                    continue
                self.write_zip_entry(apk, info, info.filename, "apk assets")
                n += 1
        print(f"[apk] {n} asset files extracted under assets/")

    def assets_dir(self, assets_path: Path) -> None:
        n = 0
        for src_path in sorted(p for p in assets_path.rglob("*") if p.is_file()):
            self.copy_file(src_path, str(Path("assets") / src_path.relative_to(assets_path)),
                           "apk assets")
            n += 1
        print(f"[apk] {n} asset files copied under assets/")

    def finish(self) -> int:
        if self.manifest and not self.dry:
            self.manifest.parent.mkdir(parents=True, exist_ok=True)
            with open(self.manifest, "w") as f:
                f.write("# regenerated from a Gangstar Vegas distribution\n")
                f.write(f"# {len(self.manifest_lines)} files\n")
                f.write("\n".join(self.manifest_lines))
                f.write("\n")
            print(f"[manifest] {len(self.manifest_lines)} entries -> {self.manifest}")
        self.stats.report()
        if self.collisions:
            shown = self.collisions[:20]
            print(f"\n  name collisions: {len(self.collisions)} (showing {len(shown)})")
            for dest, action, src in shown:
                print(f"    {dest}: {action} {src}")
        return 0


def pick_obbs(candidates):
    mains = [c for c in candidates if "patch" not in c[0].lower()]
    patches = [c for c in candidates if "patch" in c[0].lower()]
    main = max(mains, key=lambda c: c[1]) if mains else None
    patch = max(patches, key=lambda c: c[1]) if patches else None
    return main, patch


def discover_zip(zf: zipfile.ZipFile):
    apk_entries = []
    loose = {}  # rel basename -> ZipInfo
    obb_candidates = []
    for info in zf.infolist():
        if info.is_dir():
            continue
        name = info.filename
        base = os.path.basename(name)
        lower = base.lower()
        if lower.endswith(".apk"):
            apk_entries.append((base, info.file_size, info))
        in_files = name.startswith("files/") or "/files/" in name
        if in_files or name.count("/") == 0:
            if lower.endswith(".obb"):
                obb_candidates.append((base, info.file_size, info))
                loose[base] = info
            elif in_files:
                loose[base] = info
            elif name.count("/") == 0 and not lower.endswith(".zip"):
                loose[base] = info
    if not apk_entries:
        raise RuntimeError("no .apk found in the distribution archive")
    apk_entries.sort(key=lambda c: c[1], reverse=True)
    apk_name, _, apk_info = apk_entries[0]
    loose[apk_name] = apk_info
    main_c, patch_c = pick_obbs([(b, s) for b, s, _ in obb_candidates])
    missing = []
    if main_c is None:
        missing.append("main OBB")
    if patch_c is None:
        missing.append("patch OBB")
    if missing:
        raise RuntimeError("distribution archive is missing " + ", ".join(missing))
    entries = [(info, rel) for rel, info in sorted(loose.items())]
    return apk_name, main_c[0], patch_c[0], entries


def discover_dir(root: Path):
    apks, obbs, loose = [], [], {}
    for p in sorted(root.rglob("*")):
        if not p.is_file():
            continue
        lower = p.name.lower()
        under_files = "files" in p.relative_to(root).parts[:-1]
        if lower.endswith(".apk"):
            apks.append((p.name, p.stat().st_size, p))
        elif lower.endswith(".obb"):
            obbs.append((p.name, p.stat().st_size, p))
        elif under_files or p.parent == root:
            if lower.endswith((".bin", ".json", ".db", ".dat")) or under_files:
                loose[p.name] = p
    assets_dir = root / "assets"
    if not assets_dir.is_dir():
        assets_dir = None
    if not apks and assets_dir is None:
        raise RuntimeError(f"no .apk (or extracted assets/ tree) found under {root}")
    apks.sort(key=lambda c: (("gangstar" not in c[0].lower() and "gloft" not in c[0].lower()), -c[1]))
    apk_path = apks[0][2] if apks else None
    main_c, patch_c = pick_obbs([(b, s) for b, s, _ in obbs])
    missing = []
    if main_c is None:
        missing.append("main OBB")
    if patch_c is None:
        missing.append("patch OBB")
    if missing:
        raise RuntimeError(f"distribution folder is missing {', '.join(missing)} under {root}")
    main_path = next(p for b, s, p in obbs if b == main_c[0])
    patch_path = next(p for b, s, p in obbs if b == patch_c[0])
    if apk_path is not None:
        loose[apk_path.name] = apk_path
    loose[main_path.name] = main_path
    loose[patch_path.name] = patch_path
    return apk_path, main_path, patch_path, loose, assets_dir


VCT_MAP = {
    "skillpack": "skillpack",
    "cashpack": "cashpack",
    "keypack": "key",
    "bundlepack": "bundle",
    "diamondpack": "diamonds",
}
IOS_ID_RE = re.compile(r"^(?P<prefix>.+)\.iOS_(?P<type>[a-z]+)_CRM_(?P<major>\d+)\.(?P<minor>\d+)$")


def product_item(pid: str, prod, currency: str, symbol: str, vct: str) -> dict:
    price = float(prod["price"])
    return {
        "id": pid,
        "title": prod["title"],
        "description": prod["title"],
        "tracking_uid": pid,
        "offline_items_bonus": 1,
        "amount": int(round(price * 100)),
        "base_amount": int(round(price * 100)),
        "type": "inapp",
        "virtual_cash_type": vct,
        "locale": prod["locale"],
        "billing_methods": [{
            "type": "android",
            "name": "legacy",
            "currency": currency,
            "currency_symbol": symbol,
            "price": price,
            "display_price": f"{symbol}{price:.2f}",
            "content_id": pid,
        }],
    }


def gen_iap_header(main_obb: Path, dest: Path, dry: bool) -> None:
    with zipfile.ZipFile(main_obb) as obb:
        gz = zipfile.ZipFile(io.BytesIO(obb.read("gamedata.zip")))
        products = json.loads(gz.read("fakeiosbillingdata_crm.json"))["products"]
    items = []
    for prod in products:
        locale = prod.get("locale", "")
        currency = locale.split("currency=")[-1] if "currency=" in locale else ""
        if currency != "USD":
            continue
        pid = prod["content_id"]
        m = IOS_ID_RE.match(pid)
        if m:
            vct = VCT_MAP.get(m.group("type"), m.group("type"))
        else:
            tm = re.search(r"\.iOS_([a-z]+)_CRM", pid)
            vct = VCT_MAP.get(tm.group(1), tm.group(1)) if tm else "pack"
        items.append(product_item(pid, prod, currency, "$", vct))
        if m:
            android_id = (f"{m.group('prefix')}.android_{m.group('type')}"
                          f"{m.group('major')}_crm_{m.group('minor')}")
            items.append(product_item(android_id, prod, currency, "$", vct))
    payload = json.dumps({"items": items}, separators=(",", ":"), ensure_ascii=False)
    print(f"[iap] {len(items)} items from {len(products)} source products")
    if dry:
        print(f"[iap] would write {dest}")
        return
    def cstr(s: str) -> str:
        return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'
    lines = []
    for i in range(0, len(payload), 100):
        lines.append("    " + cstr(payload[i:i + 100]))
    dest.parent.mkdir(parents=True, exist_ok=True)
    with open(dest, "w", encoding="utf-8") as f:
        f.write("/* Generated by tools/regen_data.py from gamedata.zip/"
                "fakeiosbillingdata_crm.json in the main OBB.\n")
        f.write(" * Do not edit by hand; regenerate after extracting game data. */\n")
        f.write("#ifndef IAP_PRODUCTS_H\n#define IAP_PRODUCTS_H\n")
        f.write("static const char kIapProductsJson[] =\n")
        f.write("\n".join(lines))
        f.write(";\n#endif\n")
    print(f"[iap] wrote {dest}")


def free_space_check(out: Path, need: int) -> None:
    probe = out
    while not probe.exists() and probe != probe.parent:
        probe = probe.parent
    free = shutil.disk_usage(probe).free
    if free < need:
        raise SystemExit(f"not enough space in {probe}: need {human(need)}, have {human(free)}")
    print(f"[disk] {human(free)} free, ~{human(need)} needed")


def auto_detect() -> Path:
    seen = []
    for base in (Path.cwd(), ROOT):
        if base in seen:
            continue
        seen.append(base)
        zips = sorted(p for p in base.glob("*.zip") if p.is_file())
        if len(zips) == 1:
            return zips[0]
        if len(zips) > 1:
            names = ", ".join(p.name for p in zips)
            raise SystemExit(f"multiple archives in {base} ({names}); "
                             "pass the distribution zip or folder explicitly")
    raise SystemExit("no distribution archive found in . or the repo root; "
                     "pass <distribution.zip|folder> explicitly")


def prepare_out(out: Path, force: bool, dry: bool) -> None:
    if out.exists() and any(out.iterdir()):
        if not force:
            raise SystemExit(f"{out} is not empty; pass --force to replace its contents")
        if dry:
            print(f"[out] would replace the contents of {out}")
            return
        print(f"[out] removing contents of {out}")
        for child in out.iterdir():
            if child.is_dir() and not child.is_symlink():
                shutil.rmtree(child)
            else:
                child.unlink()
    out.mkdir(parents=True, exist_ok=True)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("input", nargs="?", default=None,
                    help="distribution zip file or extracted folder "
                         "(auto-detected in . / repo root if omitted)")
    ap.add_argument("--out", default=str(DEFAULT_OUT), help="output tree (default: %(default)s)")
    ap.add_argument("--force", action="store_true", help="replace a non-empty output tree")
    ap.add_argument("--dry-run", action="store_true", help="report, write nothing")
    ap.add_argument("--manifest", default=None, help="write a sha256 manifest here")
    ap.add_argument("--iap-header", default=str(DEFAULT_IAP_HEADER),
                    help="generated IAP products header (default: %(default)s)")
    ap.add_argument("--no-iap", action="store_true", help="skip IAP header generation")
    args = ap.parse_args()

    inp = Path(args.input) if args.input else auto_detect()
    out = Path(args.out)
    ex = Extractor(out, args.dry_run, Path(args.manifest) if args.manifest else None)

    if inp.is_file():
        with zipfile.ZipFile(inp) as zf:
            apk_name, main_name, patch_name, entries = discover_zip(zf)
            ren = {main_name: "main.obb", patch_name: "patch.obb", apk_name: "game.apk"}
            entries = [(info, ren.get(rel, rel)) for info, rel in entries]
            apk_name = "game.apk"
            main_name = "main.obb"
            need = sum(i.file_size for i in zf.infolist() if not i.is_dir()) * 2
            if not args.dry_run:
                free_space_check(out, need)
            prepare_out(out, args.force, args.dry_run)
            for info, rel in entries:
                ex.write_zip_entry(zf, info, rel, "outer")
            print(f"[outer] {len(entries)} phone-side files extracted")
            if not args.dry_run:
                ex.apk_assets_zip(out / apk_name)
            main_obb = out / main_name
    elif inp.is_dir():
        apk_path, main_path, patch_path, loose, assets_dir = discover_dir(inp)
        ren = {main_path.name: "main.obb", patch_path.name: "patch.obb"}
        if apk_path is not None:
            ren[apk_path.name] = "game.apk"
        loose = {ren.get(k, k): v for k, v in loose.items()}
        need = sum(p.stat().st_size for p in loose.values()) * 2
        if not args.dry_run:
            free_space_check(out, need)
        prepare_out(out, args.force, args.dry_run)
        for rel, src_path in sorted(loose.items()):
            ex.copy_file(src_path, rel, "outer")
        print(f"[outer] {len(loose)} phone-side files copied")
        if not args.dry_run:
            if assets_dir is not None:
                ex.assets_dir(assets_dir)
            elif apk_path is not None:
                ex.apk_assets_zip(out / "game.apk")
        main_obb = out / "main.obb"
    else:
        raise SystemExit(f"input not found: {inp}")

    if not args.no_iap:
        gen_iap_header(main_obb, Path(args.iap_header), args.dry_run)
    return ex.finish()


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (zipfile.BadZipFile, RuntimeError, ValueError, KeyError) as e:
        print(f"error: {e}", file=sys.stderr)
        sys.exit(1)
