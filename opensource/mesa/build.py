#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Build the PBEM00 Android graphics libraries outside the source checkout."""

import argparse
from functools import lru_cache
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

SOURCE = Path(__file__).resolve().parent / 'upstream'
SDK = 33
PLATFORM_HEADERS = (
    'system/core/libcutils/include', 'system/core/libsync/include',
    'system/core/libsystem/include', 'system/core/libutils/include',
    'system/core/libutils/binder/include', 'system/logging/liblog/include',
    'hardware/libhardware/include', 'frameworks/native/libs/nativebase/include',
    'frameworks/native/libs/nativewindow/include', 'frameworks/native/libs/arect/include',
)


def require(path):
    if not path.exists():
        raise SystemExit(f'Missing build input: {path}')
    return path


def write_if_changed(path, text):
    if not path.exists() or path.read_text() != text:
        path.write_text(text)


def cross_file(out, ndk, top, platform, drm_lib):
    toolchain = ndk / 'toolchains/llvm/prebuilt/linux-x86_64'
    tools = toolchain / 'bin'
    sysroot = toolchain / 'sysroot'
    compiler = f'aarch64-linux-android{SDK}-clang'
    drm = top / 'external/libdrm'
    pc = out / 'pkgconfig'
    lib = out / 'link'
    pc.mkdir(exist_ok=True)
    lib.mkdir(exist_ok=True)
    includes = ['-I' + str(require(top / sub)) for sub in PLATFORM_HEADERS]
    includes += ['-idirafter', str(SOURCE / 'include/android_stub')]
    args = includes + ['-ffile-prefix-map=' + str(SOURCE) + '=mesa',
                       '-ffile-prefix-map=' + str(out) + '=build']
    ldflags = [f'-L{lib}', '-llog', '-lcutils', '-lnativewindow', '-static-libstdc++',
               '-Wl,--undefined-version']

    # ANativeWindow internals and sync_wait are not in the NDK stub libraries.
    for name in ('cutils', 'hardware', 'nativewindow', 'sync', 'drm'):
        target = require(drm_lib if name == 'drm' else platform / f'lib{name}.so')
        link = lib / f'lib{name}.so'
        if link.is_symlink() and link.resolve() != target.resolve():
            raise SystemExit('Changed platform libraries require a fresh output directory')
        if not link.is_symlink():
            link.symlink_to(target)

    def dependency(name, version, flags, headers=''):
        write_if_changed(pc / (name + '.pc'),
                         f'Name: {name}\nDescription: Android {name}\nVersion: {version}\n'
                         f'Libs: {flags}\nCflags: {headers}\n')

    for name in ('cutils', 'hardware', 'nativewindow', 'sync'):
        dependency(name, str(SDK), '-l' + name)
    version = re.search(r"version\s*:\s*'([\d.]+)'", (drm / 'meson.build').read_text())[1]
    dependency('libdrm', version, '-ldrm', f'-I{drm} -I{drm}/include/drm')
    version = re.search(r'#define ZLIB_VERSION\s+"([\d.]+)',
                        (sysroot / 'usr/include/zlib.h').read_text())[1]
    dependency('zlib', version, '-lz')
    programs = {'c': compiler, 'cpp': compiler + '++', 'ar': 'llvm-ar',
                'strip': 'llvm-strip', 'nm': 'llvm-nm'}
    cross = out / 'android.ini'
    write_if_changed(cross, '[binaries]\n' + ''.join(
        f"{name} = '{require(tools / exe)}'\n" for name, exe in programs.items()) + f"""
pkg-config = 'pkg-config'

[host_machine]
system = 'android'
cpu_family = 'aarch64'
cpu = 'armv8-a'
endian = 'little'

[properties]
needs_exe_wrapper = true
pkg_config_libdir = '{pc}'

[built-in options]
c_args = {args!r}
cpp_args = {args!r}
c_link_args = {ldflags!r}
cpp_link_args = {ldflags!r}
""")
    return cross


# Meson's Android filenames, loader-visible destinations, SONAMEs and entry points.
LIBRARIES = (
    ('libEGL.so', 'egl/libEGL_mesa.so', 'libEGL.so', 'eglGetDisplay'),
    ('libGLESv1_CM.so', 'egl/libGLESv1_CM_mesa.so', 'libGLESv1_CM.so', 'glBindTexture'),
    ('libGLESv2.so', 'egl/libGLESv2_mesa.so', 'libGLESv2.so', 'glBindTexture'),
    ('libglapi.so', 'libglapi.so', 'libglapi.so', '_glapi_get_dispatch'),
    ('libgbm_mesa.so.1', 'libgbm_mesa.so.1', 'libgbm_mesa.so.1', 'gbm_create_device'),
    ('dri/msm_dri.so', 'dri/msm_dri.so', 'libgallium_dri.so', '__driDriverGetExtensions_msm'),
    ('libvulkan_freedreno.so', 'hw/vulkan.freedreno.so', 'libvulkan_freedreno.so', 'HMI'),
)
ALIASES = {'libgbm_mesa.so': 'libgbm_mesa.so.1', 'hw/msm_dri.so': 'dri/msm_dri.so'}


def verify(installed, ndk, platform, drm_lib):
    readelf = ndk / 'toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-readelf'

    @lru_cache(maxsize=None)
    def inspect(path):
        report = subprocess.check_output([readelf, '-W', '-h', '-d', '--dyn-syms', require(path)],
                                         text=True)
        if not re.search(r'Machine:\s+AArch64', report) or not re.search(r'Type:\s+DYN', report):
            raise SystemExit(f'Expected an AArch64 shared library: {path}')
        exports, imports = set(), set()
        for line in report.splitlines():
            fields = line.split()
            if len(fields) < 8 or fields[4] not in ('GLOBAL', 'WEAK', 'UNIQUE'):
                continue
            symbol = fields[7]
            if fields[6] == 'UND':
                if fields[4] != 'WEAK':
                    imports.add(symbol)
            elif fields[5] in ('DEFAULT', 'PROTECTED'):
                exports.add(symbol.replace('@@', '@'))
                if '@@' in symbol:
                    exports.add(symbol.split('@')[0])
        return report, exports, imports

    providers = {'libdrm.so': drm_lib, 'libglapi.so': installed / 'libglapi.so'}
    for name in ('c', 'dl', 'm', 'z', 'log', 'cutils', 'nativewindow', 'hardware', 'sync'):
        providers[f'lib{name}.so'] = platform / f'lib{name}.so'
    for source, dest, soname, entry in LIBRARIES:
        path = installed / source
        report, exports, imports = inspect(path)
        if re.findall(r'\(SONAME\).*?\[(.*?)\]', report) != [soname] or entry not in exports:
            raise SystemExit(f'Unexpected SONAME or missing {entry}: {source}')
        if re.search(r'\((?:RUNPATH|RPATH)\)', report):
            raise SystemExit(f'Unexpected runtime search path: {source}')
        needed = re.findall(r'\(NEEDED\).*?\[(.*?)\]', report)
        available = set()
        for dep in needed:
            if dep not in providers:
                raise SystemExit(f'Unexpected dependency of {source}: {dep}')
            available.update(inspect(providers[dep])[1])
        if imports - available:
            raise SystemExit(f'Unresolved in {source}: {sorted(imports - available)}')
        if source in ('libgbm_mesa.so.1', 'libEGL.so', 'dri/msm_dri.so'):
            data = path.read_bytes()
            if b'23.3.3\0' not in data or (source != 'dri/msm_dri.so' and
                                         b'/vendor/lib64/dri\0' not in data):
                raise SystemExit(f'Unexpected DRI version or search path: {source}')
        print(f'{dest}: {len(imports)} strong imports resolved')


def publish(installed, out):
    # The upstream install also creates aliases for other KMS drivers. Publish
    # only the PBEM00 targets, and never copy headers, .pc files or other aliases.
    target = out / 'vendor/lib64'
    target.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=target) as tmp:
        stage = Path(tmp)
        for source, dest, _, _ in LIBRARIES:
            (stage / dest).parent.mkdir(exist_ok=True)
            shutil.copyfile(installed / source, stage / dest)
            (stage / dest).chmod(0o644)
        for alias, dest in ALIASES.items():
            os.link(stage / dest, stage / alias)
        for dest in [row[1] for row in LIBRARIES] + list(ALIASES):
            (target / dest).parent.mkdir(exist_ok=True)
            os.replace(stage / dest, target / dest)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('ndk', 'android-top', 'platform-lib64', 'libdrm', 'out'):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('-j', '--jobs', type=int, default=4)
    options = parser.parse_args()
    top = options.android_top.resolve()
    ndk = options.ndk.resolve()
    out = options.out.resolve()
    if (options.jobs < 1 or out.is_relative_to(SOURCE.parents[2]) or
            (out.is_relative_to(top) and not out.is_relative_to(top / 'out'))):
        parser.error('Use a positive job count and a separate build directory')
    paths = (SOURCE, out, ndk, top, options.platform_lib64.resolve(), options.libdrm.resolve())
    if any(re.search(r"[\s'\\]", str(path)) for path in paths):
        parser.error('Use paths without spaces, backslashes or quotes')
    if 'Pkg.Revision = 27.2.12479018' not in (ndk / 'source.properties').read_text():
        parser.error('Use Android NDK r27c')
    if (SOURCE / 'VERSION').read_text().strip() != '23.3.3':
        parser.error('Unexpected Mesa version')
    out.mkdir(parents=True, exist_ok=True)
    cross = cross_file(out, ndk, top, options.platform_lib64.resolve(), options.libdrm.resolve())
    build = out / 'build'
    env = os.environ.copy()
    for key in ('PKG_CONFIG_PATH', 'PKG_CONFIG_SYSROOT_DIR', 'CFLAGS', 'CPPFLAGS',
                'CXXFLAGS', 'LDFLAGS', 'CPATH', 'LIBRARY_PATH', 'PYTHONPATH'):
        env.pop(key, None)
    env.update(MESA_GIT_SHA1_OVERRIDE='', PYTHONDONTWRITEBYTECODE='1',
               PKG_CONFIG_LIBDIR=str(out / 'pkgconfig'))

    def run(*args):
        subprocess.run(args, env=env, check=True, cwd=out)

    refresh = ['--reconfigure'] if (build / 'build.ninja').is_file() else []
    run('meson', 'setup', *refresh, build, SOURCE, '--cross-file', cross,
        '--prefix=/vendor', '--libdir=lib64', '--buildtype=debugoptimized',
        '--wrap-mode=nofallback', '-Dplatforms=android', f'-Dplatform-sdk-version={SDK}',
        '-Dandroid-libbacktrace=disabled', '-Dandroid-stub=false', '-Dopengl=true',
        '-Dgles1=enabled', '-Dgles2=enabled', '-Degl=enabled', '-Dglx=disabled',
        '-Dshared-glapi=enabled', '-Dgbm=enabled', '-Ddri-search-path=/vendor/lib64/dri',
        '-Dgallium-drivers=freedreno', '-Dvulkan-drivers=freedreno', '-Dfreedreno-kmds=msm',
        '-Dllvm=disabled', '-Dzstd=disabled', '-Dzlib=enabled', '-Dvalgrind=disabled',
        '-Dlibunwind=disabled', '-Dbuild-tests=false', '-Dgallium-va=disabled',
        '-Dgallium-vdpau=disabled', '-Dgallium-xa=disabled', '-Dxmlconfig=disabled')
    run('ninja', '-C', build, '-j', str(options.jobs))
    with tempfile.TemporaryDirectory(dir=out) as staging:
        run('meson', 'install', '-C', build, '--no-rebuild', '--strip', '--destdir', staging)
        installed = Path(staging) / 'vendor/lib64'
        verify(installed, ndk, options.platform_lib64.resolve(), options.libdrm.resolve())
        publish(installed, out)


if __name__ == '__main__':
    main()
