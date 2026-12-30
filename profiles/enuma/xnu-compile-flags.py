#!/usr/bin/env python3
"""Generate normalized XNU compile-flag records for decoupled board/driver nodes."""

import argparse
import hashlib
import importlib.util
import io
import json
import os
from pathlib import Path
import subprocess
import tarfile


DEVICE = Path(__file__).resolve().parents[2]
TOOL = Path("/opt/unixnu-linux")
XNU_OBJECTS_SCRIPT = DEVICE / "profiles/enuma/xnu-objects.py"
TARGETS = (
    ("iokit", "iokit/DEVELOPMENT/IOPlatformExpert.cpo", "IOPlatformExpert.cpo"),
    ("bsd", "bsd/DEVELOPMENT/kern_exec.o", "kern_exec.o"),
    ("bsd", "bsd/DEVELOPMENT/vfs_conf.o", "vfs_conf.o"),
    ("bsd", "bsd/DEVELOPMENT/bsd_init.o", "bsd_init.o"),
)
TARGET_NAMES = tuple(rel for _, rel, _ in TARGETS)


def _load_module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def _sha256_bytes(data):
    return hashlib.sha256(data).hexdigest()


def _dry_run_shim_source(clang):
    return f"""#!/usr/bin/env python3
import json
import os
from pathlib import Path
import sys

CLANG = {clang!r}
VALUE_FLAGS = frozenset({{
    "-o", "-target", "-arch", "-x", "-I", "-isysroot", "-isystem",
    "-iquote", "-idirafter", "-include", "-imacros", "-iprefix",
    "-iwithprefix", "-iwithprefixbefore", "-F", "-L", "-l", "-D", "-U",
    "-MF", "-MT", "-MQ", "-mllvm", "-Xclang", "-Xassembler",
    "-Xpreprocessor", "-Xlinker", "-Wl", "-Wa", "-Wp", "-framework",
    "-weak_framework", "-serialize-diagnostics", "-dependency-file",
    "--param", "-aux-info", "-B",
}})
SOURCE_EXTS = (".c", ".cc", ".cpp", ".cxx", ".c++", ".m", ".mm", ".s", ".S", ".i", ".ii")

def main():
    orig_args = sys.argv[1:]
    mj_path = None
    out_path = None
    mf_path = None
    filtered = []
    i = 0
    while i < len(orig_args):
        arg = orig_args[i]
        if arg == "-MJ" and i + 1 < len(orig_args):
            mj_path = orig_args[i + 1]
            i += 2
            continue
        if arg.startswith("-MJ"):
            mj_path = arg[3:]
            i += 1
            continue
        if arg == "-o" and i + 1 < len(orig_args):
            out_path = orig_args[i + 1]
        elif arg.startswith("-o") and len(arg) > 2:
            out_path = arg[2:]
        if arg == "-MF" and i + 1 < len(orig_args):
            mf_path = orig_args[i + 1]
        filtered.append(arg)
        i += 1

    positional = []
    after_dd = False
    i = 0
    while i < len(filtered):
        arg = filtered[i]
        if after_dd:
            positional.append(arg)
            i += 1
            continue
        if arg == "--":
            after_dd = True
            i += 1
            continue
        if arg in VALUE_FLAGS and i + 1 < len(filtered):
            i += 2
            continue
        if arg.startswith("-"):
            i += 1
            continue
        positional.append(arg)
        i += 1
    src = ""
    for candidate in reversed(positional):
        if candidate.endswith(SOURCE_EXTS):
            src = candidate
            break
    if not src and positional:
        src = positional[-1]

    if out_path:
        p = Path(out_path)
        p.parent.mkdir(parents=True, exist_ok=True)
        p.touch()
    if mf_path:
        p = Path(mf_path)
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text("", encoding="utf-8")
    if mj_path:
        p = Path(mj_path)
        p.parent.mkdir(parents=True, exist_ok=True)
        record = {{
            "directory": os.getcwd(),
            "file": src,
            "output": out_path or "",
            "arguments": [CLANG, *filtered],
        }}
        p.write_text(json.dumps(record) + "\\n", encoding="utf-8")

if __name__ == "__main__":
    main()
"""


def _normalize_args(args):
    """Strip output/depfile/MJ metadata flags so compiler flags compare strictly."""
    out = []
    i = 0
    while i < len(args):
        arg = args[i]
        if arg in ("-MJ", "-MF", "-MT", "-MQ"):
            i += 2
            continue
        if arg.startswith(("-MJ", "-MF", "-MT", "-MQ")):
            i += 1
            continue
        out.append(arg)
        i += 1
    return out


def verify_compile_flags_match(xnu_archive, flags_archive, targets=TARGET_NAMES):
    """Fail-closed check ensuring decoupled compile-flags match real xnu-objects records."""
    with tarfile.open(xnu_archive, "r:") as xnu_tar, tarfile.open(flags_archive, "r:") as flags_tar:
        for rel in targets:
            member_name = f"compile-records/{rel}.json"
            xnu_raw = xnu_tar.extractfile(member_name).read().decode("utf-8").strip().rstrip(",")
            flg_raw = flags_tar.extractfile(member_name).read().decode("utf-8").strip().rstrip(",")
            xnu_rec = json.loads(xnu_raw)
            flg_rec = json.loads(flg_raw)
            if xnu_rec.get("directory") != flg_rec.get("directory"):
                raise ValueError(
                    f"compile-flags drift ({rel}): directory {flg_rec.get('directory')!r} "
                    f"!= {xnu_rec.get('directory')!r}"
                )
            if xnu_rec.get("file") != flg_rec.get("file"):
                raise ValueError(
                    f"compile-flags drift ({rel}): file {flg_rec.get('file')!r} "
                    f"!= {xnu_rec.get('file')!r}"
                )
            xnu_args = _normalize_args(xnu_rec.get("arguments", []))
            flg_args = _normalize_args(flg_rec.get("arguments", []))
            if xnu_args != flg_args:
                raise ValueError(
                    f"compile-flags drift ({rel}): compiler arguments differ between "
                    f"xnu-compile-flags and real xnu-objects build"
                )


def verify_flags_manifest(archive_path, manifest_path):
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    if manifest.get("scope") != "xnu-compile-flags":
        raise ValueError("unexpected xnu-compile-flags manifest scope")
    expected = {entry["path"]: entry["sha256"] for entry in manifest["records"]}
    with tarfile.open(archive_path, "r:") as archive:
        seen = {}
        for member in archive:
            if not member.isfile() or member.name in seen:
                raise ValueError(f"invalid xnu-compile-flags member: {member.name}")
            seen[member.name] = _sha256_bytes(archive.extractfile(member).read())
    if seen != expected:
        raise ValueError("xnu-compile-flags archive differs from manifest")


def _component_make_args(tree, xnu_mod):
    """Return KEY=VALUE make args suitable for component-level Makefile invocation."""
    return [arg for arg in xnu_mod.make_arguments(tree) if "=" in arg]


def build(output):
    output.mkdir(parents=True, exist_ok=True)
    work = output / "work"
    work.mkdir()
    xnu_mod = _load_module("enuma_xnu_objects_for_flags", XNU_OBJECTS_SCRIPT)
    env = xnu_mod.build_environment(work)
    os.environ.clear()
    os.environ.update(env)

    regen = _load_module("enuma_header_regen_for_flags", xnu_mod.REGEN)
    regen.ROOT = work
    regen.TREE = work / "tree"
    regen.XNU = regen.TREE / ".cache/xnu-work"
    regen.SDK = regen.TREE / ".cache/fakeroot"
    regen.OLD = DEVICE / "inputs/enuma-core-ext"
    regen.prepare(headers_only=True)
    regen.generate()

    objroot = regen.TREE / "build/xnu/ios-obj"
    objpath = objroot / "DEVELOPMENT_ARM64_BCM2837"
    clang = f"{TOOL}/llvm/bin/clang"
    shim = regen.TREE / ".cache/dry-run-cross-clang"
    shim.parent.mkdir(parents=True, exist_ok=True)
    shim.write_text(_dry_run_shim_source(clang), encoding="utf-8")
    shim.chmod(0o755)

    for part in ("iokit", "bsd", "osfmk"):
        dest = objpath / part / "DEVELOPMENT"
        dest.mkdir(parents=True, exist_ok=True)
        conf_env = dict(
            os.environ,
            OBJROOT=str(objroot),
            SRCROOT=str(regen.XNU),
            SOURCE=str(regen.XNU / part / "conf"),
        )
        subprocess.run(
            [
                str(regen.XNU / "SETUP/config/doconf"),
                "-c", "-cpu", "arm64", "-soc", "bcm2837",
                "-platform", "iPhoneOS", "-d", str(dest),
                "-s", str(regen.XNU / part / "conf"),
                "-m", str(regen.XNU / "config"), "DEVELOPMENT",
            ],
            env=conf_env,
            check=True,
        )

    core_headers = _load_module("enuma_core_headers_for_flags", DEVICE / "scripts/enuma_core_headers.py")
    core_headers.generate_mig_headers(regen, objroot)

    base_env = xnu_mod.make_environment(regen.TREE)
    base_env["CROSS_CLANG"] = clang
    make_kv = _component_make_args(regen.TREE, xnu_mod)
    by_part = {}
    for part, _, target in TARGETS:
        by_part.setdefault(part, []).append(target)

    for part, part_targets in by_part.items():
        dest = objpath / part / "DEVELOPMENT"
        part_env = dict(
            base_env,
            SOURCE=f"{regen.XNU}/{part}/",
            RELATIVE_SOURCE_PATH=f"./{part}",
            TARGET=str(dest),
        )
        subprocess.run(
            ["/usr/bin/make", "-j4", "-f", str(dest / "Makefile"), *make_kv, *part_targets],
            cwd=dest,
            env=part_env,
            check=True,
        )

    path_map = ((regen.TREE, "/__enuma_build__"), (TOOL, "/__enuma_toolchain__"))
    records_manifest = []
    archive_path = output / "compile-flags.tar"
    with tarfile.open(archive_path, "w") as archive:
        for _, rel, _ in TARGETS:
            rec_path = objpath / f"{rel}.json"
            if not rec_path.is_file():
                raise ValueError(f"missing compile record: {rec_path}")
            text = rec_path.read_text(encoding="utf-8")
            data = xnu_mod.logical_text(text, path_map).encode("utf-8")
            arcname = f"compile-records/{rel}.json"
            info = tarfile.TarInfo(name=arcname)
            info.size = len(data)
            info.mode = 0o644
            info.uid = info.gid = info.mtime = 0
            info.uname = info.gname = ""
            archive.addfile(info, io.BytesIO(data))
            records_manifest.append({"path": arcname, "sha256": _sha256_bytes(data)})

    manifest = {
        "scope": "xnu-compile-flags",
        "records": records_manifest,
        "archive_sha256": _sha256_bytes(archive_path.read_bytes()),
    }
    (output / "compile-flags.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    build(args.output.resolve())


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, tarfile.TarError, subprocess.SubprocessError) as exc:
        raise SystemExit(str(exc))
