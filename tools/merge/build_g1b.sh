#!/usr/bin/env bash
# Merge step G1b: incremental Windows build of the game (ninja -j4, -k 0 to collect all errors), then, when it
# links, the C++ test targets. Prints error lines, warnings in files changed against HEAD, and one line per test.
# Usage: tools/merge/build_g1b.sh [game|tests|all]   (default all)
cd "$(dirname "$0")/../.." || exit 1
source ./msys2-env.sh
what=${1:-all}
free_mb=$(powershell -NoProfile -Command "[math]::Round((Get-CimInstance Win32_OperatingSystem).FreePhysicalMemory/1KB)" | tr -d '\r')
echo "free memory: ${free_mb} MiB"
if [[ ${free_mb:-0} -lt 6144 ]]; then echo "under 6 GB free: not building"; exit 2; fi
if [[ $what != tests ]]; then
    ninja -C out/gpu -j4 -k 0 LBPPC-Game bb-gpu-capabilities bb-fg401-capabilities > out/g1b-build.log 2>&1
    rc=$?
    echo "game build rc=$rc"
    echo "error lines: $(grep -c ' error: ' out/g1b-build.log)"
    grep -E ' error: ' out/g1b-build.log | sed -E 's#^.*/gpu/#gpu/#' | sort -u | head -60
    changed=$(git diff --name-only HEAD -- gpu/shadps4 gpu/shim tests 2>/dev/null | sed -E 's#^gpu/##')
    echo "warnings in changed files:"
    grep -E 'warning:' out/g1b-build.log | sed -E 's#^.*/gpu/##' | grep -F "$changed" | sort -u | head -40
    [[ $rc -ne 0 ]] && exit $rc
    cp out/gpu/LBPPC-Game.exe out/gpu/bb-gpu-capabilities.exe out/gpu/bb-fg401-capabilities.exe out/ 2>/dev/null
fi
[[ $what == game ]] && exit 0
tests="fsr411-requirements-test command-buffer-test fsr4vk-post-test motion-history-test object-motion-cache-test
motion-shader-test ui-composition-test ui-composition-sharp-test scene-resolution-test taa-shader-test camera-motion-test
srt-walker-test pad-use-test vram-warning-test upscaler-support-test shared-graphics-test fsr-driver-test
shared-graphics-overlay-test fsr411-sharpen-test jpeg-test aliasing-test blend-rewrite-test depth-stencil-state-test
async-compiler-test warmup-inbox-test readback-queue-test readback-sources-test wait-diagnostics-test page-state-test"
for t in $tests; do
    if ninja -C out/gpu -j4 "$t" > "out/g1b-$t.log" 2>&1; then
        exe="out/gpu/$t.exe"
        args=()
        [[ $t == fsr-driver-test ]] && args=(out/gpu/libfsr-driver-invalid-fixture.dll out/gpu/libfsr-driver-fixture.dll
                                             ${FSR4VK_PACKAGE_DIR:-})
        if [[ -x $exe ]]; then
            if out=$("$exe" "${args[@]}" 2>&1); then echo "PASS $t: $(echo "$out" | tail -n 1 | cut -c1-120)"
            else echo "FAIL($?) $t: $(echo "$out" | tail -n 3 | tr '\n' ' ' | cut -c1-300)"; fi
        else echo "BUILT-NO-EXE $t"; fi
    else
        echo "BUILD-FAIL $t: $(grep -E ' error: |undefined (symbol|reference)' "out/g1b-$t.log" | sed -E 's#^.*/(gpu|tests)/#\1/#' | sort -u | head -3 | tr '\n' ' ' | cut -c1-400)"
    fi
done
