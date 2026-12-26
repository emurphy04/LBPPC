#!/usr/bin/env bash
# Builds dist/LBPPC-<version>-linux-x86_64.AppImage (and its .sha256) from a Linux build (bash build.sh first):
# the launcher frozen with PyInstaller (no Python needed on the player's PC; it runs run.py and the preparation
# scripts with --script), the game (bin/LBPPC-Game, bin/gpu/libbbgpu.so), the libraries it needs that a desktop or
# SteamOS may not have (lib/), the scripts, tools and documents. No game files: players point the launcher at their
# own copy. The player's files live in ~/.local/share/LBPPC (packaging/linux/AppRun).
# The launcher is the Qt one (launcher/lbppc_qt.py): a native Wayland window on a Wayland desktop, X11 otherwise.
# Made on Ubuntu 24.04 (.github/workflows/linux-appimage.yml): the oldest system it runs on has that glibc (2.39).
# Needs: python3 with venv (python3-venv), Pillow for the icon, patchelf, file, and appimagetool (APPIMAGETOOL, or
# on PATH). The Linux launcher is Qt; it does not import the Tk launcher or bundle Tk.
set -euo pipefail
cd -- "$(dirname -- "$0")/../.."
[[ -f out/LBPPC-Game && -f out/gpu/libbbgpu.so ]] || { echo 'Build first: bash build.sh' >&2; exit 1; }
version=$(sed -n "s/^VERSION = '\(.*\)'$/\1/p" launcher/lbppc_core.py)
appimagetool=${APPIMAGETOOL:-$(command -v appimagetool || true)}
[[ -n $appimagetool ]] || { echo 'Need appimagetool (APPIMAGETOOL=path)' >&2; exit 1; }

# The launcher, frozen.
python=${PYTHON:-python3}
# A venv made on another machine (a build folder shared with the host, or a different Python) cannot be used here:
# its packages are for that Python. Make it again when they are not found.
# Also reject a venv whose Python/extensions need a newer glibc than the AppImage target: building the launcher on a
# rolling distro (new glibc) would bundle .so files that fail to load on older systems (e.g. "GLIBC_2.44 not found").
glibc_max=${LBPPC_MAX_GLIBC:-2.39}
if [[ -x out/pyenv-linux/bin/python ]]; then
    bad=0
    if ! out/pyenv-linux/bin/python -c \
            'import importlib.util as u; raise SystemExit(not all(u.find_spec(m) for m in ("pip", "PyInstaller", "PIL", "PySide6")))' \
            >/dev/null 2>&1; then
        bad=1
    else
        need=$( (objdump -T out/pyenv-linux/bin/python out/pyenv-linux/lib/python*/lib-dynload/*.so 2>/dev/null || true) |
                grep -o 'GLIBC_2\.[0-9]*' | sort -t. -k2 -n -u | tail -1)
        if [[ -n $need ]]; then
            need_minor=${need##*.}
            max_minor=${glibc_max##*.}
            if (( need_minor > max_minor )); then
                echo "out/pyenv-linux Python needs $need (> GLIBC_${glibc_max} target): making it again." >&2
                bad=1
            fi
        fi
    fi
    if (( bad )); then
        echo 'out/pyenv-linux holds another Python environment: making it again.' >&2
        rm -rf out/pyenv-linux
    fi
fi
[[ -x out/pyenv-linux/bin/python ]] || "$python" -m venv out/pyenv-linux
out/pyenv-linux/bin/python -m pip install --disable-pip-version-check pyinstaller pillow PySide6-Essentials
hidden=()
for module in argparse base64 bisect collections contextlib ctypes hashlib importlib.util json platform re runpy \
              secrets shutil signal socket struct subprocess tempfile time urllib.request urllib.error zlib \
              launcher_options upscaling_choice upscaling_env frame_rate_env local_players_env trophies; do
    hidden+=(--hidden-import "$module")
done
out/pyenv-linux/bin/python -m PyInstaller --noconfirm --clean --log-level INFO --windowed --name LBPPC \
    --distpath out/pyi-dist-linux --workpath out/pyi-work-linux --specpath out/pyi-work-linux \
    --paths "$PWD/scripts" --paths "$PWD/launcher" "${hidden[@]}" \
    --add-data "$PWD/launcher/fonts:fonts" --add-data "$PWD/launcher/assets:assets" \
    --add-data "$PWD/launcher/lang:lang" "$PWD/launcher/lbppc_qt.py"

appdir=out/AppDir
rm -rf -- "$appdir"
dest=$appdir/opt/lbppc
mkdir -p "$dest/bin/gpu" "$dest/lib" "$dest/docs" "$dest/licenses" "$dest/tools" "$dest/assets"
cp -r out/pyi-dist-linux/LBPPC/. "$dest/"
# The game without its debug information (out/ keeps the symbols for crash reports).
strip --strip-debug -o "$dest/bin/LBPPC-Game" out/LBPPC-Game
strip --strip-debug -o "$dest/bin/gpu/libbbgpu.so" out/gpu/libbbgpu.so
cp out/bb-gpu-capabilities "$dest/bin/"
# The shipped copies look only inside the package (merge M-R7: build.sh links them with the build PC's out/gpu and
# /opt/deps/lib as run paths, which the local-path scan below rightly refused).
patchelf --set-rpath '$ORIGIN/gpu:$ORIGIN/../lib' "$dest/bin/LBPPC-Game"
patchelf --set-rpath '$ORIGIN/../../lib' "$dest/bin/gpu/libbbgpu.so"
chmod 755 "$dest/bin/LBPPC-Game" "$dest/bin/gpu/libbbgpu.so" "$dest/bin/bb-gpu-capabilities"

# Libraries: everything the game loads except what every Linux desktop has and must come from the system (the C
# library, the graphics driver and Vulkan loader, X11/Wayland, sound, OpenSSL, zlib). SDL3 loads the display and
# sound libraries itself when it needs them.
# Whole names up to .so: a bare prefix took libminiupnpc for libm (and libcrypto, libcap for libc), leaving it out.
system='^(ld-linux[-a-z0-9_]*|libc|libm|libdl|libpthread|librt|libresolv|libutil|libgcc_s|libstdc\+\+|libvulkan|'
system+='libX[-A-Za-z0-9]*|libxcb[-a-z0-9]*|libwayland-[a-z]+|libxkbcommon[-a-z0-9]*|libdecor-[0-9]+|libdrm[_a-z]*|'
system+='libgbm|libGL|libGLX|libEGL|libOpenGL|libGLdispatch|libasound|libpulse[-a-z]*|libpipewire-[0-9.]+|libjack|'
system+='libdbus-[0-9]+|libudev|libsystemd|libz|libssl|libcrypto|libexpat|libffi|libuuid|libcap|liblzma|libzstd|'
system+='liblz4|libgcrypt|libgpg-error|libbsd|libmd)\.so'
bundled=()
for elf in out/LBPPC-Game out/gpu/libbbgpu.so; do
    while read -r name path; do
        [[ -n $path && -f $path ]] || continue
        [[ $name == */* ]] && continue  # ldd can name the loader by path (/lib64/ld-linux-x86-64.so.2)
        [[ $name =~ $system ]] && continue
        [[ $name == libbbgpu.so ]] && continue  # bin/gpu/libbbgpu.so, found through the game's $ORIGIN/gpu
        [[ -f $dest/lib/$name ]] && continue
        cp -L "$path" "$dest/lib/$name"
        bundled+=("$name")
    done < <(ldd "$elf" | awk '$2 == "=>" {print $1, $3}')
done
# Their own dependencies (FFmpeg's, SDL3's) are found next to them.
for library in "$dest"/lib/*.so*; do
    [[ -f $library ]] && patchelf --set-rpath '$ORIGIN' "$library"
done
echo "Bundled: ${bundled[*]:-nothing}"
# The C++ library the game was built with, for systems whose own is older (run.py uses it only then).
needs=$(objdump -T out/LBPPC-Game out/gpu/libbbgpu.so "$dest"/lib/*.so* 2>/dev/null |
        grep -o 'GLIBCXX_3\.4\.[0-9]*' | sort -t. -k3 -n -u | tail -1)
mkdir -p "$dest/lib/compat"
cp -L "$(g++ -print-file-name=libstdc++.so.6)" "$dest/lib/compat/libstdc++.so.6"
cp -L "$(gcc -print-file-name=libgcc_s.so.1)" "$dest/lib/compat/libgcc_s.so.1"
echo "$needs" > "$dest/lib/compat/NEEDS"
echo "C++ library needed: ${needs:-none}"
glibc=$( (objdump -T out/LBPPC-Game out/gpu/libbbgpu.so "$dest"/lib/*.so* 2>/dev/null;           find "$dest" -type f \( -name '*.so' -o -name '*.so.*' -o -name 'python3*' \) -print0 2>/dev/null | xargs -0 -r objdump -T 2>/dev/null) |
        grep -o 'GLIBC_2\.[0-9]*' | sort -t. -k2 -n -u | tail -1)
echo "Needs glibc: $glibc"
glibc_max=${LBPPC_MAX_GLIBC:-2.39}
if [[ -n $glibc ]]; then
    glibc_minor=${glibc##*.}
    max_minor=${glibc_max##*.}
    if (( glibc_minor > max_minor )); then
        echo "ERROR: packaged binaries need $glibc, but the AppImage target is GLIBC_${glibc_max} max." >&2
        echo "This usually means the launcher was frozen with a host Python newer than the Docker image (PyInstaller bundles its extensions)." >&2
        echo "Build/package inside the Ubuntu 24.04 Docker image (packaging/linux/README.md), or set LBPPC_MAX_GLIBC intentionally." >&2
        exit 1
    fi
fi

# The shader list (tools/shader_list.py): recorded pipelines and where their shaders are, no game code. Only one
# recorded with this game's shader build (the 16 characters after the header; the game refuses another build's).
# (Recorded on Windows: the shader build is the same on Linux, a fingerprint of the sources.)
list_build=$( [[ -f out/lbp3-shaders.bin && $(head -c 8 out/lbp3-shaders.bin) == LBPSLST3 ]] &&
              head -c 36 out/lbp3-shaders.bin | tail -c 16 || true)
if [[ -n $list_build ]] && grep -qaF "$list_build" out/gpu/libbbgpu.so; then
    cp out/lbp3-shaders.bin "$dest/bin/"
    echo "Shader list: shader build $list_build"
elif [[ -f out/lbp3-shaders.bin ]]; then
    echo "WARNING: no shader list in this package: out/lbp3-shaders.bin (shader build ${list_build:-unknown}) is" \
         'not for this game build; record it again (tools/shader_list.py, "Rebuild")' >&2
else
    echo 'No shader list in this package (tools/shader_list.py)' >&2
fi
cp -r scripts "$dest/"
cp tools/shadnet_account.py tools/refresh_account.py "$dest/tools/"
# The on-screen keyboard's English word list with its licence notice (data/osk/NOTICE.md), beside bin/.
mkdir -p "$dest/data" && cp -r data/osk "$dest/data/"
# The default controls: packaging/input.ini (the working copy, input.ini, is the developer's and is not in git).
cp packaging/input.ini "$dest/input.ini"
cp run.py LICENSE LICENSE-GPL-2.0 README.md "$dest/"
# Test builds: the switches' template (players copy it to ~/.local/share/LBPPC/beta.env; run.py reads it there).
[[ $version == *-* ]] && cp packaging/beta.env "$dest/beta.env.example"
cp launcher/assets/logo-128.rgba "$dest/assets/"  # the game window's icon (run.py)
cp docs/online.md docs/troubleshooting.md "$dest/docs/"
cp gpu/third_party/httplib/LICENSE "$dest/licenses/cpp-httplib-LICENSE.txt"
cp launcher/fonts/Fredoka-OFL.txt "$dest/licenses/"
# The in-game menu's fonts from LittleBigPlanet 3 PC (built into the game: Inter, Fredoka, Patrick Hand, Tabler Icons).
cp gpu/third_party/fonts/LICENSE-*.txt "$dest/licenses/"
cp gpu/bbnet/SHADNET-PORT.md "$dest/licenses/online-code-NOTICE.md"
for package in libsdl3-0 libprotobuf32t64 libzydis4 libfmt9 libxxhash0; do
    [[ -f /usr/share/doc/$package/copyright ]] && cp "/usr/share/doc/$package/copyright" "$dest/licenses/$package-copyright.txt"
done
for license in "${DEPS_PREFIX:-/opt/deps}"/share/licenses/*; do
    [[ -f $license ]] && cp "$license" "$dest/licenses/"
done
find "$dest" -name __pycache__ -prune -exec rm -r {} +
printf 'LBPPC_VERSION=%s\nBUILD=Linux AppImage\nSOURCE=%s\n' "$version" \
    "$(git rev-parse --short HEAD 2>/dev/null || echo unknown)$(git diff --quiet HEAD 2>/dev/null || echo ' (changed)')" \
    > "$dest/VERSION"
# No path of the build PC in what ships (packaging/scan_local_paths.py, from LittleBigPlanet 3 PC): the repository
# and the home folder, as ASCII/UTF-8 and UTF-16, in our binaries (LBPPC with its frozen modules unpacked) and our
# text files. The bundled system libraries are third-party builds, not checked. __FILE__ is repo-relative
# (-fmacro-prefix-map, gpu/CMakeLists.txt).
mine=(--needle "$PWD/" --needle "$HOME/")
binaries=("$dest/LBPPC" "$dest/bin/LBPPC-Game" "$dest/bin/gpu/libbbgpu.so" "$dest/bin/bb-gpu-capabilities")
texts=()
while IFS= read -r -d '' f; do texts+=("$f"); done < <(
    find "$dest/run.py" "$dest/scripts" "$dest/tools" "$dest/docs" "$dest/data" "$dest"/*.md "$dest"/*.ini "$dest/VERSION" \
         -type f -print0 2>/dev/null)
scan() { out/pyenv-linux/bin/python packaging/scan_local_paths.py "$@"; }
if ! { scan "${mine[@]}" "${binaries[@]}" && scan "${mine[@]}" "${texts[@]}"; } > out/path-scan.txt; then
    echo "The package holds paths of the build PC (out/path-scan.txt):" >&2
    head -40 out/path-scan.txt >&2
    exit 1
fi
grep '^Local paths:' out/path-scan.txt

install -m755 packaging/linux/AppRun "$appdir/AppRun"
cp packaging/linux/lbppc.desktop "$appdir/lbppc.desktop"
cp launcher/assets/logo-256.png "$appdir/lbppc.png"  # the stitched globe, 256 px (launcher/lbppc_theme.py)
ln -s lbppc.png "$appdir/.DirIcon"
mkdir -p "$appdir/usr/share/applications" "$appdir/usr/share/icons/hicolor/256x256/apps"
cp packaging/linux/lbppc.desktop "$appdir/usr/share/applications/"
cp "$appdir/lbppc.png" "$appdir/usr/share/icons/hicolor/256x256/apps/lbppc.png"

mkdir -p dist
image=dist/LBPPC-$version-linux-x86_64.AppImage
rm -f "$image" "$image.sha256"
ARCH=x86_64 "$appimagetool" --no-appstream "$appdir" "$image"
(cd dist && sha256sum "$(basename "$image")" > "$(basename "$image").sha256")
ls -l "$image"
cat "$image.sha256"
