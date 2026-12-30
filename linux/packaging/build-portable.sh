#!/bin/bash
# Builds the portable Linux download: a Pachiri/ folder with the program and every library it needs, packed as
# Pachiri-<version>-linux-x86_64.tar.gz. Unpack and open "pachiri": it works from there, and it can install itself.
#
# The video libraries (libmpv, FFmpeg), LibRaw and lcms2 go in the folder too, but Pachiri loads them only when a video, a
# RAW photo or one with unusual colors is opened.
# Built on Ubuntu 24.04: runs on distributions from 2024 on (glibc 2.39 or newer).
#
# Needs: the build dependencies from the README, patchelf, SDL3 (PKG_CONFIG_PATH pointing at it if it is not in
# the system) and the libheif decoder plugins (libheif-plugin-libde265, libheif-plugin-dav1d).
set -euo pipefail

HERE="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="$HERE/build-portable"
OUT="$BUILD/Pachiri"
VERSION="$(grep -oP '#define PACHIRI_VERSION "\K[^"]+' "$HERE/src/app.cpp")"

rm -rf "$BUILD"
cmake -S "$HERE" -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build "$BUILD"

mkdir -p "$OUT/lib/heif-plugins"
cp "$BUILD/pachiri" "$OUT/"
strip "$OUT/pachiri"
cp -r "$HERE/fonts" "$OUT/fonts"
mkdir -p "$OUT/icons"
cp -r "$HERE/../res/icons/hicolor" "$OUT/icons/"

# Libraries loaded on demand and plugins: they are roots for the dependency scan too
# Full path of a library: in the libdir of its pkg-config package (so /opt prefixes work), else from ldconfig
libpath() {
    local d; d="$(pkg-config --variable=libdir "$2" 2>/dev/null || true)"
    if [ -n "$d" ] && [ -e "$d/$1" ]; then echo "$d/$1"; return; fi
    ldconfig -p | awk -v n="$1" '$1 == n && /x86-64/ { print $NF; exit }'
}
# Value of a numeric macro from a library's headers: inc <header> <pkg-config name> <MACRO>
inc() { echo $(( $(printf '#include <%s>\nPACHIRI_VAL=%s\n' "$1" "$3" | cc -E -P $(pkg-config --cflags "$2") - |
                  grep '^PACHIRI_VAL=' | cut -d= -f2- | sed -E 's/\(unsigned long\)//g; s/([0-9]+)U?L+/\1/g') )); }
ON_DEMAND=()
MPV_MAJOR=$(( $(inc mpv/client.h mpv MPV_CLIENT_API_VERSION) >> 16 ))
for entry in "libmpv.so.$MPV_MAJOR:mpv" \
          "libavformat.so.$(inc libavformat/version_major.h libavformat LIBAVFORMAT_VERSION_MAJOR):libavformat" \
          "libavcodec.so.$(inc libavcodec/version_major.h libavcodec LIBAVCODEC_VERSION_MAJOR):libavcodec" \
          "libswscale.so.$(inc libswscale/version_major.h libswscale LIBSWSCALE_VERSION_MAJOR):libswscale" \
          "libavutil.so.$(inc libavutil/version.h libavutil LIBAVUTIL_VERSION_MAJOR):libavutil" \
          "libraw_r.so.$(inc libraw/libraw_version.h libraw_r LIBRAW_SHLIB_CURRENT):libraw_r" \
          "liblcms2.so.2:lcms2" \
          "libvulkan.so.1:vulkan" "libva.so.2:libva" "libva-drm.so.2:libva-drm"; do
    so="${entry%%:*}"
    p="$(libpath "$so" "${entry##*:}")"
    [ -n "$p" ] || { echo "No se encuentra $so" >&2; exit 1; }
    ON_DEMAND+=("$p")
done
HEIF_PLUGINS="$(pkg-config --variable=libdir libheif)/libheif/plugins"
PLUGINS=()
for p in libheif-libde265.so libheif-dav1d.so; do
    [ -f "$HEIF_PLUGINS/$p" ] || { echo "Falta el plugin $p de libheif" >&2; exit 1; }
    cp "$HEIF_PLUGINS/$p" "$OUT/lib/heif-plugins/"
    PLUGINS+=("$HEIF_PLUGINS/$p")
done

# Never bundled: the system's own copies must be used (C library, graphics drivers, display server, sound
# configuration, fonts), and every Linux desktop has them.
EXCLUDE='^(linux-vdso|ld-linux.*|libc|libm|libdl|libpthread|librt|libresolv|libutil|libanl|libmvec|libBrokenLocale|libgcc_s|libstdc\+\+|libGL|libGLX|libEGL|libGLdispatch|libOpenGL|libGLES.*|libgbm|libdrm.*|libX11|libX11-xcb|libxcb.*|libXau|libXdmcp|libXext|libXfixes|libXi|libXrandr|libXrender|libXcursor|libXinerama|libXss|libXv|libXpresent|libXxf86vm|libxkbcommon.*|libwayland-.*|libasound|libfontconfig|libfreetype|libharfbuzz|libexpat|libz|libudev|libdbus-1|libselinux|libmount|libblkid|libuuid)\.so'

# Libraries from private prefixes (SDL3, FFmpeg, libmpv built with build-deps.sh) must be found by ldd too
export LD_LIBRARY_PATH="$(pkg-config --variable=libdir mpv):$(pkg-config --variable=libdir libavcodec):$(pkg-config --variable=libdir libraw_r):$(pkg-config --variable=libdir sdl3):${LD_LIBRARY_PATH:-}"
declare -A SEEN=()
for p in "${ON_DEMAND[@]}"; do SEEN["$(basename "$p")"]="$p"; done
# Walk the NEEDED entries, not ldd's whole list: what an excluded system library needs is the system's business
# (bundling it would put an older copy in front of the system's newer one)
QUEUE=("$OUT/pachiri" "${ON_DEMAND[@]}" "${PLUGINS[@]}")
while [ ${#QUEUE[@]} -gt 0 ]; do
    f="${QUEUE[0]}"; QUEUE=("${QUEUE[@]:1}")
    declare -A WHERE=()
    while read -r name arrow path _; do
        [ "$arrow" = "=>" ] && [ -f "$path" ] && WHERE["$name"]="$path"
    done < <(ldd "$f")
    for need in $(objdump -p "$f" | awk '$1 == "NEEDED" { print $2 }'); do
        [[ "$need" =~ $EXCLUDE ]] && continue
        [ -n "${SEEN[$need]:-}" ] && continue
        path="${WHERE[$need]:-}"
        [ -n "$path" ] || { echo "No se encuentra $need (de $f)" >&2; exit 1; }
        SEEN["$need"]="$path"
        QUEUE+=("$path")
    done
    unset WHERE
done
for name in "${!SEEN[@]}"; do
    cp -L "${SEEN[$name]}" "$OUT/lib/$name"
done

# libva apart: Pachiri uses the system's (it goes with the graphics driver) and this one only if there is none
mkdir -p "$OUT/lib/va"
mv "$OUT"/lib/libva*.so* "$OUT/lib/va/"

# Each library finds the others next to it; the program looks in lib/
chmod u+w "$OUT"/lib/*.so* "$OUT"/lib/heif-plugins/*.so
for f in "$OUT"/lib/*.so*; do patchelf --set-rpath '$ORIGIN' "$f"; done
for f in "$OUT"/lib/heif-plugins/*.so "$OUT"/lib/va/*.so*; do chmod u+w "$f"; patchelf --set-rpath '$ORIGIN:$ORIGIN/..' "$f"; done
patchelf --set-rpath '$ORIGIN/lib' "$OUT/pachiri"

# Anything the bundled copies still cannot find?
missing=0
for f in "$OUT/pachiri" "$OUT"/lib/*.so* "$OUT"/lib/va/*.so* "$OUT"/lib/heif-plugins/*.so; do
    if env -u LD_LIBRARY_PATH ldd "$f" 2>/dev/null | grep -q "not found"; then echo "Falta algo para $f:" >&2; env -u LD_LIBRARY_PATH ldd "$f" | grep "not found" >&2; missing=1; fi
done
[ $missing = 0 ] || exit 1

# Where each bundled library comes from (Ubuntu package and version), for the GPL/LGPL source offer
if command -v dpkg >/dev/null; then
    {
        echo "Bibliotecas incluidas en lib/ y el paquete de Ubuntu $(. /etc/os-release; echo "$VERSION_ID") del que salen."
        echo "El código fuente de cada una: apt-get source <paquete>=<versión>, o https://launchpad.net/ubuntu/+source/<origen>"
        echo
        printf '%-40s %-36s %-32s %s\n' "BIBLIOTECA" "PAQUETE" "VERSIÓN" "ORIGEN"
        for f in "$OUT"/lib/*.so* "$OUT"/lib/va/*.so* "$OUT"/lib/heif-plugins/*.so; do
            name="$(basename "$f")"
            src="${SEEN[$name]:-$HEIF_PLUGINS/$name}"
            pkg="$( (dpkg -S "$(readlink -f "$src")" 2>/dev/null || true) | head -1 | cut -d: -f1)"
            [ -n "$pkg" ] || pkg="$( (dpkg -S "$src" 2>/dev/null || true) | head -1 | cut -d: -f1)"
            if [ -n "$pkg" ]; then
                ver="$(dpkg-query -W -f='${Version}' "$pkg" 2>/dev/null)"
                orig="$(dpkg-query -W -f='${source:Package}' "$pkg" 2>/dev/null)"
            else
                tag() { grep -oP "^$1=\K\S+" "$HERE/packaging/build-deps.sh"; }
                case "$name" in
                    libSDL3*) pkg="(build-deps.sh)"; ver="SDL $(tag SDL_TAG)"; orig="https://github.com/libsdl-org/SDL" ;;
                    libraw*) pkg="(build-deps.sh)"; ver="LibRaw $(tag LIBRAW_TAG)"; orig="https://github.com/LibRaw/LibRaw" ;;
                    libmpv*) pkg="(build-deps.sh)"; ver="mpv $(tag MPV_TAG)"; orig="https://github.com/mpv-player/mpv" ;;
                    libav*|libsw*) pkg="(build-deps.sh)"; ver="FFmpeg $(tag FFMPEG_TAG)"; orig="https://github.com/FFmpeg/FFmpeg" ;;
                    *) pkg="(compilada aparte)"; ver="-"; orig="-" ;;
                esac
            fi
            printf '%-40s %-36s %-32s %s\n' "$name" "$pkg" "$ver" "$orig"
        done
    } > "$OUT/lib/PAQUETES.txt"
fi

cp "$HERE/packaging/LEEME.txt" "$OUT/"
cp "$HERE/../LICENSE" "$OUT/LICENSE.txt"
cp "$HERE/../THIRD_PARTY_NOTICES.md" "$OUT/"
cp "$HERE/fonts/OFL.txt" "$OUT/fonts/"
RAW_DOC="$(pkg-config --variable=prefix libraw_r)/share/doc/libraw" # where LibRaw's own "make install" leaves it
if [ -f "$RAW_DOC/LICENSE.LGPL" ]; then cat "$RAW_DOC/COPYRIGHT" "$RAW_DOC/LICENSE.LGPL" > "$OUT/lib/LibRaw-LICENSE.txt"; fi
chmod +x "$OUT/pachiri"

TAR="$BUILD/Pachiri-$VERSION-linux-x86_64.tar.gz"
tar -C "$BUILD" -czf "$TAR" Pachiri
echo "Listo: $TAR ($(du -h "$TAR" | cut -f1); $(du -sh "$OUT" | cut -f1) descomprimido, $(ls "$OUT/lib" | wc -l) bibliotecas)"
