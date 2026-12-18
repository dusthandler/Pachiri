// Renderer test: draws a sample of the UI and saves it to a PNG (used during development).
#include "../src/render.h"
#include "../src/icons.h"
#include <SDL3/SDL.h>
#include <png.h>
#include <cstdio>

static void SavePng(const char* path, int w, int h, const std::vector<uint8_t>& px) {
    png_image img{};
    img.version = PNG_IMAGE_VERSION;
    img.width = w; img.height = h; img.format = PNG_FORMAT_RGBA;
    png_image_write_to_file(&img, path, 0, px.data(), w * 4, nullptr);
}

int main(int argc, char** argv) {
    const char* fontDir = argc > 1 ? argv[1] : "fonts";
    float scale = argc > 2 ? (float)atof(argv[2]) : 1.0f;
    SDL_Init(SDL_INIT_VIDEO);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    int W = (int)(720 * scale), H = (int)(420 * scale);
    SDL_Window* win = SDL_CreateWindow("test", W, H, SDL_WINDOW_OPENGL);
    SDL_GLContext ctx = SDL_GL_CreateContext(win);
    if (!ctx) { printf("GL: %s\n", SDL_GetError()); return 1; }
    const char* miss = nullptr;
    if (!gl::Load(&miss)) { printf("missing %s\n", miss); return 1; }
    printf("GL %s / %s\n", gl::glGetString(GL_VERSION), gl::glGetString(GL_RENDERER));
    Renderer r;
    std::string err;
    if (!r.Init(fontDir, err)) { printf("init: %s\n", err.c_str()); return 1; }
    r.BeginFrame(W, H, scale);
    r.Clear(Palette::CanvasBg());
    float w = 720;
    r.FillRectGradientV(RectF(0, 0, w, 54), Color(0, 0, 0, 0.55f), Color(0, 0, 0, 0));
    r.Text(Font::TopTitle, "IMG_2041.jpg   ·   4032 × 3024   ·   21%   ·   3 / 17", RectF(16, 0, w - 148, 36), Palette::TextPrimary(), HAlign::Left);
    // window buttons
    float x = w - 132;
    Icons::WinMinimize(r, x + 22, 17, Palette::IconNormal());
    r.FillRect(RectF(x + 44, 0, x + 88, 34), Palette::Hover());
    Icons::WinMaximize(r, x + 66, 17, false, Palette::PrimaryHover());
    r.FillRect(RectF(x + 88, 0, x + 132, 34), Palette::CloseHover());
    Icons::WinClose(r, x + 110, 17, Palette::PrimaryHover());

    r.Text(Font::Title, "Pachiri", RectF(0, 110, w, 160), Palette::TextPrimary());
    r.Text(Font::Ui, "Arrastra una foto o un vídeo aquí, o pulsa Ctrl+O para abrir", RectF(0, 166, w, 196), Palette::TextMuted());
    RectF btn(w * 0.5f - 76, 204, w * 0.5f + 76, 242);
    r.FillRoundRect(btn, 8, Palette::PrimaryFill());
    r.Text(Font::UiBold, "Abrir archivo", btn, Palette::PrimaryText());

    // toolbar
    RectF tb(60, 300, 660, 344);
    r.SoftShadow(RectF(tb.l - 1, tb.t + 3, tb.r + 1, tb.b + 5), 12, 4, Palette::Shadow());
    r.FillRoundRect(tb, 11, Palette::Surface());
    r.StrokeRoundRect(tb, 11, 1, Palette::Border());
    float cx = tb.l + 10 + 16, cy = tb.CY();
    auto slot = [&](bool hov) { if (hov) r.FillRoundRect(RectF(cx - 16, cy - 16, cx + 16, cy + 16), 7, Palette::Hover()); };
    Color ic = Palette::IconNormal();
    slot(false); Icons::Prev(r, cx, cy, ic); cx += 35;
    slot(true); Icons::Next(r, cx, cy, ic); cx += 35;
    r.Line(cx - 6, tb.t + 11, cx - 6, tb.b - 11, 1, Palette::Border().A(0.75f)); cx += 6;
    Icons::ZoomOut(r, cx, cy, ic); cx += 41;
    r.Text(Font::Ui, "21%", RectF(cx - 25, cy - 16, cx + 25, cy + 16), Palette::TextPrimary()); cx += 41;
    Icons::ZoomIn(r, cx, cy, ic); cx += 41;
    Icons::Rotate(r, cx, cy, false, ic); cx += 35;
    Icons::Rotate(r, cx, cy, true, ic); cx += 35;
    Icons::FlipH(r, cx, cy, ic); cx += 41;
    Icons::Crop(r, cx, cy, ic); cx += 35;
    Icons::Thumbs(r, cx, cy, ic); cx += 35;
    Icons::Checker(r, cx, cy, ic); cx += 35;
    Icons::Info(r, cx, cy, ic); cx += 35;
    Icons::Fullscreen(r, cx, cy, false, ic); cx += 41;
    Icons::Delete(r, cx, cy, ic); cx += 35;
    // video icons row
    cx = 80; cy = 380;
    Icons::Play(r, cx, cy, ic); cx += 40;
    Icons::Pause(r, cx, cy, ic); cx += 40;
    Icons::Speaker(r, cx, cy, false, 80, ic); cx += 40;
    Icons::Speaker(r, cx, cy, true, 80, ic); cx += 40;
    Icons::Subtitles(r, cx, cy, ic); cx += 40;
    Icons::Audio(r, cx, cy, ic); cx += 40;
    Icons::OpenFile(r, cx, cy, ic); cx += 40;
    Icons::Fullscreen(r, cx, cy, true, ic); cx += 40;
    r.Text(Font::Time, "0:12 / 3:45", RectF(cx, cy - 14, cx + 160, cy + 14), Palette::TextPrimary(), HAlign::Left);
    r.Checkerboard(RectF(560, 360, 640, 400), 8);
    r.EndFrame();
    SavePng("/tmp/test_render.png", W, H, r.ReadPixels());
    printf("ok\n");
    return 0;
}
