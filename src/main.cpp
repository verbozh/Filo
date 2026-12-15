// Filo - point d'entrée, fenêtres Win32 et boucle de messages.
#include "app.h"
#include <dbt.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>
#include <ole2.h>
#pragma comment(lib, "dwmapi.lib")

static const wstring CLS_ = APP_NAME L"Window" + profileName(), WAKE_ = APP_NAME L"Wake" + profileName();
static const wchar_t *CLS = CLS_.c_str(), *WAKE = WAKE_.c_str();
static double startupMs = 0;

// Une passe = toute l'interface. Sans dessin pour traiter un événement, avec dessin pour l'afficher.
static void pass(Win& w, bool draw) {
    static bool busy = false; if (busy) return;  // boucles modales imbriquées
    busy = true; RECT rc; GetClientRect(w.h, &rc); double t0 = nowMs(); gfx.scale = w.scale; w.ui.hwnd = w.h;
    gfx.on = draw && gfx.begin(w.h, w.surf, w.scale, th.bg); bool drawn = gfx.on; if (drawn) imagesPump();
    w.ui.begin(); eachPanel(w.root.get(), [&](Panel& p) { poll(w, p.tab()); });
    drawWindow(w, rc.right / w.scale, rc.bottom / w.scale);
    w.ui.end(); bool anim = w.ui.anim || !w.toast.empty(); gfx.on = true;
    if (drawn) { w.frameMs = nowMs() - t0; gfx.end(w.surf, true); if (!startupMs) { FILETIME c, e, k, u, n; GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u); GetSystemTimePreciseAsFileTime(&n); startupMs = (*(i64*)&n - *(i64*)&c) / 1e4; } }
    busy = false;
    HWND h = w.h; auto todo = std::move(w.deferred); w.deferred.clear(); for (auto& f : todo) f();
    if (w.closing) { DestroyWindow(h); return; }
    if (!draw || anim || !todo.empty()) InvalidateRect(h, nullptr, FALSE);
}
static int modifiers() {
    bool c = GetKeyState(VK_CONTROL) < 0, a = GetKeyState(VK_MENU) < 0; if (GetKeyState(VK_RMENU) < 0) c = a = false;  // AltGr sert à taper des caractères
    return (c ? M_CTRL : 0) | (GetKeyState(VK_SHIFT) < 0 ? M_SHIFT : 0) | (a ? M_ALT : 0);
}

static LRESULT CALLBACK wndProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    Win* w = (Win*)GetWindowLongPtrW(h, GWLP_USERDATA); if (!w) return DefWindowProcW(h, m, wp, lp);
    auto& in = w->ui.in; LRESULT r;
    if (nativeMenuMsg(m, wp, lp, r)) return r;
    const bool dragging = app.drag.on || app.carry.on;
    auto mouse = [&](LPARAM l) { in.mx = GET_X_LPARAM(l) / w->scale; in.my = GET_Y_LPARAM(l) / w->scale; in.mods = modifiers(); };
    auto button = [&](int b, bool down, bool dbl = false) {
        mouse(lp); if (down) { SetFocus(h); SetCapture(h); in.down[b] = in.pressed[b] = true; in.dbl = dbl; } else { in.down[b] = false; in.released[b] = true; }
        if (!down && !in.down[0] && !in.down[1] && !in.down[2]) ReleaseCapture(); pass(*w, false); };
    switch (m) {
    case WM_NCCALCSIZE: if (wp) {  // pas de barre de titre système, mais bordures, ombre et ancrage natifs
        auto* p = (NCCALCSIZE_PARAMS*)lp; LONG top = p->rgrc[0].top; LRESULT x = DefWindowProcW(h, m, wp, lp); if (x) return x;
        UINT d = GetDpiForWindow(h); p->rgrc[0].top = top + (IsZoomed(h) ? GetSystemMetricsForDpi(SM_CYSIZEFRAME, d) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, d) : 0); return 0; } break;
    case WM_NCHITTEST: {
        LRESULT x = DefWindowProcW(h, m, wp, lp); if (x != HTCLIENT) return x;
        POINT c{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}; ScreenToClient(h, &c); float X = c.x / w->scale, Y = c.y / w->scale;
        if (!IsZoomed(h) && Y < 5) return HTTOP; if (w->overlay != Overlay::None) return HTCLIENT;
        if (w->ui.maxBtn.has(X, Y)) return HTMAXBUTTON; for (auto& z : w->ui.caption) if (z.has(X, Y)) return HTCAPTION; return HTCLIENT; }
    case WM_NCMOUSEMOVE: { POINT c{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}; ScreenToClient(h, &c); in.mx = c.x / w->scale; in.my = c.y / w->scale; TRACKMOUSEEVENT t{sizeof t, TME_LEAVE | TME_NONCLIENT, h}; TrackMouseEvent(&t); InvalidateRect(h, nullptr, FALSE); break; }
    case WM_NCLBUTTONDOWN: if (wp == HTMAXBUTTON) return 0; break;
    case WM_NCLBUTTONUP: if (wp == HTMAXBUTTON) { ShowWindow(h, IsZoomed(h) ? SW_RESTORE : SW_MAXIMIZE); return 0; } break;
    case WM_MOUSEMOVE: { mouse(lp); TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, h}; TrackMouseEvent(&t); InvalidateRect(h, nullptr, FALSE); return 0; }
    case WM_MOUSELEAVE: case WM_NCMOUSELEAVE: if (!in.down[0]) { in.mx = in.my = -1; InvalidateRect(h, nullptr, FALSE); } return 0;
    case WM_CAPTURECHANGED: if ((HWND)lp != h && (in.down[0] || in.down[1] || in.down[2])) { in.down[0] = in.down[1] = in.down[2] = app.drag.on = false; if (!app.carry.ole) app.carry.on = false; InvalidateRect(h, nullptr, FALSE); } return 0;  // souris reprise par Windows : on annule le glisser
    case WM_LBUTTONDOWN: button(0, true); return 0;
    case WM_LBUTTONDBLCLK: button(0, true, true); return 0;
    case WM_LBUTTONUP: button(0, false); return 0;
    case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK: button(1, true); return 0;
    case WM_RBUTTONUP: button(1, false); return 0;
    case WM_MBUTTONDOWN: case WM_MBUTTONDBLCLK: button(2, true); return 0;
    case WM_MBUTTONUP: button(2, false); return 0;
    case WM_XBUTTONDOWN: mouse(lp); eachPanel(w->root.get(), [&](Panel& p) { if (p.rect.has(in.mx, in.my)) w->focus = &p; }); if (GET_XBUTTON_WPARAM(wp) == XBUTTON1) goBack(w->tab()); else goFwd(w->tab()); InvalidateRect(h, nullptr, FALSE); return TRUE;
    case WM_MOUSEWHEEL: in.mods = modifiers(); in.wheel = GET_WHEEL_DELTA_WPARAM(wp) / 120.f; if (cfg.reverse && !(in.mods & M_CTRL)) in.wheel = -in.wheel; pass(*w, false); return 0;
    case WM_KEYDOWN: case WM_SYSKEYDOWN:
        if (m == WM_SYSKEYDOWN && (wp == VK_F4 || wp == VK_SPACE)) break;
        if (wp == VK_CONTROL || wp == VK_SHIFT || wp == VK_MENU) { if (dragging) in.mods = modifiers(), InvalidateRect(h, nullptr, FALSE); return 0; }  // glisser : Ctrl copie
        if (dragging) { if (wp == VK_ESCAPE) app.drag.on = app.carry.on = in.down[0] = false, w->ui.active = 0, ReleaseCapture(), InvalidateRect(h, nullptr, FALSE); return 0; }  // Échap annule, les autres touches attendent
        in.key = (int)wp; in.mods = modifiers(); pass(*w, false); return 0;
    case WM_KEYUP: if (dragging) in.mods = modifiers(), InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_SYSKEYUP: return 0;
    case WM_SYSCHAR: if (wp == VK_SPACE) break; return 0;
    case WM_CHAR: if (wp >= 32) { in.ch = (wchar_t)wp; in.mods = modifiers(); pass(*w, false); } return 0;
    case WM_SETCURSOR: if (LOWORD(lp) == HTCLIENT) { SetCursor(LoadCursorW(nullptr, w->ui.cursor)); return TRUE; } break;
    case WM_PAINT: { PAINTSTRUCT ps; BeginPaint(h, &ps); EndPaint(h, &ps); pass(*w, true); POINT c; if (IsWindow(h) && GetCursorPos(&c) && WindowFromPoint(c) == h && in.mx >= 0) { ScreenToClient(h, &c); RECT rc; GetClientRect(h, &rc); if (PtInRect(&rc, c)) SetCursor(LoadCursorW(nullptr, w->ui.cursor)); } return 0; }
    case WM_ERASEBKGND: return 1;
    case WM_SIZE: if (wp != SIZE_MINIMIZED) InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_DPICHANGED: { w->scale = winScale(h); auto* n = (RECT*)lp; SetWindowPos(h, nullptr, n->left, n->top, n->right - n->left, n->bottom - n->top, SWP_NOZORDER | SWP_NOACTIVATE); return 0; }
    case WM_GETMINMAXINFO: ((MINMAXINFO*)lp)->ptMinTrackSize = {MulDiv(480, GetDpiForWindow(h), 96), MulDiv(300, GetDpiForWindow(h), 96)}; return 0;
    case WM_SETTINGCHANGE: if (cfg.system && lp && !wcscmp((const wchar_t*)lp, L"ImmersiveColorSet")) applySettings(); break;
    case WM_ACTIVATE: if (LOWORD(wp) != WA_INACTIVE) { static double last = 0; if (nowMs() - last > 5000) last = nowMs(), refreshDrives(); } InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_TIMER: {  // réveil périodique : ne redessine que s'il y a quelque chose à rattraper
        const bool moving = serversTick(); if (IsIconic(h)) return 0; bool need = moving || app.engine.scanning > 0; double now = nowMs(); u64 v = app.engine.version;
        eachPanel(w->root.get(), [&](Panel& p) { Tab& t = p.tab(); if ((t.refreshAt && now >= t.refreshAt) || t.job || (t.viaIndex() ? t.resVersion != v : t.list.letter && t.sizeVersion != v) || (t.path.empty() && !t.searching() && hubStale())) need = true; });
        if (w->overlay == Overlay::Palette && !w->pal.s.empty() && w->pal.s[0] != L'>' && w->palVersion != v && !w->palSel && app.indexTotal && w->palItems.empty()) fillPalette(*w), need = true;
        if (need) InvalidateRect(h, nullptr, FALSE); return 0; }
    case WM_APP_WAKE: if (wp == 2 || wp == 3) { auto* s = (wstring*)lp; toast(*w, *s, wp == 3); delete s; app.indexTotal = app.engine.total(); } return 0;
    case WM_DEVICECHANGE: if (wp == DBT_DEVICEARRIVAL || wp == DBT_DEVICEREMOVECOMPLETE || wp == DBT_DEVNODES_CHANGED) { refreshDrives(); std::thread([] { app.engine.rescanDrives(); }).detach(); } return TRUE;
    case WM_QUERYENDSESSION: saveSession(); app.engine.saveAll(); return TRUE;
    case WM_CLOSE:
        if (wstring why; app.wins.size() == 1 && wp != 1 && serversBusy(why)) { auto a = std::make_shared<Ask>(); a->title = tr(L"Quitter Filo ?"); a->text = why + tr(L" Quitter maintenant l'interrompt."); a->buttons = {tr(L"Quitter"), tr(L"Attendre")}; a->danger = true; a->done = [h](int b, const wstring&, bool) { if (!b) PostMessageW(h, WM_CLOSE, 1, 0); }; ask(a); return 0; }
        saveSession(); if (app.wins.size() == 1) ShowWindow(h, SW_HIDE); DestroyWindow(h); return 0;
    case WM_DESTROY: RevokeDragDrop(h); return 0;
    case WM_NCDESTROY: forgetWindow(w); SetWindowLongPtrW(h, GWLP_USERDATA, 0); std::erase_if(app.wins, [&](auto& x) { return x.get() == w; }); if (app.wins.empty()) PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

Win* createWindow(const wstring* path, std::unique_ptr<Tab> tab, bool show) {
    auto u = std::make_unique<Win>(); Win* w = u.get(); Win* ref = app.wins.empty() ? nullptr : app.wins.back().get();
    if (!tab) tab = newTab(path ? *path : L"");
    w->root = std::make_unique<Node>(); w->root->panel = std::make_unique<Panel>(); w->root->panel->tabs.push_back(std::move(tab)); w->focus = w->root->panel.get();
    UINT dpi = GetDpiForSystem(); int cx = MulDiv(1180, dpi, 96), cy = MulDiv(720, dpi, 96); RECT wa; SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0); cx = std::min<int>(cx, (wa.right - wa.left) * 9 / 10); cy = std::min<int>(cy, (wa.bottom - wa.top) * 9 / 10);
    int x = wa.left + (wa.right - wa.left - cx) / 2, y = wa.top + (wa.bottom - wa.top - cy) / 2; if (ref) { RECT q; GetWindowRect(ref->h, &q); x = q.left + 36; y = q.top + 36; w->sidebar = ref->sidebar; w->sideW = ref->sideW; }
    w->h = CreateWindowExW(0, CLS, APP_NAME, WS_OVERLAPPEDWINDOW, x, y, cx, cy, nullptr, nullptr, app.inst, nullptr);
    w->scale = winScale(w->h); SetWindowLongPtrW(w->h, GWLP_USERDATA, (LONG_PTR)w);
    BOOL d = th.dark; DwmSetWindowAttribute(w->h, 20 /*IMMERSIVE_DARK_MODE*/, &d, sizeof d); int cp = cfg.round ? 0 : 1; DwmSetWindowAttribute(w->h, 33 /*WINDOW_CORNER_PREFERENCE*/, &cp, sizeof cp); MARGINS mg{0, 0, 1, 0}; DwmExtendFrameIntoClientArea(w->h, &mg);
    SetWindowPos(w->h, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    registerDrop(w->h, [w](POINT c, DWORD keys, const vector<wstring>& f, int phase) -> DWORD {
        auto& u = w->ui; u.extDrag = phase == 0 || phase == 1; u.in.mx = c.x / w->scale; u.in.my = c.y / w->scale; u.in.down[0] = false;
        if (phase == 2) { u.in.mx = u.in.my = -1; InvalidateRect(w->h, nullptr, FALSE); return 0; }
        pass(*w, false); if (app.carry.on && app.carry.zone >= 0) { if (phase == 1) u.extDrag = false, openDropped(*w, app.carry.over, app.carry.zone, app.carry.files); InvalidateRect(w->h, nullptr, FALSE); return DROPEFFECT_LINK; }
        wstring dir = u.dropOk ? u.dropPath : L""; DWORD e = dropEffect(f, dir, keys); if (phase == 1) { u.extDrag = false; dropFiles(*w, f, dir, keys); } InvalidateRect(w->h, nullptr, FALSE); return e; });
    SetTimer(w->h, 1, 250, nullptr); app.wins.push_back(std::move(u)); if (show) ShowWindow(w->h, SW_SHOW); return w;
}

static void openRequest(const wstring& path) {  // lancement alors que Filo tourne déjà
    Win* w = app.wins.empty() ? nullptr : app.wins.back().get(); if (!w) return;
    if (path.empty()) w = createWindow(&path); else { openTab(*w, *w->focus, path); invalidate(*w); }
    if (IsIconic(w->h)) ShowWindow(w->h, SW_RESTORE); SetForegroundWindow(w->h);
}
static LRESULT CALLBACK wakeProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_APP_WAKE: if (wp == 1) { std::unique_ptr<vector<Drive>> d((vector<Drive>*)lp); app.drives = *d; } if (wp == 4) { std::unique_ptr<std::function<void()>> f((std::function<void()>*)lp); (*f)(); } invalidateAll(); return 0;
    case WM_APP_INDEX: app.indexPing = false; { u64 n = app.engine.total(); if (n != app.indexTotal || app.engine.scanning) app.indexTotal = n, invalidateAll(); } return 0;
    case WM_APP_FS: for (auto& w : app.wins) eachPanel(w->root.get(), [&](Panel& p) { for (auto& t : p.tabs) if (t->id == (int)wp && !t->refreshAt) { t->refreshAt = nowMs() + (t->subs.empty() ? 80 : 600); SetTimer(h, 7, t->subs.empty() ? 100 : 620, nullptr); } }); return 0;
    case WM_TIMER: KillTimer(h, wp); invalidateAll(); return 0;
    case WM_COPYDATA: { auto* c = (COPYDATASTRUCT*)lp; openRequest(wstring((wchar_t*)c->lpData, c->cbData / 2)); return TRUE; }
    }
    return DefWindowProcW(h, m, wp, lp);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR, int) {
    int argc; wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (wchar_t pipe[200]; GetEnvironmentVariableW(L"FILO_ASK", pipe, 200)) return askpassMain(pipe, argc > 1 ? argv[1] : L"");  // ssh nous charge de poser une question
    if (argc >= 4 && !wcscmp(argv[1], L"--mft")) return mftHelperMain((wchar_t)towupper(argv[2][0]), argv[3]);
    wstring arg = argc > 1 ? argv[1] : L"";
    CreateMutexW(nullptr, FALSE, (L"Local\\" APP_NAME L"-instance" + profileName()).c_str());
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        for (int i = 0; i < 40; i++) if (HWND o = FindWindowExW(HWND_MESSAGE, nullptr, WAKE, nullptr)) { DWORD pid; GetWindowThreadProcessId(o, &pid); AllowSetForegroundWindow(pid); COPYDATASTRUCT c{1, (DWORD)arg.size() * 2, arg.data()}; SendMessageW(o, WM_COPYDATA, 0, (LPARAM)&c); return 0; } else Sleep(50);
    }
    (void)OleInitialize(nullptr); app.inst = inst;
    WNDCLASSEXW wc{sizeof wc}; wc.style = CS_DBLCLKS; wc.lpfnWndProc = wndProc; wc.hInstance = inst; wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1)); wc.hCursor = LoadCursorW(nullptr, IDC_ARROW); wc.lpszClassName = CLS; RegisterClassExW(&wc);
    WNDCLASSEXW wk{sizeof wk}; wk.lpfnWndProc = wakeProc; wk.hInstance = inst; wk.lpszClassName = WAKE; RegisterClassExW(&wk);
    wakeWnd = CreateWindowExW(0, WAKE, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, inst, nullptr);
    if (!gfx.init()) { MessageBoxW(nullptr, tr(L"Impossible d'initialiser Direct3D 11."), APP_NAME, MB_ICONERROR); return 1; }
    app.engine.onChange = [] { if (!app.indexPing.exchange(true)) PostMessageW(wakeWnd, WM_APP_INDEX, 0, 0); };
    loadSettings(); applySettings(); imagesInit(); app.places = knownPlaces(); iconPlaces(app.places); refreshDrives();
    loadSites(); app.restoring = true; bool restored = loadSession() || (cfg.startup == 3 && loadLayout()); app.restoring = false;
    if (!restored) { wstring p = cfg.startup == 2 ? cfg.startPath : L""; createWindow(&p); }
    std::thread([] { app.engine.start(); }).detach(); watchUpdates();  // après la session : elle dit s'il faut indexer le réseau
    if (!arg.empty()) { Win* w = app.wins.back().get(); openTab(*w, *w->focus, arg); }
    MSG m; while (GetMessageW(&m, nullptr, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
    app.engine.onChange = nullptr; serversExit(); app.engine.saveAll();
    ExitProcess(0);  // les threads de fond n'ont rien à terminer proprement
}
