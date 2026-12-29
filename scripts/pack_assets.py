#!/usr/bin/env python3
"""Builds reshade_assets.pack: the tiny uncompressed archive consumed by the
Zygisk module to stage shaders/textures into an injected game's private files
directory (no storage permission required).

Format (little-endian):
  char   magic[8] = b"RSHAPK1\\0"
  uint32 entry_count
  repeat:
    uint16 path_len
    char   path[path_len]  (e.g. "Shaders/Bloom.fx")
    uint32 data_len
    uint8  data[data_len]
"""
import os
import struct
import sys


def main() -> int:
    if len(sys.argv) != 4:
        print(f"usage: {sys.argv[0]} <shaders_dir> <textures_dir> <out.pack>", file=sys.stderr)
        return 2
    shaders_dir, textures_dir, out_path = sys.argv[1:4]
    entries = []
    for kind, src_dir, dst_dir in (
        ("Shaders", shaders_dir, "Shaders"),
        ("Textures", textures_dir, "Textures"),
    ):
        if not os.path.isdir(src_dir):
            print(f"[pack-assets] missing directory: {src_dir}", file=sys.stderr)
            return 1
        for name in sorted(os.listdir(src_dir)):
            full = os.path.join(src_dir, name)
            if not os.path.isfile(full):
                continue
            if kind == "Shaders" and not name.lower().endswith((".fx", ".fxh", ".hlsl", ".glsl")):
                continue
            if kind == "Textures" and not name.lower().endswith((".png", ".jpg", ".jpeg", ".dds", ".bmp")):
                continue
            with open(full, "rb") as f:
                data = f.read()
            rel = f"{dst_dir}/{name}"
            if len(rel.encode("utf-8")) > 1024:
                raise ValueError(f"path too long: {rel}")
            entries.append((rel.encode("utf-8"), data))

    os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
    with open(out_path, "wb") as f:
        f.write(b"RSHAPK1\0")
        f.write(struct.pack("<I", len(entries)))
        for rel, data in entries:
            f.write(struct.pack("<H", len(rel)))
            f.write(rel)
            f.write(struct.pack("<I", len(data)))
            f.write(data)
    total = sum(len(data) for _, data in entries)
    print(f"[pack-assets] wrote {out_path}: {len(entries)} files, {total} bytes payload")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
