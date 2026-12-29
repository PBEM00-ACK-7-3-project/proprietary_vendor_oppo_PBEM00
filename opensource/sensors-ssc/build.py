#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Offline ARM64 standalone build; all external inputs must be supplied explicitly."""

import argparse
import concurrent.futures
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile


SERVICE = "android.hardware.sensors-service.ssc"
APIS = (
    ("common", "hardware/interfaces/common/aidl/aidl_api/android.hardware.common/2",
     2, "c32ddfdeb69c6e4a8a45519e6f9a39c4b66fd99f"),
    ("fmq", "hardware/interfaces/common/fmq/aidl/aidl_api/android.hardware.common.fmq/1",
     1, "6a780550f6e6965d6969fd7964c3ca81b6b0ccdf"),
    ("sensors", "hardware/interfaces/sensors/aidl/aidl_api/android.hardware.sensors/3",
     3, "b051523be857524c99057b69f253a7d0bd295400"),
    ("suspend", "system/hardware/interfaces/suspend/aidl/aidl_api/android.system.suspend/1",
     1, "082a58c2505b703702f34ab8abcb1d1b5e890be4"),
)
PLATFORM_SOURCES = (
    "system/libfmq/EventFlag.cpp", "system/libfmq/FmqInternal.cpp",
    "system/core/libutils/SystemClock.cpp", "system/core/libutils/Timers.cpp",
    "system/core/libcutils/native_handle.cpp", "system/core/libcutils/ashmem-dev.cpp",
    "system/libbase/file.cpp", "system/libbase/logging.cpp", "system/libbase/parsebool.cpp",
    "system/libbase/properties.cpp", "system/libbase/strings.cpp",
    "system/libbase/stringprintf.cpp", "system/libbase/threads.cpp",
    "hardware/libhardware_legacy/power.cpp", "system/core/libcutils/trace-dev.cpp",
    "system/core/libcutils/properties.cpp",
)
INCLUDE_DIRS = (
    "system/libbase/include", "system/core/include", "system/core/libutils/include",
    "system/core/libutils/binder/include", "system/logging/liblog/include",
    "hardware/libhardware/include",
    "frameworks/native/include", "frameworks/native/libs/binder/include",
    "frameworks/native/libs/binder/ndk/include_ndk",
    "frameworks/native/libs/binder/ndk/include_platform",
    "frameworks/native/libs/binder/ndk/include_cpp",
)
NATIVE_SOURCES = ("Ssc.cpp", "Mapping.cpp", "Registry.cpp", "Backend.cpp", "Sensors.cpp", "main.cpp")
REGISTRY_SOURCES = ("sns-listen.c", "packet.c", "stdio_ro.c", "snapshot.c")


def run(*args, cwd):
    subprocess.run([str(arg) for arg in args], check=True, cwd=cwd)


def existing(path):
    return Path(path).expanduser().resolve(strict=True)


def required(path):
    if not path.is_file():
        raise ValueError(f"Missing build input: {path}")
    return path


def outside_repositories(out, roots):
    forbidden = set(roots)
    for root in roots:
        for ancestor in (root, *root.parents):
            if (ancestor / ".git").exists() or (ancestor / ".repo").exists():
                forbidden.add(ancestor)
    for root in forbidden:
        if out == root or root in out.parents:
            raise ValueError(f"Output must be outside source repositories: {out}")


def api_root(args, label, relative):
    if label == "sensors" and args.sensors_api:
        return args.sensors_api
    for tree in (args.headers, args.aosp):
        root = tree / relative
        if (root / ".hash").is_file():
            return root
    raise ValueError(f"Missing frozen {label} snapshot: {relative}")


def generate(args, work):
    roots = [(label, api_root(args, label, relative), version, digest)
             for label, relative, version, digest in APIS]
    imports = [arg for _, root, _, _ in roots for arg in ("-I", root)]
    for label, root, version, digest in roots:
        hashes = required(root / ".hash").read_text().splitlines()
        if not hashes or hashes[-1].strip() != digest:
            raise ValueError(f"Unexpected frozen {label} V{version} hash: {root}")
        sources = sorted(root.rglob("*.aidl"))
        if not sources:
            raise ValueError(f"Empty frozen API: {root}")
        # AIDL's frozen hash is sha1(sorted sha1sum lines + previous version).
        manifest = "".join(f"{hashlib.sha1(p.read_bytes()).hexdigest()}  ./"
                           f"{p.relative_to(root).as_posix()}\n" for p in sources)
        previous = str(version - 1) if version > 1 else "latest-version"
        if hashlib.sha1((manifest + previous + "\n").encode()).hexdigest() != digest:
            raise ValueError(f"Frozen {label} API content does not match its hash: {root}")
        run(args.aidl, "--lang=ndk", "--structured", "--stability=vintf",
            f"--version={version}", f"--hash={digest}", "--min_sdk_version=36",
            "--omit_invocation", *imports, "-h", work / "include",
            "-o", work / "gen", *sources, cwd=work)
    return sorted((work / "gen").rglob("*.cpp"))


def build(args):
    src = Path(__file__).resolve().parent
    outside_repositories(args.out, (src, args.aosp, args.headers))
    for path in args.out.parents:
        if (path / ".git").exists() or (path / ".repo").exists():
            raise ValueError(f"Output must not be inside a repository: {args.out}")
    args.out.mkdir(parents=True, exist_ok=True)
    tools = args.clang / "bin"
    cc, cxx = required(tools / "clang"), required(tools / "clang++")
    readelf, strip = required(tools / "llvm-readelf"), required(tools / "llvm-strip")
    resource = Path(subprocess.check_output([str(cc), "-print-resource-dir"], text=True).strip())
    runtime = args.clang / "android_libc++/platform/aarch64/lib"
    static_runtime = [required(runtime / name) for name in ("libc++_static.a", "libc++abi.a")]
    builtins = required(resource / "lib/linux/libclang_rt.builtins-aarch64-android.a")
    shared_names = ("libbinder_ndk", "liblog", "libc", "libm", "libdl")
    dsos = {name: required(args.system_libs / f"{name}.so") for name in shared_names}
    crtbegin, crtbrand, crtend = [required(args.crt / name) for name in
                                ("crtbegin_dynamic.o", "crtbrand.o", "crtend_android.o")]
    platform = [required(args.aosp / path) for path in PLATFORM_SOURCES]
    native = [required(src / path) for path in NATIVE_SOURCES]
    registry = [required(src / "listener" / path) for path in REGISTRY_SOURCES]
    with tempfile.TemporaryDirectory(prefix=".build-", dir=args.out) as temporary:
        work = Path(temporary)
        generated = generate(args, work)
        target = "--target=aarch64-linux-android36"
        common = [target, "-nostdinc", "-O2", "-fPIE", "-DNDEBUG", "-D__ANDROID_VENDOR__",
                  "-ffunction-sections", "-fdata-sections", "-fstack-protector-strong",
                  "-mbranch-protection=standard", "-fvisibility=hidden", "-fno-strict-aliasing"]
        system = [resource / "include", args.headers / "bionic/libc/include",
                  args.headers / "bionic/libc/kernel/uapi",
                  args.headers / "bionic/libc/kernel/uapi/asm-arm64",
                  args.headers / "bionic/libc/kernel/android/uapi",
                  args.headers / "system/libfmq/include", args.headers / "system/libfmq/base"]
        includes = [work / "include", src, src / "listener",
                    args.aosp / "hardware/libhardware_legacy/include"]
        includes += [args.headers / path for path in INCLUDE_DIRS]
        common += [f"-isystem{path}" for path in system]
        common += [f"-I{path}" for path in includes]
        for root, replacement in ((src, "sensors-ssc"), (args.aosp, "aosp"),
                                  (args.headers, "platform"), (args.clang, "clang"),
                                  (work, "build")):
            common += [f"-ffile-prefix-map={root}={replacement}"]
        cpp = ["-fno-rtti", "-fno-exceptions", "-fvisibility-inlines-hidden",
               "-DBACKEND_NDK", "-DBINDER_STABILITY_SUPPORT",
               "-D_LIBCPP_ENABLE_THREAD_SAFETY_ANNOTATIONS",
               "-Wno-deprecated-anon-enum-enum-conversion"]
        cpp += [f"-isystem{path}" for path in (
            args.clang / "android_libc++/platform/aarch64/include/c++/v1",
            args.clang / "include/c++/v1")]

        def compile_one(item):
            index, path = item
            is_registry = path in registry
            local = path in native or is_registry
            extra = ["-Wall", "-Wextra", "-Werror"] if local else []
            if is_registry:
                command = [cc, *common, "-std=c11", "-DPBEM00_REGISTRY_SERVICE"]
            else:
                standard = "c++23" if path in platform else "c++20"
                command = [cxx, *cpp, *common, f"-std={standard}"]
            obj = work / f"{index:03d}-{path.stem}.o"
            print("CC" if is_registry else "CXX", path.name, flush=True)
            run(*command, *extra, "-c", path, "-o", obj, cwd=work)
            return obj

        all_sources = generated + platform + native + registry
        with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
            objects = list(pool.map(compile_one, enumerate(all_sources)))
        split = len(objects) - len(registry)
        products = ((SERVICE, cxx, objects[:split], static_runtime, shared_names),
                    ("sns-registry", cc, objects[split:], (), ("liblog", "libc", "libm", "libdl")))
        for name, compiler, objs, runtime_libs, allowed in products:
            elf = work / name
            run(compiler, target, "-nostdlib", "-fuse-ld=lld", "-pie",
                "-Wl,-dynamic-linker,/system/bin/linker64",
                "-Wl,--gc-sections,--as-needed,--exclude-libs,ALL,-z,defs,-z,now,-z,relro,"
                "-z,max-page-size=16384,--build-id=sha1",
                f"-Wl,-rpath-link,{args.system_libs}", crtbegin, crtbrand, *objs,
                *runtime_libs, crtend, builtins, *(dsos[n] for n in allowed), "-o", elf, cwd=work)
            dynamic = subprocess.check_output([str(readelf), "-d", str(elf)], text=True)
            needed = set(re.findall(r"\(NEEDED\).*?\[([^]]+)\]", dynamic))
            if "(RPATH)" in dynamic or "(RUNPATH)" in dynamic or needed - {n + ".so" for n in allowed}:
                raise ValueError(f"Unexpected dynamic dependencies for {name}: {dynamic}")
            required_dso = "libbinder_ndk.so" if name == SERVICE else "liblog.so"
            if required_dso not in needed:
                raise ValueError(f"Missing expected stable interface {required_dso} in {name}")
            run(strip, "--strip-unneeded", elf, cwd=work)
            destination = args.out / "bin" / ("hw" if name == SERVICE else "") / name
            destination.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(elf, destination)
            destination.chmod(0o755)
            print("LINK", destination, flush=True)
        for name in ("sns-registry.rc", "android.hardware.sensors-service.ssc.rc"):
            dest = args.out / "etc/init" / name
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(src / name, dest)
        dest = args.out / "etc/vintf/manifest/android.hardware.sensors-service.ssc.xml"
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(src / dest.name, dest)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for option, help_text in (
        ("aosp", "AOSP source tree containing the platform support implementations"),
        ("clang", "Android platform Clang root including ARM64 platform static libc++"),
        ("aidl", "host AIDL compiler executable"),
        ("crt", "target crtbegin_dynamic.o, crtbrand.o and crtend_android.o directory"),
        ("system-libs", "matching target stable libbinder_ndk/liblog/libc/libm/libdl .so directory"),
    ):
        parser.add_argument("--" + option, type=existing, required=True, help=help_text)
    parser.add_argument("--headers", type=existing, help="optional separate modern platform header/API tree")
    parser.add_argument("--sensors-api", type=existing, help="optional Sensors V3 frozen snapshot directory")
    parser.add_argument("--out", type=lambda p: Path(p).expanduser().resolve(), required=True,
                        help="output directory outside source repositories")
    parser.add_argument("--jobs", type=int, default=min(4, os.cpu_count() or 1))
    args = parser.parse_args()
    args.headers = args.headers or args.aosp
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    try:
        build(args)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"Build failed: {error}\n")


if __name__ == "__main__":
    main()
