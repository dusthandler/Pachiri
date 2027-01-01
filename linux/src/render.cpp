#include "render.h"
#include "system_fonts.h"

#include <SDL3/SDL.h>
#include <ft2build.h>
#include FT_FREETYPE_H

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>

namespace gl {
#define PACHIRI_GL_DEFINE(type, name) type name = nullptr;
PACHIRI_GL_FUNCS(PACHIRI_GL_DEFINE)
#undef PACHIRI_GL_DEFINE

bool Load(const char** missing) {
#define PACHIRI_GL_LOAD(type, name) \
    name = reinterpret_cast<type>(SDL_GL_GetProcAddress(#name)); \
    if (!name) { if (missing) *missing = #name; return false; }
    PACHIRI_GL_FUNCS(PACHIRI_GL_LOAD)
#undef PACHIRI_GL_LOAD
    return true;
}
}

using namespace gl;

namespace {

const char* kVS = R"(#version 330 core
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aLocal;
layout(location = 2) in float aType;
layout(location = 3) in vec4 aP0;
layout(location = 4) in vec4 aP1;
layout(location = 5) in vec4 aP2;
layout(location = 6) in vec4 aColor;
uniform vec2 uViewport;
out vec2 vLocal;
flat out int vType;
flat out vec4 vP0;
flat out vec4 vP1;
flat out vec4 vP2;
out vec4 vColor;
void main() {
    gl_Position = vec4(aPos.x / uViewport.x * 2.0 - 1.0, 1.0 - aPos.y / uViewport.y * 2.0, 0.0, 1.0);
    vLocal = aLocal;
    vType = int(aType + 0.5);
    vP0 = aP0; vP1 = aP1; vP2 = aP2;
    vColor = aColor;
}
)";

const char* kFS = R"(#version 330 core
in vec2 vLocal;
flat in int vType;
flat in vec4 vP0;
flat in vec4 vP1;
flat in vec4 vP2;
in vec4 vColor;
uniform sampler2D uAtlas;
uniform sampler2D uImage;
out vec4 fragColor;

float sdRoundBox(vec2 p, vec2 c, vec2 h, float r) {
    vec2 q = abs(p - c) - (h - vec2(r));
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
}
float sdSegment(vec2 p, vec2 a, vec2 b) {
    vec2 pa = p - a, ba = b - a;
    float h = clamp(dot(pa, ba) / max(dot(ba, ba), 1e-6), 0.0, 1.0);
    return length(pa - ba * h);
}
vec2 polyPt(int i) {
    if (i == 0) return vP0.xy; if (i == 1) return vP0.zw;
    if (i == 2) return vP1.xy; if (i == 3) return vP1.zw;
    if (i == 4) return vP2.xy; return vP2.zw;
}
float sdPolygon(vec2 p, int n) {
    vec2 v0 = polyPt(0);
    float d = dot(p - v0, p - v0);
    float s = 1.0;
    for (int i = 0, j = n - 1; i < n; j = i, i++) {
        vec2 vi = polyPt(i), vj = polyPt(j);
        vec2 e = vj - vi;
        vec2 w = p - vi;
        vec2 b = w - e * clamp(dot(w, e) / max(dot(e, e), 1e-6), 0.0, 1.0);
        d = min(d, dot(b, b));
        bvec3 cond = bvec3(p.y >= vi.y, p.y < vj.y, e.x * w.y > e.y * w.x);
        if (all(cond) || all(not(cond))) s *= -1.0;
    }
    return s * sqrt(d);
}

void main() {
    vec4 c = vColor;
    if (vType == 0) {            // rounded rectangle: p0 = center, half size; p1 = radius, stroke, blur
        float d = sdRoundBox(vLocal, vP0.xy, vP0.zw, vP1.x);
        if (vP1.y > 0.0) d = abs(d) - vP1.y * 0.5;
        float cov = vP1.z > 0.0 ? 1.0 - smoothstep(-vP1.z, vP1.z, d) : clamp(0.5 - d, 0.0, 1.0);
        c.a *= cov;
    } else if (vType == 1) {     // line with round caps: p0 = a, b; p1.x = half width
        float d = sdSegment(vLocal, vP0.xy, vP0.zw) - vP1.x;
        c.a *= clamp(0.5 - d, 0.0, 1.0);
    } else if (vType == 2) {     // circle: p0 = center, radius, stroke (0 = filled)
        float d = length(vLocal - vP0.xy) - vP0.z;
        if (vP0.w > 0.0) d = abs(d) - vP0.w * 0.5;
        c.a *= clamp(0.5 - d, 0.0, 1.0);
    } else if (vType == 8) {     // arc: p0 = center, radius, half width; p1 = mid angle, half aperture
        vec2 q = vLocal - vP0.xy;
        float cs = cos(-vP1.x), sn = sin(-vP1.x);
        q = vec2(q.x * cs - q.y * sn, q.x * sn + q.y * cs);
        float phi = atan(q.y, q.x);
        float d;
        if (abs(phi) <= vP1.y) d = abs(length(q) - vP0.z);
        else {
            vec2 e = vP0.z * vec2(cos(vP1.y), sign(phi) * sin(vP1.y));
            d = length(q - e);
        }
        d -= vP0.w;
        c.a *= clamp(0.5 - d, 0.0, 1.0);
    } else if (vType >= 10) {    // polygon with up to 6 points
        float d = sdPolygon(vLocal, vType - 10);
        c.a *= clamp(0.5 - d, 0.0, 1.0);
    } else if (vType == 4) {     // image (premultiplied), color.a = opacity
        fragColor = texture(uImage, vLocal) * c.a;
        return;
    } else if (vType == 5) {     // text glyph
        float a = texture(uAtlas, vLocal).r;
        c.a *= pow(a, 0.82);
    } else if (vType == 6) {     // transparency checkerboard: p0 = origin, cell size
        vec2 g = floor((vLocal - vP0.xy) / vP0.z);
        float k = mod(g.x + g.y, 2.0);
        c = mix(vec4(0.110, 0.110, 0.110, 1.0), vec4(0.157, 0.157, 0.157, 1.0), k); // #1C1C1C / #282828
    }
    fragColor = vec4(c.rgb * c.a, c.a);
}
)";

GLuint Compile(GLenum type, const char* src, std::string& err) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048];
        glGetShaderInfoLog(s, sizeof(log), nullptr, log);
        err = log;
        glDeleteShader(s);
        return 0;
    }
    return s;
}

struct FontDef { const char* file; float sizeDip; bool bold = false; };
// Same sizes as the Windows version (Segoe UI). Inter is a bit larger at the same size, so it is scaled down.
constexpr float kInterScale = 0.93f;
const FontDef kFonts[(int)Font::Count] = {
    { "Inter-Regular.ttf",  12.5f },   // Ui
    { "Inter-SemiBold.ttf", 12.5f, true }, // UiBold
    { "Inter-SemiBold.ttf", 12.5f, true }, // TopTitle
    { "Inter-Regular.ttf",  11.5f },   // Small
    { "Inter-SemiBold.ttf", 10.0f, true }, // Section
    { "Inter-SemiBold.ttf",  8.5f, true }, // Badge
    { "Inter-Light.ttf",    28.0f },   // Title
    { "Inter-Regular.ttf",  12.5f },   // Time (digits drawn with a fixed width)
    { "Inter-SemiBold.ttf", 21.0f, true }, // Song
    { "Inter-Regular.ttf",  14.0f },   // Artist
};

// Decodes one UTF-8 code point; advances i
uint32_t NextCp(std::string_view s, size_t& i) {
    unsigned char c = (unsigned char)s[i];
    if (c < 0x80) { ++i; return c; }
    int n = (c >= 0xF0) ? 3 : (c >= 0xE0) ? 2 : (c >= 0xC0) ? 1 : 0;
    uint32_t cp = c & (0x3F >> n);
    ++i;
    for (int k = 0; k < n && i < s.size(); ++k, ++i) cp = (cp << 6) | ((unsigned char)s[i] & 0x3F);
    return cp;
}

std::unordered_map<std::string, std::vector<unsigned char>> g_fontFiles;

} // namespace

bool Renderer::Init(const std::string& fontDir, std::string& error) {
    fontDir_ = fontDir;
    std::string err;
    GLuint vs = Compile(GL_VERTEX_SHADER, kVS, err);
    if (!vs) { error = "Shader: " + err; return false; }
    GLuint fs = Compile(GL_FRAGMENT_SHADER, kFS, err);
    if (!fs) { error = "Shader: " + err; return false; }
    prog_ = glCreateProgram();
    glAttachShader(prog_, vs);
    glAttachShader(prog_, fs);
    glLinkProgram(prog_);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(prog_, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048];
        glGetProgramInfoLog(prog_, sizeof(log), nullptr, log);
        error = std::string("Shader link: ") + log;
        return false;
    }
    glUseProgram(prog_);
    uViewport_ = glGetUniformLocation(prog_, "uViewport");
    glUniform1i(glGetUniformLocation(prog_, "uAtlas"), 0);
    glUniform1i(glGetUniformLocation(prog_, "uImage"), 1);

    glGenVertexArrays(1, &vao_);
    glBindVertexArray(vao_);
    glGenBuffers(1, &vbo_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    const GLsizei stride = sizeof(Vertex);
    auto attr = [&](GLuint idx, int n, size_t off) {
        glEnableVertexAttribArray(idx);
        glVertexAttribPointer(idx, n, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<void*>(off));
    };
    attr(0, 2, offsetof(Vertex, x));
    attr(1, 2, offsetof(Vertex, lx));
    attr(2, 1, offsetof(Vertex, type));
    attr(3, 4, offsetof(Vertex, p) + 0 * sizeof(float));
    attr(4, 4, offsetof(Vertex, p) + 4 * sizeof(float));
    attr(5, 4, offsetof(Vertex, p) + 8 * sizeof(float));
    attr(6, 4, offsetof(Vertex, r));

    // Static index buffer for up to 16384 quads
    std::vector<uint32_t> idx(16384 * 6);
    for (uint32_t q = 0; q < 16384; ++q) {
        uint32_t b = q * 4;
        uint32_t* o = &idx[q * 6];
        o[0] = b; o[1] = b + 1; o[2] = b + 2; o[3] = b; o[4] = b + 2; o[5] = b + 3;
    }
    glGenBuffers(1, &ibo_);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo_);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, idx.size() * sizeof(uint32_t), idx.data(), GL_STATIC_DRAW);

    // Glyph atlas
    glGenTextures(1, &atlas_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, atlas_);
    std::vector<uint8_t> zero((size_t)atlasSize_ * atlasSize_, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, atlasSize_, atlasSize_, 0, GL_RED, GL_UNSIGNED_BYTE, zero.data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    GLint mt = 4096;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &mt);
    maxTex_ = std::max(1024, (int)mt);

    FT_Library lib = nullptr;
    if (FT_Init_FreeType(&lib)) { error = "FreeType no se pudo iniciar"; return false; }
    ft_ = lib;
    for (int i = 0; i < (int)Font::Count; ++i) {
        std::string path = fontDir_ + "/" + kFonts[i].file;
        auto& buf = g_fontFiles[path];
        if (buf.empty()) {
            std::ifstream f(path, std::ios::binary);
            buf.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
        }
        FT_Face face = nullptr;
        if (buf.empty() || FT_New_Memory_Face(lib, buf.data(), (FT_Long)buf.size(), 0, &face)) {
            error = "No se encontró la fuente " + path;
            return false;
        }
        faces_[i].face = face;
        faces_[i].sizeDip = kFonts[i].sizeDip * kInterScale;
        faces_[i].bold = kFonts[i].bold;
    }
    return true;
}

void Renderer::Shutdown() {
    for (auto& f : faces_) {
        for (void* other : f.spare) FT_Done_Face((FT_Face)other);
        f.spare.clear();
        if (f.face) { FT_Done_Face((FT_Face)f.face); f.face = nullptr; }
    }
    if (ft_) { FT_Done_FreeType((FT_Library)ft_); ft_ = nullptr; }
    if (atlas_) glDeleteTextures(1, &atlas_);
    if (vbo_) glDeleteBuffers(1, &vbo_);
    if (ibo_) glDeleteBuffers(1, &ibo_);
    if (vao_) glDeleteVertexArrays(1, &vao_);
    if (prog_) glDeleteProgram(prog_);
    atlas_ = vbo_ = ibo_ = vao_ = prog_ = 0;
}

void Renderer::BeginFrame(int pxW, int pxH, float scale) {
    pxW_ = std::max(1, pxW);
    pxH_ = std::max(1, pxH);
    scale_ = scale > 0.1f ? scale : 1.0f;
    EnsureFaces();
    glViewport(0, 0, pxW_, pxH_);
    glUseProgram(prog_);
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo_);
    glUniform2f(uViewport_, (float)pxW_, (float)pxH_);
    glEnable(GL_BLEND);
    glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_SCISSOR_TEST);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, atlas_);
    boundImage_ = 0;
    clips_.clear();
    verts_.clear();
}

void Renderer::EndFrame() {
    Flush();
    glDisable(GL_SCISSOR_TEST);
}

void Renderer::Clear(Color c) {
    verts_.clear();
    glDisable(GL_SCISSOR_TEST);
    glClearColor(c.r, c.g, c.b, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    ApplyScissor();
}

void Renderer::Flush() {
    if (verts_.empty()) return;
    glBufferData(GL_ARRAY_BUFFER, verts_.size() * sizeof(Vertex), verts_.data(), GL_STREAM_DRAW);
    size_t quads = verts_.size() / 4;
    for (size_t done = 0; done < quads; ) {
        size_t n = std::min<size_t>(16384, quads - done);
        // Index buffer starts at quad 0: draw each chunk by offsetting the base through the attribute pointers
        if (done > 0) {
            const GLsizei stride = sizeof(Vertex);
            size_t base = done * 4 * sizeof(Vertex);
            auto attr = [&](GLuint idx, int nn, size_t off) {
                glVertexAttribPointer(idx, nn, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<void*>(base + off));
            };
            attr(0, 2, offsetof(Vertex, x)); attr(1, 2, offsetof(Vertex, lx)); attr(2, 1, offsetof(Vertex, type));
            attr(3, 4, offsetof(Vertex, p)); attr(4, 4, offsetof(Vertex, p) + 16); attr(5, 4, offsetof(Vertex, p) + 32);
            attr(6, 4, offsetof(Vertex, r));
        }
        glDrawElements(GL_TRIANGLES, (GLsizei)(n * 6), GL_UNSIGNED_INT, nullptr);
        done += n;
    }
    if (quads > 16384) {
        const GLsizei stride = sizeof(Vertex);
        auto attr = [&](GLuint idx, int nn, size_t off) {
            glVertexAttribPointer(idx, nn, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<void*>(off));
        };
        attr(0, 2, offsetof(Vertex, x)); attr(1, 2, offsetof(Vertex, lx)); attr(2, 1, offsetof(Vertex, type));
        attr(3, 4, offsetof(Vertex, p)); attr(4, 4, offsetof(Vertex, p) + 16); attr(5, 4, offsetof(Vertex, p) + 32);
        attr(6, 4, offsetof(Vertex, r));
    }
    verts_.clear();
}

void Renderer::Quad(float x0, float y0, float x1, float y1, int type, const float* p, int np, Color c, Color c2, bool gradient) {
    Vertex v{};
    v.type = (float)type;
    for (int i = 0; i < 12; ++i) v.p[i] = (i < np) ? p[i] : 0.0f;
    auto put = [&](float x, float y, Color col) {
        v.x = x; v.y = y; v.lx = x; v.ly = y;
        v.r = col.r; v.g = col.g; v.b = col.b; v.a = col.a;
        verts_.push_back(v);
    };
    put(x0, y0, c);
    put(x1, y0, c);
    put(x1, y1, gradient ? c2 : c);
    put(x0, y1, gradient ? c2 : c);
}

void Renderer::FillRect(const RectF& r, Color c) {
    if (c.a <= 0.0f) return;
    float s = scale_;
    float p[6] = { r.CX() * s, r.CY() * s, r.W() * 0.5f * s, r.H() * 0.5f * s, 0.0f, 0.0f };
    Quad(r.l * s, r.t * s, r.r * s, r.b * s, T_SOLID, p, 6, c, c, false);
}

void Renderer::FillRectGradientV(const RectF& r, Color top, Color bottom) {
    float s = scale_;
    Quad(r.l * s, r.t * s, r.r * s, r.b * s, T_SOLID, nullptr, 0, top, bottom, true);
}

void Renderer::FillRoundRect(const RectF& r, float radius, Color c) {
    if (c.a <= 0.0f || r.Empty()) return;
    float s = scale_;
    float rad = std::min(radius, std::min(r.W(), r.H()) * 0.5f) * s;
    float p[8] = { r.CX() * s, r.CY() * s, r.W() * 0.5f * s, r.H() * 0.5f * s, rad, 0.0f, 0.0f, 0.0f };
    const float m = 1.0f;
    Quad(r.l * s - m, r.t * s - m, r.r * s + m, r.b * s + m, T_RRECT, p, 8, c, c, false);
}

void Renderer::StrokeRoundRect(const RectF& r, float radius, float width, Color c) {
    if (c.a <= 0.0f || r.Empty()) return;
    float s = scale_;
    float rad = std::min(radius, std::min(r.W(), r.H()) * 0.5f) * s;
    float w = std::max(width * s, 0.75f);
    float p[8] = { r.CX() * s, r.CY() * s, r.W() * 0.5f * s, r.H() * 0.5f * s, rad, w, 0.0f, 0.0f };
    const float m = w + 1.0f;
    Quad(r.l * s - m, r.t * s - m, r.r * s + m, r.b * s + m, T_RRECT, p, 8, c, c, false);
}

void Renderer::SoftShadow(const RectF& r, float radius, float blur, Color c) {
    if (c.a <= 0.0f) return;
    float s = scale_;
    float rad = std::min(radius, std::min(r.W(), r.H()) * 0.5f) * s;
    float bl = std::max(1.0f, blur * s);
    float p[8] = { r.CX() * s, r.CY() * s, r.W() * 0.5f * s, r.H() * 0.5f * s, rad, 0.0f, bl, 0.0f };
    Quad(r.l * s - bl * 2, r.t * s - bl * 2, r.r * s + bl * 2, r.b * s + bl * 2, T_RRECT, p, 8, c, c, false);
}

void Renderer::Line(float x0, float y0, float x1, float y1, float width, Color c) {
    if (c.a <= 0.0f) return;
    float s = scale_;
    float hw = std::max(width * s, 0.75f) * 0.5f;
    float p[5] = { x0 * s, y0 * s, x1 * s, y1 * s, hw };
    float m = hw + 1.5f;
    Quad(std::min(x0, x1) * s - m, std::min(y0, y1) * s - m, std::max(x0, x1) * s + m, std::max(y0, y1) * s + m,
         T_LINE, p, 5, c, c, false);
}

void Renderer::FillCircle(float cx, float cy, float radius, Color c) {
    if (c.a <= 0.0f) return;
    float s = scale_;
    float p[4] = { cx * s, cy * s, radius * s, 0.0f };
    float m = radius * s + 1.5f;
    Quad(cx * s - m, cy * s - m, cx * s + m, cy * s + m, T_CIRCLE, p, 4, c, c, false);
}

void Renderer::StrokeCircle(float cx, float cy, float radius, float width, Color c) {
    if (c.a <= 0.0f) return;
    float s = scale_;
    float w = std::max(width * s, 0.75f);
    float p[4] = { cx * s, cy * s, radius * s, w };
    float m = radius * s + w + 1.5f;
    Quad(cx * s - m, cy * s - m, cx * s + m, cy * s + m, T_CIRCLE, p, 4, c, c, false);
}

void Renderer::FillPolygon(const PointF* pts, int n, Color c) {
    if (c.a <= 0.0f || n < 3) return;
    n = std::min(n, 6);
    float s = scale_;
    float p[12] = {};
    float minX = 1e9f, minY = 1e9f, maxX = -1e9f, maxY = -1e9f;
    for (int i = 0; i < n; ++i) {
        p[i * 2] = pts[i].x * s;
        p[i * 2 + 1] = pts[i].y * s;
        minX = std::min(minX, p[i * 2]); maxX = std::max(maxX, p[i * 2]);
        minY = std::min(minY, p[i * 2 + 1]); maxY = std::max(maxY, p[i * 2 + 1]);
    }
    Quad(minX - 1.5f, minY - 1.5f, maxX + 1.5f, maxY + 1.5f, 10 + n, p, 12, c, c, false);
}

void Renderer::Arc(float cx, float cy, float radius, float a0, float a1, float width, Color c) {
    if (c.a <= 0.0f) return;
    float s = scale_;
    float hw = std::max(width * s, 0.75f) * 0.5f;
    float p[6] = { cx * s, cy * s, radius * s, hw, (a0 + a1) * 0.5f, std::fabs(a1 - a0) * 0.5f };
    float m = radius * s + hw + 1.5f;
    Quad(cx * s - m, cy * s - m, cx * s + m, cy * s + m, 8, p, 6, c, c, false);
}

void Renderer::Checkerboard(const RectF& r, float cell) {
    float s = scale_;
    float p[4] = { r.l * s, r.t * s, std::max(2.0f, cell * s), 0.0f };
    Quad(r.l * s, r.t * s, r.r * s, r.b * s, T_CHECKER, p, 4, Color(1, 1, 1, 1), Color(1, 1, 1, 1), false);
}

void Renderer::SetImageTexture(GLuint id) {
    if (boundImage_ == id) return;
    Flush();
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, id);
    glActiveTexture(GL_TEXTURE0);
    boundImage_ = id;
}

Texture Renderer::CreateTexture(int w, int h, const uint8_t* rgba, bool mipmaps) {
    Texture t;
    if (w <= 0 || h <= 0 || !rgba) return t;
    Flush();
    glGenTextures(1, &t.id);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, t.id);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    if (mipmaps) {
        glGenerateMipmap(GL_TEXTURE_2D);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    } else {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glBindTexture(GL_TEXTURE_2D, boundImage_);
    glActiveTexture(GL_TEXTURE0);
    t.w = w; t.h = h; t.mipmaps = mipmaps;
    return t;
}

void Renderer::UpdateTexture(Texture& t, const uint8_t* rgba) {
    if (!t.id || !rgba) return;
    Flush();
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, t.id);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, t.w, t.h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    if (t.mipmaps) glGenerateMipmap(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, boundImage_);
    glActiveTexture(GL_TEXTURE0);
}

void Renderer::DestroyTexture(Texture& t) {
    if (!t.id) return;
    Flush();
    if (boundImage_ == t.id) boundImage_ = 0;
    glDeleteTextures(1, &t.id);
    t = Texture{};
}

void Renderer::DrawTexture(const Texture& t, const PointF c[4], float opacity, Filter f) {
    if (!t.id || opacity <= 0.0f) return;
    SetImageTexture(t.id);
    // Filtering is per texture: set it right before drawing (the batch was flushed on bind)
    Flush();
    glActiveTexture(GL_TEXTURE1);
    GLint mag = (f == Filter::Nearest) ? GL_NEAREST : GL_LINEAR;
    GLint min = (f == Filter::Nearest) ? GL_NEAREST : (t.mipmaps ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, mag);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, min);
    glActiveTexture(GL_TEXTURE0);

    float s = scale_;
    static const float uv[4][2] = { {0, 0}, {1, 0}, {1, 1}, {0, 1} };
    Vertex v{};
    v.type = T_TEX;
    v.r = v.g = v.b = 1.0f; v.a = opacity;
    for (int i = 0; i < 4; ++i) {
        v.x = c[i].x * s; v.y = c[i].y * s;
        v.lx = uv[i][0]; v.ly = uv[i][1];
        verts_.push_back(v);
    }
    Flush();
}

void Renderer::DrawTextureRect(const Texture& t, const RectF& d, float opacity, Filter f) {
    PointF c[4] = { {d.l, d.t}, {d.r, d.t}, {d.r, d.b}, {d.l, d.b} };
    DrawTexture(t, c, opacity, f);
}

// ---------------------------------------------------------------- text
// For the fonts of the system: Inter's size is a little smaller, because its letters are bigger
static void SetSpareSize(void* face, float interSize) {
    FT_Set_Char_Size((FT_Face)face, 0, (FT_F26Dot6)std::lround(interSize / kInterScale * 64.0f), 72, 72);
}

void Renderer::EnsureFaces() {
    if (facesScale_ == scale_) return;
    Flush();
    facesScale_ = scale_;
    for (auto& fi : faces_) {
        FT_Face face = (FT_Face)fi.face;
        if (!face) continue;
        FT_Set_Char_Size(face, 0, (FT_F26Dot6)std::lround(fi.sizeDip * scale_ * 64.0f), 72, 72);
        fi.ascender = face->size->metrics.ascender / 64.0f;
        fi.descender = face->size->metrics.descender / 64.0f;
        fi.height = face->size->metrics.height / 64.0f;
        for (void* other : fi.spare) SetSpareSize(other, fi.sizeDip * scale_);
        fi.glyphs.clear();
    }
    atlasX_ = atlasY_ = atlasRowH_ = 0;
}

// The font to write a character with when Inter does not have it
void* Renderer::SpareFace(FaceInfo& fi, uint32_t cp) {
    for (void* f : fi.spare) if (FT_Get_Char_Index((FT_Face)f, cp)) return f;
    std::string file;
    int index = 0;
    FT_Face face = nullptr;
    if (fi.spare.size() >= 8 || !SystemFonts::Find(cp, fi.bold, file, index)) return nullptr;
    if (FT_New_Face((FT_Library)ft_, file.c_str(), index, &face)) return nullptr;
    if (!FT_Get_Char_Index(face, cp)) { FT_Done_Face(face); return nullptr; }
    SetSpareSize(face, fi.sizeDip * scale_);
    fi.spare.push_back(face);
    return face;
}

const Renderer::Glyph& Renderer::GetGlyph(FaceInfo& fi, uint32_t cp) {
    auto it = fi.glyphs.find(cp);
    if (it != fi.glyphs.end()) return it->second;
    Glyph g;
    FT_Face face = (FT_Face)fi.face;
    FT_Int32 how = FT_LOAD_RENDER | FT_LOAD_TARGET_LIGHT;
    if (face && cp > ' ' && !FT_Get_Char_Index(face, cp)) {
        if (void* other = SpareFace(fi, cp)) { face = (FT_Face)other; how |= FT_LOAD_NO_BITMAP; }
    }
    if (face && !FT_Load_Char(face, cp, how)) {
        FT_GlyphSlot slot = face->glyph;
        const FT_Bitmap& bm = slot->bitmap;
        g.advance = slot->advance.x / 64.0f;
        g.left = slot->bitmap_left;
        g.top = slot->bitmap_top;
        g.w = (int)bm.width;
        g.h = (int)bm.rows;
        g.valid = true;
        if (g.w > 0 && g.h > 0) {
            if (atlasX_ + g.w + 1 > atlasSize_) { atlasX_ = 0; atlasY_ += atlasRowH_ + 1; atlasRowH_ = 0; }
            if (atlasY_ + g.h + 1 > atlasSize_) {
                // Atlas full: draw what is queued, then start over
                Flush();
                for (auto& f2 : faces_) f2.glyphs.clear();
                atlasX_ = atlasY_ = atlasRowH_ = 0;
            }
            g.x = atlasX_; g.y = atlasY_;
            std::vector<uint8_t> tmp((size_t)g.w * g.h);
            for (int row = 0; row < g.h; ++row)
                memcpy(&tmp[(size_t)row * g.w], bm.buffer + (ptrdiff_t)row * bm.pitch, g.w);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, atlas_);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glTexSubImage2D(GL_TEXTURE_2D, 0, g.x, g.y, g.w, g.h, GL_RED, GL_UNSIGNED_BYTE, tmp.data());
            atlasX_ += g.w + 1;
            atlasRowH_ = std::max(atlasRowH_, g.h);
        }
    }
    return fi.glyphs.emplace(cp, g).first->second;
}

float Renderer::LineHeight(Font f) {
    EnsureFaces();
    return faces_[(int)f].height / scale_;
}

float Renderer::TextWidth(Font f, std::string_view s) {
    EnsureFaces();
    FaceInfo& fi = faces_[(int)f];
    float w = 0;
    float digitW = (f == Font::Time) ? GetGlyph(fi, '0').advance : 0.0f;
    for (size_t i = 0; i < s.size();) {
        uint32_t cp = NextCp(s, i);
        const Glyph& g = GetGlyph(fi, cp);
        w += (digitW > 0 && cp >= '0' && cp <= '9') ? digitW : g.advance;
    }
    return w / scale_;
}

void Renderer::Text(Font f, std::string_view s, const RectF& r, Color c, HAlign h, VAlign v, bool ellipsis) {
    if (s.empty() || c.a <= 0.0f) return;
    EnsureFaces();
    FaceInfo& fi = faces_[(int)f];
    std::string tmp;
    float width = TextWidth(f, s);
    if (ellipsis && width > r.W()) {
        const std::string_view dots = "\xE2\x80\xA6";
        float dw = TextWidth(f, dots);
        size_t cut = 0, i = 0;
        float acc = 0;
        while (i < s.size()) {
            size_t j = i;
            uint32_t cp = NextCp(s, j);
            float a = GetGlyph(fi, cp).advance / scale_;
            if (acc + a + dw > r.W()) break;
            acc += a;
            i = j;
            cut = i;
        }
        tmp.assign(s.substr(0, cut));
        tmp += dots;
        s = tmp;
        width = acc + dw;
    }
    float s_ = scale_;
    float penX;
    if (h == HAlign::Left) penX = r.l * s_;
    else if (h == HAlign::Right) penX = r.r * s_ - width * s_;
    else penX = r.CX() * s_ - width * s_ * 0.5f;
    float baseline = (v == VAlign::Top) ? r.t * s_ + fi.ascender
                                        : r.CY() * s_ + (fi.ascender + fi.descender) * 0.5f;
    baseline = std::round(baseline);
    float digitW = (f == Font::Time) ? GetGlyph(fi, '0').advance : 0.0f;
    const float inv = 1.0f / atlasSize_;
    for (size_t i = 0; i < s.size();) {
        uint32_t cp = NextCp(s, i);
        const Glyph& g = GetGlyph(fi, cp);
        float adv = (digitW > 0 && cp >= '0' && cp <= '9') ? digitW : g.advance;
        float gx = std::round(penX) + g.left + ((digitW > 0 && cp >= '0' && cp <= '9') ? std::round((digitW - g.advance) * 0.5f) : 0.0f);
        if (g.valid && g.w > 0) {
            float gy = baseline - g.top;
            Vertex vx{};
            vx.type = T_TEXT;
            vx.r = c.r; vx.g = c.g; vx.b = c.b; vx.a = c.a;
            float u0 = g.x * inv, v0 = g.y * inv, u1 = (g.x + g.w) * inv, v1 = (g.y + g.h) * inv;
            auto put = [&](float x, float y, float u, float vv) { vx.x = x; vx.y = y; vx.lx = u; vx.ly = vv; verts_.push_back(vx); };
            put(gx, gy, u0, v0);
            put(gx + g.w, gy, u1, v0);
            put(gx + g.w, gy + g.h, u1, v1);
            put(gx, gy + g.h, u0, v1);
        }
        penX += adv;
    }
}

float Renderer::TextWrapped(Font f, std::string_view s, float x, float y, float maxW, Color c, bool draw) {
    EnsureFaces();
    float lh = LineHeight(f);
    float lineY = y;
    int lines = 0;
    size_t start = 0;
    while (start < s.size()) {
        // Longest run of whole words that fits; break inside a word only when it alone is too long
        size_t i = start, lastBreak = std::string_view::npos;
        float w = 0;
        while (i < s.size()) {
            if (s[i] == '\n') { lastBreak = i; break; }
            size_t j = i;
            uint32_t cp = NextCp(s, j);
            float a = TextWidth(f, s.substr(i, j - i));
            if (w + a > maxW && i > start) {
                if (lastBreak == std::string_view::npos || lastBreak <= start) lastBreak = i; // hard break
                break;
            }
            if (cp == ' ') lastBreak = i;
            w += a;
            i = j;
            if (i >= s.size()) lastBreak = s.size();
        }
        if (lastBreak == std::string_view::npos) lastBreak = s.size();
        std::string_view line = s.substr(start, lastBreak - start);
        if (draw) Text(f, line, RectF(x, lineY, x + maxW, lineY + lh), c, HAlign::Left, VAlign::Top);
        lineY += lh;
        ++lines;
        start = lastBreak;
        while (start < s.size() && (s[start] == ' ' || s[start] == '\n')) ++start;
    }
    return std::max(1, lines) * lh;
}

// ---------------------------------------------------------------- clipping
void Renderer::ApplyScissor() {
    if (clips_.empty()) { glDisable(GL_SCISSOR_TEST); return; }
    RectF r = clips_.back();
    int x0 = (int)std::floor(r.l * scale_), y0 = (int)std::floor(r.t * scale_);
    int x1 = (int)std::ceil(r.r * scale_), y1 = (int)std::ceil(r.b * scale_);
    glEnable(GL_SCISSOR_TEST);
    glScissor(x0, pxH_ - y1, std::max(0, x1 - x0), std::max(0, y1 - y0));
}

void Renderer::PushClip(const RectF& r) {
    Flush();
    RectF c = r;
    if (!clips_.empty()) {
        const RectF& p = clips_.back();
        c = RectF(std::max(c.l, p.l), std::max(c.t, p.t), std::min(c.r, p.r), std::min(c.b, p.b));
    }
    clips_.push_back(c);
    ApplyScissor();
}

void Renderer::PopClip() {
    Flush();
    if (!clips_.empty()) clips_.pop_back();
    ApplyScissor();
}

std::vector<uint8_t> Renderer::ReadPixels() const {
    std::vector<uint8_t> px((size_t)pxW_ * pxH_ * 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, pxW_, pxH_, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    // Flip to top-down
    std::vector<uint8_t> row((size_t)pxW_ * 4);
    for (int y = 0; y < pxH_ / 2; ++y) {
        uint8_t* a = &px[(size_t)y * pxW_ * 4];
        uint8_t* b = &px[(size_t)(pxH_ - 1 - y) * pxW_ * 4];
        memcpy(row.data(), a, row.size()); memcpy(a, b, row.size()); memcpy(b, row.data(), row.size());
    }
    return px;
}
