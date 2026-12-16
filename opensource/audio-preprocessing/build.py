#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Build the arm64 WebRTC audio effect from a pinned Android source tree."""

import argparse
import hashlib
import re
import shutil
import subprocess
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
LIB = 'libaudio_preprocessing_webrtc.so'
INSTALL = Path('vendor/lib64/soundfx') / LIB
WRAPPER = 'frameworks/av/media/libeffects/preprocessing/PreProcessing.cpp'
WRAPPER_SHA = '10e8af297f849d272c2722a335af9d30c0769fcab9b1b8f4d3480abc28bde4f3'
SOURCES_SHA = '560c79095133dcd4458d3367f41a2d6cd52d2c04666aa3f315b5110cee856af9'

HEADERS_SHA = '8778958d4b384ca6170b7eb49e215dabb466b584cd2c37d9f4c442ecc6a5110d'
NOTICES_SHA = '4069ddf61ef44daa5b4a83e0193937b995a611545f6586ac7117e0b518a4acaa'
NOTICES = '''
    frameworks/av/media/libeffects/preprocessing/NOTICE
    external/webrtc/LICENSE
    external/webrtc/PATENTS
    external/webrtc/license_template.txt
    external/webrtc/modules/third_party/fft/LICENSE
    external/webrtc/common_audio/third_party/ooura/LICENSE
    external/webrtc/common_audio/third_party/spl_sqrt_floor/LICENSE
    external/pffft/LICENSE.txt
    external/rnnoise/COPYING
    external/abseil-cpp/LICENSE
    hardware/libhardware/NOTICE
    system/media/NOTICE
    system/core/libcutils/NOTICE
    ndk/NOTICE
    ndk/NOTICE.toolchain
'''.split()

COMMON = '''
    -fPIC -O2 -fstack-protector-strong -funwind-tables -ffunction-sections
    -fdata-sections -fvisibility=hidden -Werror
'''.split()
DEFINES = '''
    -DNDEBUG -D_FORTIFY_SOURCE=2 -DWEBRTC_ENABLE_PROTOBUF=0
    -DWEBRTC_STRICT_FIELD_TRIALS=0 -DWEBRTC_INCLUDE_INTERNAL_AUDIO_DEVICE
    -DWEBRTC_LIBRARY_IMPL -DWEBRTC_NON_STATIC_TRACE_EVENT_HANDLERS=1
    -DWEBRTC_POSIX -DWEBRTC_LINUX -DABSL_ALLOCATOR_NOTHROW=1 -DHAVE_ARM64_CRC32C=0
    -DWEBRTC_ANDROID_PLATFORM_BUILD=1 -DWEBRTC_APM_DEBUG_DUMP=0 -D_FILE_OFFSET_BITS=64
    -D_GNU_SOURCE -D_LARGEFILE64_SOURCE -D_LARGEFILE_SOURCE
    -DWEBRTC_ARCH_ARM64 -DWEBRTC_HAS_NEON -DPFFFT_ENABLE_NEON
'''.split()
INCLUDES = ['external/webrtc', 'external/webrtc/modules/include',
            'external/webrtc/modules/audio_processing/include', 'external/abseil-cpp',
            'external/pffft', 'external/rnnoise/src']
PLATFORM = ['system/media/audio_effects/include', 'hardware/libhardware/include',
            'system/media/audio/include', 'system/core/libcutils/include']


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def check_inputs(label, files, expected):
    h = hashlib.sha256()
    for name, path in files:
        h.update(f'{name}\n{sha(path)}\n'.encode())
    if h.hexdigest() != expected:
        raise SystemExit(f'Unexpected {label} contents or order: {h.hexdigest()}')


def prepare(top, out):
    sources = (HERE / 'sources.txt').read_text().splitlines()
    if sha(top / WRAPPER) != WRAPPER_SHA:
        raise SystemExit(f'Unexpected {WRAPPER}')
    check_inputs('sources', ((f, top / f) for f in sources), SOURCES_SHA)

    # Port only the private log includes and the seven C ABI boundaries. Keep
    # exceptions enabled in this TU; none may unwind into the effect client.
    text = (top / WRAPPER).read_text()
    includes = '#include <utils/Log.h>\n#include <utils/Timers.h>'
    text = text.replace(includes, '#include "apm_log.h"  // Modified: NDK log and noexcept callbacks')
    callbacks = r'(?m)^(int PreProcessing(?:Fx|Lib)_\w+\([^;{}]*?\)) \{'
    text, count = re.subn(callbacks, r'\1 noexcept {', text)
    if count != 7 or text.count('#include "apm_log.h"') != 1:
        raise SystemExit('Unexpected effect wrapper ABI')
    (out / 'PreProcessing.cpp').write_text(text)
    shutil.copyfile(HERE / 'apm_log.h', out / 'apm_log.h')
    return sources


def flags(src):
    if src.endswith('.c'):
        opts = ['-std=gnu11']
    else:
        opts = ['-std=gnu++20', '-fno-exceptions', '-fno-rtti', '-fvisibility-inlines-hidden']
    opts += DEFINES + ['-I' + path for path in INCLUDES]
    if src.startswith('external/webrtc/'):
        opts += ['-Wno-implicit-const-int-float-conversion',
                 '-Wno-missing-field-initializers', '-Wno-unused-parameter']
        if src.endswith('/system_wrappers/source/field_trial.cc'):
            opts.append('-Iexternal/webrtc/webrtc')
    elif src.startswith('external/pffft/'):
        opts.append('-Wno-#pragma-messages')
    elif src == WRAPPER:
        opts.remove('-fno-exceptions')
        opts += ['-fexceptions', '-Wall', '-Wextra', '-Wno-unused-parameter']
        for path in PLATFORM:
            opts += ['-isystem', path]
    return opts


def collect_inputs(objects, sources, top, ndk, out):
    # Clang writes paths relative to its cwd, except for the NDK and local shim.
    deps = set()
    for obj in objects:
        text = obj.with_suffix('.d').read_text().replace('\\\n', ' ')
        deps.update(text.partition(':')[2].split())
    deps.difference_update(sources, [str(out / 'apm_log.h'), str(out / 'PreProcessing.cpp')])
    headers = sorted('ndk/' + str(Path(f).relative_to(ndk)) if f.startswith('/') else f
                     for f in deps)

    def resolve(name):
        return ndk / name[4:] if name.startswith('ndk/') else top / name

    check_inputs('headers', ((f, resolve(f)) for f in headers), HEADERS_SHA)
    notices = [(name, resolve(name)) for name in NOTICES]
    check_inputs('licenses', notices, NOTICES_SHA)
    with (out / 'NOTICE.txt').open('wb') as bundle:
        bundle.write(b'WebRTC audio preprocessing: NDK logging and noexcept ABI adaptation.\n'
                     b'PreProcessing.cpp: Copyright (C) 2011 The Android Open Source Project.\n')
        for name, path in notices:
            bundle.write(f'\n--- {name} ---\n'.encode() + path.read_bytes() + b'\n')
    return [resolve(f) for f in sources + headers + NOTICES]


def verify(tools, lib, env):
    elf = subprocess.check_output([tools / 'llvm-readelf', '-hldW', lib], env=env, text=True)
    exports = subprocess.check_output([tools / 'llvm-nm', '-D', '--defined-only',
                                       '--print-size', '--format=posix', lib], env=env, text=True)
    needed = re.findall(r'\(NEEDED\).*?\[(.*?)\]', elf)
    if not re.search(r'Machine:\s+AArch64', elf) or f'Library soname: [{LIB}]' not in elf:
        raise SystemExit('Unexpected architecture or SONAME')
    # llvm-nm prints the arm64 audio_effect_library_t size (56 bytes) in hex.
    valid_abi = re.fullmatch(r'AELI D [0-9a-f]+ 38\s*', exports)
    if not valid_abi or set(needed) != {'liblog.so', 'libm.so', 'libdl.so', 'libc.so'}:
        raise SystemExit(f'Unexpected exports or shared runtime dependencies: {exports} {needed}')
    loads = [line.split()[-1] for line in elf.splitlines() if line.strip().startswith('LOAD ')]
    if not loads or any(int(align, 0) < 16384 for align in loads):
        raise SystemExit('Invalid ELF segment alignment')
    if (not re.search(r'GNU_STACK .* RW +0x', elf) or 'GNU_RELRO' not in elf
            or 'BIND_NOW' not in elf or 'TEXTREL' in elf):
        raise SystemExit('Invalid ELF hardening')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ('android-top', 'ndk', 'out'):
        parser.add_argument('--' + arg, type=Path, required=True)
    parser.add_argument('-j', '--jobs', type=int, choices=(1, 2, 3), default=3)
    parser.add_argument('--adapter-header', type=Path,
                        help='Require the engine digest pinned by the native effects adapter')
    args = parser.parse_args()
    top, ndk, out = (path.resolve() for path in (args.android_top, args.ndk, args.out))
    if any(re.search(r'[\s#$:\\]', str(p)) for p in (top, ndk, out, HERE)):
        parser.error('Use simple Android build paths without whitespace or Make metacharacters')
    inputs = [HERE.parents[1], ndk, *((top / d).resolve() for d in
                                     ('device', 'external', 'frameworks', 'system', 'hardware', 'vendor'))]
    if any(out.is_relative_to(p) for p in inputs) or out == top:
        parser.error('Use a dedicated output directory outside source components and NDK')
    expected = None
    if args.adapter_header:
        pins = re.findall(r'\bkModernPreprocessingSha256\[\]\s*=\s*"([a-f0-9]{64})"\s*;',
                          args.adapter_header.read_text())
        if len(pins) != 1:
            parser.error('Expected exactly one WebRTC SHA-256 in the adapter header')
        expected = pins[0]
    if 'Pkg.Revision = 26.1.10909125' not in (ndk / 'source.properties').read_text().splitlines():
        parser.error('Android NDK r26b required')
    llvm = ndk / 'toolchains/llvm/prebuilt/linux-x86_64'
    tools = llvm / 'bin'
    obj = out / 'obj'
    obj.mkdir(parents=True, exist_ok=True)
    sources = prepare(top, out)
    env = dict(PATH='/usr/bin:/bin', HOME=str(out), LC_ALL='C', TMPDIR=str(out),
               SOURCE_DATE_EPOCH='1704067200')
    target = ['--target=aarch64-linux-android30', '--sysroot=' + str(llvm / 'sysroot'),
              '-march=armv8-a', '-mbranch-protection=standard', '-mno-outline-atomics']
    prefix = [f'-ffile-prefix-map={out}=apm', f'-ffile-prefix-map={top}=platform']

    def compile_one(item):
        i, src = item
        compiler = tools / ('clang' if src.endswith('.c') else 'clang++')
        path = out / 'PreProcessing.cpp' if src == WRAPPER else src
        dest = obj / f'{i:03d}.o'
        subprocess.run([compiler, *target, *COMMON, *prefix, *flags(src), '-MD', '-MF',
                        dest.with_suffix('.d'), '-c', path, '-o', dest], cwd=top, env=env, check=True)
        return dest

    print(f'Compiling {len(sources)} translation units (-j {args.jobs})', flush=True)
    # map yields in manifest order, independent of compiler completion times.
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        objects = list(pool.map(compile_one, enumerate(sources)))

    # Keep the caller's spelling of the target and top for the outer Ninja edge.
    deps = collect_inputs(objects, sources, args.android_top, ndk, out)
    (out / 'apm.d').write_text(f'{args.out / INSTALL}: ' + ' '.join(map(str, deps)) + '\n')
    unstripped = out / 'unstripped.so'
    staged = out / LIB
    link = [tools / 'clang++', *target, '-shared',
            '-Wl,-z,defs,-z,now,-z,relro,-z,noexecstack,--gc-sections,--build-id=sha1',
            '-Wl,-soname,' + LIB, '-Wl,--version-script=' + str(HERE / 'exports.map'),
            '-Wl,-Map=' + str(out / 'link.map'),
            '-static-libstdc++', '-Wl,--exclude-libs,ALL,-z,max-page-size=16384',
            *objects, '-Wl,--as-needed', '-llog', '-lm', '-ldl', '-o', unstripped]
    subprocess.run(link, cwd=top, env=env, check=True)
    subprocess.run([tools / 'llvm-strip', '--strip-unneeded', '-o', staged, unstripped],
                   cwd=top, env=env, check=True)
    verify(tools, staged, env)
    digest = sha(staged)
    if expected is not None and digest != expected:
        raise SystemExit(f'WebRTC engine SHA-256 {digest} differs from adapter pin {expected}')
    dest = out / INSTALL
    dest.parent.mkdir(parents=True, exist_ok=True)
    staged.chmod(0o644)
    staged.replace(dest)
    print(f'{digest}  {dest}')


if __name__ == '__main__':
    main()
