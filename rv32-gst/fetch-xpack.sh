#!/usr/bin/env bash
set -euo pipefail

if [[ $(uname -s) != Linux || $(uname -m) != x86_64 ]]; then
    echo 'This download is for Linux x86_64. Install an RV32IM/newlib-nano toolchain and pass the GCC executable to rv32-gst/guest/build_guest.py with --cc.' >&2
    exit 1
fi

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)
parent="$root/build/toolchains"
target="$parent/xpack-riscv-15.2.0-1"
mkdir -p "$parent"

if [[ ! -x "$target/bin/riscv-none-elf-gcc" ]]; then
    temporary=$(mktemp -d "$parent/.xpack.XXXXXX")
    trap 'rm -rf -- "$temporary"' EXIT
    url=https://github.com/xpack-dev-tools/riscv-none-elf-gcc-xpack/releases/download/v15.2.0-1/xpack-riscv-none-elf-gcc-15.2.0-1-linux-x64.tar.gz
    digest=aaaa8060c914851a3e5ee1ba82cc3d6f80972f90638a05c6e823a37557a33758
    curl -fL --retry 2 --connect-timeout 15 -o "$temporary/toolchain.tar.gz" "$url"
    printf '%s  %s\n' "$digest" "$temporary/toolchain.tar.gz" | sha256sum -c -
    mkdir "$temporary/toolchain"
    tar -xzf "$temporary/toolchain.tar.gz" --strip-components=1 -C "$temporary/toolchain"
    test -x "$temporary/toolchain/bin/riscv-none-elf-gcc"
    mv -T -- "$temporary/toolchain" "$target"
fi

"$target/bin/riscv-none-elf-gcc" --version | sed -n '1p'
printf 'Toolchain prefix: %s/bin/riscv-none-elf-\n' "$target"
