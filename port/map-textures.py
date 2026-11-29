#!/usr/bin/env python3
"""Convert PCSX2 replacements using original dumps from both renderers."""

import argparse
from collections import defaultdict
import csv
import hashlib
import re
from pathlib import Path
from shutil import copyfile

from PIL import Image


def png_files(folder):
    return sorted(path for path in folder.rglob("*") if path.is_file() and path.suffix.lower() == ".png")


def fingerprint(path):
    # Ignore RGB data hidden by fully transparent pixels and tolerate differing
    # alpha scales in the dumpers. Preserve visible RGB and the transparency mask.
    with Image.open(path) as source:
        rgba = source.convert("RGBA")
        mask = rgba.getchannel("A").point([0] + [255] * 255)
        visible = Image.composite(rgba.convert("RGB"), Image.new("RGB", rgba.size), mask)
        digest = hashlib.sha256(visible.tobytes() + mask.tobytes()).digest()
        return rgba.size, digest


def pcsx2_hashes(stem):
    # The trailing field describes TEX0. Keep the texture hash, palette hash
    # and any region identifier when matching dumps made with other TEX0 values.
    match = re.fullmatch(r"([0-9a-f]{16}(?:-[0-9a-f]{16})?(?:-r[0-9a-f]+)?)-[0-9a-f]{8}", stem.lower())
    return match[1] if match else None


def native_textures(index):
    by_pixels = defaultdict(set)
    dimensions = set()
    with index.open(encoding="utf-8") as source:
        rows = csv.reader((row for row in source if not row.startswith("#")), delimiter="\t")
        for key, width, height, _, _, relative in rows:
            path = index.parent / relative
            if not path.is_file():
                continue
            pixels = fingerprint(path)
            if pixels[0] != (int(width), int(height)):
                continue
            dimensions.add(pixels[0])
            by_pixels[pixels].add(key)
    return by_pixels, dimensions


def convert(pack, pcsx2_dumps, native_indexes, output):
    replacements = png_files(pack)
    original_files = defaultdict(list)
    originals_by_hash = defaultdict(list)
    for path in (path for folder in pcsx2_dumps for path in png_files(folder)):
        original_files[path.stem.lower()].append(path)
        hashes = pcsx2_hashes(path.stem)
        if hashes:
            originals_by_hash[hashes].append(path)

    by_pixels = defaultdict(set)
    dimensions = set()
    for index in native_indexes:
        textures, sizes = native_textures(index)
        dimensions.update(sizes)
        for pixels, keys in textures.items():
            by_pixels[pixels].update(keys)
    candidates = defaultdict(set)
    statuses = {}
    for replacement in replacements:
        originals = original_files[replacement.stem.lower()] or originals_by_hash[pcsx2_hashes(replacement.stem)]
        if not originals:
            statuses[replacement] = "missing PCSX2 original"
            continue
        with Image.open(replacement) as image:
            size = image.size
        keys = set()
        has_supported_size = False
        for original in originals:
            with Image.open(original) as image:
                w, h = image.size
            if not any(size == (w * scale, h * scale) for scale in (1, 2, 4, 8)):
                continue
            has_supported_size = True
            if (w, h) in dimensions:
                keys.update((key, w, h) for key in by_pixels.get(fingerprint(original), ()))
        if not keys:
            statuses[replacement] = "no native pixel match" if has_supported_size else "unsupported replacement dimensions"
        for key, w, h in keys:
            candidates[key, w, h].add(replacement)

    output.mkdir(parents=True, exist_ok=False)
    mapped = defaultdict(list)
    with (output / "textures_index.tsv").open("w", encoding="utf-8", newline="") as manifest:
        writer = csv.writer(manifest, delimiter="\t", lineterminator="\n")
        writer.writerow(["# key_hex", "width", "height", "mtime_ns", "size_bytes", "rel_path"])
        for (key, w, h), choices in sorted(candidates.items()):
            if len(choices) != 1:
                for path in choices:
                    statuses[path] = "conflicting replacements"
                continue
            path = next(iter(choices))
            target = output / f"{key}.png"
            copyfile(path, target)
            # Zero baseline metadata marks the file as a replacement on every host.
            writer.writerow([key, w, h, 0, 0, target.name])
            mapped[path].append(key)
    with (output / "mapping-report.tsv").open("w", encoding="utf-8", newline="") as report:
        writer = csv.writer(report, delimiter="\t", lineterminator="\n")
        writer.writerow(["replacement", "status", "native_keys"])
        for path in replacements:
            status = statuses.get(path, "mapped")
            if mapped[path] and status == "conflicting replacements":
                status = "mapped with conflicts"
            writer.writerow([path.relative_to(pack), status, ",".join(mapped[path])])
    count = sum(bool(keys) for keys in mapped.values())
    print(f"Mapped {count}/{len(replacements)} PNGs to {sum(map(len, mapped.values()))} native keys. See {output / 'mapping-report.tsv'}.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("pack", type=Path, help="PCSX2 replacement PNG folder")
    parser.add_argument("pcsx2_dumps", type=Path, help="original PCSX2 texture dump folder")
    parser.add_argument("--extra-pcsx2-dumps", action="append", default=[], type=Path, help="additional original dump folder (repeatable)")
    parser.add_argument("native_indexes", nargs="+", type=Path, help="one or more native textures_index.tsv files")
    parser.add_argument("output", type=Path, help="new directory for the native pack and mapping report")
    args = parser.parse_args()
    original_folders = [args.pcsx2_dumps, *args.extra_pcsx2_dumps]
    for folder in (args.pack, *original_folders):
        if not folder.is_dir():
            parser.error(f"directory does not exist: {folder}")
    for index in args.native_indexes:
        if not index.is_file():
            parser.error(f"native index does not exist: {index}")
    if args.output.exists():
        parser.error(f"output already exists: {args.output}")
    convert(args.pack, original_folders, args.native_indexes, args.output)


if __name__ == "__main__":
    main()
