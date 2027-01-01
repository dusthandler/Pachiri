#include "video.h"
#include "dynload.h"
#include "gl.h"
#include "icons.h"

#include <algorithm>
#include <atomic>
#include <clocale>
#include <cmath>
#include <cstring>
#include <filesystem>

#include <fcntl.h>
#include <unistd.h>

namespace {

std::atomic<bool> g_renderUpdate{ false };

std::string FormatTime(double sec) {
    if (!(sec >= 0.0) || !std::isfinite(sec)) sec = 0.0;
    long long t = (long long)std::floor(sec + 0.0001);
    long long h = t / 3600, m = (t / 60) % 60, s = t % 60;
    char buf[32];
    if (h > 0) snprintf(buf, sizeof(buf), "%lld:%02lld:%02lld", h, m, s);
    else snprintf(buf, sizeof(buf), "%lld:%02lld", m, s);
    return buf;
}

std::string SpeedLabel(double s) {
    char buf[32];
    snprintf(buf, sizeof(buf), "%g×", std::round(s * 100.0) / 100.0);
    std::string r = buf;
    for (auto& c : r) if (c == '.') c = ',';
    return r;
}

// Audio and subtitle languages to prefer, from the system language (es_ES.UTF-8 -> "es,spa,...")
std::string LocaleLanguages() {
    const char* l = getenv("LC_ALL");
    if (!l || !*l) l = getenv("LC_MESSAGES");
    if (!l || !*l) l = getenv("LANG");
    std::string code = (l && strlen(l) >= 2) ? std::string(l, 2) : "es";
    struct { const char* two; const char* three; } map[] = {
        { "es", "spa" }, { "en", "eng" }, { "ca", "cat" }, { "fr", "fre,fra" }, { "de", "ger,deu" }, { "it", "ita" },
        { "pt", "por" }, { "ja", "jpn" }, { "eu", "baq,eus" }, { "gl", "glg" }, { "nl", "dut,nld" }, { "fi", "fin" } };
    std::string out = code;
    for (auto& m : map) if (code == m.two) { out += ","; out += m.three; }
    return out;
}

void* GetProc(void*, const char* name) { return (void*)SDL_GL_GetProcAddress(name); }

// Rendering happens on this same thread, with MPV_RENDER_PARAM_ADVANCED_CONTROL: every call into the mpv core
// from here must be asynchronous, or the core can wait for a frame while we wait for the core (deadlock).
void SetPropString(mpv_handle* h, const char* name, const char* value) {
    mpvf::mpv_set_property_async(h, 0, name, MPV_FORMAT_STRING, &value);
}

// Who draws the window. It decides how videos are decoded.
enum class Gpu { Software, Nvidia, Mesa };

Gpu DrawingGpu() {
    auto name = [](GLenum what) { const GLubyte* s = gl::glGetString(what); return std::string(s ? reinterpret_cast<const char*>(s) : ""); };
    const std::string renderer = name(GL_RENDERER);
    for (const char* soft : { "llvmpipe", "softpipe", "Software", "swrast" })
        if (renderer.find(soft) != std::string::npos) return Gpu::Software; // no graphics card (virtual machines)
    return name(GL_VENDOR).find("NVIDIA Corporation") != std::string::npos ? Gpu::Nvidia : Gpu::Mesa;
}

// The device of the GPU that draws the window (/dev/dri/renderD128...), or -1
int OpenRenderNode() {
    constexpr int kDevice = 0x322C, kRenderNodeFile = 0x3377; // EGL_DEVICE_EXT, EGL_DRM_RENDER_NODE_FILE_EXT
    auto displayAttrib = reinterpret_cast<unsigned (*)(void*, int, intptr_t*)>(SDL_EGL_GetProcAddress("eglQueryDisplayAttribEXT"));
    auto deviceString = reinterpret_cast<const char* (*)(void*, int)>(SDL_EGL_GetProcAddress("eglQueryDeviceStringEXT"));
    void* display = SDL_EGL_GetCurrentDisplay();
    intptr_t device = 0;
    if (display && displayAttrib && deviceString && displayAttrib(display, kDevice, &device) && device) {
        if (const char* node = deviceString(reinterpret_cast<void*>(device), kRenderNodeFile)) return open(node, O_RDWR | O_CLOEXEC);
    }
    // The driver does not say which one it is: safe to guess only if there is just one
    int found = -1;
    for (int i = 128; i < 144; ++i) {
        int fd = open(("/dev/dri/renderD" + std::to_string(i)).c_str(), O_RDWR | O_CLOEXEC);
        if (fd < 0) continue;
        if (found >= 0) { close(fd); close(found); return -1; }
        found = fd;
    }
    return found;
}

} // namespace

bool VideoPlayer::Open(SDL_Window* win, const std::string& path, double volume, bool muted, double startAt, std::string& error) {
    const bool audio = pachiri_audio::IsAudio(path);
    if (mpv_ && audio != audio_) Close(); // one is made to show video and the other is not
    audio_ = audio;
    win_ = win;
    path_ = path;
    if (!mpv_) {
        if (!mpvf::Load(error)) return false;
        setlocale(LC_NUMERIC, "C"); // libmpv requires it
        mpv_ = mpvf::mpv_create();
        if (!mpv_) { error = "No se pudo crear el reproductor"; return false; }
        auto opt = [&](const char* k, const char* v) { mpvf::mpv_set_option_string(mpv_, k, v); };
        opt("vo", audio_ ? "null" : "libmpv"); // the cover is asked for and drawn here: see AskForCover
        opt("config", "no");
        opt("terminal", "no");
        opt("idle", "yes");
        opt("keep-open", "yes");
        opt("input-default-bindings", "no");
        opt("input-vo-keyboard", "no");
        opt("osc", "no");
        opt("load-scripts", "no");
        opt("ytdl", "no");
        opt("osd-level", "0");
        opt("audio-client-name", "Pachiri"); // name in the volume mixer: "video.mp4 - Pachiri"
        opt("title", "${?media-title:${media-title} - }Pachiri");
        opt("ao", "pulse,alsa"); // PipeWire desktops also speak PulseAudio's protocol
        opt("volume-max", "100");
        if (!audio_) {
            // Hardware decoding: NVIDIA's own driver uses NVDEC; the others (Intel, AMD, nouveau) VA-API. Loading only
            // the right one is also faster.
            const Gpu gpu = DrawingGpu();
            opt("hwdec", gpu == Gpu::Software ? "no" : "auto-safe");
            opt("gpu-hwdec-interop", gpu == Gpu::Software ? "no" : gpu == Gpu::Nvidia ? "cuda" : "vaapi");
            opt("background-color", "#141414"); // mpv 0.38 and later
            opt("background", "#141414");       // mpv 0.37 and earlier (same option under its old name)
            // Without a graphics card (virtual machines: OpenGL done by the processor) mpv's default scalers are
            // far too slow; use its light settings there. With a real GPU the default quality stays.
            if (gpu == Gpu::Software) opt("profile", "fast");
        }
        if (const char* log = getenv("PACHIRI_MPV_LOG")) opt("log-file", log); // diagnostics
        if (const char* extra = getenv("PACHIRI_MPV_OPTS")) {                 // diagnostics: "key=value,key=value"
            std::string all = extra;
            size_t a = 0;
            while (a < all.size()) {
                size_t b = all.find(',', a);
                if (b == std::string::npos) b = all.size();
                std::string kv = all.substr(a, b - a);
                size_t eq = kv.find('=');
                if (eq != std::string::npos) opt(kv.substr(0, eq).c_str(), kv.substr(eq + 1).c_str());
                a = b + 1;
            }
        }
        opt("sub-auto", audio_ ? "no" : "fuzzy");
        std::string langs = LocaleLanguages();
        opt("alang", langs.c_str());
        opt("slang", langs.c_str());
        char vol[32];
        snprintf(vol, sizeof(vol), "%d", (int)std::lround(std::clamp(volume, 0.0, 100.0)));
        opt("volume", vol);
        opt("mute", muted ? "yes" : "no");
        if (mpvf::mpv_initialize(mpv_) < 0) {
            mpvf::mpv_terminate_destroy(mpv_);
            mpv_ = nullptr;
            error = "No se pudo iniciar el reproductor";
            return false;
        }
        mpvf::mpv_observe_property(mpv_, 1, "time-pos", MPV_FORMAT_DOUBLE);
        mpvf::mpv_observe_property(mpv_, 2, "duration", MPV_FORMAT_DOUBLE);
        mpvf::mpv_observe_property(mpv_, 3, "pause", MPV_FORMAT_FLAG);
        mpvf::mpv_observe_property(mpv_, 4, "eof-reached", MPV_FORMAT_FLAG);
        mpvf::mpv_observe_property(mpv_, 5, "volume", MPV_FORMAT_DOUBLE);
        mpvf::mpv_observe_property(mpv_, 6, "mute", MPV_FORMAT_FLAG);
        mpvf::mpv_observe_property(mpv_, 7, "track-list", MPV_FORMAT_NODE);
        mpvf::mpv_observe_property(mpv_, 8, "dwidth", MPV_FORMAT_INT64);
        mpvf::mpv_observe_property(mpv_, 9, "dheight", MPV_FORMAT_INT64);
        mpvf::mpv_observe_property(mpv_, 10, "speed", MPV_FORMAT_DOUBLE);
        if (audio_) mpvf::mpv_observe_property(mpv_, 11, "metadata", MPV_FORMAT_NODE);
        if (audio_) mpvf::mpv_observe_property(mpv_, 12, "current-ao", MPV_FORMAT_STRING);
        soundOpen_ = false;
        mpvf::mpv_set_wakeup_callback(mpv_, [](void* d) { auto* self = static_cast<VideoPlayer*>(d); if (self->host_.wake) self->host_.wake(); }, this);
        if (!audio_ && !StartDrawing(error)) return false;
    }
    // New file in the same player
    marginRatio_ = -1.0;
    loaded_ = paused_ = eof_ = false;
    timePos_ = duration_ = 0;
    width_ = height_ = 0;
    tracks_.clear();
    errorText_.clear();
    noSound_ = false;
    pendingSeek_ = startAt;
    DropCover();
    title_.clear();
    artist_.clear();
    album_.clear();
    started_ = false;
    ResetZoom();
    menu_.Close();
    const char* cmd[] = { "loadfile", path.c_str(), nullptr };
    mpvf::mpv_command_async(mpv_, 0, cmd);
    SetPropString(mpv_, "pause", "no");
    Activity();
    hudDirty_ = true;
    return true;
}

// mpv draws the video in our window
bool VideoPlayer::StartDrawing(std::string& error) {
    mpv_opengl_init_params glInit{ GetProc, nullptr };
    int advanced = 1;
    std::vector<mpv_render_param> params = {
        { MPV_RENDER_PARAM_API_TYPE, const_cast<char*>(MPV_RENDER_API_TYPE_OPENGL) },
        { MPV_RENDER_PARAM_OPENGL_INIT_PARAMS, &glInit },
        { MPV_RENDER_PARAM_ADVANCED_CONTROL, &advanced },
    };
    // VA-API opens the GPU directly instead of going through the X11 or Wayland connection: it is the same for
    // both, and through Wayland libva crashes on desktops that no longer have the old wl_drm protocol.
    if (DrawingGpu() == Gpu::Mesa) gpu_.render_fd = OpenRenderNode();
    if (gpu_.render_fd >= 0) params.push_back({ MPV_RENDER_PARAM_DRM_DISPLAY_V2, &gpu_ });
    params.push_back({ MPV_RENDER_PARAM_INVALID, nullptr });
    if (mpvf::mpv_render_context_create(&rctx_, mpv_, params.data()) < 0) {
        mpvf::mpv_terminate_destroy(mpv_);
        mpv_ = nullptr;
        CloseGpu();
        error = "No se pudo iniciar el reproductor de vídeo (OpenGL)";
        return false;
    }
    mpvf::mpv_render_context_set_update_callback(rctx_, [](void* d) {
        g_renderUpdate = true;
        auto* self = static_cast<VideoPlayer*>(d);
        if (self->host_.wake) self->host_.wake();
    }, this);
    return true;
}

void VideoPlayer::CloseGpu() {
    if (gpu_.render_fd >= 0) close(gpu_.render_fd);
    gpu_.render_fd = -1;
}

void VideoPlayer::Close() {
    menu_.Close();
    if (rctx_) { mpvf::mpv_render_context_free(rctx_); rctx_ = nullptr; }
    if (mpv_) { mpvf::mpv_terminate_destroy(mpv_); mpv_ = nullptr; }
    CloseGpu();
    DropCover();
    loaded_ = false;
    draggingSeek_ = draggingVolume_ = panning_ = frameDown_ = false;
}

// The cover of an audio file is, for mpv, a video of a single picture. It can be asked for once the file is playing and it
// is known that there is one: the two things come in either order.
void VideoPlayer::AskForCover() {
    if (!audio_ || !started_ || coverAsked_ != 0) return;
    if (std::none_of(tracks_.begin(), tracks_.end(), [](const TrackInfo& t) { return t.type == "video" && t.selected; })) return;
    coverAsked_ = ++coverCount_; // the answer may come when another file is already open
    const char* cmd[] = { "screenshot-raw", "video", nullptr };
    mpvf::mpv_command_async(mpv_, coverAsked_, cmd);
}

void VideoPlayer::DropCover() {
    cover_ = {};
    coverAsked_ = 0;
    if (coverTex_.id) gl::glDeleteTextures(1, &coverTex_.id);
    coverTex_ = Texture{};
}

void VideoPlayer::ProcessEvents() {
    if (!mpv_) return;
    for (int guard = 0; guard < 1000; ++guard) {
        mpv_event* e = mpvf::mpv_wait_event(mpv_, 0);
        if (!e || e->event_id == MPV_EVENT_NONE) break;
        switch (e->event_id) {
        case MPV_EVENT_PROPERTY_CHANGE: {
            auto* p = static_cast<mpv_event_property*>(e->data);
            switch (e->reply_userdata) {
            case 1: {
                const double old = timePos_;
                timePos_ = (p->format == MPV_FORMAT_DOUBLE) ? *static_cast<double*>(p->data) : 0.0;
                // There are no frames to go with: drawn only when what is seen changes (the second, or the bar by a pixel)
                if (audio_ && std::floor(old) == std::floor(timePos_) && ProgressPx(old) == ProgressPx(timePos_)) continue;
                break;
            }
            case 2: duration_ = (p->format == MPV_FORMAT_DOUBLE) ? *static_cast<double*>(p->data) : 0.0; break;
            case 3: paused_ = p->format == MPV_FORMAT_FLAG && *static_cast<int*>(p->data); Activity(); break;
            case 4: eof_ = p->format == MPV_FORMAT_FLAG && *static_cast<int*>(p->data); if (eof_) Activity(); break;
            case 5: if (p->format == MPV_FORMAT_DOUBLE) volume_ = *static_cast<double*>(p->data); break;
            case 6: muted_ = p->format == MPV_FORMAT_FLAG && *static_cast<int*>(p->data); break;
            case 7: if (p->format == MPV_FORMAT_NODE) ParseTracks(static_cast<mpv_node*>(p->data)); AskForCover(); break;
            case 8: width_ = (p->format == MPV_FORMAT_INT64) ? *static_cast<int64_t*>(p->data) : 0; ClampPan(); PushZoom(); break;
            case 9: height_ = (p->format == MPV_FORMAT_INT64) ? *static_cast<int64_t*>(p->data) : 0; ClampPan(); PushZoom(); break;
            case 10: if (p->format == MPV_FORMAT_DOUBLE) speed_ = *static_cast<double*>(p->data); break;
            case 12: soundOpen_ = p->format == MPV_FORMAT_STRING; break;
            case 11: {
                pachiri_audio::Tags tags = pachiri_audio::ReadTags(p->format == MPV_FORMAT_NODE ? static_cast<mpv_node*>(p->data) : nullptr);
                title_ = std::move(tags.title);
                artist_ = std::move(tags.artist);
                album_ = std::move(tags.album);
                break;
            }
            }
            hudDirty_ = true;
            break;
        }
        case MPV_EVENT_FILE_LOADED:
            loaded_ = true;
            errorText_.clear();
            if (pendingSeek_ > 0.0) {
                char buf[32];
                snprintf(buf, sizeof(buf), "%.3f", pendingSeek_);
                Command({ "seek", buf, "absolute" });
                pendingSeek_ = 0.0;
            }
            UpdateSubtitleMargin(true);
            hudDirty_ = true;
            break;
        case MPV_EVENT_PLAYBACK_RESTART:
            started_ = true;
            AskForCover();
            break;
        case MPV_EVENT_COMMAND_REPLY:
            if (coverAsked_ != 0 && e->reply_userdata == coverAsked_ && e->error >= 0 && e->data) {
                cover_ = pachiri_audio::ReadCover(&static_cast<mpv_event_command*>(e->data)->result, 1000);
                for (size_t i = 0; i + 3 < cover_.px.size(); i += 4) std::swap(cover_.px[i], cover_.px[i + 2]); // to RGB
                hudDirty_ = true;
            }
            break;
        case MPV_EVENT_END_FILE: {
            auto* ef = static_cast<mpv_event_end_file*>(e->data);
            if (ef && ef->reason == MPV_END_FILE_REASON_ERROR) {
                errorText_ = audio_ ? "No se pudo reproducir este audio" : "No se pudo reproducir este vídeo";
                const char* why = mpvf::mpv_error_string(ef->error);
                if (audio_ && ef->error == MPV_ERROR_AO_INIT_FAILED) NoSound();
                else if (why && *why) errorText_ += std::string(" (") + why + ")";
                loaded_ = false;
                Activity();
                hudDirty_ = true;
            }
            break;
        }
        default: break;
        }
    }
    // A computer without speakers nor headphones: mpv goes to the end of the file without having played anything
    if (audio_ && loaded_ && eof_ && !soundOpen_ && !noSound_ && timePos_ + 1.0 < duration_) {
        NoSound();
        hudDirty_ = true;
    }
}

void VideoPlayer::NoSound() {
    noSound_ = true;
    errorText_ = "No hay salida de sonido. Conecta altavoces o auriculares y dale al play";
}

bool VideoPlayer::WantsFrame() {
    bool want = false;
    if (rctx_ && g_renderUpdate.exchange(false)) {
        uint64_t flags = mpvf::mpv_render_context_update(rctx_);
        if (flags & MPV_RENDER_UPDATE_FRAME) want = true;
    }
    if (hudDirty_) want = true;
    return want;
}

void VideoPlayer::Render(Renderer& r, int pxW, int pxH, float scale) {
    winW_ = pxW / scale;
    winH_ = pxH / scale;
    scale_ = scale;
    if (rctx_) {
        // The thumbnail strip, when shown, keeps the bottom of the window: the video stays above it
        double inset = host_.bottomInset ? host_.bottomInset() : 0.0;
        double ratio = std::clamp(inset / std::max(1.0f, winH_), 0.0, 0.9);
        if (ratio != marginRatio_ && mpv_) { mpvf::mpv_set_property_async(mpv_, 0, "video-margin-ratio-bottom", MPV_FORMAT_DOUBLE, &ratio); marginRatio_ = ratio; }
        mpv_opengl_fbo fbo{ 0, pxW, pxH, 0 };
        int flip = 1;
        int block = 0; // never wait for a frame: the HUD must stay responsive
        mpv_render_param rp[] = {
            { MPV_RENDER_PARAM_OPENGL_FBO, &fbo },
            { MPV_RENDER_PARAM_FLIP_Y, &flip },
            { MPV_RENDER_PARAM_BLOCK_FOR_TARGET_TIME, &block },
            { MPV_RENDER_PARAM_INVALID, nullptr } };
        mpvf::mpv_render_context_render(rctx_, rp);
    }
    r.BeginFrame(pxW, pxH, scale);
    if (audio_) DrawCard(r);
    DrawTop(r);
    DrawBottom(r);
    hudDirty_ = false;
}

// Audio: the card with the cover, where the video would be
void VideoPlayer::DrawCard(Renderer& r) {
    r.Clear(Palette::CanvasBg());
    if (!coverTex_.id && !cover_.empty()) {
        coverTex_ = r.CreateTexture(cover_.w, cover_.h, cover_.px.data(), true);
        cover_ = {};
    }
    const std::string title = title_.empty() ? std::filesystem::path(path_).stem().string() : title_;
    const float W = winW_, H = winH_;
    const float textH = 30.0f + (artist_.empty() ? 0.0f : 24.0f) + (album_.empty() ? 0.0f : 22.0f);
    const float top = kTopBarH + 16.0f, bottom = H - kControlsH - 12.0f; // between the title bar and the controls
    float side = std::floor(std::min({ 400.0f, W - 64.0f, bottom - top - textH - 24.0f }));
    if (side < 72.0f) side = 0.0f; // a very small window: only the text
    float cw = side, ch = side;
    if (side > 0.0f && coverTex_.id) { // whole, although it is not square
        const float k = side / (float)std::max(coverTex_.w, coverTex_.h);
        cw = std::max(1.0f, std::round(coverTex_.w * k));
        ch = std::max(1.0f, std::round(coverTex_.h * k));
    }
    float y = std::floor(std::max(top, (top + bottom - ch - (side > 0.0f ? 24.0f : 0.0f) - textH) * 0.5f));
    if (side > 0.0f) {
        const float x = std::floor((W - cw) * 0.5f), radius = 12.0f;
        const RectF rc(x, y, x + cw, y + ch);
        if (coverTex_.id) {
            r.DrawTextureRect(coverTex_, rc, 1.0f, Renderer::Filter::Smooth);
            // Its corners, rounded: a frame of the color of the background, whose inner edge is the one of the cover
            const float w = 8.0f;
            r.StrokeRoundRect(RectF(rc.l - w * 0.5f, rc.t - w * 0.5f, rc.r + w * 0.5f, rc.b + w * 0.5f), radius + w * 0.5f, w, Palette::CanvasBg());
        } else {
            r.FillRoundRect(rc, radius, Palette::SurfaceSolid());
            Icons::Note(r, rc.CX(), rc.CY(), side * 0.42f, Palette::Border());
        }
        y += ch + 24.0f;
    }
    auto line = [&](const std::string& text, Font f, float h, Color c) {
        if (text.empty()) return;
        r.Text(f, text, RectF(28.0f, y, std::max(29.0f, W - 28.0f), y + h), c, HAlign::Center, VAlign::Center, true);
        y += h;
    };
    line(title, Font::Song, 30.0f, Palette::TextPrimary());
    line(artist_, Font::Artist, 24.0f, Palette::IconNormal());
    line(album_, Font::Artist, 22.0f, Palette::TextMuted());
}

void VideoPlayer::AfterSwap() {
    if (rctx_) mpvf::mpv_render_context_report_swap(rctx_);
}

void VideoPlayer::Command(std::initializer_list<const char*> args) {
    if (!mpv_) return;
    std::vector<const char*> v(args);
    v.push_back(nullptr);
    mpvf::mpv_command_async(mpv_, 0, v.data());
}

void VideoPlayer::TogglePause() {
    if (mpv_ && noSound_) { // now there may be where to play it
        const std::string path = path_;
        std::string error;
        Open(win_, path, volume_, muted_, 0.0, error);
        return;
    }
    if (!mpv_ || !loaded_) return;
    lastToggleRestarted_ = eof_;
    if (eof_) {
        Command({ "seek", "0", "absolute+exact" });
        SetPropString(mpv_, "pause", "no");
    } else {
        Command({ "cycle", "pause" });
    }
    Activity();
}

void VideoPlayer::SeekRelative(double sec, bool exact) {
    if (!mpv_ || !loaded_) return;
    char buf[32];
    snprintf(buf, sizeof(buf), "%.3f", sec);
    Command({ "seek", buf, exact ? "relative+exact" : "relative" });
    Activity();
}

void VideoPlayer::SeekAbsolute(double sec, bool exact) {
    if (!mpv_ || !loaded_ || duration_ <= 0.0) return;
    sec = std::clamp(sec, 0.0, duration_);
    char buf[32];
    snprintf(buf, sizeof(buf), "%.3f", sec);
    Command({ "seek", buf, exact ? "absolute+exact" : "absolute+keyframes" });
    timePos_ = sec;
    hudDirty_ = true;
}

void VideoPlayer::SetVolume(double v, bool notify) {
    if (!mpv_) return;
    v = std::clamp(v, 0.0, 100.0);
    mpvf::mpv_set_property_async(mpv_, 0, "volume", MPV_FORMAT_DOUBLE, &v);
    volume_ = v;
    if (muted_ && v > 0) { int f = 0; mpvf::mpv_set_property_async(mpv_, 0, "mute", MPV_FORMAT_FLAG, &f); muted_ = false; }
    if (host_.volumeChanged) host_.volumeChanged(volume_, muted_);
    if (notify) Toast("Volumen " + std::to_string((int)std::lround(v)) + " %");
    hudDirty_ = true;
}

void VideoPlayer::ChangeVolume(double d) { SetVolume((muted_ ? 0.0 : volume_) + d, true); Activity(); }

void VideoPlayer::ToggleMute() {
    if (!mpv_) return;
    int f = muted_ ? 0 : 1;
    mpvf::mpv_set_property_async(mpv_, 0, "mute", MPV_FORMAT_FLAG, &f);
    muted_ = f != 0;
    if (host_.volumeChanged) host_.volumeChanged(volume_, muted_);
    Toast(muted_ ? "Silenciado" : "Volumen " + std::to_string((int)std::lround(volume_)) + " %");
    Activity();
}

void VideoPlayer::SetSpeed(double s) {
    if (!mpv_) return;
    s = std::clamp(s, 0.25, 4.0);
    mpvf::mpv_set_property_async(mpv_, 0, "speed", MPV_FORMAT_DOUBLE, &s);
    speed_ = s;
    Toast("Velocidad " + SpeedLabel(s));
    Activity();
}

void VideoPlayer::ParseTracks(mpv_node* root) {
    tracks_.clear();
    if (!root || root->format != MPV_FORMAT_NODE_ARRAY || !root->u.list) return;
    for (int i = 0; i < root->u.list->num; ++i) {
        mpv_node& item = root->u.list->values[i];
        if (item.format != MPV_FORMAT_NODE_MAP || !item.u.list) continue;
        TrackInfo t;
        for (int k = 0; k < item.u.list->num; ++k) {
            const char* key = item.u.list->keys[k];
            mpv_node& v = item.u.list->values[k];
            if (!strcmp(key, "id") && v.format == MPV_FORMAT_INT64) t.id = v.u.int64;
            else if (!strcmp(key, "type") && v.format == MPV_FORMAT_STRING) t.type = v.u.string;
            else if (!strcmp(key, "title") && v.format == MPV_FORMAT_STRING) t.title = v.u.string;
            else if (!strcmp(key, "lang") && v.format == MPV_FORMAT_STRING) t.lang = v.u.string;
            else if (!strcmp(key, "codec") && v.format == MPV_FORMAT_STRING) t.codec = v.u.string;
            else if (!strcmp(key, "selected") && v.format == MPV_FORMAT_FLAG) t.selected = v.u.flag != 0;
            else if (!strcmp(key, "external") && v.format == MPV_FORMAT_FLAG) t.external = v.u.flag != 0;
        }
        tracks_.push_back(std::move(t));
    }
}

int VideoPlayer::CountTracks(const char* type) const {
    int n = 0;
    for (auto& t : tracks_) if (t.type == type) ++n;
    return n;
}

bool VideoPlayer::SubtitlesOn() const {
    for (auto& t : tracks_) if (t.type == "sub" && t.selected) return true;
    return false;
}

std::string VideoPlayer::TrackLabel(const TrackInfo& t, int ordinal) const {
    static const struct { const char* code; const char* name; } langs[] = {
        { "spa", "Español" }, { "es", "Español" }, { "eng", "Inglés" }, { "en", "Inglés" }, { "cat", "Catalán" },
        { "ca", "Catalán" }, { "fre", "Francés" }, { "fra", "Francés" }, { "fr", "Francés" }, { "ger", "Alemán" },
        { "deu", "Alemán" }, { "de", "Alemán" }, { "ita", "Italiano" }, { "it", "Italiano" }, { "por", "Portugués" },
        { "pt", "Portugués" }, { "jpn", "Japonés" }, { "ja", "Japonés" }, { "kor", "Coreano" }, { "chi", "Chino" },
        { "zho", "Chino" }, { "rus", "Ruso" }, { "eus", "Euskera" }, { "baq", "Euskera" }, { "glg", "Gallego" } };
    std::string lang;
    for (auto& l : langs) if (t.lang == l.code) { lang = l.name; break; }
    if (lang.empty() && !t.lang.empty()) lang = t.lang;
    std::string label = (t.type == "sub" ? "Subtítulos " : "Pista ") + std::to_string(ordinal);
    if (!lang.empty() && !t.title.empty() && t.title != lang) label = lang + " — " + t.title;
    else if (!lang.empty()) label = lang;
    else if (!t.title.empty()) label = t.title;
    if (t.external) label += " (archivo)";
    return label;
}

void VideoPlayer::SelectTrack(const char* type, long long id) {
    if (!mpv_) return;
    const char* prop = !strcmp(type, "sub") ? "sid" : "aid";
    if (id == 0) SetPropString(mpv_, prop, "no");
    else { int64_t v = id; mpvf::mpv_set_property_async(mpv_, 0, prop, MPV_FORMAT_INT64, &v); }
    Activity();
}

void VideoPlayer::CycleTrack(const char* type, const char* what) {
    if (!mpv_) return;
    std::vector<const TrackInfo*> list;
    for (auto& t : tracks_) if (t.type == type) list.push_back(&t);
    bool isSub = !strcmp(type, "sub");
    if (list.empty()) { Toast(isSub ? "Este vídeo no tiene subtítulos" : audio_ ? "No hay otras pistas" : "Este vídeo no tiene audio"); return; }
    int cur = -1;
    for (size_t i = 0; i < list.size(); ++i) if (list[i]->selected) cur = (int)i;
    int next = cur + 1;
    if (next >= (int)list.size()) next = isSub ? -1 : 0;
    if (next < 0) { SelectTrack(type, 0); Toast(std::string(what) + ": desactivados"); }
    else { SelectTrack(type, list[next]->id); Toast(std::string(what) + ": " + TrackLabel(*list[next], next + 1)); }
}

void VideoPlayer::ShowTrackMenu(const char* type, float x, float y) {
    bool isSub = !strcmp(type, "sub");
    std::vector<MenuItem> items;
    std::vector<long long> ids;
    if (isSub) { items.push_back({ 1, "Desactivados", "", !SubtitlesOn() }); ids.push_back(0); }
    int ord = 0;
    for (auto& t : tracks_) {
        if (t.type != type) continue;
        ++ord;
        items.push_back({ (int)ids.size() + 1, TrackLabel(t, ord), "", t.selected });
        ids.push_back(t.id);
    }
    if (!isSub && ids.empty()) items.push_back({ 0, "Este vídeo no tiene audio", "", false, false });
    if (isSub) {
        MenuItem sep; sep.separator = true;
        items.push_back(sep);
        items.push_back({ 900, "Cargar subtítulos desde un archivo…" });
    }
    std::string t = type;
    menu_.Open(std::move(items), x, y, [this, ids, t](int id) {
        if (id == 900) {
            if (host_.pickSubtitleFile) host_.pickSubtitleFile([this](std::string file) {
                if (file.empty() || !mpv_) return;
                Command({ "sub-add", file.c_str(), "select" });
                Toast("Subtítulos cargados");
            });
        } else if (id >= 1 && id <= (int)ids.size()) {
            SelectTrack(t.c_str(), ids[id - 1]);
        }
    });
    Activity();
}

void VideoPlayer::ShowSpeedMenu(float x, float y) {
    static const double speeds[] = { 0.25, 0.5, 0.75, 1.0, 1.25, 1.5, 1.75, 2.0, 3.0 };
    std::vector<MenuItem> items;
    for (int i = 0; i < 9; ++i)
        items.push_back({ i + 1, speeds[i] == 1.0 ? "Normal (1×)" : SpeedLabel(speeds[i]), "", std::fabs(speed_ - speeds[i]) < 0.01 });
    menu_.Open(std::move(items), x, y, [this](int id) { if (id >= 1 && id <= 9) SetSpeed(speeds[id - 1]); });
    Activity();
}

void VideoPlayer::ShowContextMenu(float x, float y) {
    std::vector<MenuItem> items;
    MenuItem sep; sep.separator = true;
    bool fs = host_.isFullscreen && host_.isFullscreen();
    items.push_back({ 1, (paused_ || eof_) ? "Reproducir" : "Pausa", "Espacio" });
    items.push_back({ 2, fs ? "Salir de pantalla completa" : "Pantalla completa", "F" });
    items.push_back(sep);
    if (!audio_) items.push_back({ 3, "Subtítulos…", "S" });
    if (CountTracks("audio") > 1) items.push_back({ 4, "Pista de audio…", "A" });
    items.push_back({ 5, "Velocidad…" });
    if (CanZoom()) {
        items.push_back(sep);
        items.push_back({ 7, "Ajustar a la ventana", "0", false, IsZoomed() });
        items.push_back({ 8, "Tamaño real (100 %)", "1" });
    }
    items.push_back(sep);
    items.push_back({ 6, "Mostrar en la carpeta", "Ctrl+E" });
    menu_.Open(std::move(items), x, y, [this, x, y](int id) {
        switch (id) {
        case 1: TogglePause(); break;
        case 2: if (host_.toggleFullscreen) host_.toggleFullscreen(); break;
        case 3: ShowTrackMenu("sub", x, y); break;
        case 4: ShowTrackMenu("audio", x, y); break;
        case 5: ShowSpeedMenu(x, y); break;
        case 6: if (host_.revealInFileManager) host_.revealInFileManager(); break;
        case 7: ZoomFit(); break;
        case 8: Zoom100(); break;
        }
    });
    Activity();
}

// ---------------------------------------------------------------- HUD
std::vector<VideoPlayer::HudItem> VideoPlayer::BottomItems() const {
    std::vector<HudItem> items;
    float W = winW_;
    float top = AreaH() - kBotH;
    float rowY = top + kBotH - 28.0f;
    float seekY = top + kBotH - 62.0f;
    bool multi = host_.fileCount && host_.fileCount() > 1;
    items.push_back({ ItemSeek, RectF(16.0f, seekY - 9.0f, W - 16.0f, seekY + 9.0f), nullptr });
    float x = 14.0f;
    auto add = [&](Item id, float w, const char* tip) {
        items.push_back({ id, RectF(x, rowY - 17.0f, x + w, rowY + 17.0f), tip });
        x += w + 2.0f;
    };
    if (multi) add(ItemPrev, 34.0f, "Archivo anterior (Re Pág)");
    add(ItemPlay, 40.0f, "Reproducir / Pausa (Espacio)");
    if (multi) add(ItemNext, 34.0f, "Archivo siguiente (Av Pág)");
    x += 8.0f;
    add(ItemVolume, 34.0f, "Silenciar (M)");
    items.push_back({ ItemVolSlider, RectF(x, rowY - 12.0f, x + 86.0f, rowY + 12.0f), "Volumen (↑ ↓, rueda)" });
    float r = W - 14.0f;
    auto addRight = [&](Item id, float w, const char* tip) {
        items.push_back({ id, RectF(r - w, rowY - 17.0f, r, rowY + 17.0f), tip });
        r -= w + 2.0f;
    };
    addRight(ItemFullscreen, 34.0f, "Pantalla completa (F)");
    addRight(ItemSpeed, 48.0f, "Velocidad");
    if (CountTracks("audio") > 1) addRight(ItemAudio, 34.0f, "Pista de audio (A)");
    if (!audio_) addRight(ItemSubs, 34.0f, "Subtítulos (S)");
    if (multi && !audio_) addRight(ItemThumbs, 34.0f, "Miniaturas (B)");
    return items;
}

std::vector<VideoPlayer::HudItem> VideoPlayer::TopItems() const {
    std::vector<HudItem> items;
    float x = winW_ - kWinBtnW * 3.0f;
    items.push_back({ ItemWinMin, RectF(x, 0, x + kWinBtnW, kWinBtnH), nullptr }); x += kWinBtnW;
    items.push_back({ ItemWinMax, RectF(x, 0, x + kWinBtnW, kWinBtnH), nullptr }); x += kWinBtnW;
    items.push_back({ ItemWinClose, RectF(x, 0, x + kWinBtnW, kWinBtnH), nullptr });
    return items;
}

void VideoPlayer::DrawTop(Renderer& r) {
    float a = hudAlpha_;
    float W = winW_;
    if (a >= 0.01f) {
        if (!audio_) r.FillRectGradientV(RectF(0, 0, W, 58.0f), Color(0, 0, 0, 0.72f * a), Color(0, 0, 0, 0));
        std::string header = std::filesystem::path(path_).filename().string();
        if (loaded_ && width_ > 0 && height_ > 0 && !audio_) header += "   ·   " + std::to_string(width_) + " × " + std::to_string(height_);
        if (IsZoomed()) header += "   ·   " + std::to_string((int)std::lround(zoom_ * FitScale() * 100.0)) + " %";
        std::string idx = host_.indexText ? host_.indexText() : "";
        if (!idx.empty()) header += "   ·   " + idx;
        r.Text(Font::TopTitle, header, RectF(16.0f, 0.0f, std::max(16.0f, W - kWinBtnW * 3.0f - 16.0f), kTopBarH),
               Palette::TextPrimary().A(a), HAlign::Left, VAlign::Center, true);
        bool fs = host_.isFullscreen && host_.isFullscreen();
        bool maxed = host_.isMaximized && host_.isMaximized();
        for (auto& it : TopItems()) {
            bool hov = hoverItem_ == it.id;
            if (hov) r.FillRect(it.r, (it.id == ItemWinClose ? Palette::CloseHover() : Palette::Hover()).A(a));
            Color ic = (hov ? Palette::PrimaryHover() : Palette::IconNormal()).A(a);
            float cx = it.r.CX(), cy = it.r.CY();
            if (it.id == ItemWinMin) Icons::WinMinimize(r, cx, cy, ic);
            else if (it.id == ItemWinMax) Icons::WinMaximize(r, cx, cy, maxed || fs, ic);
            else Icons::WinClose(r, cx, cy, ic);
        }
    }
    // Messages (volume, speed, errors) show even while the rest of the bar is hidden
    std::string msg = !errorText_.empty() ? errorText_ : toastText_;
    float ma = !errorText_.empty() ? 1.0f : toastAlpha_;
    if (!msg.empty() && ma > 0.01f) {
        float tw = std::min(W - 40.0f, std::max(150.0f, r.TextWidth(Font::Ui, msg) + 40.0f));
        RectF rc((W - tw) * 0.5f, 46.0f, (W + tw) * 0.5f, 78.0f);
        r.FillRoundRect(rc, 9, Palette::Surface().A(ma));
        r.StrokeRoundRect(rc, 9, 1, Palette::Border().A(ma));
        r.Text(Font::Ui, msg, rc, Palette::TextPrimary().A(ma), HAlign::Center, VAlign::Center, true);
    }
}

void VideoPlayer::DrawItemIcon(Renderer& r, Item id, float cx, float cy, Color c) {
    switch (id) {
    case ItemPrev: Icons::Prev(r, cx, cy, c); break;
    case ItemNext: Icons::Next(r, cx, cy, c); break;
    case ItemPlay: if (paused_ || eof_ || !loaded_) Icons::Play(r, cx, cy, c); else Icons::Pause(r, cx, cy, c); break;
    case ItemVolume: Icons::Speaker(r, cx, cy, muted_, volume_, c); break;
    case ItemSubs: Icons::Subtitles(r, cx, cy, c); break;
    case ItemAudio: Icons::Audio(r, cx, cy, c); break;
    case ItemSpeed: r.Text(Font::UiBold, SpeedLabel(speed_), RectF(cx - 24, cy - 12, cx + 24, cy + 12), c); break;
    case ItemThumbs: Icons::Thumbs(r, cx, cy, c); break;
    case ItemFullscreen: Icons::Fullscreen(r, cx, cy, host_.isFullscreen && host_.isFullscreen(), c); break;
    default: break;
    }
}

void VideoPlayer::DrawBottom(Renderer& r) {
    float a = hudAlpha_;
    if (a < 0.01f) { menu_.Draw(r, winW_, winH_); return; }
    float W = winW_;
    float top = AreaH() - kBotH;
    if (!audio_) r.FillRectGradientV(RectF(0, top, W, top + kBotH), Color(0, 0, 0, 0), Color(0, 0, 0, 0.72f * a));
    auto items = BottomItems();
    const HudItem* hovered = nullptr;
    for (auto& it : items) if (hoverItem_ == it.id) hovered = &it;
    float rowY = top + kBotH - 28.0f;
    float timeX = 14.0f;
    for (auto& it : items) {
        float cx = it.r.CX(), cy = it.r.CY();
        bool hov = hovered == &it;
        switch (it.id) {
        case ItemSeek: {
            float x0 = it.r.l, x1 = it.r.r;
            bool active = hov || draggingSeek_;
            float th = active ? 6.0f : 4.0f;
            RectF track(x0, cy - th * 0.5f, x1, cy + th * 0.5f);
            r.FillRoundRect(track, th * 0.5f, Color(1, 1, 1, 0.26f * a));
            double frac = duration_ > 0.0 ? std::clamp(timePos_ / duration_, 0.0, 1.0) : 0.0;
            float fx = x0 + (float)((x1 - x0) * frac);
            if (fx > x0 + 0.5f) r.FillRoundRect(RectF(x0, track.t, fx, track.b), th * 0.5f, Palette::PrimaryFill().A(a));
            if (active && duration_ > 0.0) {
                r.FillCircle(fx, cy, 7.0f, Palette::PrimaryHover().A(a));
                float hx = std::clamp(mouseX_, x0, x1);
                double ht = duration_ * (hx - x0) / std::max(1.0f, x1 - x0);
                std::string tt = FormatTime(draggingSeek_ ? timePos_ : ht);
                float bw = 64.0f;
                float tl = std::clamp(hx - bw * 0.5f, 4.0f, W - bw - 4.0f);
                RectF tip(tl, cy - 40.0f, tl + bw, cy - 14.0f);
                r.FillRoundRect(tip, 6, Palette::SurfaceSolid().A(a));
                r.StrokeRoundRect(tip, 6, 1, Palette::Border().A(a));
                r.Text(Font::Time, tt, tip, Palette::TextPrimary().A(a));
            }
            break;
        }
        case ItemVolSlider: {
            float x0 = it.r.l + 4.0f, x1 = it.r.r - 4.0f;
            double v = muted_ ? 0.0 : volume_ / 100.0;
            r.FillRoundRect(RectF(x0, cy - 1.5f, x1, cy + 1.5f), 1.5f, Color(1, 1, 1, 0.26f * a));
            float fx = x0 + (float)((x1 - x0) * v);
            if (fx > x0) r.FillRoundRect(RectF(x0, cy - 1.5f, fx, cy + 1.5f), 1.5f, Palette::PrimaryFill().A(a));
            if (hov || draggingVolume_) r.FillCircle(fx, cy, 6.0f, Palette::PrimaryFill().A(a));
            timeX = it.r.r + 14.0f;
            break;
        }
        default: {
            bool toggled = (it.id == ItemSubs && SubtitlesOn()) || (it.id == ItemThumbs && host_.thumbnailsOn && host_.thumbnailsOn());
            if (hov || toggled) r.FillRoundRect(it.r, 8, (toggled && !hov ? Palette::Active() : Palette::Hover()).A(a));
            DrawItemIcon(r, it.id, cx, cy, (hov ? Palette::PrimaryHover() : Palette::IconNormal()).A(a));
            break;
        }
        }
    }
    std::string tt = FormatTime(timePos_) + " / " + FormatTime(duration_);
    r.Text(Font::Time, tt, RectF(timeX, rowY - 14.0f, timeX + 160.0f, rowY + 14.0f), Palette::TextPrimary().A(a), HAlign::Left);

    if (hovered && hovered->tip && hovered->id != ItemSeek && !draggingVolume_ && !menu_.IsOpen()) {
        std::string tip = hovered->tip;
        float tw = std::max(80.0f, r.TextWidth(Font::Ui, tip) + 24.0f);
        float tl = std::clamp(hovered->r.CX() - tw * 0.5f, 6.0f, W - tw - 6.0f);
        RectF rc(tl, hovered->r.t - 64.0f, tl + tw, hovered->r.t - 39.0f);
        r.FillRoundRect(rc, 6, Palette::SurfaceSolid().A(a));
        r.StrokeRoundRect(rc, 6, 1, Palette::Border().A(a));
        r.Text(Font::Ui, tip, rc, Palette::TextPrimary().A(a));
    }
    menu_.Draw(r, winW_, winH_);
}

void VideoPlayer::Toast(const std::string& text) {
    toastText_ = text;
    toastAlpha_ = 1.0f;
    toastTick_ = SDL_GetTicks();
    hudDirty_ = true;
}

void VideoPlayer::Activity() {
    lastActivity_ = SDL_GetTicks();
    hudDirty_ = true;
}

bool VideoPlayer::HudWanted(uint64_t now) const {
    bool overTop = mouseInside_ && mouseY_ >= 0 && mouseY_ < kTopH;
    bool overBottom = mouseInside_ && mouseY_ > AreaH() - kControlsH - 6.0f && mouseY_ < AreaH();
    return audio_ || !loaded_ || paused_ || eof_ || menu_.IsOpen() || draggingSeek_ || draggingVolume_ || !errorText_.empty() ||
           overTop || overBottom || (now - lastActivity_ < 2200);
}

bool VideoPlayer::ShowCursor() const { return hudAlpha_ > 0.01f || menu_.IsOpen() || !mouseInside_; }

bool VideoPlayer::Animating() const {
    uint64_t now = SDL_GetTicks();
    float target = HudWanted(now) ? 1.0f : 0.0f;
    if (audio_) return std::fabs(hudAlpha_ - target) > 0.001f || toastAlpha_ > 0.0f; // the controls never hide
    return zoomAnim_ || std::fabs(hudAlpha_ - target) > 0.001f || toastAlpha_ > 0.0f ||
           (target > 0.5f && loaded_ && !paused_ && !eof_) || (now - lastActivity_ < 2300);
}

bool VideoPlayer::Tick(uint64_t now) {
    float dt = lastTick_ ? std::min(0.1f, (now - lastTick_) / 1000.0f) : 0.016f;
    lastTick_ = now;
    bool changed = false;
    float target = HudWanted(now) ? 1.0f : 0.0f;
    if (std::fabs(hudAlpha_ - target) > 0.001f) {
        float step = dt / 0.12f;
        hudAlpha_ = target > hudAlpha_ ? std::min(target, hudAlpha_ + step) : std::max(target, hudAlpha_ - step);
        changed = true;
    }
    if (toastAlpha_ > 0.0f && now - toastTick_ > 2000) {
        toastAlpha_ = std::max(0.0f, toastAlpha_ - dt / 0.25f);
        changed = true;
    }
    if (zoomAnim_) {
        double nz = zoom_ + (zoomTarget_ - zoom_) * std::min(1.0, 0.35 * dt / 0.016);
        if (std::fabs(nz - zoomTarget_) <= zoomTarget_ * 0.003) { nz = zoomTarget_; zoomAnim_ = false; }
        ZoomAt(nz, zoomAnchorX_, zoomAnchorY_);
        changed = true;
    }
    UpdateSubtitleMargin();
    if (changed) hudDirty_ = true;
    return changed;
}

void VideoPlayer::UpdateSubtitleMargin(bool force) {
    if (!mpv_ || audio_) return;
    bool raise = HudWanted(SDL_GetTicks());
    if (!force && raise == subsRaised_) return;
    subsRaised_ = raise;
    float areaH = AreaH();
    int64_t margin = 34; // mpv default (pixels at a window height of 720)
    if (raise && areaH > 0) margin = std::clamp((int64_t)std::lround(720.0 * kControlsH / areaH) + 10, (int64_t)34, (int64_t)600);
    if (margin == subMargin_ && !force) return;
    subMargin_ = margin;
    mpvf::mpv_set_property_async(mpv_, 0, "sub-margin-y", MPV_FORMAT_INT64, &margin);
}

// ---------------------------------------------------------------- zoom
double VideoPlayer::FitScale() const {
    if (width_ <= 0 || height_ <= 0) return 1.0;
    float s = win_ ? SDL_GetWindowDisplayScale(win_) : 1.0f;
    double f = std::min(winW_ * s / (double)width_, AreaH() * s / (double)height_);
    return f > 0.0 ? f : 1.0;
}

void VideoPlayer::ClampPan() {
    if (!CanZoom()) { panX_ = panY_ = 0.0; return; }
    float s = win_ ? SDL_GetWindowDisplayScale(win_) : 1.0f;
    double fit = FitScale();
    auto clampAxis = [](double& p, double size, double win) {
        if (size <= win + 0.5) { p = 0.0; return; }
        double lim = (size - win) / (2.0 * size);
        p = std::clamp(p, -lim, lim);
    };
    clampAxis(panX_, width_ * fit * zoom_, winW_ * s);
    clampAxis(panY_, height_ * fit * zoom_, AreaH() * s);
}

void VideoPlayer::PushZoom() {
    if (!mpv_) return;
    double z = std::log2(zoom_ > 0.0 ? zoom_ : 1.0);
    if (!(z == pushedZoom_)) { mpvf::mpv_set_property_async(mpv_, 0, "video-zoom", MPV_FORMAT_DOUBLE, &z); pushedZoom_ = z; }
    if (!(panX_ == pushedPanX_)) { double v = panX_; mpvf::mpv_set_property_async(mpv_, 0, "video-pan-x", MPV_FORMAT_DOUBLE, &v); pushedPanX_ = v; }
    if (!(panY_ == pushedPanY_)) { double v = panY_; mpvf::mpv_set_property_async(mpv_, 0, "video-pan-y", MPV_FORMAT_DOUBLE, &v); pushedPanY_ = v; }
}

void VideoPlayer::ResetZoom() {
    zoom_ = zoomTarget_ = 1.0;
    panX_ = panY_ = 0.0;
    zoomAnim_ = false;
    pushedZoom_ = pushedPanX_ = pushedPanY_ = NAN;
    PushZoom();
}

void VideoPlayer::ZoomAt(double newZoom, double ax, double ay) {
    if (!CanZoom()) return;
    double fit = FitScale();
    double w0 = width_ * fit * zoom_, h0 = height_ * fit * zoom_;
    double w1 = width_ * fit * newZoom, h1 = height_ * fit * newZoom;
    panX_ = ax / w1 - ax / w0 + panX_;
    panY_ = ay / h1 - ay / h0 + panY_;
    zoom_ = newZoom;
    ClampPan();
    PushZoom();
    hudDirty_ = true;
}

void VideoPlayer::ZoomBy(double factor, double ax, double ay) {
    if (!CanZoom()) return;
    double base = zoomAnim_ ? zoomTarget_ : zoom_;
    double target = std::clamp(base * factor, MinZoom(), MaxZoom());
    if (std::fabs(target - zoom_) < 1e-4) return;
    AnimateZoomTo(target, ax, ay);
}

void VideoPlayer::AnimateZoomTo(double target, double ax, double ay) {
    zoomTarget_ = target;
    zoomAnchorX_ = ax;
    zoomAnchorY_ = ay;
    zoomAnim_ = true;
    ShowZoomToast(target);
}

void VideoPlayer::ZoomFit() {
    if (!CanZoom()) return;
    zoomAnim_ = false;
    zoom_ = zoomTarget_ = 1.0;
    panX_ = panY_ = 0.0;
    PushZoom();
    ShowZoomToast(1.0);
}

void VideoPlayer::Zoom100() {
    if (!CanZoom()) return;
    AnimateZoomTo(std::clamp(1.0 / FitScale(), MinZoom(), MaxZoom()), 0.0, 0.0);
}

void VideoPlayer::ShowZoomToast(double z) {
    Toast(std::abs(z - 1.0) < 1e-3 ? "Ajustado a la ventana" : "Zoom " + std::to_string((int)std::lround(z * FitScale() * 100.0)) + " %");
}

void VideoPlayer::ApplySeekDrag(float x, bool exact) {
    for (auto& it : BottomItems()) {
        if (it.id != ItemSeek) continue;
        double frac = std::clamp((x - it.r.l) / std::max(1.0f, it.r.W()), 0.0f, 1.0f);
        SeekAbsolute(duration_ * frac, exact);
    }
}

void VideoPlayer::ApplyVolumeDrag(float x) {
    for (auto& it : BottomItems()) {
        if (it.id != ItemVolSlider) continue;
        float x0 = it.r.l + 4.0f, x1 = it.r.r - 4.0f;
        SetVolume(100.0 * std::clamp((x - x0) / std::max(1.0f, x1 - x0), 0.0f, 1.0f), false);
    }
}

// ---------------------------------------------------------------- input
bool VideoPlayer::MouseMove(float x, float y) {
    mouseX_ = x; mouseY_ = y;
    mouseInside_ = true;
    if (menu_.IsOpen()) { menu_.MouseMove(x, y); hoverItem_ = ItemNone; hudDirty_ = true; return true; }
    if (draggingSeek_) { ApplySeekDrag(x, false); hudDirty_ = true; return true; }
    if (draggingVolume_) { ApplyVolumeDrag(x); return true; }
    if (frameDown_) {
        if (std::hypot(x - downX_, y - downY_) > 4.0f) panDragged_ = true;
        if (IsZoomed() && panDragged_) {
            panning_ = true;
            float s = win_ ? SDL_GetWindowDisplayScale(win_) : 1.0f;
            double fit = FitScale();
            panX_ = panStartX_ + (x - downX_) * s / (width_ * fit * zoom_);
            panY_ = panStartY_ + (y - downY_) * s / (height_ * fit * zoom_);
            ClampPan();
            PushZoom();
        }
        return true;
    }
    Item h = ItemNone;
    if (hudAlpha_ > 0.25f) {
        for (auto& it : TopItems()) if (it.r.Contains(x, y)) h = it.id;
        for (auto& it : BottomItems()) if (it.r.Contains(x, y)) h = it.id;
    }
    if (h != hoverItem_) { hoverItem_ = h; hudDirty_ = true; }
    Activity();
    return true;
}

void VideoPlayer::MouseLeft() {
    mouseInside_ = false;
    hoverItem_ = ItemNone;
    hudDirty_ = true;
}

void VideoPlayer::ClickItem(Item id, float x, float y) {
    switch (id) {
    case ItemPrev: if (host_.navigate) host_.navigate(-1); break;
    case ItemNext: if (host_.navigate) host_.navigate(+1); break;
    case ItemPlay: TogglePause(); break;
    case ItemVolume: ToggleMute(); break;
    case ItemVolSlider: draggingVolume_ = true; ApplyVolumeDrag(x); break;
    case ItemSeek: if (loaded_ && duration_ > 0.0) { draggingSeek_ = true; ApplySeekDrag(x, false); } break;
    case ItemSubs: ShowTrackMenu("sub", x, y); break;
    case ItemAudio: ShowTrackMenu("audio", x, y); break;
    case ItemSpeed: ShowSpeedMenu(x, y); break;
    case ItemFullscreen: if (host_.toggleFullscreen) host_.toggleFullscreen(); break;
    case ItemThumbs: if (host_.toggleThumbnails) host_.toggleThumbnails(); break;
    case ItemWinMin: if (host_.minimize) host_.minimize(); break;
    case ItemWinMax:
        if (host_.isFullscreen && host_.isFullscreen()) { if (host_.toggleFullscreen) host_.toggleFullscreen(); }
        else if (host_.toggleMaximize) host_.toggleMaximize();
        break;
    case ItemWinClose: if (host_.close) host_.close(); break;
    default: break;
    }
    hudDirty_ = true;
}

bool VideoPlayer::MouseDown(float x, float y, int button, int clicks) {
    if (menu_.IsOpen()) { menu_.MouseDown(x, y); hoverItem_ = ItemNone; hudDirty_ = true; return true; }
    Activity();
    if (y >= AreaH()) return false; // thumbnail strip: the app handles it
    if (button == SDL_BUTTON_RIGHT) { ShowContextMenu(x, y); return true; }
    if (button != SDL_BUTTON_LEFT) return true;
    if (hudAlpha_ > 0.25f) {
        for (auto& it : TopItems()) if (it.r.Contains(x, y)) { ClickItem(it.id, x, y); return true; }
        for (auto& it : BottomItems()) if (it.r.Contains(x, y)) { ClickItem(it.id, x, y); return true; }
    }
    if (clicks >= 2) {
        // Double click: fullscreen, and undo the pause change of the first click
        frameDown_ = false;
        if (host_.toggleFullscreen) host_.toggleFullscreen();
        if (lastToggleRestarted_) {
            Command({ "seek", "100", "absolute-percent+exact" });
            SetPropString(mpv_, "pause", "yes");
            lastToggleRestarted_ = false;
        } else {
            TogglePause();
        }
        return true;
    }
    frameDown_ = true;
    panDragged_ = false;
    downX_ = x; downY_ = y;
    panStartX_ = panX_; panStartY_ = panY_;
    return true;
}

bool VideoPlayer::MouseUp(float x, float y, int button) {
    if (menu_.IsOpen()) { menu_.MouseUp(x, y); hudDirty_ = true; return true; }
    if (draggingSeek_) { ApplySeekDrag(x, true); draggingSeek_ = false; hudDirty_ = true; return true; }
    if (draggingVolume_) { draggingVolume_ = false; hudDirty_ = true; return true; }
    if (frameDown_ && button == SDL_BUTTON_LEFT) {
        frameDown_ = false;
        bool wasPan = panning_;
        panning_ = false;
        if (!panDragged_ && !wasPan) TogglePause(); // a click (not a drag) pauses or resumes
        return true;
    }
    return false;
}

bool VideoPlayer::Wheel(float x, float y, float dy) {
    if (menu_.IsOpen()) return true;
    if (y >= AreaH()) return false;
    bool overBar = hudAlpha_ > 0.01f && y >= AreaH() - kControlsH - 6.0f;
    if (overBar || !CanZoom()) { ChangeVolume(dy > 0 ? 5.0 : -5.0); return true; }
    float s = win_ ? SDL_GetWindowDisplayScale(win_) : 1.0f;
    ZoomBy(dy > 0 ? 1.18 : 1.0 / 1.18, (x - winW_ * 0.5) * s, (y - AreaH() * 0.5) * s);
    return true;
}

bool VideoPlayer::Key(SDL_Keycode k, bool ctrl, bool shift) {
    if (!mpv_) return false;
    if (menu_.IsOpen()) { menu_.Key(k); hudDirty_ = true; return true; }
    switch (k) {
    case SDLK_SPACE: case SDLK_K: TogglePause(); return true;
    case SDLK_LEFT: SeekRelative(ctrl ? -30.0 : shift ? -1.0 : -5.0, shift); return true;
    case SDLK_RIGHT: SeekRelative(ctrl ? 30.0 : shift ? 1.0 : 5.0, shift); return true;
    case SDLK_UP: ChangeVolume(+5.0); return true;
    case SDLK_DOWN: ChangeVolume(-5.0); return true;
    case SDLK_M: ToggleMute(); return true;
    case SDLK_PAGEUP: if (host_.navigate) host_.navigate(-1); return true;
    case SDLK_PAGEDOWN: if (host_.navigate) host_.navigate(+1); return true;
    case SDLK_COMMA: case SDLK_LESS:
        if (shift || k == SDLK_LESS) SetSpeed(speed_ - 0.25); else if (!audio_) { Command({ "frame-back-step" }); Activity(); }
        return true;
    case SDLK_PERIOD: case SDLK_GREATER: case SDLK_COLON:
        if (shift || k != SDLK_PERIOD) SetSpeed(speed_ + 0.25); else if (!audio_) { Command({ "frame-step" }); Activity(); }
        return true;
    case SDLK_PLUS: case SDLK_KP_PLUS: case SDLK_EQUALS: ZoomBy(1.25, 0.0, 0.0); return true;
    case SDLK_MINUS: case SDLK_KP_MINUS: ZoomBy(1.0 / 1.25, 0.0, 0.0); return true;
    case SDLK_0: case SDLK_KP_0: ZoomFit(); return true;
    case SDLK_1: case SDLK_KP_1: Zoom100(); return true;
    case SDLK_S: if (!ctrl && !audio_) { CycleTrack("sub", "Subtítulos"); return true; } return false;
    case SDLK_A: if (!ctrl) { CycleTrack("audio", "Audio"); return true; } return false;
    default: return false;
    }
}
