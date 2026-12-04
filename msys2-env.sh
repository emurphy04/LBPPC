# Sourced by the Windows build/run scripts: puts the MSYS2 CLANG64 toolchain first on PATH.
# MSYS2_ROOT overrides the default C:/msys64. Already in a CLANG64 shell (CI's setup-msys2,
# or the MSYS2 CLANG64 terminal) PATH is left alone: another MSYS2's usr/bin in front would
# mix two MSYS2 runtimes (CI runners also have one in C:/msys64), and its tools fail silently.
if [[ -n ${MSYS2_ROOT:-} || ${MSYSTEM:-} != CLANG64 ]]; then
    msys2_root=${MSYS2_ROOT:-/c/msys64}
    if [[ -d $msys2_root/clang64/bin ]]; then
        export PATH="$msys2_root/clang64/bin:$msys2_root/usr/bin:$PATH"
        export MSYSTEM=CLANG64
    fi
fi
