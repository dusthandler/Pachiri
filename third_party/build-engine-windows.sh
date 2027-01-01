#!/bin/bash
# Builds the two DLLs that the Windows version brings to open what Windows does not:
#   libmpv-2.dll       the video engine, with only what a player needs: decoders, demuxers, hardware decoding, subtitles and
#                      Direct3D 11. No encoders (so no x264 or x265), network, discs, scripts or Vulkan. The ready-made
#                      builds carry all of that and weigh three times as much. It is the same engine as in Linux
#                      (linux/packaging/build-deps.sh)
#   heif/libheif.dll   HEIC and AVIF photos
#
# Everything goes inside them: they only need what comes with Windows 10. They are built in Linux, with MinGW-w64.
# Ubuntu 24.04 packages:
#   g++-mingw-w64-x86-64-posix nasm meson ninja-build cmake pkg-config python3 git curl xz-utils
#
# Result: $WORK/Pachiri-engine/, with the DLLs, their headers and the licenses. get_deps.ps1 downloads it already built.
set -euo pipefail

WORK="${WORK:-$HOME/pachiri-engine-windows}"
SRC="$WORK/src"
PREFIX="$WORK/prefix"
OUT="$WORK/Pachiri-engine"
T=x86_64-w64-mingw32
JOBS="$(nproc)"

# name  repository  tag
SOURCES="
zlib          madler/zlib                 v1.4
win-iconv     win-iconv/win-iconv         v0.0.10
lcms2         mm2/Little-CMS              lcms2.20
dav1d         videolan/dav1d              1.6.0
nv-headers    FFmpeg/nv-codec-headers     n13.0.19.1
ffmpeg        FFmpeg/FFmpeg               n9.0.3
shaderc       google/shaderc              v2026.5
spirv-cross   KhronosGroup/SPIRV-Cross    vulkan-sdk-1.4.370.0
libplacebo    haasn/libplacebo            v7.387.0
freetype      freetype/freetype           VER-2-14-3
fribidi       fribidi/fribidi             v1.0.16
harfbuzz      harfbuzz/harfbuzz           15.2.0
libass        libass/libass               0.17.5
mpv           mpv-player/mpv              v0.42.0
libde265      strukturag/libde265         v1.1.3
libheif       strukturag/libheif          v1.23.7
"
UCHARDET=0.0.8   # not in GitHub: from the Ubuntu archive, which has the original file

mkdir -p "$SRC" "$PREFIX/lib/pkgconfig" "$PREFIX/include"
cd "$SRC"
while read -r name repo tag; do
    [ -n "$name" ] || continue
    [ -d "$name" ] && [ "$(git -C "$name" describe --tags --exact-match 2>/dev/null)" = "$tag" ] && continue
    rm -rf "${SRC:?}/$name"
    git -c advice.detachedHead=false clone -q --depth 1 --recurse-submodules --shallow-submodules --branch "$tag" "https://github.com/$repo.git" "$name"
done <<< "$SOURCES"
[ -d shaderc/third_party/glslang ] || (cd shaderc && ./utils/git-sync-deps)
if [ ! -d uchardet ]; then
    curl -fsSL -o uchardet.tar.xz "http://archive.ubuntu.com/ubuntu/pool/main/u/uchardet/uchardet_$UCHARDET.orig.tar.xz"
    mkdir uchardet && tar -xJf uchardet.tar.xz -C uchardet --strip-components=1
fi

# ------------------------------------------------------------------------------------------------ tools
export CC="$T-gcc-posix" CXX="$T-g++-posix" AR="$T-gcc-ar-posix" NM="$T-gcc-nm-posix" RANLIB="$T-gcc-ranlib-posix"
export CFLAGS="-O2 -pipe -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00" CXXFLAGS="-O2 -pipe -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00"
export CPPFLAGS="-I$PREFIX/include" LDFLAGS="-L$PREFIX/lib -static"
export PKG_CONFIG_LIBDIR="$PREFIX/lib/pkgconfig" PKG_CONFIG_PATH=
cat > "$WORK/cross.txt" <<EOF
[built-in options]
buildtype = 'release'
default_library = 'static'
wrap_mode = 'nodownload'
prefix = '$PREFIX'
libdir = 'lib'
c_args = ['-D_WIN32_WINNT=0x0A00', '-DWINVER=0x0A00', '-I$PREFIX/include']
cpp_args = ['-D_WIN32_WINNT=0x0A00', '-DWINVER=0x0A00', '-I$PREFIX/include']
c_link_args = ['-L$PREFIX/lib', '-static']
cpp_link_args = ['-L$PREFIX/lib', '-static']
[binaries]
c = '$CC'
cpp = '$CXX'
ar = '$AR'
nm = '$NM'
ranlib = '$RANLIB'
strip = '$T-strip'
windres = '$T-windres'
dlltool = '$T-dlltool'
pkg-config = 'pkg-config'
nasm = 'nasm'
[host_machine]
system = 'windows'
cpu_family = 'x86_64'
cpu = 'x86_64'
endian = 'little'
EOF
CMAKE=(-G Ninja -Wno-dev -DCMAKE_BUILD_TYPE=Release -DCMAKE_SYSTEM_NAME=Windows -DCMAKE_SYSTEM_PROCESSOR=x86_64
       -DCMAKE_C_COMPILER="$CC" -DCMAKE_CXX_COMPILER="$CXX" -DCMAKE_RC_COMPILER="$T-windres" -DCMAKE_ASM_COMPILER="$CC"
       -DCMAKE_AR="$(command -v "$AR")" -DCMAKE_RANLIB="$(command -v "$RANLIB")"
       -DCMAKE_FIND_ROOT_PATH="$PREFIX" -DCMAKE_FIND_ROOT_PATH_MODE_PROGRAM=NEVER -DCMAKE_FIND_ROOT_PATH_MODE_LIBRARY=ONLY
       -DCMAKE_FIND_ROOT_PATH_MODE_INCLUDE=ONLY -DCMAKE_INSTALL_PREFIX="$PREFIX" -DCMAKE_INSTALL_LIBDIR=lib
       -DBUILD_SHARED_LIBS=OFF -DCMAKE_POLICY_VERSION_MINIMUM=3.5)

# Each piece once: a mark says that it is done
step() { # name, command...
    local name="$1"; shift
    [ -e "$WORK/.done-$name" ] && return 0
    echo "==== $name ($(date +%H:%M:%S))"
    (cd "$SRC/$name" && "$@") > "$WORK/$name.log" 2>&1 || { tail -40 "$WORK/$name.log"; echo "FALLO en $name"; exit 1; }
    touch "$WORK/.done-$name"
}
with_cmake() { rm -rf _build; cmake -S . -B _build "${CMAKE[@]}" "$@"; cmake --build _build -j "$JOBS"; cmake --install _build; }
with_meson() { rm -rf _build; env -u CFLAGS -u CXXFLAGS -u CPPFLAGS -u LDFLAGS meson setup _build --cross-file "$WORK/cross.txt" "$@"; meson compile -C _build -j "$JOBS"; meson install -C _build; }

# ------------------------------------------------------------------------------------------------ pieces
build_zlib() {
    make -f win32/Makefile.gcc -j"$JOBS" PREFIX="$T-" CC="$CC" AR="$AR" LOC="$CFLAGS" libz.a
    make -f win32/Makefile.gcc PREFIX="$T-" CC="$CC" AR="$AR" install SHARED_MODE=0 \
        INCLUDE_PATH="$PREFIX/include" LIBRARY_PATH="$PREFIX/lib" BINARY_PATH="$PREFIX/bin"
}
build_win_iconv() {
    "$CC" $CFLAGS -DUSE_LIBICONV_DLL=0 -c win_iconv.c -o win_iconv.o
    "$AR" rcs "$PREFIX/lib/libiconv.a" win_iconv.o
    cp iconv.h "$PREFIX/include/"
}
build_nv_headers() { make PREFIX="$PREFIX" install; }
build_ffmpeg() {
    rm -rf _build && mkdir _build && cd _build
    ../configure --prefix="$PREFIX" --pkg-config=pkg-config --pkg-config-flags=--static --target-os=mingw32 --arch=x86_64 \
        --enable-cross-compile --cross-prefix="$T-" --cc="$CC" --cxx="$CXX" --ar="$AR" --nm="$NM" --ranlib="$RANLIB" \
        --extra-cflags="$CFLAGS -I$PREFIX/include" --extra-ldflags="-L$PREFIX/lib" \
        --enable-static --disable-shared --disable-programs --disable-doc --disable-debug \
        --enable-gpl --enable-version3 \
        --disable-avdevice --disable-devices \
        --disable-encoders --enable-encoder=png,mjpeg \
        --disable-muxers --disable-network --disable-protocols --enable-protocol=file,pipe,data \
        --disable-filters --enable-filter=aformat,aresample,anull,null,format,scale,transpose,hflip,vflip,rotate,yadif,bwdif,crop,pad,setsar,setdar,fps,volume,atempo,buffer,buffersink,abuffer,abuffersink,hwupload,hwdownload \
        --enable-libdav1d --enable-zlib --disable-bzlib --disable-lzma --disable-iconv --disable-schannel --disable-sdl2 \
        --enable-d3d11va --enable-dxva2 --enable-ffnvcodec --enable-nvdec --enable-cuvid \
        --disable-vulkan --disable-nvenc --disable-amf --disable-mediafoundation --disable-d3d12va
    make -j"$JOBS"
    make install
}
build_spirv_cross() {
    with_cmake -DSPIRV_CROSS_SHARED=OFF -DSPIRV_CROSS_STATIC=ON -DSPIRV_CROSS_CLI=OFF -DSPIRV_CROSS_ENABLE_TESTS=OFF
    # libplacebo and mpv ask for the library of the DLL: this says that the static ones are the same
    cat > "$PREFIX/lib/pkgconfig/spirv-cross-c-shared.pc" <<PC
prefix=$PREFIX
libdir=\${prefix}/lib
includedir=\${prefix}/include/spirv_cross
Name: spirv-cross-c-shared
Description: SPIRV-Cross, static
Version: $(sed -n 's/^set(spirv-cross-abi-major \(.*\))/\1/p' CMakeLists.txt).$(sed -n 's/^set(spirv-cross-abi-minor \(.*\))/\1/p' CMakeLists.txt).0
Libs: -L\${libdir} -lspirv-cross-c -lspirv-cross-hlsl -lspirv-cross-msl -lspirv-cross-cpp -lspirv-cross-reflect -lspirv-cross-glsl -lspirv-cross-util -lspirv-cross-core -lstdc++
Cflags: -I\${includedir}
PC
}
build_shaderc() {
    with_cmake -DSHADERC_SKIP_TESTS=ON -DSHADERC_SKIP_EXAMPLES=ON -DSHADERC_SKIP_COPYRIGHT_CHECK=ON -DSPIRV_SKIP_EXECUTABLES=ON \
        -DENABLE_GLSLANG_BINARIES=OFF
    cp "$PREFIX/lib/pkgconfig/shaderc_combined.pc" "$PREFIX/lib/pkgconfig/shaderc.pc"
    sed -i 's/^Libs:.*/& -lstdc++/' "$PREFIX/lib/pkgconfig/shaderc.pc"
}
build_uchardet() { with_cmake -DBUILD_BINARY=OFF -DBUILD_STATIC=ON; }
build_mpv() {
    # With prefer_static, meson only looks for iconv in the folders of the compiler: it is given already linked
    with_meson -Dc_link_args="-L$PREFIX/lib -static -liconv" -Dcpp_link_args="-L$PREFIX/lib -static -liconv" -Dlibmpv=true -Dcplayer=false -Ddefault_library=shared -Dprefer_static=true -Dgpl=true -Dtests=false -Dbuild-date=false \
        -Dlua=disabled -Djavascript=disabled -Dlibarchive=disabled -Dlibbluray=disabled -Ddvdnav=disabled -Dcdda=disabled \
        -Ddvbin=disabled -Dlibavdevice=disabled -Dlibcurl=disabled -Drubberband=disabled -Dsubrandr=disabled -Dzimg=disabled \
        -Dvapoursynth=disabled -Dcplugins=disabled -Djpeg=disabled -Dsdl2-gamepad=disabled -Dsdl2-audio=disabled -Dsdl2-video=disabled \
        -Dopenal=disabled -Djack=disabled -Dcaca=disabled -Dsixel=disabled -Dvulkan=disabled -Damf=disabled -Degl-angle=disabled \
        -Dwin32-smtc=disabled -Dmanpage-build=disabled -Dhtml-build=disabled -Dpdf-build=disabled \
        -Diconv=enabled -Duchardet=enabled -Dlcms2=enabled -Dzlib=enabled -Dwasapi=enabled \
        -Dd3d11=enabled -Dshaderc=enabled -Dspirv-cross=enabled -Dd3d-hwaccel=enabled -Dd3d9-hwaccel=enabled -Dgl=enabled -Dgl-win32=enabled \
        -Dcuda-hwaccel=enabled -Dcuda-interop=enabled
}

# The HEIC and AVIF photos: a DLL of its own, with the decoders of both inside
build_libheif() {
    CXXFLAGS="$CXXFLAGS -DLIBDE265_STATIC_BUILD" with_cmake -DBUILD_SHARED_LIBS=ON -DENABLE_PLUGIN_LOADING=OFF \
        -DWITH_LIBDE265=ON -DWITH_LIBDE265_PLUGIN=OFF -DWITH_DAV1D=ON -DWITH_DAV1D_PLUGIN=OFF \
        -DWITH_X265=OFF -DWITH_X264=OFF -DWITH_OpenH264_DECODER=OFF -DWITH_AOM_DECODER=OFF -DWITH_AOM_ENCODER=OFF \
        -DWITH_LIBSHARPYUV=OFF -DWITH_EXAMPLES=OFF -DWITH_GDK_PIXBUF=OFF -DBUILD_TESTING=OFF -DBUILD_DOCUMENTATION=OFF
}

step zlib        build_zlib
step win-iconv   build_win_iconv
step nv-headers  build_nv_headers
step lcms2       with_meson -Dtests=disabled -Dutils=false
step dav1d       with_meson -Denable_tools=false -Denable_tests=false
step uchardet    build_uchardet
step freetype    with_meson -Dbzip2=disabled -Dbrotli=disabled -Dpng=disabled -Dharfbuzz=disabled -Dzlib=system
step fribidi     with_meson -Dtests=false -Ddocs=false -Dbin=false
step harfbuzz    with_meson -Dtests=disabled -Ddocs=disabled -Dutilities=disabled -Dglib=disabled -Dgobject=disabled -Dcairo=disabled -Dicu=disabled -Dfreetype=enabled
step libass      with_meson -Dfontconfig=disabled -Ddirectwrite=enabled -Dasm=enabled
step ffmpeg      build_ffmpeg
step spirv-cross build_spirv_cross
step shaderc     build_shaderc
step libplacebo  with_meson -Ddemos=false -Dtests=false -Dvulkan=disabled -Dopengl=enabled -Dd3d11=enabled -Dshaderc=enabled -Dglslang=disabled -Dlcms=enabled -Dunwind=disabled
step mpv         build_mpv
step libde265    with_cmake -DENABLE_SDL=OFF -DENABLE_DECODER=OFF
step libheif     build_libheif

# ------------------------------------------------------------------------------------------------ result
rm -rf "${OUT:?}"
mkdir -p "$OUT/heif" "$OUT/include/mpv" "$OUT/include/libheif"
cp "$PREFIX/bin/libmpv-2.dll" "$OUT/"
cp "$PREFIX/bin/libheif.dll" "$OUT/heif/"
"$T-strip" --strip-unneeded "$OUT/libmpv-2.dll" "$OUT/heif/libheif.dll"
cp "$PREFIX"/include/mpv/*.h "$OUT/include/mpv/"
cp "$PREFIX"/include/libheif/*.h "$OUT/include/libheif/"

# The licenses of everything that is inside, with their texts
license() { # what, license, files...
    printf '\n\n================================================================================\n%s\n%s\n' "$1" "$2"
    shift 2
    for f in "$@"; do printf -- '--------------------------------------------------------------------------------\n'; tr -d '\r' < "$f"; done
}
tag() { echo "$SOURCES" | awk -v n="$1" '$1 == n { print "https://github.com/" $2 "  (" $3 ")" }'; }
{
    echo "What is inside libmpv-2.dll and heif\\libheif.dll, which come with Pachiri for Windows."
    echo "Built from the official source code, without changes, with third_party/build-engine-windows.sh of"
    echo "https://github.com/dusthandler/Pachiri"
    echo
    echo "libmpv-2.dll as a whole is under the GNU GPL, version 3 or later: its text is in LICENSE.txt."
    cd "$SRC"
    license "mpv  $(tag mpv)" "GPL-2.0-or-later" mpv/Copyright
    license "FFmpeg  $(tag ffmpeg)" "GPL-3.0-or-later as built here" ffmpeg/LICENSE.md
    license "libplacebo  $(tag libplacebo)
FriBidi  $(tag fribidi)" "LGPL-2.1-or-later" libplacebo/LICENSE
    license "glad and fast_float, inside libplacebo" "MIT" libplacebo/3rdparty/glad/LICENSE libplacebo/3rdparty/fast_float/LICENSE-MIT
    license "libheif  $(tag libheif)  (in heif\\libheif.dll)
libde265  $(tag libde265)  (in heif\\libheif.dll)" "LGPL-3.0-or-later. It adds to the GPL, whose text is in LICENSE.txt" ffmpeg/COPYING.LGPLv3
    license "dav1d  $(tag dav1d)  (in both)" "BSD-2-Clause" dav1d/COPYING
    license "libass  $(tag libass)" "ISC" libass/COPYING
    license "FreeType  $(tag freetype)" "FreeType License" freetype/docs/FTL.TXT
    license "HarfBuzz  $(tag harfbuzz)" "MIT" harfbuzz/COPYING
    license "uchardet $UCHARDET  https://www.freedesktop.org/wiki/Software/uchardet/" "MPL-1.1, GPL-2.0-or-later or LGPL-2.1-or-later" uchardet/COPYING
    license "Little CMS  $(tag lcms2)" "MIT" lcms2/LICENSE
    license "zlib  $(tag zlib)" "zlib" zlib/LICENSE
    license "win-iconv  $(tag win-iconv)" "Public domain"
    license "nv-codec-headers  $(tag nv-headers)" "MIT" <(sed -n '/^ \* Copyright/,/^ \*\//p' nv-headers/include/ffnvcodec/dynlink_loader.h | sed 's/^ \*\/\{0,1\} \{0,1\}//')
    license "shaderc  $(tag shaderc)
SPIRV-Tools, which comes with it
SPIRV-Cross  $(tag spirv-cross)" "Apache-2.0" shaderc/LICENSE
    license "glslang, which comes with shaderc" "BSD-3-Clause and others" shaderc/third_party/glslang/LICENSE.txt
    license "GCC runtime libraries (libgcc, libstdc++)" "GPL-3.0-or-later with the GCC Runtime Library Exception 3.1"
    license "MinGW-w64 runtime and winpthreads" "ZPL-2.1, MIT and public domain" /usr/share/doc/mingw-w64-common/copyright
} > "$OUT/THIRD_PARTY_LICENSES.txt"
sed -i 's/$/\r/' "$OUT/THIRD_PARTY_LICENSES.txt"   # for Notepad

for dll in "$OUT/libmpv-2.dll" "$OUT/heif/libheif.dll"; do
    ls -l "$dll"
    echo "  needs from Windows: $("$T-objdump" -p "$dll" | sed -n 's/.*DLL Name: //p' | sort -fu | tr '\n' ' ')"
done
