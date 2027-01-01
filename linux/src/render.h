#pragma once
// 2D renderer on OpenGL 3.3: antialiased shapes drawn with distance fields (rounded rectangles, lines,
// circles, polygons), images and text (FreeType). Coordinates are in DIPs (device-independent points);
// the renderer multiplies by the display scale.

#include "gl.h"
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

struct Color {
    float r = 0, g = 0, b = 0, a = 1;
    constexpr Color() = default;
    constexpr Color(float r_, float g_, float b_, float a_ = 1.0f) : r(r_), g(g_), b(b_), a(a_) {}
    constexpr Color A(float m) const { return Color(r, g, b, a * m); }
};

struct RectF {
    float l = 0, t = 0, r = 0, b = 0;
    constexpr RectF() = default;
    constexpr RectF(float l_, float t_, float r_, float b_) : l(l_), t(t_), r(r_), b(b_) {}
    float W() const { return r - l; }
    float H() const { return b - t; }
    float CX() const { return (l + r) * 0.5f; }
    float CY() const { return (t + b) * 0.5f; }
    bool Contains(float x, float y) const { return x >= l && x <= r && y >= t && y <= b; }
    bool Empty() const { return r <= l || b <= t; }
};

struct PointF { float x = 0, y = 0; };

// Where the corners of a picture go (the top left one, and on clockwise) when it is turned in quarters, clockwise, and then
// flipped horizontally, in the same order as Windows
inline void PlaceCorners(const RectF& dst, int rot, bool flip, PointF out[4]) {
    const PointF s[4] = { { dst.l, dst.t }, { dst.r, dst.t }, { dst.r, dst.b }, { dst.l, dst.b } };
    for (int i = 0; i < 4; ++i) {
        int k = (i + rot) % 4;
        if (flip) { static const int mirror[4] = { 1, 0, 3, 2 }; k = mirror[k]; }
        out[i] = s[k];
    }
}

// Pure desaturated neutral dark gray palette, same values as the Windows version (ui_draw.h)
namespace Palette {
    constexpr Color CanvasBg()     { return Color(0.078f, 0.078f, 0.078f, 1.0f); }  // #141414
    constexpr Color Surface()      { return Color(0.118f, 0.118f, 0.118f, 0.94f); } // #1E1E1E
    constexpr Color SurfaceSolid() { return Color(0.118f, 0.118f, 0.118f, 1.0f); }
    constexpr Color StripBg()      { return Color(0.094f, 0.094f, 0.094f, 0.96f); } // #181818
    constexpr Color Border()       { return Color(0.220f, 0.220f, 0.220f, 1.0f); }  // #383838
    constexpr Color BorderSubtle() { return Color(0.172f, 0.172f, 0.172f, 1.0f); }  // #2C2C2C
    constexpr Color Hover()        { return Color(0.200f, 0.200f, 0.200f, 1.0f); }  // #333333
    constexpr Color Active()       { return Color(0.275f, 0.275f, 0.275f, 1.0f); }  // #464646
    constexpr Color PrimaryFill()  { return Color(0.902f, 0.902f, 0.902f, 1.0f); }  // #E6E6E6
    constexpr Color PrimaryHover() { return Color(0.975f, 0.975f, 0.975f, 1.0f); }  // #F9F9F9
    constexpr Color PrimaryText()  { return Color(0.078f, 0.078f, 0.078f, 1.0f); }  // #141414
    constexpr Color TextPrimary()  { return Color(0.910f, 0.910f, 0.910f, 1.0f); }  // #E8E8E8
    constexpr Color TextMuted()    { return Color(0.600f, 0.600f, 0.600f, 1.0f); }  // #999999
    constexpr Color IconNormal()   { return Color(0.835f, 0.835f, 0.835f, 1.0f); }  // #D5D5D5
    constexpr Color IconDisabled() { return Color(0.320f, 0.320f, 0.320f, 1.0f); }  // #525252
    constexpr Color CropMask()     { return Color(0.0f, 0.0f, 0.0f, 0.64f); }
    constexpr Color CropGrid()     { return Color(1.0f, 1.0f, 1.0f, 0.28f); }
    constexpr Color CropStroke()   { return Color(0.94f, 0.94f, 0.94f, 1.0f); }
    constexpr Color CloseHover()   { return Color(0.650f, 0.160f, 0.160f, 0.95f); }
    constexpr Color DangerHover()  { return Color(0.420f, 0.180f, 0.180f, 1.0f); }
    constexpr Color Shadow()       { return Color(0.0f, 0.0f, 0.0f, 0.44f); }
}

enum class Font { Ui, UiBold, TopTitle, Small, Section, Badge, Title, Time, Song, Artist, Count };
enum class HAlign { Left, Center, Right };
enum class VAlign { Top, Center };

struct Texture {
    GLuint id = 0;
    int w = 0, h = 0;      // texture size in pixels
    bool mipmaps = false;
};

class Renderer {
public:
    bool Init(const std::string& fontDir, std::string& error);
    void Shutdown();

    // Frame: pixel size of the drawable and DIP -> pixel scale
    void BeginFrame(int pxW, int pxH, float scale);
    void EndFrame();
    void Clear(Color c);
    float Scale() const { return scale_; }
    float WidthDips() const { return pxW_ / scale_; }
    float HeightDips() const { return pxH_ / scale_; }

    // Shapes
    void FillRect(const RectF& r, Color c);
    void FillRectGradientV(const RectF& r, Color top, Color bottom);
    void FillRoundRect(const RectF& r, float radius, Color c);
    void StrokeRoundRect(const RectF& r, float radius, float width, Color c);
    void StrokeRect(const RectF& r, float width, Color c) { StrokeRoundRect(r, 0.0f, width, c); }
    void SoftShadow(const RectF& r, float radius, float blur, Color c);
    void Line(float x0, float y0, float x1, float y1, float width, Color c);
    void FillCircle(float cx, float cy, float radius, Color c);
    void StrokeCircle(float cx, float cy, float radius, float width, Color c);
    void FillPolygon(const PointF* pts, int n, Color c); // up to 6 points, any simple polygon
    void Arc(float cx, float cy, float radius, float a0, float a1, float width, Color c); // angles in radians
    void Checkerboard(const RectF& r, float cell);

    // Images: corners in DIPs (top-left, top-right, bottom-right, bottom-left of the texture)
    enum class Filter { Smooth, Nearest };
    void DrawTexture(const Texture& t, const PointF corners[4], float opacity, Filter f);
    void DrawTextureRect(const Texture& t, const RectF& dst, float opacity, Filter f);
    Texture CreateTexture(int w, int h, const uint8_t* rgba, bool mipmaps);
    void UpdateTexture(Texture& t, const uint8_t* rgba); // same size; for animations
    void DestroyTexture(Texture& t);
    int MaxTextureSize() const { return maxTex_; }

    // Text (UTF-8)
    float TextWidth(Font f, std::string_view s);
    float LineHeight(Font f);
    void Text(Font f, std::string_view s, const RectF& r, Color c, HAlign h = HAlign::Center,
              VAlign v = VAlign::Center, bool ellipsis = false);
    // Wrapped text from (x, y) within maxW; returns the height used. Draws only if draw == true.
    float TextWrapped(Font f, std::string_view s, float x, float y, float maxW, Color c, bool draw);

    // Clipping (DIPs). Nested clips intersect.
    void PushClip(const RectF& r);
    void PopClip();

    // Read the frame back (tests and screenshots)
    std::vector<uint8_t> ReadPixels() const;

private:
    struct Vertex {
        float x, y;        // pixels
        float lx, ly;      // pixel position (for distance fields) or texture coordinates
        float type;
        float p[12];
        float r, g, b, a;
    };
    enum Type { T_RRECT = 0, T_LINE = 1, T_CIRCLE = 2, T_POLY = 3, T_TEX = 4, T_TEXT = 5, T_CHECKER = 6, T_SOLID = 7 };

    struct Glyph {
        int x = 0, y = 0, w = 0, h = 0; // atlas rect
        int left = 0, top = 0;          // bearing
        float advance = 0;              // pixels
        bool valid = false;
    };
    struct FaceInfo {
        void* face = nullptr;   // FT_Face
        std::vector<void*> spare; // the ones of the system, for the characters that it does not have
        bool bold = false;
        float sizeDip = 12.0f;
        float ascender = 0, descender = 0, height = 0; // pixels
        std::unordered_map<uint32_t, Glyph> glyphs;
    };

    void Quad(float x0, float y0, float x1, float y1, int type, const float* p, int np, Color c, Color c2, bool gradient);
    void Flush();
    void SetImageTexture(GLuint id);
    void EnsureFaces();
    void* SpareFace(FaceInfo& fi, uint32_t cp);
    const Glyph& GetGlyph(FaceInfo& fi, uint32_t cp);
    void ApplyScissor();

    GLuint prog_ = 0, vao_ = 0, vbo_ = 0, ibo_ = 0;
    GLint uViewport_ = -1;
    GLuint atlas_ = 0;
    int atlasSize_ = 1024, atlasX_ = 0, atlasY_ = 0, atlasRowH_ = 0;
    GLuint boundImage_ = 0;
    std::vector<Vertex> verts_;
    int pxW_ = 1, pxH_ = 1;
    float scale_ = 1.0f;
    int maxTex_ = 4096;

    void* ft_ = nullptr; // FT_Library
    std::string fontDir_;
    float facesScale_ = 0.0f;
    FaceInfo faces_[(int)Font::Count];

    std::vector<RectF> clips_;
};
