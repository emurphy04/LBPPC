#!/usr/bin/env bash
# G1 Windows build: build.sh's configure, ninja limited to -j4 (and -k 0 to collect all errors).
cd "$(dirname "$0")/../.." || exit 1
source ./msys2-env.sh
mkdir -p out
if [[ ! -f gpu/third_party/fsr-vulkan/CMakeLists.txt || ! -f gpu/third_party/imgui/imgui.h ]]; then
    for p in gpu/third_party/fsr-vulkan gpu/third_party/imgui gpu/third_party/magic_enum gpu/third_party/miniz \
             gpu/third_party/xbyak third_party/LibAtrac9; do
        git submodule update --init --recursive --reference "/c/Users/ethan/IdeaProjects/LBPPC/$p" "$p" > /dev/null 2>&1 ||
            git submodule update --init --recursive "$p" || { echo "submodule $p failed"; exit 1; }
    done
fi
for patch in gpu/patches/fsr-vulkan/*.patch; do
    if ! git -C gpu/third_party/fsr-vulkan apply --reverse --check --ignore-whitespace "$PWD/$patch" 2>/dev/null; then
        git -C gpu/third_party/fsr-vulkan apply --ignore-whitespace "$PWD/$patch"
    fi
done
cmake -S gpu -B out/gpu -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBB_PGO=off \
    -DBB_LTO=OFF -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ > out/g1-configure.log 2>&1 || {
    tail -30 out/g1-configure.log; exit 1; }
ninja -C out/gpu -j4 -k 0 LBPPC-Game bb-gpu-capabilities bb-fg401-capabilities > out/gpu-build.log 2>&1
rc=$?
echo "ninja rc=$rc"
grep -c ' error: ' out/gpu-build.log | sed 's/^/error lines: /'
grep -E ' error: ' out/gpu-build.log | sed -E 's#^.*gpu/##' | sort | uniq | head -80
grep -E 'FAILED:' out/gpu-build.log | sed -E 's#^.*/gpu/##' | sort -u | head -40
