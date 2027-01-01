#pragma once
// Vector icons, same drawing as the Windows version (ui_draw.h and DrawVectorIcon in main.cpp).
// All centered on (cx, cy), sizes in DIPs.

#include "render.h"
#include <cmath>

namespace Icons {

constexpr float kPi = 3.14159265358979f;

inline void WinMinimize(Renderer& r, float cx, float cy, Color c) {
    r.Line(cx - 5.0f, cy, cx + 5.0f, cy, 1.2f, c);
}

inline void WinMaximize(Renderer& r, float cx, float cy, bool restore, Color c) {
    if (restore) {
        r.StrokeRect(RectF(cx - 5.0f, cy - 3.0f, cx + 3.0f, cy + 5.0f), 1.2f, c);
        r.Line(cx - 3.0f, cy - 5.0f, cx + 5.0f, cy - 5.0f, 1.2f, c);
        r.Line(cx + 5.0f, cy - 5.0f, cx + 5.0f, cy + 3.0f, 1.2f, c);
        r.Line(cx - 3.0f, cy - 5.0f, cx - 3.0f, cy - 3.0f, 1.2f, c);
        r.Line(cx + 3.0f, cy + 3.0f, cx + 5.0f, cy + 3.0f, 1.2f, c);
    } else {
        r.StrokeRect(RectF(cx - 4.8f, cy - 4.8f, cx + 4.8f, cy + 4.8f), 1.2f, c);
    }
}

inline void WinClose(Renderer& r, float cx, float cy, Color c) {
    r.Line(cx - 4.8f, cy - 4.8f, cx + 4.8f, cy + 4.8f, 1.25f, c);
    r.Line(cx + 4.8f, cy - 4.8f, cx - 4.8f, cy + 4.8f, 1.25f, c);
}

inline void Prev(Renderer& r, float cx, float cy, Color c, float sw = 1.55f) {
    r.Line(cx + 3.0f, cy - 5.5f, cx - 2.5f, cy, sw, c);
    r.Line(cx - 2.5f, cy, cx + 3.0f, cy + 5.5f, sw, c);
}

inline void Next(Renderer& r, float cx, float cy, Color c, float sw = 1.55f) {
    r.Line(cx - 3.0f, cy - 5.5f, cx + 2.5f, cy, sw, c);
    r.Line(cx + 2.5f, cy, cx - 3.0f, cy + 5.5f, sw, c);
}

// exit = corners pointing inwards ("salir de pantalla completa")
inline void Fullscreen(Renderer& r, float cx, float cy, bool exit, Color c, float sw = 1.55f) {
    const float d = 5.5f, k = 3.2f;
    const float sx[4] = { -1.0f, 1.0f, -1.0f, 1.0f };
    const float sy[4] = { -1.0f, -1.0f, 1.0f, 1.0f };
    for (int i = 0; i < 4; ++i) {
        float px = cx + sx[i] * d, py = cy + sy[i] * d;
        if (!exit) {
            r.Line(px, py, px - sx[i] * k, py, sw, c);
            r.Line(px, py, px, py - sy[i] * k, sw, c);
        } else {
            float qx = cx + sx[i] * (d - k), qy = cy + sy[i] * (d - k);
            r.Line(qx, qy, qx + sx[i] * k, qy, sw, c);
            r.Line(qx, qy, qx, qy + sy[i] * k, sw, c);
        }
    }
}

inline void Thumbs(Renderer& r, float cx, float cy, Color c) {
    r.StrokeRoundRect(RectF(cx - 7.0f, cy - 6.0f, cx + 7.0f, cy + 6.0f), 1.5f, 1.35f, c);
    r.Line(cx - 7.0f, cy + 1.5f, cx + 7.0f, cy + 1.5f, 1.2f, c);
    r.Line(cx - 2.3f, cy + 1.5f, cx - 2.3f, cy + 6.0f, 1.2f, c);
    r.Line(cx + 2.3f, cy + 1.5f, cx + 2.3f, cy + 6.0f, 1.2f, c);
}

// Two photos one over the other
inline void Stack(Renderer& r, float cx, float cy, Color c) {
    r.StrokeRoundRect(RectF(cx - 6.8f, cy - 2.6f, cx + 3.6f, cy + 6.2f), 1.5f, 1.35f, c);
    r.Line(cx - 3.2f, cy - 6.0f, cx + 5.6f, cy - 6.0f, 1.35f, c);
    r.Line(cx + 6.8f, cy - 4.8f, cx + 6.8f, cy + 2.6f, 1.35f, c);
    r.Line(cx + 5.6f, cy - 6.0f, cx + 6.8f, cy - 4.8f, 1.35f, c);
}

// Two notes joined by their beam, in a square of side `s`
inline void Note(Renderer& r, float cx, float cy, float s, Color c) {
    const float stem = 0.062f * s;
    r.Line(cx - 0.22f * s, cy - 0.35f * s, cx - 0.22f * s, cy + 0.32f * s, stem, c); // its ends are round: inside the beam
    r.Line(cx + 0.34f * s, cy - 0.43f * s, cx + 0.34f * s, cy + 0.24f * s, stem, c);
    const float x0 = cx - 0.22f * s - stem * 0.5f, x1 = cx + 0.34f * s + stem * 0.5f, y0 = cy - 0.345f * s, y1 = cy - 0.425f * s, h = 0.065f * s;
    const PointF beam[4] = { { x0, y0 - h }, { x1, y1 - h }, { x1, y1 + h }, { x0, y0 + h } };
    r.FillPolygon(beam, 4, c);
    // The heads, a little tilted: a thick line with round ends
    const float dx = 0.040f * s * std::cos(-0.314f), dy = 0.040f * s * std::sin(-0.314f);
    for (const PointF head : { PointF{ cx - 0.325f * s, cy + 0.33f * s }, PointF{ cx + 0.235f * s, cy + 0.25f * s } })
        r.Line(head.x - dx, head.y - dy, head.x + dx, head.y + dy, 0.212f * s, c);
}

// A printer with its sheet
inline void Print(Renderer& r, float cx, float cy, Color c) {
    r.Line(cx - 3.8f, cy - 2.4f, cx - 3.8f, cy - 6.6f, 1.35f, c);
    r.Line(cx - 3.8f, cy - 6.6f, cx + 3.8f, cy - 6.6f, 1.35f, c);
    r.Line(cx + 3.8f, cy - 6.6f, cx + 3.8f, cy - 2.4f, 1.35f, c);
    r.Line(cx - 3.8f, cy + 3.6f, cx - 7.0f, cy + 3.6f, 1.35f, c);
    r.Line(cx - 7.0f, cy + 3.6f, cx - 7.0f, cy - 2.4f, 1.35f, c);
    r.Line(cx - 7.0f, cy - 2.4f, cx + 7.0f, cy - 2.4f, 1.35f, c);
    r.Line(cx + 7.0f, cy - 2.4f, cx + 7.0f, cy + 3.6f, 1.35f, c);
    r.Line(cx + 7.0f, cy + 3.6f, cx + 3.8f, cy + 3.6f, 1.35f, c);
    r.StrokeRect(RectF(cx - 3.8f, cy + 1.2f, cx + 3.8f, cy + 6.6f), 1.35f, c);
}

inline void Delete(Renderer& r, float cx, float cy, Color c) {
    r.Line(cx - 5.5f, cy - 4.0f, cx + 5.5f, cy - 4.0f, 1.4f, c);
    r.Line(cx - 2.2f, cy - 6.2f, cx + 2.2f, cy - 6.2f, 1.4f, c);
    r.StrokeRect(RectF(cx - 4.2f, cy - 4.0f, cx + 4.2f, cy + 6.0f), 1.35f, c);
    r.Line(cx - 1.5f, cy - 1.2f, cx - 1.5f, cy + 3.6f, 1.2f, c);
    r.Line(cx + 1.5f, cy - 1.2f, cx + 1.5f, cy + 3.6f, 1.2f, c);
}

inline void ZoomOut(Renderer& r, float cx, float cy, Color c) { r.Line(cx - 5.0f, cy, cx + 5.0f, cy, 1.55f, c); }
inline void ZoomIn(Renderer& r, float cx, float cy, Color c) {
    r.Line(cx - 5.0f, cy, cx + 5.0f, cy, 1.55f, c);
    r.Line(cx, cy - 5.0f, cx, cy + 5.0f, 1.55f, c);
}

// Rotate arrows: an arc of radius 5.8 around the center plus an arrow head (as on Windows)
inline void Rotate(Renderer& r, float cx, float cy, bool right, Color c) {
    const float sw = 1.55f;
    // Windows: large clockwise arc of radius 5.8 from (-4.8, -2.5) to (-2.5, 5.2) (mirrored for the right
    // arrow). Its circle is centered at (0.358, 0.153); it runs from 207.2° to 479.5° (y down).
    float s = right ? -1.0f : 1.0f;
    const float a0 = 3.6166f, a1 = 8.3688f;
    if (!right) r.Arc(cx + 0.358f, cy + 0.153f, 5.8f, a0, a1, sw, c);
    else        r.Arc(cx - 0.358f, cy + 0.153f, 5.8f, kPi - a1, kPi - a0, sw, c);
    r.Line(cx + s * -4.8f, cy - 2.5f, cx + s * -5.8f, cy - 6.8f, sw, c);
    r.Line(cx + s * -4.8f, cy - 2.5f, cx + s * -0.5f, cy - 3.3f, sw, c);
}

inline void FlipH(Renderer& r, float cx, float cy, Color c) {
    r.Line(cx, cy - 6.5f, cx, cy + 6.5f, 1.2f, c);
    r.Line(cx - 2.5f, cy - 4.5f, cx - 7.0f, cy + 4.5f, 1.4f, c);
    r.Line(cx - 7.0f, cy + 4.5f, cx - 2.5f, cy + 4.5f, 1.4f, c);
    r.Line(cx - 2.5f, cy + 4.5f, cx - 2.5f, cy - 4.5f, 1.4f, c);
    r.Line(cx + 2.5f, cy - 4.5f, cx + 7.0f, cy + 4.5f, 1.4f, c);
    r.Line(cx + 7.0f, cy + 4.5f, cx + 2.5f, cy + 4.5f, 1.4f, c);
    r.Line(cx + 2.5f, cy + 4.5f, cx + 2.5f, cy - 4.5f, 1.4f, c);
}

inline void Crop(Renderer& r, float cx, float cy, Color c) {
    const float sw = 1.55f;
    r.Line(cx - 4.0f, cy - 7.0f, cx - 4.0f, cy + 4.0f, sw, c);
    r.Line(cx - 4.0f, cy + 4.0f, cx + 7.0f, cy + 4.0f, sw, c);
    r.Line(cx - 7.0f, cy - 4.0f, cx + 4.0f, cy - 4.0f, sw, c);
    r.Line(cx + 4.0f, cy - 4.0f, cx + 4.0f, cy + 7.0f, sw, c);
}

inline void Checker(Renderer& r, float cx, float cy, Color c) {
    r.StrokeRect(RectF(cx - 6.0f, cy - 6.0f, cx + 6.0f, cy + 6.0f), 1.2f, c);
    r.FillRect(RectF(cx - 6.0f, cy - 6.0f, cx, cy), c);
    r.FillRect(RectF(cx, cy, cx + 6.0f, cy + 6.0f), c);
}

inline void Info(Renderer& r, float cx, float cy, Color c) {
    r.StrokeCircle(cx, cy, 6.5f, 1.35f, c);
    r.FillCircle(cx, cy - 2.8f, 1.0f, c);
    r.Line(cx, cy - 0.5f, cx, cy + 3.8f, 1.5f, c);
}

inline void OpenFile(Renderer& r, float cx, float cy, Color c) {
    r.Line(cx - 7.0f, cy - 5.0f, cx - 2.5f, cy - 5.0f, 1.35f, c);
    r.Line(cx - 2.5f, cy - 5.0f, cx - 1.0f, cy - 3.2f, 1.35f, c);
    r.Line(cx - 1.0f, cy - 3.2f, cx + 7.0f, cy - 3.2f, 1.35f, c);
    r.StrokeRect(RectF(cx - 7.0f, cy - 3.2f, cx + 7.0f, cy + 5.5f), 1.35f, c);
}

// ---- video controls (video_mode.h)
inline void Play(Renderer& r, float cx, float cy, Color c) {
    PointF p[3] = { {cx - 4.5f, cy - 7.5f}, {cx + 7.5f, cy}, {cx - 4.5f, cy + 7.5f} };
    r.FillPolygon(p, 3, c);
}

inline void Pause(Renderer& r, float cx, float cy, Color c) {
    r.FillRoundRect(RectF(cx - 6.0f, cy - 7.5f, cx - 1.8f, cy + 7.5f), 1.2f, c);
    r.FillRoundRect(RectF(cx + 1.8f, cy - 7.5f, cx + 6.0f, cy + 7.5f), 1.2f, c);
}

inline void Speaker(Renderer& r, float cx, float cy, bool muted, double volume, Color c) {
    PointF p[6] = { {cx - 8.0f, cy - 2.6f}, {cx - 4.4f, cy - 2.6f}, {cx + 0.2f, cy - 6.6f},
                    {cx + 0.2f, cy + 6.6f}, {cx - 4.4f, cy + 2.6f}, {cx - 8.0f, cy + 2.6f} };
    r.FillPolygon(p, 6, c);
    if (muted || volume <= 0.0) {
        r.Line(cx + 3.0f, cy - 3.5f, cx + 9.0f, cy + 3.5f, 1.5f, c);
        r.Line(cx + 9.0f, cy - 3.5f, cx + 3.0f, cy + 3.5f, 1.5f, c);
    } else {
        r.Arc(cx - 1.0f, cy, 4.5f, -0.85f, 0.85f, 1.5f, c);
        if (volume > 50.0) r.Arc(cx - 1.0f, cy, 8.0f, -0.85f, 0.85f, 1.5f, c);
    }
}

inline void Subtitles(Renderer& r, float cx, float cy, Color c) {
    r.StrokeRoundRect(RectF(cx - 8.0f, cy - 6.0f, cx + 8.0f, cy + 6.0f), 2.5f, 1.4f, c);
    r.Line(cx - 5.0f, cy + 1.0f, cx + 1.0f, cy + 1.0f, 1.4f, c);
    r.Line(cx + 3.0f, cy + 1.0f, cx + 5.0f, cy + 1.0f, 1.4f, c);
    r.Line(cx - 5.0f, cy + 3.8f, cx - 2.0f, cy + 3.8f, 1.4f, c);
    r.Line(cx, cy + 3.8f, cx + 5.0f, cy + 3.8f, 1.4f, c);
}

inline void Audio(Renderer& r, float cx, float cy, Color c) {
    const float hs[4] = { 5.0f, 11.0f, 8.0f, 13.0f };
    for (int i = 0; i < 4; ++i) {
        float x = cx - 6.0f + i * 4.0f;
        r.FillRoundRect(RectF(x - 1.1f, cy + 6.5f - hs[i], x + 1.1f, cy + 6.5f), 1.0f, c);
    }
}

} // namespace Icons
