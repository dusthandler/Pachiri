#!/bin/bash
# Builds the libraries that go in the portable Linux download and are not (or not suitably) in the distributions:
# SDL3, and the video engine: FFmpeg and libmpv with only what a player
# needs (decoders, demuxers, hardware decoding; no encoders, network or extras). The distributions' builds pull
# in ~200 libraries (encoders, speech synthesis, Blu-ray, Samba…); these need a few dozen.
#
# Installs into $PREFIX (default /opt/pachiri-deps). Then build Pachiri against it:
#   PKG_CONFIG_PATH=$PREFIX/lib/pkgconfig packaging/build-portable.sh
#
# Ubuntu 24.04 packages needed (besides Pachiri's own build dependencies):
#   nasm meson libplacebo-dev libass-dev libva-dev libdav1d-dev libffmpeg-nvenc-dev libpipewire-0.3-dev
#   libpulse-dev libasound2-dev libuchardet-dev liblcms2-dev libx11-dev libxpresent-dev libxss-dev libxrandr-dev
#   libxinerama-dev wayland-protocols libwayland-dev libxkbcommon-dev libegl-dev libdrm-dev libgbm-dev
#   libdisplay-info-dev zlib1g-dev libbz2-dev
set -euo pipefail

PREFIX="${PREFIX:-/opt/pachiri-deps}"
SRC="${SRC:-$HOME/pachiri-deps-src}"
SDL_TAG=release-3.4.22
FFMPEG_TAG=n7.1.1
MPV_TAG=v0.40.0
JOBS="$(nproc)"

mkdir -p "$SRC"
cd "$SRC"
[ -d SDL ] || git clone --depth 1 --branch "$SDL_TAG" https://github.com/libsdl-org/SDL.git SDL
[ -d ffmpeg ] || git clone --depth 1 --branch "$FFMPEG_TAG" https://github.com/FFmpeg/FFmpeg.git ffmpeg
[ -d mpv ] || git clone --depth 1 --branch "$MPV_TAG" https://github.com/mpv-player/mpv.git mpv

# ---------------------------------------------------------------------------------------------------- SDL3
cmake -S "$SRC/SDL" -B "$SRC/SDL/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$PREFIX" \
    -DCMAKE_INSTALL_LIBDIR=lib -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF
cmake --build "$SRC/SDL/build"
cmake --install "$SRC/SDL/build"

# ---------------------------------------------------------------------------------------------------- FFmpeg
cd "$SRC/ffmpeg"
./configure --prefix="$PREFIX" --enable-shared --disable-static --disable-programs --disable-doc \
    --enable-gpl --enable-version3 --disable-debug \
    --disable-avdevice --disable-postproc --disable-devices \
    --disable-encoders --enable-encoder=png,mjpeg \
    --disable-muxers --disable-network --disable-protocols --enable-protocol=file,pipe,data \
    --disable-filters --enable-filter=aformat,aresample,anull,null,format,scale,transpose,hflip,vflip,rotate,yadif,bwdif,crop,pad,setsar,setdar,fps,volume,atempo,buffer,buffersink,abuffer,abuffersink,hwupload,hwdownload,scale_vaapi,deinterlace_vaapi \
    --enable-libdav1d --enable-zlib --enable-bzlib \
    --enable-vaapi --enable-libdrm --enable-ffnvcodec --enable-nvdec --enable-cuvid \
    --disable-vulkan --disable-vdpau --disable-nvenc \
    --disable-xlib --disable-libxcb --disable-sdl2 --disable-iconv --disable-lzma --disable-alsa --disable-sndio
make -j"$JOBS"
make install

# ---------------------------------------------------------------------------------------------------- libmpv
cd "$SRC/mpv"
export PKG_CONFIG_PATH="$PREFIX/lib/pkgconfig:${PKG_CONFIG_PATH:-}"
rm -rf build
meson setup build --prefix="$PREFIX" --libdir=lib --buildtype=release \
    -Dlibmpv=true -Dcplayer=false -Dgpl=true -Dtests=false -Dbuild-date=false \
    -Dlua=disabled -Djavascript=disabled -Dlibarchive=disabled -Dlibbluray=disabled -Ddvdnav=disabled \
    -Dcdda=disabled -Ddvbin=disabled -Drubberband=disabled -Dzimg=disabled -Dvapoursynth=disabled \
    -Dsdl2=disabled -Dsdl2-audio=disabled -Dsdl2-video=disabled -Dsdl2-gamepad=disabled -Djpeg=disabled \
    -Dlibavdevice=disabled -Dcaca=disabled -Dsixel=disabled -Djack=disabled -Dopenal=disabled \
    -Doss-audio=disabled -Dsndio=disabled -Dvdpau=disabled -Dxv=disabled -Dvulkan=disabled \
    -Dshaderc=disabled -Dspirv-cross=disabled \
    -Dalsa=enabled -Dpulse=enabled -Dpipewire=enabled -Duchardet=enabled -Dlcms2=enabled -Dzlib=enabled \
    -Dgl=enabled -Degl=enabled -Dx11=enabled -Degl-x11=enabled -Dwayland=enabled -Degl-wayland=enabled \
    -Ddrm=enabled -Dgbm=enabled -Dvaapi=enabled -Dvaapi-x11=enabled -Dvaapi-wayland=enabled -Dvaapi-drm=enabled \
    -Dcuda-hwaccel=enabled -Dcuda-interop=enabled \
    -Dmanpage-build=disabled -Dhtml-build=disabled -Dpdf-build=disabled
meson compile -C build
meson install -C build
echo "Listo: FFmpeg $FFMPEG_TAG y libmpv $MPV_TAG en $PREFIX"
