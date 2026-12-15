#include "ui.h"
#include <cmath>

UI* ui = nullptr;
Theme th;

Color mix(Color a, Color b, float t) { return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, 1}; }
float luma(Color c) { return c.r * .3f + c.g * .59f + c.b * .11f; }
Theme makeTheme(u32 panel, u32 text, u32 acc) {
    Theme t; Color A = rgb(acc), P = rgb(panel), T = rgb(text), K = rgb(0x000000), W = rgb(0xFFFFFF); t.dark = luma(P) < .5f; t.panel = P; t.text = T;
    if (t.dark) {
        t.bg = t.field = mix(P, K, .34f); t.side = t.header = mix(P, W, .022f); t.line = mix(P, W, .08f); t.popup = mix(P, W, .04f);
        t.hover = rgb(0xFFFFFF, .055f); t.dim = mix(T, P, .37f); t.faint = mix(T, P, .6f); t.danger = rgb(0xE5534B);
        t.accent = A; t.sel = mix(t.panel, A, .36f); t.selDim = mix(t.panel, A, .18f); t.match = mix(t.panel, A, .62f);
    } else {
        t.bg = mix(P, K, .062f); t.side = t.header = mix(P, K, .032f); t.line = mix(P, K, .115f); t.field = t.popup = mix(P, W, .6f);
        t.hover = rgb(0x000000, .05f); t.dim = mix(T, P, .32f); t.faint = mix(T, P, .55f); t.danger = rgb(0xC62F28);
        t.accent = mix(A, rgb(0x000000), .18f); t.sel = mix(t.panel, A, .28f); t.selDim = mix(t.panel, A, .14f); t.match = mix(t.panel, A, .42f);
    }
    t.onAccent = luma(t.accent) > .62f ? rgb(0x101010) : rgb(0xFFFFFF);
    return t;
}

// ================================================================ coeur
void UI::begin() {
    ui = this; layer = 0; topLayer = nextTop; nextTop = 0; clips.clear(); caption.clear(); maxBtn = {};
    cursor = IDC_ARROW; anim = false; tip.clear(); lastFocus = focus; seen = 0; dropOk = false; dropPath.clear();
    for (int b = 0; b < 3; b++) if (in.pressed[b]) pressX = in.mx, pressY = in.my;
}
void UI::end() {
    if (dropOk) gfx.stroke(dropRect, th.accent, 4, 2);
    if (tip.empty() || in.down[0]) shownTip.clear(), tipSince = 0;
    else {
        if (tip != shownTip) shownTip = tip, tipSince = nowMs();
        if (nowMs() - tipSince > 450) {
            RECT c; GetClientRect(hwnd, &c); float W = c.right / gfx.scale, H = c.bottom / gfx.scale, w = gfx.width(tip, F_SMALL) + 16;
            Rect r{std::clamp(tipRect.x + tipRect.w / 2 - w / 2, 4.f, std::max(4.f, W - w - 4)), tipRect.b() + 6, w, 24};
            if (r.b() > H) r.y = tipRect.y - 30;
            gfx.fill(r, th.popup, 6); gfx.stroke(r, th.line, 6); gfx.text(r, tip, F_SMALL, th.text, A_CENTER);
        } else anim = true;
    }
    if (focus && focus == lastFocus && seen != focus) focus = 0;  // le champ actif a disparu (onglet changé...)
    if (!in.down[0] && !in.down[1] && !in.down[2]) active = 0;
    auto& i = in; for (int b = 0; b < 3; b++) i.pressed[b] = i.released[b] = false;
    i.dbl = false; i.wheel = i.hwheel = 0; i.key = 0; i.ch = 0;
}
bool UI::hover(Rect r) const {
    if (layer < topLayer || !r.has(in.mx, in.my)) return false;
    return clips.empty() || clips.back().has(in.mx, in.my);
}
bool UI::clicked(u64 id, Rect r, int b) {
    bool h = hover(r);
    if (h && in.pressed[b] && !active) { active = id; if (onPress && !b) return true; }
    if (onPress && !b) return false;
    return in.released[b] && active == id && h;
}
void UI::clip(Rect r) { if (!clips.empty()) r = r.isect(clips.back()); clips.push_back(r); gfx.pushClip(r); }
void UI::unclip() { clips.pop_back(); gfx.popClip(); }
float UI::smooth(float c, float t) {
    if (!animate || std::abs(t - c) < .5f) return t;
    anim = true; return gfx.on ? c + (t - c) * .34f : c;
}
void UI::dropZone(Rect r, const wstring& p) { if (extDrag && !p.empty() && hover(r)) dropPath = p, dropRect = r, dropOk = true; }

// ================================================================ widgets
void UI::sheet(Rect r, Color border) {
    for (int i = 5; i; i--) { float d = i * 2.4f; gfx.fill({r.x - d, r.y - d + 5, r.w + 2 * d, r.h + 2 * d}, rgb(0, th.dark ? .075f : .028f), 9 + d); }
    gfx.fill(r, th.popup, 9); gfx.stroke(r, border, 9);
}
bool UI::button(u64 id, Rect r, const wchar_t* icon, wstring_view label, bool on, bool enabled, bool primary) {
    bool h = enabled && hover(r), hit = enabled && clicked(id, r);
    if (primary) gfx.fill(r, h ? mix(th.accent, rgb(0xFFFFFF), .12f) : th.accent, 6);
    else if (h || on || !label.empty()) gfx.fill(r, active == id ? fade(th.hover, 2.2f) : on ? fade(th.hover, 1.6f) : th.hover, 6);
    Color c = !enabled ? fade(th.faint, .6f) : primary ? th.onAccent : on ? th.accent : h ? th.text : th.dim;
    if (label.empty()) gfx.text(r, icon, r.h < 22 ? F_ICON_S : F_ICON, c, A_CENTER);
    else {
        Rect x = r.inset(8, 0);
        if (icon) gfx.text(x.cutL(22), icon, F_ICON, c);
        gfx.text(x, label, F_UI, primary ? th.onAccent : enabled ? th.text : th.faint, icon ? A_LEFT : A_CENTER);
    }
    return hit;
}

bool UI::toggle(u64 id, Rect r, bool on) {
    bool h = hover(r); Rect b{r.r() - 38, r.y + (r.h - 20) / 2, 38, 20};
    gfx.fill(b, on ? th.accent : mix(th.popup, th.text, h ? .28f : .2f), 10);
    gfx.fill({on ? b.r() - 17 : b.x + 3, b.y + 3, 14, 14}, on ? th.onAccent : th.dim, 7);
    return clicked(id, r);
}
float UI::keycaps(Rect r, wstring_view keys0, bool sel, Align a, bool draw) {
    const wstring kt = keysText(wstring(keys0)); wstring_view keys = kt;  // « Maj » -> « Shift » en anglais
    if (keys.empty()) return 0; vector<wstring_view> v;
    for (size_t i = 0;;) { size_t e = keys.find(L'|', i); v.push_back(keys.substr(i, e == keys.npos ? e : e - i)); if (e == keys.npos) break; i = e + 1; }
    float tot = -4; for (auto k : v) tot += gfx.width(k, F_SMALL) + 14;
    if (draw) { float x = a == A_RIGHT ? r.r() - tot : r.x; for (auto k : v) { float w = gfx.width(k, F_SMALL) + 10; Rect b{x, r.y + (r.h - 18) / 2, w, 18}; gfx.fill(b, fade(th.hover, sel ? 2.f : 1.f), 4); gfx.stroke(b, sel ? fade(th.text, .5f) : th.line, 4); gfx.text(b, k, F_SMALL, sel ? th.text : th.dim, A_CENTER); x += w + 4; } }
    return tot;
}

void TextEdit::insert(wstring_view t) {
    int a = lo(); s.erase(a, hi() - a);
    wstring c; for (wchar_t ch : t) if (ch >= 32 && ch != 127) c += ch;  // une seule ligne
    s.insert(a, c); caret = anchor = a + (int)c.size();
}
static wstring clipText(HWND h) {
    wstring r; if (!OpenClipboard(h)) return r;
    if (HANDLE g = GetClipboardData(CF_UNICODETEXT)) if (auto* p = (const wchar_t*)GlobalLock(g)) { r.assign(p, wcsnlen(p, GlobalSize(g) / 2)); GlobalUnlock(g); }
    CloseClipboard(); return r;
}
static void setClipText(HWND h, const wstring& s) {
    if (!OpenClipboard(h)) return;
    EmptyClipboard(); HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (s.size() + 1) * 2);
    if (g) { memcpy(GlobalLock(g), s.c_str(), (s.size() + 1) * 2); GlobalUnlock(g); if (!SetClipboardData(CF_UNICODETEXT, g)) GlobalFree(g); }
    CloseClipboard();
}
static int wordStep(const wstring& s, int i, int d) {
    auto sep = [](wchar_t c) { return wcschr(L" \\/.-_()", c) != nullptr; };
    if (d < 0) { while (i > 0 && sep(s[i - 1])) i--; while (i > 0 && !sep(s[i - 1])) i--; }
    else { while (i < (int)s.size() && !sep(s[i])) i++; while (i < (int)s.size() && sep(s[i])) i++; }
    return i;
}
int UI::edit(u64 id, Rect r, TextEdit& t, wstring_view hint, Font f, bool frame) {
    int res = E_NONE; bool h = hover(r), foc = focus == id; if (foc) seen = id; auto view = [&] { return t.secret ? wstring(t.s.size(), L'•') : t.s; }; const int n = (int)t.s.size();
    t.caret = std::clamp(t.caret, 0, n); t.anchor = std::clamp(t.anchor, 0, n);
    if (frame) { gfx.fill(r, th.field, 6); gfx.stroke(r, foc ? th.accent : h ? th.faint : th.line, 6); }
    Rect x = r.inset(frame ? 8.f : 2.f, 2); if (h) cursor = IDC_IBEAM;
    if (h && in.pressed[0]) {
        focus = id; active = id; foc = true;
        int i = gfx.hitIndex(view(), f, in.mx - x.x + t.scroll); t.caret = i; if (!(in.mods & M_SHIFT)) t.anchor = i;
        if (in.dbl) t.anchor = 0, t.caret = n;
    } else if (foc && in.pressed[0] && !h) { focus = 0; foc = false; res |= E_BLUR; }
    if (active == id && in.down[0] && !in.dbl && in.mx != pressX) t.caret = gfx.hitIndex(view(), f, in.mx - x.x + t.scroll);
    if (foc) {
        bool sh = in.mods & M_SHIFT, ct = in.mods & M_CTRL, al = in.mods & M_ALT; wstring before = t.s;
        auto move = [&](int i) { t.caret = std::clamp(i, 0, (int)t.s.size()); if (!sh) t.anchor = t.caret; in.key = 0; };
        if (in.ch >= 32 && in.ch != 127) { t.insert({&in.ch, 1}); in.ch = 0; }
        if (!al) switch (in.key) {
        case VK_LEFT: move(ct ? wordStep(t.s, t.caret, -1) : !sh && t.caret != t.anchor ? t.lo() : t.caret - 1); break;
        case VK_RIGHT: move(ct ? wordStep(t.s, t.caret, 1) : !sh && t.caret != t.anchor ? t.hi() : t.caret + 1); break;
        case VK_HOME: move(0); break;
        case VK_END: move((int)t.s.size()); break;
        case VK_BACK: if (t.caret == t.anchor) t.anchor = ct ? wordStep(t.s, t.caret, -1) : std::max(0, t.caret - 1); t.insert(L""); in.key = 0; break;
        case VK_DELETE: if (sh) break; if (t.caret == t.anchor) t.anchor = ct ? wordStep(t.s, t.caret, 1) : std::min((int)t.s.size(), t.caret + 1); t.insert(L""); in.key = 0; break;
        case 'A': if (ct && !sh) t.anchor = 0, t.caret = (int)t.s.size(), in.key = 0; break;
        case 'C': case 'X': if (ct && !sh) { if (t.lo() < t.hi() && !t.secret) { setClipText(hwnd, t.s.substr(t.lo(), t.hi() - t.lo())); if (in.key == 'X') t.insert(L""); } in.key = 0; } break;
        case 'V': if (ct && !sh) t.insert(clipText(hwnd)), in.key = 0; break;
        case VK_RETURN: if (!ct && !sh) res |= E_ENTER, in.key = 0; break;
        case VK_ESCAPE: res |= E_ESC; in.key = 0; break;
        }
        if (t.s != before) res |= E_CHANGED;
    }
    const wstring vs = view(); float cx = gfx.width(wstring_view(vs).substr(0, t.caret), f);
    if (!foc) t.scroll = 0; else {
        float maxS = std::max(0.f, gfx.width(vs, f) - x.w + 2); t.scroll = std::min(t.scroll, maxS);
        t.scroll = std::clamp(t.scroll, std::max(0.f, cx - x.w + 2), std::max(0.f, cx));
    }
    clip(x);
    if (t.s.empty()) gfx.text(x, hint, f, th.faint);
    else {
        Rect tx{x.x - t.scroll, x.y, 100000, x.h};
        if (foc && t.lo() < t.hi()) { float a = gfx.width(wstring_view(vs).substr(0, t.lo()), f), b = gfx.width(wstring_view(vs).substr(0, t.hi()), f); gfx.fill({tx.x + a, x.y + 1, b - a, x.h - 2}, th.sel); }
        gfx.text(tx, vs, f, th.text);
    }
    if (foc) gfx.fill({x.x - t.scroll + cx, x.y + (x.h - 15) / 2, 1.2f, 15}, th.text);
    unclip();
    return res;
}

bool UI::scrollbar(u64 id, Rect tr, float content, float view, float& target, float& pos) {
    float maxS = std::max(0.f, content - view); target = std::clamp(target, 0.f, maxS); pos = std::clamp(pos, 0.f, maxS);
    if (maxS <= 0) return false;
    float th_ = std::max(28.f, tr.h * view / content), ty = tr.y + (tr.h - th_) * pos / maxS; Rect thumb{tr.x, ty, tr.w, th_};
    bool h = hover(tr); static float grab;
    if (h && in.pressed[0] && !active) { active = id; grab = thumb.has(in.mx, in.my) ? in.my - ty : th_ / 2; }
    bool drag = active == id && in.down[0];
    if (drag) target = pos = std::clamp((in.my - grab - tr.y) / (tr.h - th_), 0.f, 1.f) * maxS;
    float w = h || drag ? 7.f : 4.f;
    gfx.fill({tr.r() - w - 2, ty + 2, w, th_ - 4}, fade(th.dim, h || drag ? .8f : .4f), w / 2);
    return drag || (h && in.pressed[0]);
}
