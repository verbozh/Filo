// Filo - rendu GPU : Direct3D 11 + Direct2D + DirectWrite, unités indépendantes du DPI.
#pragma once
#include "util.h"
#include <d2d1_1.h>
#include <d3d11.h>
#include <dwrite.h>
#include <dxgi1_3.h>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;

struct Color { float r, g, b, a = 1; };
constexpr Color rgb(u32 h, float a = 1) { return {(h >> 16 & 255) / 255.f, (h >> 8 & 255) / 255.f, (h & 255) / 255.f, a}; }
constexpr Color fade(Color c, float a) { c.a *= a; return c; }

struct Rect {
    float x = 0, y = 0, w = 0, h = 0;
    float r() const { return x + w; }
    float b() const { return y + h; }
    bool has(float px, float py) const { return px >= x && px < x + w && py >= y && py < y + h; }
    Rect inset(float d) const { return inset(d, d); }
    Rect inset(float dx, float dy) const { return {x + dx, y + dy, std::max(0.f, w - 2 * dx), std::max(0.f, h - 2 * dy)}; }
    // découpe une bande et la retire du rectangle courant
    Rect cutL(float n) { n = std::min(n, w); Rect o{x, y, n, h}; x += n; w -= n; return o; }
    Rect cutR(float n) { n = std::min(n, w); w -= n; return {x + w, y, n, h}; }
    Rect cutT(float n) { n = std::min(n, h); Rect o{x, y, w, n}; y += n; h -= n; return o; }
    Rect cutB(float n) { n = std::min(n, h); h -= n; return {x, y + h, w, n}; }
    Rect isect(const Rect& o) const { float X = std::max(x, o.x), Y = std::max(y, o.y); return {X, Y, std::max(0.f, std::min(r(), o.r()) - X), std::max(0.f, std::min(b(), o.b()) - Y)}; }
};

enum Font { F_UI, F_BOLD, F_SMALL, F_TITLE, F_MONO, F_ICON, F_ICON_S, F_ICON_L, F_COUNT };
enum Align { A_LEFT, A_CENTER, A_RIGHT };

struct Pixels { int w = 0, h = 0; vector<u32> px; };  // BGRA prémultiplié
struct Image { ComPtr<ID2D1Bitmap1> bmp; int w = 0, h = 0; };

struct Surface {  // une par fenêtre
    ComPtr<IDXGISwapChain1> swap; ComPtr<ID2D1Bitmap1> target; int w = 0, h = 0; u32 epoch = 0;
};

struct Gfx {
    bool on = true;          // false : passe logique sans dessin
    bool round = true;       // coins arrondis
    float scale = 1;
    u32 epoch = 1;           // change quand le périphérique GPU est recréé
    bool init();
    bool setFonts(const wstring& ui, const wstring& mono, float monoPx);
    vector<wstring> families();   // polices installées
    bool begin(HWND hwnd, Surface& s, float dpiScale, Color clear);
    void end(Surface& s, bool vsync);

    void fill(Rect r, Color c, float radius = 0);
    void stroke(Rect r, Color c, float radius = 0, float width = 1);
    void line(float x0, float y0, float x1, float y1, Color c, float width = 1);
    // Renvoie la largeur dessinée. Coupe avec « … » si le texte dépasse.
    float text(Rect r, wstring_view s, Font f, Color c, Align a = A_LEFT);
    float paragraph(Rect r, wstring_view s, Font f, Color c, bool draw = true);  // texte sur plusieurs lignes ; renvoie sa hauteur
    float width(wstring_view s, Font f);
    int hitIndex(wstring_view s, Font f, float x);
    void image(const Image& im, Rect r, float alpha = 1);  // conserve les proportions
    bool upload(const Pixels& p, Image& out);
    void pushClip(Rect r);
    void popClip();
    void pushAlpha(float a);      // tout ce qui suit est dessiné en transparence
    void popAlpha();
private:
    ComPtr<ID3D11Device> d3d; ComPtr<IDXGIFactory2> dxgi; ComPtr<ID2D1Factory1> d2d; ComPtr<ID2D1Device> dev;
    ComPtr<ID2D1DeviceContext> dc; ComPtr<ID2D1SolidColorBrush> brush;
    ComPtr<IDWriteFactory> dw; ComPtr<IDWriteTextFormat> fmt[F_COUNT]; ComPtr<IDWriteInlineObject> dots[F_COUNT];
    struct Cached { ComPtr<IDWriteTextLayout> l; float w = 0, h = 0; u32 used = 0; };
    std::unordered_map<u64, Cached> cache; u32 frame = 0;
    Cached& layout(wstring_view s, Font f, float maxW);
    bool createDevice();
    Rect snap(Rect r) const;
    ID2D1SolidColorBrush* ink(Color c) { brush->SetColor({c.r, c.g, c.b, c.a}); return brush.Get(); }
};
extern Gfx gfx;

constexpr u64 FNV = 14695981039346656037ull;
inline u64 hashBytes(const void* p, size_t n, u64 h = FNV) { for (auto* c = (const u8*)p; n--;) h = (h ^ *c++) * 1099511628211ull; return h; }
inline u64 hashStr(wstring_view s, u64 h = FNV) { return hashBytes(s.data(), s.size() * 2, h); }
