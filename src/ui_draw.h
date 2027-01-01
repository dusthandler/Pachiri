#pragma once

// Shared look of Pachiri: font, color palette and the small vector icons used by both the photo view
// (main.cpp) and the video controls (video_mode.h).

#include <windows.h>
#include <d2d1.h>

// Windows 11's interface font. Windows 10 does not have it, and DirectWrite does not say so: it would draw with
// whatever it finds.
inline const wchar_t* UiFontFamily() {
    static const wchar_t* family = [] {
        using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
        OSVERSIONINFOW v{};
        v.dwOSVersionInfoSize = sizeof(v);
        const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        const auto getVersion = ntdll ? reinterpret_cast<RtlGetVersionFn>(GetProcAddress(ntdll, "RtlGetVersion")) : nullptr;
        return (getVersion && getVersion(&v) == 0 && v.dwBuildNumber >= 22000) ? L"Segoe UI Variable" : L"Segoe UI";
    }();
    return family;
}

// Pure desaturated neutral dark gray palette (ZERO blue tint)
namespace Palette {
    inline D2D1_COLOR_F CanvasBg()       { return D2D1::ColorF(0.078f, 0.078f, 0.078f, 1.0f); } // #141414
    inline D2D1_COLOR_F Surface()        { return D2D1::ColorF(0.118f, 0.118f, 0.118f, 0.94f); } // #1E1E1E
    inline D2D1_COLOR_F SurfaceSolid()   { return D2D1::ColorF(0.118f, 0.118f, 0.118f, 1.0f); }
    inline D2D1_COLOR_F StripBg()        { return D2D1::ColorF(0.094f, 0.094f, 0.094f, 0.96f); } // #181818
    inline D2D1_COLOR_F Border()         { return D2D1::ColorF(0.220f, 0.220f, 0.220f, 1.0f); } // #383838
    inline D2D1_COLOR_F BorderSubtle()   { return D2D1::ColorF(0.172f, 0.172f, 0.172f, 1.0f); } // #2C2C2C
    inline D2D1_COLOR_F Hover()          { return D2D1::ColorF(0.200f, 0.200f, 0.200f, 1.0f); } // #333333
    inline D2D1_COLOR_F Active()         { return D2D1::ColorF(0.275f, 0.275f, 0.275f, 1.0f); } // #464646
    inline D2D1_COLOR_F PrimaryFill()    { return D2D1::ColorF(0.902f, 0.902f, 0.902f, 1.0f); } // #E6E6E6
    inline D2D1_COLOR_F PrimaryHover()   { return D2D1::ColorF(0.975f, 0.975f, 0.975f, 1.0f); } // #F9F9F9
    inline D2D1_COLOR_F PrimaryText()    { return D2D1::ColorF(0.078f, 0.078f, 0.078f, 1.0f); } // #141414
    inline D2D1_COLOR_F TextPrimary()    { return D2D1::ColorF(0.910f, 0.910f, 0.910f, 1.0f); } // #E8E8E8
    inline D2D1_COLOR_F TextMuted()      { return D2D1::ColorF(0.600f, 0.600f, 0.600f, 1.0f); } // #999999
    inline D2D1_COLOR_F IconNormal()     { return D2D1::ColorF(0.835f, 0.835f, 0.835f, 1.0f); } // #D5D5D5
    inline D2D1_COLOR_F IconDisabled()   { return D2D1::ColorF(0.320f, 0.320f, 0.320f, 1.0f); } // #525252
    inline D2D1_COLOR_F CropMask()       { return D2D1::ColorF(0.000f, 0.000f, 0.000f, 0.64f); }
    inline D2D1_COLOR_F CropGrid()       { return D2D1::ColorF(1.000f, 1.000f, 1.000f, 0.28f); }
    inline D2D1_COLOR_F CropStroke()     { return D2D1::ColorF(0.940f, 0.940f, 0.940f, 1.0f); }
    inline D2D1_COLOR_F CloseHover()     { return D2D1::ColorF(0.650f, 0.160f, 0.160f, 0.95f); }
    inline D2D1_COLOR_F DangerHover()    { return D2D1::ColorF(0.420f, 0.180f, 0.180f, 1.0f); }
    inline D2D1_COLOR_F Shadow()         { return D2D1::ColorF(0.000f, 0.000f, 0.000f, 0.44f); }
}

// Icons centered on (cx, cy), drawn with the brush's current color. Sizes in DIPs.
namespace UiIcons {
    inline void Line(ID2D1RenderTarget* t, ID2D1Brush* b, float x0, float y0, float x1, float y1, float w) {
        t->DrawLine(D2D1::Point2F(x0, y0), D2D1::Point2F(x1, y1), b, w);
    }

    inline void WinMinimize(ID2D1RenderTarget* t, ID2D1Brush* b, float cx, float cy) {
        Line(t, b, cx - 5.0f, cy, cx + 5.0f, cy, 1.2f);
    }

    inline void WinMaximize(ID2D1RenderTarget* t, ID2D1Brush* b, float cx, float cy, bool restore) {
        if (restore) {
            // Restore (overlapping squares)
            t->DrawRectangle(D2D1::RectF(cx - 5.0f, cy - 3.0f, cx + 3.0f, cy + 5.0f), b, 1.2f);
            Line(t, b, cx - 3.0f, cy - 5.0f, cx + 5.0f, cy - 5.0f, 1.2f);
            Line(t, b, cx + 5.0f, cy - 5.0f, cx + 5.0f, cy + 3.0f, 1.2f);
            Line(t, b, cx - 3.0f, cy - 5.0f, cx - 3.0f, cy - 3.0f, 1.2f);
            Line(t, b, cx + 3.0f, cy + 3.0f, cx + 5.0f, cy + 3.0f, 1.2f);
        } else {
            t->DrawRectangle(D2D1::RectF(cx - 4.8f, cy - 4.8f, cx + 4.8f, cy + 4.8f), b, 1.2f);
        }
    }

    inline void WinClose(ID2D1RenderTarget* t, ID2D1Brush* b, float cx, float cy) {
        Line(t, b, cx - 4.8f, cy - 4.8f, cx + 4.8f, cy + 4.8f, 1.25f);
        Line(t, b, cx + 4.8f, cy - 4.8f, cx - 4.8f, cy + 4.8f, 1.25f);
    }

    inline void Prev(ID2D1RenderTarget* t, ID2D1Brush* b, float cx, float cy, float sw = 1.55f) {
        Line(t, b, cx + 3.0f, cy - 5.5f, cx - 2.5f, cy, sw);
        Line(t, b, cx - 2.5f, cy, cx + 3.0f, cy + 5.5f, sw);
    }

    inline void Next(ID2D1RenderTarget* t, ID2D1Brush* b, float cx, float cy, float sw = 1.55f) {
        Line(t, b, cx - 3.0f, cy - 5.5f, cx + 2.5f, cy, sw);
        Line(t, b, cx + 2.5f, cy, cx - 3.0f, cy + 5.5f, sw);
    }

    // exit = corners pointing inwards ("salir de pantalla completa")
    inline void Fullscreen(ID2D1RenderTarget* t, ID2D1Brush* b, float cx, float cy, bool exit = false, float sw = 1.55f) {
        const float d = 5.5f, k = 3.2f;
        const float sx[4] = { -1.0f, 1.0f, -1.0f, 1.0f };
        const float sy[4] = { -1.0f, -1.0f, 1.0f, 1.0f };
        for (int i = 0; i < 4; ++i) {
            float px = cx + sx[i] * d, py = cy + sy[i] * d;            // outer corner
            if (!exit) {
                Line(t, b, px, py, px - sx[i] * k, py, sw);
                Line(t, b, px, py, px, py - sy[i] * k, sw);
            } else {
                float qx = cx + sx[i] * (d - k), qy = cy + sy[i] * (d - k); // inner corner
                Line(t, b, qx, qy, qx + sx[i] * k, qy, sw);
                Line(t, b, qx, qy, qx, qy + sy[i] * k, sw);
            }
        }
    }

    // Thumbnail strip toggle: a frame with a row of small cells at the bottom
    inline void Thumbs(ID2D1RenderTarget* t, ID2D1Brush* b, float cx, float cy) {
        t->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - 7.0f, cy - 6.0f, cx + 7.0f, cy + 6.0f), 1.5f, 1.5f), b, 1.35f);
        Line(t, b, cx - 7.0f, cy + 1.5f, cx + 7.0f, cy + 1.5f, 1.2f);
        Line(t, b, cx - 2.3f, cy + 1.5f, cx - 2.3f, cy + 6.0f, 1.2f);
        Line(t, b, cx + 2.3f, cy + 1.5f, cx + 2.3f, cy + 6.0f, 1.2f);
    }

    // Two photos one over the other
    inline void Stack(ID2D1RenderTarget* t, ID2D1Brush* b, float cx, float cy) {
        t->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - 6.8f, cy - 2.6f, cx + 3.6f, cy + 6.2f), 1.5f, 1.5f), b, 1.35f);
        Line(t, b, cx - 3.2f, cy - 6.0f, cx + 5.6f, cy - 6.0f, 1.35f);
        Line(t, b, cx + 5.6f, cy - 6.0f, cx + 6.8f, cy - 4.8f, 1.35f);
        Line(t, b, cx + 6.8f, cy - 4.8f, cx + 6.8f, cy + 2.6f, 1.35f);
    }

    // Two notes joined by their beam, in a square of side `s`
    inline void Note(ID2D1RenderTarget* t, ID2D1Brush* b, float cx, float cy, float s) {
        const float stem = 0.062f * s;
        Line(t, b, cx - 0.22f * s, cy - 0.40f * s, cx - 0.22f * s, cy + 0.32f * s, stem);
        Line(t, b, cx + 0.34f * s, cy - 0.48f * s, cx + 0.34f * s, cy + 0.24f * s, stem);
        Line(t, b, cx - 0.22f * s - stem * 0.5f, cy - 0.345f * s, cx + 0.34f * s + stem * 0.5f, cy - 0.425f * s, 0.13f * s);
        for (const D2D1_POINT_2F head : { D2D1::Point2F(cx - 0.325f * s, cy + 0.33f * s), D2D1::Point2F(cx + 0.235f * s, cy + 0.25f * s) }) {
            t->SetTransform(D2D1::Matrix3x2F::Rotation(-18.0f, head));
            t->FillEllipse(D2D1::Ellipse(head, 0.145f * s, 0.108f * s), b);
        }
        t->SetTransform(D2D1::Matrix3x2F::Identity());
    }

    // A printer with its sheet
    inline void Print(ID2D1RenderTarget* t, ID2D1Brush* b, float cx, float cy) {
        Line(t, b, cx - 3.8f, cy - 2.4f, cx - 3.8f, cy - 6.6f, 1.35f);
        Line(t, b, cx - 4.4f, cy - 6.6f, cx + 4.4f, cy - 6.6f, 1.35f);
        Line(t, b, cx + 3.8f, cy - 6.6f, cx + 3.8f, cy - 2.4f, 1.35f);
        Line(t, b, cx - 3.8f, cy + 3.6f, cx - 7.0f, cy + 3.6f, 1.35f);
        Line(t, b, cx - 7.0f, cy + 3.6f, cx - 7.0f, cy - 2.4f, 1.35f);
        Line(t, b, cx - 7.6f, cy - 2.4f, cx + 7.6f, cy - 2.4f, 1.35f);
        Line(t, b, cx + 7.0f, cy - 2.4f, cx + 7.0f, cy + 3.6f, 1.35f);
        Line(t, b, cx + 7.0f, cy + 3.6f, cx + 3.8f, cy + 3.6f, 1.35f);
        t->DrawRectangle(D2D1::RectF(cx - 3.8f, cy + 1.2f, cx + 3.8f, cy + 6.6f), b, 1.35f);
    }

    inline void Delete(ID2D1RenderTarget* t, ID2D1Brush* b, float cx, float cy) {
        Line(t, b, cx - 5.5f, cy - 4.0f, cx + 5.5f, cy - 4.0f, 1.4f);
        Line(t, b, cx - 2.2f, cy - 6.2f, cx + 2.2f, cy - 6.2f, 1.4f);
        t->DrawRectangle(D2D1::RectF(cx - 4.2f, cy - 4.0f, cx + 4.2f, cy + 6.0f), b, 1.35f);
        Line(t, b, cx - 1.5f, cy - 1.2f, cx - 1.5f, cy + 3.6f, 1.2f);
        Line(t, b, cx + 1.5f, cy - 1.2f, cx + 1.5f, cy + 3.6f, 1.2f);
    }
}
