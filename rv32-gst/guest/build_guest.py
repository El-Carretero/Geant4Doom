#!/usr/bin/env python3
"""Build the existing sysprog21 Doom port against G4Fun's narrow guest ABI."""

import argparse
import hashlib
import json
from pathlib import Path
import re
from shutil import copytree, ignore_patterns
import subprocess


EXPECTED_COMMIT = "81ccabe737686ba0841572e10c5b52ca4ed7fc4d"
PORT = Path(__file__).resolve().parent


def edit_video(path):
    source = path.read_text(encoding="utf-8")
    source = source.replace('#include "doomdef.h"',
                            '#include "doomdef.h"\n#include "doomstat.h"\n#include "g4_guest_abi.h"', 1)
    source, count = re.subn(
        r'\tregister int a0 __asm__\("a0"\) = \(uintptr_t\) buffer;.*?'
        r': "\+r"\(a0\) : "r"\(a1\), "r"\(a2\), "r"\(a7\)\);',
        '\tg4_host(G4_PRESENT, (uintptr_t)buffer, SCREENWIDTH, SCREENHEIGHT, gametic);',
        source, flags=re.DOTALL,
    )
    if count != 2:
        raise RuntimeError(f"Expected two framebuffer hooks, found {count}")
    path.write_text(source, encoding="utf-8")


def mute_audio(path):
    source = path.read_text(encoding="utf-8")
    source, calls = re.subn(r'(?m)^\s*__asm__ volatile\("ecall"[^\n]*\);\n', "\n", source)
    if calls != 6:
        raise RuntimeError(f"Expected six upstream audio calls, found {calls}")
    source = re.sub(r'(?m)^\s*register int a[0-7] __asm__[^\n]*;\n', "\n", source)
    source = re.sub(r'(?m)^\s*int request_type = \w+;\n', "\n", source)
    path.write_text(source, encoding="utf-8")


def edit_startup(path):
    source = path.read_text(encoding="utf-8")
    source, count = re.subn(
        r"(?m)^    autostart\s*=\s*(?:true|false);[^\n]*$",
        """    autostart    = !M_CheckParm("-title");

    const int warp = M_CheckParm("-warp");
    const int difficulty = M_CheckParm("-skill");
    nomonsters = M_CheckParm("-nomonsters") != 0;
    if (warp) {
        if (warp + 2 >= myargc)
            I_Error("-warp needs episode and map");
        startepisode = atoi(myargv[warp + 1]);
        startmap = atoi(myargv[warp + 2]);
        if (startepisode != 1 || startmap < 1 || startmap > 9)
            I_Error("The shareware guest needs episode 1 and map 1 through 9");
        autostart = true;
    }
    if (difficulty) {
        if (difficulty + 1 >= myargc)
            I_Error("-skill needs a value from 1 to 5");
        const int skill = atoi(myargv[difficulty + 1]);
        if (skill < 1 || skill > 5)
            I_Error("-skill must be from 1 to 5");
        startskill = skill - 1;
    }""", source, count=1,
    )
    if count != 1:
        raise RuntimeError("Could not locate the port's startup options")
    demo_hook = "    if ( gameaction != ga_loadgame )"
    if source.count(demo_hook) != 1:
        raise RuntimeError("Could not locate the demo startup hook")
    source = source.replace(demo_hook, """    const int timed_demo = M_CheckParm("-timedemo");
    const int play_demo = M_CheckParm("-playdemo");
    if (timed_demo || play_demo) {
        const int demo_option = timed_demo ? timed_demo : play_demo;
        if (demo_option + 1 >= myargc)
            I_Error("A built-in demo lump name is required");
        if (timed_demo)
            G_TimeDemo(myargv[demo_option + 1]);
        else {
            singledemo = true;
            G_DeferedPlayDemo(myargv[demo_option + 1]);
        }
    }
    else if ( gameaction != ga_loadgame )""", 1)
    path.write_text(source, encoding="utf-8")


def build(checkout, compiler, work, zone_mib):
    commit = subprocess.check_output(
        ["git", "-C", str(checkout), "rev-parse", "HEAD"], text=True
    ).strip()
    if commit != EXPECTED_COMMIT:
        raise ValueError(f"Use the verified sysprog21/doom_riscv checkout {EXPECTED_COMMIT}; got {commit}")
    source = work / "source"
    if source.exists():
        raise FileExistsError(f"Choose a fresh output directory: {source} exists")
    work.mkdir(parents=True, exist_ok=True)
    copytree(checkout / "src", source, ignore=ignore_patterns("*.elf", "*.o", "*.bin", "*.hex"))
    riscv = source / "riscv"
    edit_startup(riscv / "d_main.c")
    edit_video(riscv / "i_video.c")
    mute_audio(riscv / "i_sound.c")
    make_sources = (source / "sources.mk").read_text(encoding="utf-8").split("\n\n", 1)[0]
    engine = [source / f for f in re.findall(r"\b\w+\.c\b", make_sources)
              if f not in ("d_main.c", "s_sound.c")]
    platform = [riscv / filename for filename in
                ("d_main.c", "i_net.c", "i_sound.c", "i_video.c", "s_sound.c", "console.c")]
    options = [
        "-Wall", "-O3", "-march=rv32im", "-mabi=ilp32", "-ffreestanding", "-flto",
        "-fomit-frame-pointer", "-ffunction-sections", "-fdata-sections", "--specs=nano.specs",
        "-DSCREENWIDTH=320", "-DSCREENHEIGHT=200", f"-DG4_DOOM_ZONE_MIB={zone_mib}",
        "-Wl,-Bstatic,--strip-debug,--gc-sections",
    ]
    target = work / "doom-rv32.elf"
    subprocess.run(
        [str(compiler), *options, "-I", str(source), "-I", str(PORT), "-o", str(target),
         *map(str, engine + platform + [PORT / "g4_guest.c", PORT / "g4_platform.c"])],
        cwd=riscv, check=True,
    )
    version = subprocess.check_output([str(compiler), "--version"], text=True).splitlines()[0]
    provenance = {
        "project": "https://github.com/sysprog21/doom_riscv",
        "upstream_commit": commit,
        "compiler": version,
        "compiler_options": options,
        "elf_sha256": hashlib.sha256(target.read_bytes()).hexdigest(),
        "asset_policy": "Requires a separate local shareware DOOM1.WAD.",
    }
    (work / "build-info.json").write_text(json.dumps(provenance, indent=2) + "\n", encoding="utf-8")
    print(target, flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--cc", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--zone-mib", type=int, default=6)
    args = parser.parse_args()
    if not 2 <= args.zone_mib <= 12:
        parser.error("the guest's fixed heap supports 2 to 12 MiB zone")
    build(args.source.resolve(), args.cc.resolve(), args.work.resolve(), args.zone_mib)


if __name__ == "__main__":
    main()
