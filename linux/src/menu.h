#pragma once
// Dark popup menu (tracks, speed, right click). Clicking outside closes it and the click goes nowhere,
// so closing a menu never pauses or resumes a video.

#include "render.h"

#include <SDL3/SDL.h>
#include <functional>
#include <string>
#include <vector>

struct MenuItem {
    int id = 0;
    std::string label;
    std::string shortcut;
    bool checked = false;
    bool enabled = true;
    bool separator = false;
};

class PopupMenu {
public:
    void Open(std::vector<MenuItem> items, float x, float y, std::function<void(int)> onPick) {
        items_ = std::move(items);
        onPick_ = std::move(onPick);
        x_ = x; y_ = y;
        open_ = true;
        hover_ = -1;
        placed_ = false;
    }
    bool IsOpen() const { return open_; }
    void Close() { open_ = false; items_.clear(); onPick_ = nullptr; }

    void Draw(Renderer& r, float winW, float winH) {
        if (!open_) return;
        Layout(r, winW, winH);
        r.SoftShadow(RectF(rc_.l, rc_.t + 3, rc_.r, rc_.b + 5), 10, 6, Palette::Shadow());
        r.FillRoundRect(rc_, 8, Palette::SurfaceSolid());
        r.StrokeRoundRect(rc_, 8, 1, Palette::Border());
        float y = rc_.t + kPad;
        for (int i = 0; i < (int)items_.size(); ++i) {
            const MenuItem& it = items_[i];
            if (it.separator) {
                r.Line(rc_.l + 8, y + kSepH * 0.5f, rc_.r - 8, y + kSepH * 0.5f, 1, Palette::BorderSubtle());
                y += kSepH;
                continue;
            }
            RectF row(rc_.l + 4, y, rc_.r - 4, y + kItemH);
            if (i == hover_ && it.enabled) r.FillRoundRect(row, 5, Palette::Hover());
            Color tc = it.enabled ? Palette::TextPrimary() : Palette::IconDisabled();
            if (it.checked) {
                float cx = row.l + 15, cy = row.CY();
                r.Line(cx - 4.5f, cy + 0.2f, cx - 1.5f, cy + 3.2f, 1.5f, tc);
                r.Line(cx - 1.5f, cy + 3.2f, cx + 4.5f, cy - 3.6f, 1.5f, tc);
            }
            r.Text(Font::Ui, it.label, RectF(row.l + 30, row.t, row.r - 12, row.b), tc, HAlign::Left);
            if (!it.shortcut.empty())
                r.Text(Font::Ui, it.shortcut, RectF(row.l + 30, row.t, row.r - 12, row.b), Palette::TextMuted(), HAlign::Right);
            y += kItemH;
        }
    }

    // All return true when the menu took the event
    bool MouseMove(float x, float y) {
        if (!open_) return false;
        int h = HitItem(x, y);
        if (h != hover_) hover_ = h;
        return true;
    }
    bool MouseDown(float x, float y) {
        if (!open_) return false;
        if (!rc_.Contains(x, y)) Close();   // dismiss: the click stops here
        return true;
    }
    bool MouseUp(float x, float y) {
        if (!open_) return false;
        int h = HitItem(x, y);
        if (h >= 0 && items_[h].enabled && !items_[h].separator) Pick(h);
        return true;
    }
    bool Key(SDL_Keycode k) {
        if (!open_) return false;
        if (k == SDLK_ESCAPE) { Close(); return true; }
        if (k == SDLK_DOWN || k == SDLK_UP) {
            int n = (int)items_.size();
            for (int step = 0; step < n; ++step) {
                hover_ = (hover_ + (k == SDLK_DOWN ? 1 : n - 1) + (hover_ < 0 && k == SDLK_UP ? 1 : 0)) % n;
                if (!items_[hover_].separator && items_[hover_].enabled) break;
            }
            return true;
        }
        if ((k == SDLK_RETURN || k == SDLK_KP_ENTER || k == SDLK_SPACE) && hover_ >= 0) { Pick(hover_); return true; }
        return true;
    }

private:
    static constexpr float kItemH = 30.0f, kSepH = 9.0f, kPad = 5.0f;

    void Layout(Renderer& r, float winW, float winH) {
        float w = 180.0f;
        for (auto& it : items_) {
            if (it.separator) continue;
            float tw = 30.0f + r.TextWidth(Font::Ui, it.label) + 24.0f + (it.shortcut.empty() ? 0.0f : r.TextWidth(Font::Ui, it.shortcut) + 28.0f);
            w = std::max(w, tw);
        }
        float h = kPad * 2;
        for (auto& it : items_) h += it.separator ? kSepH : kItemH;
        float x = x_, y = y_;
        if (x + w > winW - 6) x = std::max(6.0f, x - w);
        if (y + h > winH - 6) y = std::max(6.0f, y - h);
        rc_ = RectF(x, y, x + w, y + h);
        placed_ = true;
    }
    int HitItem(float x, float y) const {
        if (!placed_ || !rc_.Contains(x, y)) return -1;
        float yy = rc_.t + kPad;
        for (int i = 0; i < (int)items_.size(); ++i) {
            float h = items_[i].separator ? kSepH : kItemH;
            if (y >= yy && y < yy + h) return items_[i].separator ? -1 : i;
            yy += h;
        }
        return -1;
    }
    void Pick(int i) {
        int id = items_[i].id;
        auto cb = onPick_;
        Close();
        if (cb) cb(id);
    }

    std::vector<MenuItem> items_;
    std::function<void(int)> onPick_;
    float x_ = 0, y_ = 0;
    RectF rc_;
    bool open_ = false, placed_ = false;
    int hover_ = -1;
};
