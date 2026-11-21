#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")"

temporary_dir="$(mktemp -d)"
trap 'rm -f "$temporary_dir/engine.tar.gz" "$temporary_dir/freedoom.zip" "$temporary_dir/doom19s.zip"; rmdir "$temporary_dir"' EXIT

if [[ "${1:-}" == --shareware ]]; then
    curl -fLSs --retry 2 -o "$temporary_dir/doom19s.zip" \
        https://www.gamers.org/pub/idgames/idstuff/doom/doom19s.zip
    sha256sum --check <<EOF
cacf0142b31ca1af00796b4a0339e07992ac5f21bc3f81e7532fe1b5e1b486e6  $temporary_dir/doom19s.zip
EOF
    mkdir -p data
    python3 - "$temporary_dir/doom19s.zip" <<'PY'
import io
import sys
from pathlib import Path
from zipfile import ZipFile

with ZipFile(sys.argv[1]) as archive:
    installer = archive.read("DOOMS_19.1") + archive.read("DOOMS_19.2")
with ZipFile(io.BytesIO(installer)) as archive:
    wad = archive.read("DOOM1.WAD")

target = Path("data/doom1.wad")
if target.exists():
    if target.read_bytes() != wad:
        sys.exit(f"{target} already contains a different WAD.")
else:
    with target.open("xb") as output:
        output.write(wad)
PY
    exit
fi

engine_rev=e257a09527062bfb986b6e5e0780839b6cbd5b71
freedoom_version=0.13.0
curl -fLSs --retry 2 -o "$temporary_dir/engine.tar.gz" \
    "https://codeload.github.com/ozkl/doomgeneric/tar.gz/$engine_rev"
curl -fLSs --retry 2 -o "$temporary_dir/freedoom.zip" \
    "https://github.com/freedoom/freedoom/releases/download/v$freedoom_version/freedoom-$freedoom_version.zip"
sha256sum --check <<EOF
26f8f60daa6c6e4d3c01e5eac9fb700d592dede803d13ac848154ff356b2a2e7  $temporary_dir/engine.tar.gz
3f9b264f3e3ce503b4fb7f6bdcb1f419d93c7b546f4df3e874dd878db9688f59  $temporary_dir/freedoom.zip
EOF

mkdir -p vendor data
tar -xzf "$temporary_dir/engine.tar.gz" --strip-components=1 -C vendor
patch --batch --forward -p1 -d vendor -i "$PWD/patches/doomgeneric-renderer.patch"
python3 - "$temporary_dir/freedoom.zip" "$freedoom_version" <<'PY'
import sys
from pathlib import Path
from zipfile import ZipFile

with ZipFile(sys.argv[1]) as archive:
    directory = f"freedoom-{sys.argv[2]}"
    for source, destination in (
        ("freedoom1.wad", "freedoom1.wad"),
        ("COPYING.txt", "freedoom-LICENSE.txt"),
    ):
        Path("data", destination).write_bytes(archive.read(f"{directory}/{source}"))
PY
