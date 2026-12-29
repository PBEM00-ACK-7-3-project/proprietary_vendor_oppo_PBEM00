#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Public Android SDK build for Linux/WSL; accepts a Linux or Windows JDK.
set -euo pipefail
umask 077

usage() {
    printf 'Usage: %s ANDROID_JAR BUILD_TOOLS JAVA_HOME OUT_DIR [KEY_PK8 CERT_PEM]\n' "$0"
    printf 'Without signing inputs, builds R17-SensorLab-unsigned.apk. No keys are generated.\n'
    printf 'An encrypted signing key may use SENSORLAB_KEY_PASS from the environment.\n'
}
if [[ $# == 1 && $1 == --help ]]; then usage; exit 0; fi
if [[ $# != 4 && $# != 6 ]]; then usage >&2; exit 2; fi
src=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
platform=$(realpath -e -- "$1")
bt=$(realpath -e -- "$2")
jdk=$(realpath -e -- "$3")
out=$(realpath -m -- "$4")
repo=$(git -C "$src" rev-parse --show-toplevel)
case "$out" in "$repo"|"$repo"/*) printf 'Use an output directory outside the source repository\n' >&2; exit 2;; esac
windows=false
if [[ -x $jdk/bin/javac.exe ]]; then
    windows=true
    suffix=.exe
    command -v wslpath >/dev/null
else
    suffix=
fi
argpath() {
    if $windows; then wslpath -w "$1"; else printf '%s\n' "$1"; fi
}
for tool in java javac jar; do test -x "$jdk/bin/$tool$suffix"; done
for tool in aapt2 zipalign; do test -x "$bt/$tool"; done
for file in d8.jar apksigner.jar; do test -r "$bt/lib/$file"; done
artifact=R17-SensorLab-unsigned.apk
if [[ $# == 6 ]]; then
    key=$(realpath -e -- "$5")
    cert=$(realpath -e -- "$6")
    artifact=R17-SensorLab.apk
fi
if [[ -e $out/$artifact ]]; then printf 'Output already exists: %s\n' "$out/$artifact" >&2; exit 2; fi
mkdir -p -- "$out"
work=$(mktemp -d "$out/.sensorlab.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
export TMPDIR="$work"
mkdir -- "$work/dex" "$work/classes" "$work/gen"
"$bt/aapt2" compile --dir "$src/res" -o "$work/resources.zip"
"$bt/aapt2" link -I "$platform" --manifest "$src/AndroidManifest.xml" \
    --java "$work/gen" -o "$work/base.apk" "$work/resources.zip"
files=()
while IFS= read -r -d '' file; do files+=("$(argpath "$file")"); done \
    < <(find "$src/src" "$work/gen" -name '*.java' -type f -print0)
"$jdk/bin/javac$suffix" -encoding UTF-8 --release 8 -Xlint:-options \
    -classpath "$(argpath "$platform")" -d "$(argpath "$work/classes")" "${files[@]}"
"$jdk/bin/jar$suffix" --create --file "$(argpath "$work/app.jar")" -C "$(argpath "$work/classes")" .
"$jdk/bin/java$suffix" -cp "$(argpath "$bt/lib/d8.jar")" com.android.tools.r8.D8 \
    --min-api 30 --lib "$(argpath "$platform")" --output "$(argpath "$work/dex")" "$(argpath "$work/app.jar")"
zip -j -q "$work/base.apk" "$work/dex/"*.dex
"$bt/zipalign" 4 "$work/base.apk" "$work/aligned.apk"
built=$work/aligned.apk
if [[ $# == 6 ]]; then
    sign=("$jdk/bin/java$suffix" -jar "$(argpath "$bt/lib/apksigner.jar")")
    keypass=()
    if [[ -v SENSORLAB_KEY_PASS ]]; then
        export SENSORLAB_KEY_PASS
        keypass=(--key-pass env:SENSORLAB_KEY_PASS)
        if $windows; then export WSLENV="${WSLENV:+$WSLENV:}SENSORLAB_KEY_PASS"; fi
    fi
    "${sign[@]}" sign --key "$(argpath "$key")" --cert "$(argpath "$cert")" "${keypass[@]}" \
        --v4-signing-enabled false --out "$(argpath "$work/signed.apk")" "$(argpath "$built")"
    built=$work/signed.apk
    "${sign[@]}" verify --verbose "$(argpath "$built")"
fi
"$bt/zipalign" -c 4 "$built"
"$bt/aapt2" dump badging "$built" | grep -E '^(package:|uses-permission:|launchable-activity:|targetSdkVersion:)'
install -m 644 -- "$built" "$out/$artifact"
sha256sum -- "$out/$artifact"
