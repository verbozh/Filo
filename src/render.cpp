#include "render.h"
#include <cmath>
#include <d2d1_1helper.h>
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "dxgi.lib")

Gfx gfx;

bool Gfx::createDevice() {
    D3D_FEATURE_LEVEL fl; HRESULT hr = E_FAIL; ComPtr<IDXGIDevice1> xd; ComPtr<IDXGIAdapter> ad;
    brush.Reset(); dc.Reset(); dev.Reset(); d3d.Reset(); dxgi.Reset();
    for (auto t : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP}) {  // repli logiciel (bureau à distance, VM)
        hr = D3D11CreateDevice(nullptr, t, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_SINGLETHREADED, nullptr, 0, D3D11_SDK_VERSION, &d3d, &fl, nullptr);
        if (SUCCEEDED(hr)) break;
    }
    if (FAILED(hr) || FAILED(d3d.As(&xd))) return false;
    xd->SetMaximumFrameLatency(1);
    if (FAILED(xd->GetAdapter(&ad)) || FAILED(ad->GetParent(IID_PPV_ARGS(&dxgi)))) return false;
    if (FAILED(d2d->CreateDevice(xd.Get(), &dev)) || FAILED(dev->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &dc))) return false;
    dc->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    return SUCCEEDED(dc->CreateSolidColorBrush({1, 1, 1, 1}, &brush));
}

bool Gfx::init() {
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, IID_PPV_ARGS(&d2d))) || !createDevice()) return false;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)dw.GetAddressOf()))) return false;
    return setFonts(L"Segoe UI", L"Cascadia Mono", 11.5f);
}
bool Gfx::setFonts(const wstring& uiName, const wstring& monoName, float monoPx) {
    ComPtr<IDWriteFontCollection> fc; dw->GetSystemFontCollection(&fc); cache.clear();
    auto have = [&](const wchar_t* n) { UINT32 i; BOOL e = FALSE; return fc && SUCCEEDED(fc->FindFamilyName(n, &i, &e)) && e; };
    const wchar_t* ui = have(uiName.c_str()) ? uiName.c_str() : L"Segoe UI";
    const wchar_t* ic = have(L"Segoe Fluent Icons") ? L"Segoe Fluent Icons" : L"Segoe MDL2 Assets";
    // « Segoe UI » désigne la police du système : sur Windows 11, sa version variable, dessinée pour chaque taille
    bool var = uiName == L"Segoe UI" && have(L"Segoe UI Variable Text"); const wchar_t *tiny = var ? L"Segoe UI Variable Small" : ui, *big = var ? L"Segoe UI Variable Display" : ui; if (var) ui = L"Segoe UI Variable Text";
    struct { const wchar_t* fam; DWRITE_FONT_WEIGHT w; float px; } D[F_COUNT] = {
        {ui, DWRITE_FONT_WEIGHT_NORMAL, 13}, {ui, DWRITE_FONT_WEIGHT_SEMI_BOLD, 13}, {tiny, DWRITE_FONT_WEIGHT_NORMAL, 11.75f},
        {big, DWRITE_FONT_WEIGHT_SEMI_BOLD, 20}, {have(monoName.c_str()) ? monoName.c_str() : L"Consolas", DWRITE_FONT_WEIGHT_NORMAL, monoPx},
        {ic, DWRITE_FONT_WEIGHT_NORMAL, 14}, {ic, DWRITE_FONT_WEIGHT_NORMAL, 10}, {ic, DWRITE_FONT_WEIGHT_NORMAL, 28}};
    for (int i = 0; i < F_COUNT; i++) {
        fmt[i].Reset(); dots[i].Reset();
        if (FAILED(dw->CreateTextFormat(D[i].fam, nullptr, D[i].w, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, D[i].px, L"fr-fr", &fmt[i]))) return false;
        fmt[i]->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        dw->CreateEllipsisTrimmingSign(fmt[i].Get(), &dots[i]);
    }
    return true;
}

vector<wstring> Gfx::families() {
    vector<wstring> v; ComPtr<IDWriteFontCollection> fc; if (FAILED(dw->GetSystemFontCollection(&fc))) return v;
    for (UINT32 i = 0, n = fc->GetFontFamilyCount(); i < n; i++) {
        ComPtr<IDWriteFontFamily> f; ComPtr<IDWriteLocalizedStrings> s; if (FAILED(fc->GetFontFamily(i, &f)) || FAILED(f->GetFamilyNames(&s))) continue;
        UINT32 k = 0; BOOL ok = FALSE; s->FindLocaleName(L"en-us", &k, &ok); wchar_t b[128]; if (SUCCEEDED(s->GetString(ok ? k : 0, b, 128))) v.push_back(b);
    }
    std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return lstrcmpiW(a.c_str(), b.c_str()) < 0; }); return v;
}

bool Gfx::begin(HWND hwnd, Surface& s, float dpiScale, Color clear) {
    RECT rc; GetClientRect(hwnd, &rc); int w = std::max(1l, rc.right), h = std::max(1l, rc.bottom);
    if (s.epoch != epoch) { s = {}; s.epoch = epoch; }
    if (!s.swap) {
        DXGI_SWAP_CHAIN_DESC1 d{}; d.Width = w; d.Height = h; d.Format = DXGI_FORMAT_B8G8R8A8_UNORM; d.SampleDesc.Count = 1;
        d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; d.BufferCount = 2; d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD; d.Scaling = DXGI_SCALING_NONE;
        if (FAILED(dxgi->CreateSwapChainForHwnd(d3d.Get(), hwnd, &d, nullptr, nullptr, &s.swap))) return false;
        dxgi->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
        s.w = w; s.h = h;
    }
    if (s.w != w || s.h != h) {
        dc->SetTarget(nullptr); s.target.Reset();
        if (FAILED(s.swap->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, 0))) { epoch++; createDevice(); return false; }
        s.w = w; s.h = h;
    }
    if (!s.target) {
        ComPtr<IDXGISurface> back;
        if (FAILED(s.swap->GetBuffer(0, IID_PPV_ARGS(&back)))) return false;
        D2D1_BITMAP_PROPERTIES1 p{}; p.pixelFormat = {DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE}; p.dpiX = p.dpiY = 96 * dpiScale;
        p.bitmapOptions = D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW;
        if (FAILED(dc->CreateBitmapFromDxgiSurface(back.Get(), &p, &s.target))) return false;
    }
    scale = dpiScale; frame++;
    dc->SetTarget(s.target.Get()); dc->SetDpi(96 * scale, 96 * scale);
    dc->BeginDraw(); dc->Clear({clear.r, clear.g, clear.b, 1});
    return true;
}

void Gfx::end(Surface& s, bool vsync) {
    HRESULT hr = dc->EndDraw(); dc->SetTarget(nullptr);
    if (SUCCEEDED(hr)) hr = s.swap->Present(vsync ? 1 : 0, 0);
    if (hr == (HRESULT)D2DERR_RECREATE_TARGET || hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) { epoch++; createDevice(); }
    if (cache.size() > 6000) std::erase_if(cache, [&](auto& c) { return frame - c.second.used > 60; });
}

Rect Gfx::snap(Rect r) const {  // bords nets au pixel près
    auto f = [&](float v) { return std::round(v * scale) / scale; };
    float x = f(r.x), y = f(r.y); return {x, y, f(r.r()) - x, f(r.b()) - y};
}
static D2D1_RECT_F RF(Rect r) { return {r.x, r.y, r.r(), r.b()}; }

void Gfx::fill(Rect r, Color c, float rad) {
    if (!on || r.w <= 0 || r.h <= 0 || c.a <= 0) return;
    r = snap(r); if (!round) rad = 0;
    if (rad > 0) dc->FillRoundedRectangle({RF(r), rad, rad}, ink(c)); else dc->FillRectangle(RF(r), ink(c));
}
void Gfx::stroke(Rect r, Color c, float rad, float w) {
    if (!on || r.w <= 0 || r.h <= 0) return;
    r = snap(r); w = std::max(1.f, std::round(w * scale)) / scale; r = r.inset(w / 2); if (!round) rad = 0;
    if (rad > 0) dc->DrawRoundedRectangle({RF(r), rad, rad}, ink(c), w); else dc->DrawRectangle(RF(r), ink(c), w);
}
void Gfx::line(float x0, float y0, float x1, float y1, Color c, float w) {
    if (on) dc->DrawLine({x0, y0}, {x1, y1}, ink(c), w);
}

// Cache de mises en page : le texte déjà vu ne coûte presque rien à redessiner.
Gfx::Cached& Gfx::layout(wstring_view s, Font f, float maxW) {
    int wk = maxW > 0 ? (int)(maxW * 2) : -1; u64 k = hashStr(s, hashBytes(&wk, 4, FNV + f));
    Cached& c = cache[k]; c.used = frame;
    if (!c.l) {
        dw->CreateTextLayout(s.data(), (UINT32)s.size(), fmt[f].Get(), maxW > 0 ? maxW : 100000, 1000, &c.l);
        if (!c.l) return c;
        if (maxW > 0) { DWRITE_TRIMMING t{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0}; c.l->SetTrimming(&t, dots[f].Get()); }
        DWRITE_TEXT_METRICS m; c.l->GetMetrics(&m); c.w = m.widthIncludingTrailingWhitespace; c.h = m.height;
    }
    return c;
}
float Gfx::width(wstring_view s, Font f) { return s.empty() ? 0 : layout(s, f, 0).w; }
float Gfx::text(Rect r, wstring_view s, Font f, Color c, Align a) {
    if (s.empty() || r.w <= 2) return 0;
    if (s.size() > 1024) s = s.substr(0, 1024);
    Cached* l = &layout(s, f, 0); float w = l->w;
    if (w > r.w + .5f) { l = &layout(s, f, r.w); w = r.w; }
    if (on && l->l) {
        float x = a == A_LEFT ? r.x : a == A_RIGHT ? r.r() - w : r.x + (r.w - w) / 2;
        auto sn = [&](float v) { return std::round(v * scale) / scale; };
        dc->DrawTextLayout({sn(x), sn(r.y + (r.h - l->h) / 2)}, l->l.Get(), ink(c), D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
    }
    return w;
}
float Gfx::paragraph(Rect r, wstring_view s, Font f, Color c, bool draw) {
    ComPtr<IDWriteTextLayout> l; if (s.empty()) return 0; dw->CreateTextLayout(s.data(), (UINT32)s.size(), fmt[f].Get(), r.w, 10000, &l); if (!l) return 0;
    l->SetWordWrapping(DWRITE_WORD_WRAPPING_EMERGENCY_BREAK); l->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR); DWRITE_TEXT_METRICS m{}; l->GetMetrics(&m);
    if (on && draw) dc->DrawTextLayout({r.x, r.y}, l.Get(), ink(c), D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
    return std::ceil(m.height);
}
int Gfx::hitIndex(wstring_view s, Font f, float x) {
    if (s.empty() || x <= 0) return 0;
    BOOL trail, in; DWRITE_HIT_TEST_METRICS m; auto& c = layout(s, f, 0); if (!c.l) return 0;
    c.l->HitTestPoint(x, 1, &trail, &in, &m);
    return (int)std::min<size_t>(s.size(), m.textPosition + (trail ? m.length : 0));
}

bool Gfx::upload(const Pixels& p, Image& o) {
    D2D1_BITMAP_PROPERTIES1 bp{}; bp.pixelFormat = {DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED}; bp.dpiX = bp.dpiY = 96;
    if (p.w <= 0 || p.h <= 0 || FAILED(dc->CreateBitmap({(UINT32)p.w, (UINT32)p.h}, p.px.data(), p.w * 4, &bp, &o.bmp))) return false;
    o.w = p.w; o.h = p.h; return true;
}
void Gfx::image(const Image& im, Rect r, float alpha) {
    if (!on || !im.bmp) return;
    float k = std::min(r.w / im.w, r.h / im.h), w = im.w * k, h = im.h * k;
    r = snap({r.x + (r.w - w) / 2, r.y + (r.h - h) / 2, w, h});
    auto d = RF(r); dc->DrawBitmap(im.bmp.Get(), &d, alpha, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
}
void Gfx::pushClip(Rect r) { if (on) dc->PushAxisAlignedClip(RF(snap(r)), D2D1_ANTIALIAS_MODE_ALIASED); }
void Gfx::popClip() { if (on) dc->PopAxisAlignedClip(); }
void Gfx::pushAlpha(float a) { if (on) dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_ALIASED, D2D1::IdentityMatrix(), a), nullptr); }
void Gfx::popAlpha() { if (on) dc->PopLayer(); }
