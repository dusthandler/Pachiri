#pragma once
// libmpv and FFmpeg are loaded only when they are needed (the first video, the first video thumbnail), the same
// as libmpv-2.dll on Windows: opening photos never pays for the ~200 libraries a full video stack brings along.
// The library names come from the headers Pachiri was built with, so the versions always match.

#include <mpv/client.h>
#include <mpv/render_gl.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/display.h>
#include <libavutil/log.h>
#include <libswscale/swscale.h>
}

#include <string>

// ------------------------------------------------------------------------------------------------ libmpv
#define PACHIRI_MPV_FUNCS(X) \
    X(mpv_create) X(mpv_initialize) X(mpv_terminate_destroy) X(mpv_set_option_string) X(mpv_observe_property) \
    X(mpv_set_wakeup_callback) X(mpv_wait_event) X(mpv_command_async) X(mpv_set_property_async) \
    X(mpv_error_string) X(mpv_render_context_create) X(mpv_render_context_free) X(mpv_render_context_render) \
    X(mpv_render_context_report_swap) X(mpv_render_context_set_update_callback) X(mpv_render_context_update)

namespace mpvf {
#define X(fn) extern decltype(&::fn) fn;
PACHIRI_MPV_FUNCS(X)
#undef X
// Loads libmpv once; false (with a message for the user) if it is not installed
bool Load(std::string& error);
}

// ------------------------------------------------------------------------------------------------ FFmpeg
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(60, 31, 100)
#define PACHIRI_FF_SIDEDATA(X) X(avcodec, av_packet_side_data_get)
#else
#define PACHIRI_FF_SIDEDATA(X) X(avformat, av_stream_get_side_data)
#endif

#define PACHIRI_FF_FUNCS(X) \
    X(avformat, avformat_open_input) X(avformat, avformat_find_stream_info) X(avformat, av_find_best_stream) \
    X(avformat, av_seek_frame) X(avformat, av_read_frame) X(avformat, avformat_close_input) \
    X(avcodec, avcodec_alloc_context3) X(avcodec, avcodec_parameters_to_context) X(avcodec, avcodec_open2) \
    X(avcodec, avcodec_send_packet) X(avcodec, avcodec_receive_frame) X(avcodec, avcodec_free_context) \
    X(avcodec, av_packet_alloc) X(avcodec, av_packet_free) X(avcodec, av_packet_unref) \
    X(avutil, av_frame_alloc) X(avutil, av_frame_free) X(avutil, av_display_rotation_get) X(avutil, av_log_set_level) \
    X(swscale, sws_getContext) X(swscale, sws_scale) X(swscale, sws_freeContext) \
    PACHIRI_FF_SIDEDATA(X)

namespace ff {
#define X(lib, fn) extern decltype(&::fn) fn;
PACHIRI_FF_FUNCS(X)
#undef X
// Loads FFmpeg once (thread-safe); false if it is not available
bool Load();
}
