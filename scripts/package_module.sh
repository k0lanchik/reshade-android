#!/usr/bin/env bash
# Packages the flashable/installable Zygisk module zip.
# Usage: scripts/package_module.sh [native_build_dir] [output_zip]
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
NATIVE_BUILD="${1:-$ROOT/build-native}"
OUT_ZIP="${2:-$ROOT/build-module/ReShade-Android-Module-v1.0.1.zip}"
STAGE="$ROOT/build-module/stage"

# Resolve the output path to an absolute path before we cd into the staging dir.
mkdir -p "$(dirname "$OUT_ZIP")"
OUT_ZIP="$(cd "$(dirname "$OUT_ZIP")" && pwd)/$(basename "$OUT_ZIP")"

ZYGISK_SO="$NATIVE_BUILD/libzygisk_reshade.so"
if [ ! -f "$ZYGISK_SO" ]; then
    echo "[module] missing $ZYGISK_SO (build the zygisk_reshade target first)" >&2
    exit 1
fi

rm -rf "$STAGE"
mkdir -p "$STAGE/zygisk" "$STAGE/reshade" "$(dirname "$OUT_ZIP")"
cp "$ROOT/module/module.prop" "$STAGE/module.prop"
cp "$ROOT/module/customize.sh" "$STAGE/customize.sh"
cp "$ROOT/module/targets.conf" "$STAGE/targets.conf"
cp "$ROOT/module/reshade.ini" "$STAGE/reshade.ini"
cp "$ZYGISK_SO" "$STAGE/zygisk/arm64-v8a.so"
cp -R "$ROOT/shaders" "$STAGE/reshade/Shaders"
cp -R "$ROOT/textures" "$STAGE/reshade/Textures"
find "$STAGE/reshade" -type f \( -name '*.fx' -o -name '*.fxh' -o -name '*.png' -o -name '*.jpg' -o -name '*.jpeg' -o -name '*.dds' -o -name '*.bmp' \) -print | sort

python3 "$ROOT/scripts/pack_assets.py" "$ROOT/shaders" "$ROOT/textures" "$STAGE/reshade_assets.pack"

chmod 755 "$STAGE/customize.sh" "$STAGE/zygisk/arm64-v8a.so"
rm -f "$OUT_ZIP"
(
    cd "$STAGE"
    zip -q -r -9 "$OUT_ZIP" .
)
echo "[module] packaged $OUT_ZIP ($(stat -c%s "$OUT_ZIP") bytes)"
python3 - "$OUT_ZIP" <<'PY'
import sys, zipfile
z = zipfile.ZipFile(sys.argv[1])
names = z.namelist()
required = ["module.prop", "customize.sh", "targets.conf", "reshade_assets.pack",
            "zygisk/arm64-v8a.so", "reshade/Shaders/CAS.fx", "reshade/Textures/AreaTex.png"]
missing = [n for n in required if n not in names]
if missing:
    raise SystemExit("module zip missing: %s" % ", ".join(missing))
print("[module] verified %d entries" % len(names))
PY
