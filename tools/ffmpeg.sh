#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -euo pipefail
export LC_ALL=C VSLANG=1033 MAKEFLAGS=
args=()
if [[ "$1" == MSVC ]]; then
    export PATH="/usr/bin:$PATH" MSYS2_ARG_CONV_EXCL="-fdebug-prefix-map="
    args=(--toolchain=msvc --arch=x86_64 --target-os=win32 --extra-cflags="-MT -Gy -Gw" --disable-schannel)
    type -p cl.exe link.exe lib.exe make nasm sh || { echo "See docs/video.md for the build tools."; exit 1; }
elif [[ "$(uname)" == Darwin ]]; then
    args=(--disable-videotoolbox --disable-audiotoolbox --disable-coreimage)
fi
./ffmpeg-9.1/configure "${args[@]}" --prefix=stage --enable-small \
    --disable-shared --enable-static --disable-debug --disable-doc --disable-programs \
    --disable-autodetect --disable-network --disable-gpl --disable-version3 --disable-nonfree \
    --disable-avdevice --disable-avfilter --disable-everything \
    --enable-protocol=file --enable-demuxer=mov,matroska,avi,mpegts,flv \
    --enable-parser=h264,hevc,vp8,vp9,mjpeg,mpeg4video,mpegvideo,mpegaudio,aac,opus,vorbis,flac \
    --enable-decoder=h264,hevc,vp9,vp8,mjpeg,mpeg4,mpeg2video,aac,mp3,opus,vorbis,flac,pcm_s16le,pcm_s16be,pcm_s24le,mp2,flv,ac3,eac3
make -j4 prefix=stage install-libs install-headers
