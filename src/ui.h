// Filo - interface en mode immédiat : chaque widget est une fonction appelée à chaque image.
#pragma once
#include "render.h"

struct Theme {
    Color bg, panel, side, header, line, hover, sel, selDim, text, dim, faint, accent, onAccent, field, popup, danger, match;
    bool dark;
};
extern Theme th;
Color mix(Color a, Color b, float t);
float luma(Color c);
Theme makeTheme(u32 panel, u32 text, u32 accent);  // tout le thème découle de ces trois couleurs

enum Mods { M_CTRL = 1, M_SHIFT = 2, M_ALT = 4 };
struct Input {  // état vu par une passe ; les fronts (pressed, key...) ne durent qu'une passe
    float mx = -1, my = -1; bool down[3] = {}, pressed[3] = {}, released[3] = {}; bool dbl = false;
    float wheel = 0, hwheel = 0; int key = 0, mods = 0; wchar_t ch = 0;
};

struct TextEdit {
    wstring s; int caret = 0, anchor = 0; float scroll = 0; bool secret = false;  // secret : affiché en points, jamais copié
    void set(const wstring& v, bool selectAll = false) { s = v; caret = (int)v.size(); anchor = selectAll ? 0 : caret; scroll = 0; }
    void insert(wstring_view t);
    int lo() const { return std::min(caret, anchor); }
    int hi() const { return std::max(caret, anchor); }
};
enum EditResult { E_NONE = 0, E_CHANGED = 1, E_ENTER = 2, E_ESC = 4, E_BLUR = 8 };

struct UI {  // une instance par fenêtre
    Input in; HWND hwnd = nullptr;
    u64 active = 0, focus = 0, lastFocus = 0, seen = 0; float pressX = 0, pressY = 0;
    int layer = 0, topLayer = 0, nextTop = 0;       // couches : un menu ouvert masque ce qui est dessous
    vector<Rect> clips; vector<Rect> caption;       // zones servant à déplacer la fenêtre
    Rect maxBtn; LPCWSTR cursor = IDC_ARROW; bool anim = false;
    bool extDrag = false; wstring dropPath; Rect dropRect; bool dropOk = false;  // glisser-déposer entrant
    wstring tip, shownTip; Rect tipRect; double tipSince = 0;

    void begin(); void end();
    bool hover(Rect r) const;
    bool clicked(u64 id, Rect r, int btn = 0);      // pressé puis relâché au même endroit
    bool dragging(u64 id) const { return active == id && in.down[0]; }
    void clip(Rect r); void unclip();
    static inline bool animate = true, onPress = false;  // options : animations, agir dès l'appui
    bool key(int vk, int mods = 0) { if (in.key == vk && in.mods == mods) { in.key = 0; return true; } return false; }
    float smooth(float cur, float target);          // animation amortie
    void dropZone(Rect r, const wstring& path);
    void tooltip(Rect r, const wstring& s) { if (hover(r)) tip = s, tipRect = r; }

    bool button(u64 id, Rect r, const wchar_t* icon, wstring_view label = {}, bool on = false, bool enabled = true, bool primary = false);
    void sheet(Rect r, Color border);                // fond d'un menu ou d'une fenêtre flottante, avec son ombre
    int edit(u64 id, Rect r, TextEdit& t, wstring_view hint, Font f = F_UI, bool frame = true);
    bool toggle(u64 id, Rect r, bool on);
    float keycaps(Rect r, wstring_view keys, bool sel = false, Align a = A_RIGHT, bool draw = true);  // « Ctrl+W|Ctrl+F4 » ; renvoie la largeur
    bool scrollbar(u64 id, Rect track, float content, float view, float& target, float& pos);
};
extern UI* ui;
inline u64 uid(const void* p, int a = 0, int b = 0) { u64 v[3] = {(u64)p, (u64)(u32)a, (u64)(u32)b}; return hashBytes(v, sizeof v) | 1; }

// Glyphes Segoe Fluent Icons / MDL2
#define IC_BACK L""
#define IC_FWD L""
#define IC_UP L""
#define IC_REFRESH L""
#define IC_SEARCH L""
#define IC_FOLDER L""
#define IC_CLOSE L""
#define IC_MIN L""
#define IC_MAX L""
#define IC_RESTORE L""
#define IC_ADD L""
#define IC_GRID L""
#define IC_LIST L""
#define IC_STAR L""
#define IC_STARF L""
#define IC_DRIVE L""
#define IC_USB L""
#define IC_NET L""
#define IC_DESKTOP L""
#define IC_DOWNLOAD L""
#define IC_DOC L""
#define IC_PIC L""
#define IC_MUSIC L""
#define IC_VIDEO L""
#define IC_HOME L""
#define IC_PC L""
#define IC_USER L""
#define IC_SPLITR L""
#define IC_SPLITB L""
#define IC_PANE L""
#define IC_INFO L""
#define IC_COPY L""
#define IC_CUT L""
#define IC_PASTE L""
#define IC_DELETE L""
#define IC_RENAME L""
#define IC_NEWFOLDER L""
#define IC_WINDOW L""
#define IC_TERMINAL L""
#define IC_PROPS L""
#define IC_BOLT L""
#define IC_CLOCK L""
#define IC_RIGHT L""
#define IC_DOWN L""
#define IC_UPS L""
#define IC_MORE L""
#define IC_GLOBE L""
#define IC_LINK L""
#define IC_THEME L""
#define IC_CMD L""
#define IC_GEAR L"\uE713"
#define IC_RESET L"\uE7A7"
#define IC_LEFT L"\uE76B"
#define IC_TREE L"\uE8B7"
#define IC_SORT L"\uE8CB"
#define IC_COLUMNS L"\uE89A"
#define IC_ROWS L"\uE8C4"
#define IC_FILTER L"\uE71C"
#define IC_FLAT L"\uF168"
#define IC_ZIP L"\uF012"
#define IC_SHIFTL L"\uE892"
#define IC_SHIFTR L"\uE893"
#define IC_CHECK L""
