#!/usr/bin/env bash
# G1: rebuild the touched translation units (warnings), copy the game as build.sh does, then the C++ test targets.
cd /c/Users/ethan/IdeaProjects/LBPPC-merge || exit 1
source ./msys2-env.sh
S=/c/Users/ethan/AppData/Local/Temp/claude/b7e3c17e71ebfdcb/69f57cd0-137c-463b-b6df-4b456e635d11/scratchpad/g1
ninja -C out/gpu -j6 LBPPC-Game bb-gpu-capabilities bb-fg401-capabilities > out/g1-rebuild.log 2>&1
echo "game build rc=$?"
cp out/gpu/LBPPC-Game.exe out/gpu/bb-gpu-capabilities.exe out/gpu/bb-fg401-capabilities.exe out/ 2>/dev/null
echo "warnings in touched files:"
grep -E 'warning:' out/g1-rebuild.log | sed -E 's#^.*/gpu/##' | grep -F -f $S/touched_pat.txt | sort -u | head -40
echo "all warnings: $(grep -c 'warning:' out/g1-rebuild.log)"
tests="fsr411-requirements-test command-buffer-test fsr4vk-post-test motion-history-test object-motion-cache-test
motion-shader-test ui-composition-test ui-composition-sharp-test scene-resolution-test taa-shader-test camera-motion-test
srt-walker-test pad-use-test vram-warning-test upscaler-support-test shared-graphics-test fsr-driver-test
shared-graphics-overlay-test fsr411-sharpen-test jpeg-test aliasing-test blend-rewrite-test depth-stencil-state-test async-compiler-test warmup-inbox-test readback-queue-test readback-sources-test wait-diagnostics-test page-state-test"
for t in $tests; do
    if ninja -C out/gpu -j6 "$t" > "out/g1-$t.log" 2>&1; then
        exe="out/gpu/$t.exe"
        if [[ -x $exe ]]; then
            if out=$("$exe" 2>&1); then echo "PASS $t: $(echo "$out" | tail -n 1 | cut -c1-120)"; else echo "FAIL($?) $t: $(echo "$out" | tail -n 3 | tr '\n' ' ' | cut -c1-300)"; fi
        else echo "BUILT-NO-EXE $t"; fi
    else
        echo "BUILD-FAIL $t: $(grep -E ' error: ' "out/g1-$t.log" | sed -E 's#^.*/(gpu|tests)/#\1/#' | sort -u | head -3 | tr '\n' ' ' | cut -c1-400)"
    fi
done
