#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -eo pipefail
project_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
geant4_prefix="${GEANT4_PREFIX:-$HOME/physics/geant4-root}"

# The lab installation uses a standalone Geant4 and Qt prefix.
if [[ -d "$geant4_prefix/lib" ]]; then
    export LD_LIBRARY_PATH="$geant4_prefix/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
fi
if [[ -f "$geant4_prefix/bin/geant4.sh" && ! -d "$geant4_prefix/conda-meta" ]]; then
    source "$geant4_prefix/bin/geant4.sh"
fi
if [[ -d "$geant4_prefix/share/Geant4/data" ]]; then
    export GEANT4_DATA_DIR="${GEANT4_DATA_DIR:-$geant4_prefix/share/Geant4/data}"
fi
if [[ -z "${G4ENSDFSTATEDATA:-}" && -n "${GEANT4_DATA_DIR:-}" ]]; then
    for dataset in "$GEANT4_DATA_DIR"/{G4ENSDFSTATE,ENSDFSTATE}*; do
        if [[ -r "$dataset/ENSDFSTATE.dat" ]]; then
            export G4ENSDFSTATEDATA="$dataset"
            break
        fi
    done
fi
if [[ -n "${CHROME_REMOTE_DESKTOP_SESSION:-}" ]]; then
    export QT_QPA_PLATFORM="${QT_QPA_PLATFORM:-xcb}"
fi

config_dir="${XDG_CONFIG_HOME:-$HOME/.config}/g4-doom"
if [[ "${1:-}" == --freedoom ]]; then
    shift
    set -- -iwad "$project_dir/data/freedoom1.wad" -warp 1 1 -skill 2 "$@"
elif [[ $# -eq 0 ]]; then
    iwad="$project_dir/data/freedoom1.wad"
    if [[ -f "$project_dir/data/doom1.wad" ]]; then
        iwad="$project_dir/data/doom1.wad"
        config_dir="$config_dir/shareware"
    fi
    set -- -iwad "$iwad" -warp 1 1 -skill 2
fi
mkdir -p "$config_dir"
cd "$config_dir"
exec "$project_dir/build/g4-doom" -config "$config_dir/doom.cfg" -nosound "$@"
