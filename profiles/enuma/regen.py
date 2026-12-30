#!/usr/bin/env python3
# wh1stl3/UniXNU-enuma local experiment, docs/build-headers-regen-20261202.md at e471cff66fc3bcc0c2d66ec5cf4e029430a90e29; license not specified.
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import time

ROOT = Path(__file__).resolve().parent
_PINNED_UNIXNU = Path("/mnt/d/Code/PortingiOS/enuma/.bk-cache/pinned-unixnu")
BASE = _PINNED_UNIXNU if _PINNED_UNIXNU.is_dir() else Path("/mnt/d/Code/PortingiOS/UniXNU")
DEVICE = Path("/mnt/d/Code/PortingiOS/enuma/UniXNU-enuma")
SOC = Path("/mnt/d/Code/PortingiOS/enuma/UniXNU-sm8250-common")
OLD = Path("/root/enuma-step10/UniXNU/out/enuma/ipados-17.7.11-21H461/enuma/tree")
OFFLINE = Path("/opt/unixnu-sources")
TREE = ROOT / "tree"
XNU = TREE / ".cache/xnu-work"
SDK = TREE / ".cache/fakeroot"

HEADER_OR_META_SUFFIXES = {
    ".h", ".hpp", ".hh", ".hxx", ".defs", ".mig", ".inc", ".inl", ".ipp",
    ".tcc", ".exports", ".config", ".master", ".def", ".modulemap",
}
PREPARED_SOURCE_TARGETS = ("bsd/kern/bsd_init.c", "iokit/Kernel/IOUserClient.cpp")


def parse_patch_touched_files(patch_path):
    """Return sorted relative paths touched by unified diff headers."""
    touched = set()
    for line in Path(patch_path).read_text(encoding="utf-8", errors="replace").splitlines():
        if not (line.startswith("+++ ") or line.startswith("--- ")):
            continue
        raw = line[4:].split("\t", 1)[0].strip()
        if not raw or raw == "/dev/null":
            continue
        if raw.startswith(("a/", "b/")):
            raw = raw[2:]
        touched.add(raw)
    return sorted(touched)


def is_header_or_meta_path(rel_path):
    """Return True if a relative XNU path is a header or build-metadata file."""
    rel = rel_path.replace("\\", "/")
    name = os.path.basename(rel)
    if rel.startswith(("config/", "makedefs/")):
        return True
    if name in ("Makefile", "files", "MASTER"):
        return True
    if name.startswith(("Makefile.", "MakeInc.", "files.", "MASTER.")):
        return True
    return Path(name).suffix.lower() in HEADER_OR_META_SUFFIXES


def classify_device_xnu_patches(device_dir=DEVICE):
    """Classify local device XNU patches from patches/xnu/{os-series,series}."""
    device_dir = Path(device_dir)
    all_patches = []
    header_patches = []
    prepared_patches = []
    targets = set(PREPARED_SOURCE_TARGETS)
    seen = set()
    for series_name in ("os-series", "series"):
        listing = device_dir / "patches/xnu" / series_name
        if not listing.is_file():
            continue
        for line in listing.read_text(encoding="utf-8").splitlines():
            line = line.strip()
            if not line or line.startswith("#") or line.startswith("component:"):
                continue
            rel = f"patches/xnu/{line}"
            if rel in seen:
                continue
            seen.add(rel)
            patch_path = device_dir / rel
            touched = parse_patch_touched_files(patch_path)
            all_patches.append(rel)
            if any(is_header_or_meta_path(p) for p in touched):
                header_patches.append(rel)
            if any(p in targets for p in touched):
                prepared_patches.append(rel)
    return {
        "all": all_patches,
        "headers": header_patches,
        "prepared_sources": prepared_patches,
    }


def run(args, **kwargs):
    print("+", " ".join(map(str, args)), flush=True)
    subprocess.run(list(map(str, args)), check=True, **kwargs)

def sha(data):
    return hashlib.sha256(data).hexdigest()

def prepare(headers_only=False):
    TREE.mkdir()
    shutil.copytree(BASE / "scripts", TREE / "scripts", ignore=shutil.ignore_patterns("__pycache__"))
    (TREE / ".cache").mkdir()
    (TREE / "build").mkdir()
    source = Path(os.environ.get("BK_SOURCE_TREE_XNU", str(OFFLINE / "xnu-b7545ced")))
    revision = "d8b80295118ef25ac3a784134bcf95cd8e88109f"
    if subprocess.check_output(["git", "-C", source, "rev-parse", "HEAD"], text=True).strip() != revision:
        raise ValueError("XNU source revision mismatch")
    run(["git", "clone", "--no-hardlinks", "--no-checkout", source, XNU])
    run(["git", "-C", XNU, "checkout", "--detach", revision])
    run(["/usr/bin/rsync", "-a", "--checksum", "--delete", "--exclude=/.git",
         str(source) + "/", str(XNU) + "/"])
    device_series = DEVICE / "patches/xnu/series"
    series = [BASE / "profiles/arch/arm64/patches/xnu/series", SOC / "patches/xnu/series",
              DEVICE / "patches/xnu/os-series", device_series]
    for source in series:
        for line in source.read_text().splitlines():
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            path = BASE / "kits/XnuPrelink" / line.split("/", 1)[1] if line.startswith("component:XnuPrelink/") else source.parent / line
            if headers_only and source == device_series and not line.startswith("component:"):
                meta_files = [p for p in parse_patch_touched_files(path) if is_header_or_meta_path(p)]
                if not meta_files:
                    continue
                run(["git", "-C", XNU, "apply", *(f"--include={f}" for f in meta_files), path.resolve()])
            else:
                run(["git", "-C", XNU, "apply", path.resolve()])
    cache = OLD / ".cache/sources"
    restore = [("xnu-driverkit-10063.121.3.json", "iokit/DriverKit", ""),
               ("xnu-driverkit-crypto-10063.121.3.json", "iokit/DriverKit/crypto", ""),
               ("xnu-trustcache-8796.101.5.json", "EXTERNAL_HEADERS/TrustCache", "")]
    count = 0
    for manifest, target, _ in restore:
        for entry in json.loads((cache / manifest).read_text()):
            name = entry["name"]
            if entry["type"] != "file" or not name.endswith(".h"):
                continue
            dest = XNU / target / name
            if dest.exists():
                continue
            data = (cache / "verified-git-blobs" / entry["sha"]).read_bytes()
            actual = hashlib.sha1(b"blob " + str(len(data)).encode() + b"\0" + data).hexdigest()
            if actual != entry["sha"]:
                raise ValueError(f"git blob mismatch: {name}")
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(data)
            count += 1
    print(f"restored {count} omitted source headers from git-blob-verified cache", flush=True)
    run(["python3", TREE / "scripts/linux/prepare-xnu.py", "source"], cwd=TREE)
    avail = OFFLINE / "AvailabilityVersions-6928d18a"
    if subprocess.check_output(["git", "-C", avail, "rev-parse", "HEAD"], text=True).strip() != "933f9360f1b70dfbda5548386a3d65e0358b4f7d":
        raise ValueError("AvailabilityVersions revision mismatch")
    run(["make", "-C", avail, "install", "-j8", f"OBJROOT={TREE}/build/availability",
         f"SYMROOT={TREE}/build/availability", f"DSTROOT={SDK}", "CMAKE=cmake", "NINJA=ninja"])

def generate():
    tool = Path("/opt/unixnu-linux")
    clt = tool / "CommandLineTools/usr"
    xct = tool / "XcodeDefault.xctoolchain/usr"
    env = dict(os.environ, PATH=f"{clt}/bin:{tool}/bin:" + os.environ["PATH"], LC_ALL="C",
               CLT_PREFIX=str(clt), XCTOOLCHAIN_PREFIX=str(xct), XNU_TOOLCHAIN_BIN=f"{clt}/bin {xct}/bin",
               UNIXNU_SDKROOT=str(SDK), UNIXNU_SDK_VERSION="17.0",
               UNIXNU_PLATFORM_PATH=f"{SDK}/Platforms/iPhoneOS.platform",
               CROSS_CLANG=f"{tool}/llvm/bin/clang", DARWIN_TRIPLE="arm64-apple-ios17.0",
               CROSS_EXTRA_FLAGS="-mllvm -disable-atexit-based-global-dtor-lowering",
               CCC_OVERRIDE_OPTIONS="# +-Wno-missing-designated-field-initializers +-Wno-unused-but-set-global",
               PLATFORM="iPhoneOS", HOST_CC=f"{clt}/bin/xnu-host-cc", MIGCOM=f"{clt}/libexec/migcom",
               XNU_AVAILABILITY_PL=f"{SDK}/usr/local/libexec/availability.pl", KERNEL_SDKROOT=str(SDK))
    for source, dest in [("libplatform-0f31118b/include", "usr/local/include"),
                         ("libplatform-0f31118b/private", "usr/local/include"),
                         ("libplatform-0f31118b/private/platform", "System/Library/Frameworks/Kernel.framework/Versions/A/PrivateHeaders/platform")]:
        shutil.copytree(OFFLINE / source, SDK / dest, dirs_exist_ok=True)
    dest = SDK / "usr/local/include/os"
    dest.mkdir(parents=True, exist_ok=True)
    for header in (OFFLINE / "libdispatch-d8f167ce/os").glob("*.h"):
        p = subprocess.run(["unifdef", "-DKERNEL=1", "-DOS_FIREHOSE_SPI=1", "-DOS_VOUCHER_ACTIVITY_SPI_TYPES=1",
                            "-UOS_VOUCHER_ACTIVITY_SPI", str(header)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env)
        if p.returncode not in (0, 1):
            raise RuntimeError(p.stderr.decode())
        (dest / header.name).write_bytes(p.stdout)
    args = ["make", "-C", XNU, "exporthdrs", "SDKROOT=iphoneos", "ARCH_CONFIGS=ARM64",
            "MACHINE_CONFIGS=BCM2837", "KERNEL_CONFIGS=DEVELOPMENT",
            "ARCH_STRING_FOR_CURRENT_MACHINE_CONFIG=arm64", "LARGE_MEMORY_DEFINE=-UARM_LARGE_MEMORY",
            "ARM64_LINK_ADDR=0xfffffff007004000", "ARM64_PLKSEG_ADDR=0xfffffff004004000",
            "DEPLOYMENT_TARGET_FLAGS=-miphoneos-version-min=17.0 -DXNU_TARGET_OS_IOS",
            "DEPLOYMENT_LINKER_FLAGS=-Wl,-ios_version_min,17.0", "RC_DARWIN_KERNEL_VERSION=23.6.0",
            "RC_ProjectSourceVersion=10063.141.1", "BUILD_LTO=0", "BOUND_CHECKS=0", "BUILD_WERROR=0",
            "MAKEJOBS=-j8", "TIGHTBEAMC=tightbeamc-not-supported", "BUILD_DSYM=0",
            "MEMORY_SIZE=4294967296", "SYSCTL_HW_PHYSICALCPU=8",
            "SYSCTL_HW_LOGICALCPU=8", f"LD_KERNEL_LIBS={SDK}/usr/local/lib/kernel/libcc_kext.a",
            f"OBJROOT={TREE}/build/xnu/ios-obj", f"SYMROOT={TREE}/build/xnu/ios-sym", f"DSTROOT={TREE}/build/xnu/ios-dst"]
    run(args, cwd=TREE, env=env)

if __name__ == "__main__":
    start = time.monotonic()
    try:
        prepare()
        generate()
    finally:
        print(f"elapsed_seconds={time.monotonic()-start:.3f}", flush=True)
