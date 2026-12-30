#!/usr/bin/env python3
"""Rebuild the candidate AppleKeyStoreState archive from source."""

import argparse
import importlib.util
import os
from pathlib import Path
import runpy
import shlex


DEVICE = Path(__file__).resolve().parents[2]
_PINNED_UNIXNU = DEVICE.parent / ".bk-cache/pinned-unixnu"
BASE = _PINNED_UNIXNU if _PINNED_UNIXNU.is_dir() else DEVICE.parent.parent / "UniXNU"
PACKAGE = DEVICE / "package"
FAIRPLAY = PACKAGE / "fairplay"
STATE = PACKAGE / "keystore/NativeKeyStoreEvents.cpp"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def load_core():
    path = DEVICE / "scripts/enuma-core-node-20261202.py"
    spec = importlib.util.spec_from_file_location("enuma_core_node", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def build(headers, output):
    core = load_core()
    output.mkdir()
    baseline = output / "base"
    core.ramblock(headers, baseline)
    lines = (baseline / "command.txt").read_text().splitlines()
    directory = shlex.split(lines[0])
    if len(lines) != 2 or len(directory) != 2 or directory[0] != "cd":
        raise ValueError("invalid generated compile command")
    command = shlex.split(lines[1])
    env = dict(os.environ)
    for name in ("CCC_OVERRIDE_OPTIONS", "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH",
                 "OBJC_INCLUDE_PATH", "SDKROOT", "IPHONEOS_DEPLOYMENT_TARGET",
                 "MACOSX_DEPLOYMENT_TARGET"):
        env.pop(name, None)
    env["LC_ALL"] = "C"
    for source, name in ((STATE, "NativeKeyStoreEvents"), (PACKAGE / "EnumaKeyStoreProbe.cpp",
                                                            "EnumaKeyStoreProbe")):
        obj = output / (name + ".o")
        argv = list(command)
        argv[argv.index("-xc++") + 1] = str(source)
        argv[argv.index("-o") + 1] = str(obj)
        argv[argv.index("-MF") + 1] = str(obj.with_suffix(".d"))
        argv.extend(("-I", str(PACKAGE), "-I", str(PACKAGE / "keystore")))
        core.run(argv, cwd=directory[1], env=env)
    fairplay = FAIRPLAY / "hakios_fairplay.c"
    kdebug = load("enuma_kdebug_object", DEVICE / "profiles/enuma/kdebug-object.py")
    cwd, argv = kdebug.command(output / "ramblock-work/headers", fairplay,
                               output / "hakios_fairplay.o")
    argv.extend(("-I", str(FAIRPLAY), "-I", str(PACKAGE / "compat")))
    core.run(argv, cwd=cwd, env=env)
    hwaes_src = FAIRPLAY / "HakiosAesArm64.S"
    hwaes_obj = output / "HakiosAesArm64.o"
    hwaes_argv = [
        "/opt/unixnu-linux/CommandLineTools/usr/bin/clang",
        "-target", "arm64-apple-ios17.0",
        "-x", "assembler-with-cpp",
        "-march=armv8.2-a+crypto",
        "-c", str(hwaes_src),
        "-o", str(hwaes_obj),
    ]
    core.run(hwaes_argv, cwd=cwd, env=env)
    pkb_src = PACKAGE / "keystore/EnumaPasscodeCore.c"
    pkb_obj = output / "EnumaPasscodeCore.o"
    pkb_cwd, pkb_argv = kdebug.command(output / "ramblock-work/headers", pkb_src, pkb_obj)
    pkb_argv.extend(("-I", str(PACKAGE / "keystore"), "-I", str(PACKAGE / "compat")))
    core.run(pkb_argv, cwd=pkb_cwd, env=env)
    state = output / "NativeKeyStoreEvents.o"
    late = output / "NativeKeyStoreEvents.late.o"
    helper = runpy.run_path(str(DEVICE / "scripts/build-enuma-r11-keystore.py"))
    if helper["init_sections"](state) != {"__DATA": 8}:
        raise ValueError("unexpected keystore initializer section")
    core.run(["/usr/bin/llvm-objcopy", "--remove-section=__DATA,__mod_init_func", state, late],
             env=env)
    if helper["init_sections"](late):
        raise ValueError("keystore initializer section was not removed")
    helper["export_initializer"](late)
    core.run([core.AR, "rcsD", output / "libAppleKeyStoreState.a",
              late, output / "EnumaKeyStoreProbe.o", output / "hakios_fairplay.o",
              hwaes_obj, output / "EnumaPasscodeCore.o"], env=env)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--headers", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    build(args.headers.resolve(), args.output.resolve())


if __name__ == "__main__":
    main()
