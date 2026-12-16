// Filo - dessin et interactions. Toute modification de structure (onglets, panneaux) passe par w.deferred,
// pour ne jamais détruire un objet en cours de parcours.
#include "app.h"
#include <cmath>

static constexpr float TOP = 40, BAR = 44, FOOT = 28, CAPW = 138, EDGE = 6, CARD = 8;  // EDGE : marge autour des panneaux, CARD : leur arrondi

static wstring plural(u64 n, const wchar_t* one, const wchar_t* many) { return fmtCount(n) + L" " + tr((english() ? n != 1 : n > 1) ? many : one); }
static void goTo(Win& w, const wstring& p) { w.deferred.push_back([&w, p] { navigate(w.tab(), p); }); }
static void goNewTab(Win& w, const wstring& p) { w.deferred.push_back([&w, p] { openTab(w, *w.focus, p, false); }); }

// Poignée de redimensionnement : renvoie true pendant le glissement.
static bool splitter(u64 id, Rect r, bool horiz) {
    Rect hit = horiz ? Rect{r.x - 3, r.y, r.w + 6, r.h} : Rect{r.x, r.y - 3, r.w, r.h + 6};
    bool h = ui->hover(hit); if (h && ui->in.pressed[0] && !ui->active) ui->active = id;
    bool d = ui->dragging(id); if (h || d) { ui->cursor = horiz ? IDC_SIZEWE : IDC_SIZENS; gfx.fill(horiz ? Rect{r.x + r.w / 2 - 1, r.y + 4, 2, r.h - 8} : Rect{r.x + 4, r.y + r.h / 2 - 1, r.w - 8, 2}, fade(th.accent, d ? 1 : .6f)); }
    return d;
}
static wstring shownName(const Row& r) { return !r.alias.empty() ? r.alias : r.isDir || (cfg.showExt && !isLink(r)) ? r.name : withoutExt(r.name); }
static const wchar_t* viewName(const Tab& t) { return t.view == View::Details ? tr(L"Détails") : t.view == View::List ? tr(L"Liste") : t.view == View::Columns ? tr(L"Colonnes") : tr(L"Icônes"); }
// Aide clavier en bas des panneaux : [touche] action
// Texte dont les lettres trouvées par la recherche sont colorées. fuzzy : accepte aussi les lettres dispersées.
static float matchText(Rect r, const wstring& s, const vector<wstring>& terms, Font f, Color c, bool fuzzy) {
    float full = gfx.width(s, f); if (terms.empty()) return gfx.text(r, s, f, c);
    if (full > r.w) {  // trop long : on coupe nous-mêmes pour garder le surlignage
        size_t a = 0, b = s.size(); float dots = gfx.width(L"…", f); while (a < b) { size_t m = (a + b + 1) / 2; if (gfx.width(wstring_view(s).substr(0, m), f) + dots <= r.w) a = m; else b = m - 1; }
        return a ? matchText({r.x, r.y, r.w + 1, r.h}, s.substr(0, a) + L"…", terms, f, c, fuzzy) : gfx.text(r, s, f, c);
    }
    wstring k = foldWide(s); if (k.size() != s.size()) return gfx.text(r, s, f, c); vector<char> m(s.size(), 0); bool any = false;
    for (auto& t : terms) {
        if (size_t p = k.find(t); p != wstring::npos) { std::fill_n(m.begin() + p, t.size(), 1); any = true; continue; }
        if (!fuzzy) continue; vector<size_t> at; for (size_t i = 0; i < k.size() && at.size() < t.size(); i++) if (k[i] == t[at.size()]) at.push_back(i);
        if (at.size() == t.size()) { for (size_t i : at) m[i] = 1; any = true; }
    }
    if (!any) return gfx.text(r, s, f, c); Color hi = th.dark ? mix(th.accent, rgb(0xFFFFFF), .3f) : th.accent;
    for (size_t i = 0; i < s.size();) { size_t e = i; while (e < s.size() && m[e] == m[i]) e++; float x = gfx.width(wstring_view(s).substr(0, i), f), w = gfx.width(wstring_view(s).substr(i, e - i), f); gfx.text({r.x + x, r.y, w + 2, r.h}, wstring_view(s).substr(i, e - i), f, m[i] ? hi : c); i = e; }
    return full;
}
static void drawIcon(const wstring& path, const wstring& ext, bool dir, Rect r, float a = 1) { auto* s = dir ? siteOf(path) : nullptr; if (auto* i = iconFor(s && sitePath(*s) == path ? remoteRoot(path) : path, ext, dir)) gfx.image(*i, r, a); }

// ================================================================ barre latérale
static void drawSidebar(Win& w, Rect r) {
    Rect top = r.cutT(TOP); Tab& t = w.tab(); const float by = (TOP - 28) / 2;
    ui->caption.push_back({top.x, top.y, top.w - 66, top.h});
    { Rect g{top.r() - 60, by, 28, 28}; if (ui->button(uid(&w, 13), g, IC_GEAR)) w.deferred.push_back([&w] { openOptions(w); }); ui->tooltip(g, tr(L"Options (Ctrl+,)")); }
    Rect lg = top.inset(16, 0); Rect ic = lg.cutL(24); float ix = ic.x, iy = ic.y + ic.h / 2 - 8;
    gfx.fill({ix + 7, iy, 9, 9}, fade(th.accent, .35f), 2.5f); gfx.fill({ix + 3.5f, iy + 3.5f, 9, 9}, fade(th.accent, .65f), 2.5f); gfx.fill({ix, iy + 7, 9, 9}, th.accent, 2.5f);
    gfx.text(lg, APP_NAME, F_BOLD, th.text);
    if (ui->button(uid(&w, 10), {top.r() - 30, by, 28, 28}, IC_PANE)) w.deferred.push_back([&w] { w.sidebar = false; });
    ui->tooltip({top.r() - 30, by, 28, 28}, tr(L"Masquer la barre latérale (Ctrl+Maj+B)"));

    bool scan = app.engine.scanning > 0, busy = scan || !app.indexTotal; Rect foot = busy ? r.cutB(34) : Rect{r.x, r.b(), r.w, 0}; if (busy && ui->hover(foot)) gfx.fill(foot.inset(6, 3), th.hover, 6);  // l'index ne se montre que pendant qu'il travaille
    if (!app.newVersion.empty() && cfg.updates) {  // discret : une ligne au-dessus de l'état de l'index
        Rect nv = r.cutB(30); if (ui->hover(nv)) gfx.fill(nv.inset(6, 2), th.hover, 6); Rect nx = nv.inset(16, 0); gfx.text(nx.cutL(18), IC_DOWNLOAD, F_ICON_S, th.accent);
        gfx.text(nx, trf(L"Filo {} est disponible", {app.newVersion.substr(app.newVersion[0] == L'v')}), F_SMALL, th.text);
        if (ui->clicked(uid(&w, 12), nv)) w.deferred.push_back([] { openNewVersion(); }); ui->tooltip(nv, tr(L"Ouvrir la page de téléchargement sur GitHub"));
    }
    if (busy) {
        Rect fx = foot.inset(16, 0); gfx.text(fx, scan ? tr(L"Indexation... ") + fmtCount(app.engine.scanned()) : wstring(tr(L"Préparation de l'index")), F_SMALL, th.dim);
        if (ui->clicked(uid(&w, 11), foot)) w.deferred.push_back([&w] { openOptions(w, L"index"); });
        ui->tooltip(foot, tr(L"État de l'index"));
    }

    ui->clip(r); if (ui->hover(r)) w.sideTarget -= ui->in.wheel * 60;
    float y = r.y + 4 - w.sideScroll, y0 = y;
    auto section = [&](const wchar_t* name, int bit) {
        Rect h{r.x, y, r.w, 28}; bool closed = app.secClosed & bit; if (ui->clicked(uid(&w, 20, bit), h)) app.secClosed ^= bit;
        bool o = ui->hover(h); Rect x = h.inset(16, 0); gfx.text(x, name, F_SMALL, o ? th.text : th.dim); if (o || closed) gfx.text(x, closed ? IC_RIGHT : IC_DOWN, F_ICON_S, th.faint, A_RIGHT); y += 28; return !closed;
    };
    auto entry = [&](int id, const wstring& name, const wstring& path, const Drive* d = nullptr, bool removable = false) {
        const bool space = d && d->total && cfg.driveBars; Rect e{r.x + 6, y, r.w - 10, space ? 42.f : 30.f}; y += e.h; bool on = (id >= 400 ? remoteRoot(t.path) == remoteRoot(path) : t.path == path) && !(path.empty() && t.searching()), h = ui->hover(e);
        if (on) gfx.fill(e.inset(0, 1), mix(th.bg, th.text, .09f), 6), gfx.fill({e.x, e.y + 8, 3, e.h - 16}, th.accent, 1.5f); else if (h) gfx.fill(e.inset(0, 1), th.hover, 6);
        Rect x = e.inset(10, 0); Rect ic = x.cutL(24); if (space) x.y += 4, x.h = 22;
        drawIcon(id >= 400 ? remoteRoot(path) : path, L"", true, {ic.x - 1, ic.y + (ic.h - 18) / 2, 18, 18});
        if (removable && h) { Rect c{e.r() - 26, e.y + 4, 22, 22}; if (ui->button(uid(&w, 21, id), c, IC_CLOSE)) { w.deferred.push_back([path] { toggleBookmark(path); }); ui->active = 0; return; } x.w -= 20; }
        gfx.text(x, name, F_UI, th.text);
        if (d && d->total && !space) ui->tooltip(e, (d->full.empty() ? L"" : d->full + L"\n") + trf(L"{} libres sur {}", {fmtSize(d->free), fmtSize(d->total)}));
        if (space) {  // place utilisée ; les chiffres sont dans l'infobulle et sur l'accueil
            float used = 1 - (float)((double)d->free / d->total); Rect g{x.x, e.y + 29, x.w, 4}; gfx.fill(g, mix(th.bg, th.text, .16f), 2); g.w = std::max(4.f, g.w * used); gfx.fill(g, used > .9f ? th.danger : th.accent, 2); ui->tooltip(e, (d->full.empty() ? L"" : d->full + L"\n") + trf(L"{} libres sur {}", {fmtSize(d->free), fmtSize(d->total)}));
        }
        ui->dropZone(e, path);
        if (ui->clicked(uid(&w, 22, id), e)) goTo(w, path);
        if (ui->clicked(uid(&w, 22, id), e, 2)) goNewTab(w, path);
        if (id >= 200 && id < 300 && ui->clicked(uid(&w, 23, id), e, 1)) { float mx = ui->in.mx, my = ui->in.my; w.deferred.push_back([&w, path, mx, my] { driveMenu(w, path, mx, my); }); }
        if (id < 400) return; if (online(path)) gfx.fill({e.r() - 16, e.y + e.h / 2 - 3, 6, 6}, th.accent, 3); ui->tooltip(e, toUrl(remoteRoot(path)) + (online(path) ? tr(L", connecté") : L""));
        if (ui->clicked(uid(&w, 23, id), e, 1)) { float mx = ui->in.mx, my = ui->in.my; w.deferred.push_back([&w, id, mx, my] { serverMenu(w, id - 400, mx, my); }); }
    };
    entry(1, tr(L"Accueil"), L""); y += 6;
    if (!app.bookmarks.empty()) { if (section(tr(L"Signets"), 1)) { int i = 0; for (auto& b : app.bookmarks) entry(100 + i++, showLeaf(b), b, nullptr, true); } y += 4; }
    if (section(tr(L"Emplacements"), 4)) { int i = 0; for (auto& p : app.places) if (!isProfile(p)) entry(300 + i++, p.name, p.path); }
    y += 4; if (section(tr(L"Disques"), 2)) {
        int i = 0; for (auto& d : app.drives) entry(200 + i++, d.label, d.path, &d);
        Rect e{r.x + 6, y, r.w - 10, 30}; y += 30; bool h = ui->hover(e); if (h) gfx.fill(e.inset(0, 1), th.hover, 6); Rect x = e.inset(10, 0); gfx.text(x.cutL(24), IC_ADD, F_ICON_S, h ? th.text : th.faint); gfx.text(x, tr(L"Connecter un lecteur réseau"), F_UI, h ? th.text : th.dim);
        if (ui->clicked(uid(&w, 25), e)) w.deferred.push_back([&w] { connectDrive(w); });
    }
    y += 4; if (section(tr(L"Serveurs"), 8)) {
        for (int i = 0; i < (int)sites.size(); i++) entry(400 + i, showLeaf(rootOf(sites[i].at)), sitePath(sites[i]));
        Rect e{r.x + 6, y, r.w - 10, 30}; y += 30; bool h = ui->hover(e); if (h) gfx.fill(e.inset(0, 1), th.hover, 6); Rect x = e.inset(10, 0); gfx.text(x.cutL(24), IC_ADD, F_ICON_S, h ? th.text : th.faint); gfx.text(x, tr(L"Ajouter un serveur"), F_UI, h ? th.text : th.dim);
        if (ui->clicked(uid(&w, 24), e)) w.deferred.push_back([&w] { editServer(w, -1); });
    }
    float ch = y - y0 + 10; ui->unclip();
    ui->scrollbar(uid(&w, 12), {r.r() - 8, r.y, 8, r.h}, ch, r.h, w.sideTarget, w.sideScroll); w.sideScroll = ui->smooth(w.sideScroll, w.sideTarget);
}

// ================================================================ glisser : cibles et étiquette
// Cinq cibles, comme un plan miniature : la case pleine montre où ira l'élément. Renvoie 0 gauche, 1 droite, 2 haut, 3 bas, 5 centre, -1 rien.
static int dropTargets(Rect all, bool edges, int otherwise) {
    float mx = ui->in.mx, my = ui->in.my, k = std::clamp(std::min(all.w / 420, all.h / 420), .55f, 1.f), cx = all.x + all.w / 2, cy = all.y + all.h / 2; int hit = -1;
    const Rect C[5] = {{cx - 146 * k, cy - 54 * k, 80 * k, 108 * k}, {cx + 66 * k, cy - 54 * k, 80 * k, 108 * k}, {cx - 66 * k, all.y + TOP + 6, 132 * k, 80 * k}, {cx - 66 * k, all.b() - 80 * k - 8, 132 * k, 80 * k}, {cx - 54 * k, cy - 54 * k, 108 * k, 108 * k}};
    for (int i = 0; i < 5; i++) if (C[i].has(mx, my)) hit = i;
    if (hit < 0 && edges) { float d[4] = {mx - all.x, all.r() - mx, my - all.y - TOP, all.b() - my}; int z = (int)(std::min_element(d, d + 4) - d); if (d[z] < 26) hit = z; }  // les bords du panneau marchent aussi
    if (hit < 0) hit = otherwise;
    if (hit >= 0) { Rect o = all; if (hit == 0) o.w /= 2; else if (hit == 1) o.cutL(o.w / 2); else if (hit == 2) o.h /= 2; else if (hit == 3) o.cutT(o.h / 2); gfx.fill(o.inset(2), fade(th.accent, .22f), 6); gfx.stroke(o.inset(2), fade(th.accent, .8f), 6); }
    for (int i = 0; i < 5; i++) {
        Rect c = C[i]; gfx.fill(c, fade(th.bg, .92f), 9 * k); gfx.stroke(c, th.line, 9 * k); c = c.inset(7 * k); Rect a = c, b = c; bool h = i == hit;
        if (i < 2) { a.w = b.w = (c.w - 6 * k) / 2; b.x = c.r() - b.w; } else if (i < 4) { a.h = b.h = (c.h - 6 * k) / 2; b.y = c.b() - b.h; } Rect on = i == 1 || i == 3 ? b : a, off = i == 1 || i == 3 ? a : b;
        if (i < 4) gfx.stroke(off, mix(th.bg, th.text, .25f), 4); gfx.fill(on, h ? th.accent : fade(th.accent, .3f), 4); gfx.stroke(on, th.accent, 4);
    }
    return hit == 4 ? 5 : hit;
}
// Étiquette qui suit la souris : ce qu'on tient, et ce qui se passera si on lâche.
static void dragLabel(float W, float H, const wstring& path, const wstring& ext, bool dir, const wstring& title, const wstring& what, bool strong) {
    auto& in = ui->in; float gw = std::clamp(gfx.width(what, F_SMALL) + 24, 200.f, 320.f); Rect g{in.mx + 14, in.my + 12, gw, 58}; if (g.r() > W - 4) g.x = in.mx - 14 - g.w; if (g.b() > H - 4) g.y = in.my - 12 - g.h;
    ui->sheet(g, strong ? th.accent : th.line); Rect a = g.cutT(32).inset(10, 0), ic = a.cutL(22); drawIcon(path, ext, dir, {ic.x, ic.y + 8, 16, 16});
    gfx.text(a, title, F_UI, th.text); gfx.fill({g.x + 1, g.y, g.w - 2, 1}, th.line); gfx.text(g.inset(8, 0), what, F_SMALL, strong ? th.accent : th.dim, A_CENTER);
}

// ================================================================ onglets
static void drawTabs(Win& w, Panel& p, Rect r, float W) {
    bool top = r.y < 1; Rect full = r; const float by = (TOP - 28) / 2;
    if (top && r.r() > W - EDGE - 1) r.cutR(CAPW - EDGE);
    if (top && !w.sidebar && r.x < EDGE + 1) { Rect b = r.cutL(34); if (ui->button(uid(&w, 10), {b.x, by, 28, 28}, IC_PANE)) w.deferred.push_back([&w] { w.sidebar = true; }); ui->tooltip({b.x, by, 28, 28}, tr(L"Afficher la barre latérale")); }
    int n = (int)p.tabs.size(); float avail = r.w - 36, tw = std::clamp(avail / n, 90.f, 190.f); bool focused = w.focus == &p && !w.root->panel; int fit = std::max(1, (int)(avail / tw));
    if (fit < n) {  // trop d'onglets : la barre défile, flèches et molette
        Rect ar = r.cutL(44); avail -= 44; fit = std::max(1, (int)(avail / tw)); tw = std::max(40.f, avail / fit);
        if (p.shown != p.cur) { if (p.cur < p.first) p.first = p.cur; if (p.cur >= p.first + fit) p.first = p.cur - fit + 1; } if (ui->hover(full)) p.first -= (int)ui->in.wheel;
        if (ui->button(uid(&p, 5), {ar.x, ar.y + 9, 20, 22}, IC_LEFT, {}, false, p.first > 0)) p.first--; if (ui->button(uid(&p, 6), {ar.x + 20, ar.y + 9, 20, 22}, IC_RIGHT, {}, false, p.first + fit < n)) p.first++;
        p.first = std::clamp(p.first, 0, n - fit);
    } else p.first = 0;
    p.shown = p.cur; float x = r.x; const float x0 = x;
    for (int i = p.first; i < n && i < p.first + fit; i++, x += tw) {
        Tab& t = *p.tabs[i]; Rect b{x, r.y, std::min(tw, r.r() - x), r.h}; u64 id = uid(&t, 1); bool on = i == p.cur, h = ui->hover(b);
        const Rect pill{b.x, b.y + by, b.w - 4, 28};
        if (on) { gfx.fill(pill, th.dark ? mix(th.bg, th.text, .11f) : th.panel, 6); if (!th.dark) gfx.stroke(pill, th.line, 6); if (focused) gfx.fill({pill.x + pill.w / 2 - 10, pill.b() - 2.5f, 20, 2.5f}, th.accent, 1.25f); }
        else if (h) gfx.fill(pill, th.hover, 6); else if (i + 1 != p.cur && i + 1 < n) gfx.fill({b.r() - 2, b.y + 13, 1, b.h - 26}, th.line);
        if (app.drag.on && app.drag.from == &p && app.drag.idx == i) { gfx.fill(pill, fade(th.accent, .3f), 6); gfx.stroke(pill, th.accent, 6); }  // l'onglet qu'on tient
        Rect c = pill.inset(10, 0); bool close = tw > 70 && (on || h); Rect cb{pill.r() - 24, pill.y + 4, 20, 20};
        if (tw > 56) { Rect ic = c.cutL(22); if (t.searching()) gfx.text(ic, IC_SEARCH, F_ICON, th.accent); else drawIcon(t.path, L"", true, {ic.x, ic.y + (ic.h - 16) / 2, 16, 16}); }
        if (close) c.w -= 18;
        gfx.text(c, t.searching() ? t.query.s : tabTitle(t) + (t.flat ? L" […]" : L""), F_UI, on ? th.text : th.dim);
        if (close && ui->button(uid(&t, 2), cb, IC_CLOSE)) { w.deferred.push_back([&w, &p, i] { closeTab(w, p, i); }); ui->active = 0; }
        if (h && ui->in.pressed[0] && !ui->active) { ui->active = id; p.cur = i; w.focus = &p; ui->focus = 0; }
        if (ui->clicked(uid(&t, 3, 1), b, 1)) { float mx = b.x, my = b.b() + 2; w.deferred.push_back([&w, &p, i, mx, my] { tabMenu(w, p, i, mx, my); }); }
        if (ui->clicked(uid(&t, 3), b, 2)) w.deferred.push_back([&w, &p, i] { closeTab(w, p, i); });
        if (ui->dragging(id) && !app.drag.on && std::abs(ui->in.mx - ui->pressX) + std::abs(ui->in.my - ui->pressY) > 8) { app.drag.from = &p; app.drag.idx = i; app.drag.on = true; app.drag.win = &w; }
        ui->dropZone(b, t.path); if (!t.path.empty() && !close) ui->tooltip(b, toUrl(t.path));
    }
    Rect add{x, r.y + by, 28, 28}; if (add.r() < r.r()) { if (ui->button(uid(&p, 4), add, IC_ADD)) w.deferred.push_back([&w, &p] { wstring q = cfg.newTab ? p.tab().path : L""; p.cur = (int)p.tabs.size() - 1; openTab(w, p, q); }); ui->tooltip(add, tr(L"Nouvel onglet (Ctrl+T)")); x += 36; }
    if (top) ui->caption.push_back({x, r.y, std::max(0.f, r.r() - x), r.h});
    // dépôt d'un onglet dans la barre
    if (app.drag.on && full.has(ui->in.mx, ui->in.my)) { int at = std::clamp(p.first + (int)std::round((ui->in.mx - x0) / tw), p.first, std::min(n, p.first + fit)); app.drag.over = &p; app.drag.zone = 4; app.drag.at = at; gfx.fill({x0 + (at - p.first) * tw - 1, r.y + 5, 2, r.h - 8}, th.accent, 1); }
    // dépôt d'un dossier dans la barre : nouvel onglet, sauf sur un onglet où il peut être déplacé
    if (auto& c = app.carry; c.on && c.dirs && full.has(ui->in.mx, ui->in.my) && (!ui->dropOk || same(ui->dropPath, parentOf(c.files[0])))) { ui->dropOk = false; c.over = &p; c.zone = 4; gfx.fill({x0 + std::clamp(p.cur + 1 - p.first, 0, std::min(n, fit)) * tw - 1, r.y + 5, 2, r.h - 8}, th.accent, 1); }
}

// ================================================================ barre d'outils
// Saisie qui désigne un endroit plutôt qu'un nom à chercher : « C:\Projets », « \\serveur\partage », « sftp://... », « %APPDATA% ».
static wstring unquoted(wstring v) { while (!v.empty() && (v.back() == L'"' || v.back() == L' ')) v.pop_back(); while (!v.empty() && (v[0] == L'"' || v[0] == L' ')) v.erase(0, 1); return v; }
static bool pathLike(const wstring& s) {
    const wstring v = unquoted(s); if (v.size() < 2) return false;
    return (iswalpha(v[0]) && v[1] == L':' && (v.size() == 2 || v[2] == L'\\' || v[2] == L'/')) || v.rfind(L"\\\\", 0) == 0 || v.find(L"://") != wstring::npos || (v[0] == L'%' && v.find(L'%', 1) != wstring::npos);
}
// Ouvre un dossier, ou le dossier d'un fichier en le sélectionnant ; sinon un message. clear : retirer la recherche en partant, et seulement si l'on part
static void goTo(Win& w, Tab& t, const wstring& v, bool clear = false) {
    auto navigate = [&](Tab& t, const wstring& p) { if (clear) { t.query.set(L""); runSearch(t, true); } ::navigate(t, p); };
    if (wstring u, pw; v.find(L"://") != wstring::npos && fromUrl(v, u, pw)) { navigate(t, v); return; }
    wchar_t b[4096]; wstring f = unquoted(ExpandEnvironmentStringsW(v.c_str(), b, 4096) ? b : v); if (f.size() == 2 && f[1] == L':') f += L'\\';  // « C: » seul : la racine, pas le dossier courant
    while (f.size() > 3 && f.rfind(L"\\\\", 0) == 0 && f.back() == L'\\') f.pop_back(); if (isServerRoot(f)) { navigate(t, f); return; }  // un serveur : ses partages ; une erreur s'affiche dans la liste
    DWORD at = GetFileAttributesW(f.c_str()); const bool dir = at != INVALID_FILE_ATTRIBUTES && (at & FILE_ATTRIBUTE_DIRECTORY);
    if (!dir && (extOf(f) == L"zip" || foldWide(f).find(L".zip\\") != wstring::npos)) { navigate(t, f); return; }  // dans l'archive ; une erreur s'affiche dans la liste
    if (f.empty()) navigate(t, L""); else if (at == INVALID_FILE_ATTRIBUTES) toast(w, trf(L"Introuvable : {}", {f}), true);
    else if (dir) navigate(t, f); else { navigate(t, parentOf(f)); t.wantSelect = {leafOf(f)}; refresh(t); }
}
static void drawToolbar(Win& w, Panel& p, Tab& t, Rect r) {
    Rect x = r.inset(8, 7); const bool hub = t.path.empty() && !t.searching();  // l'accueil a son propre champ de recherche
    auto nav = [&](int id, const wchar_t* ic, const wchar_t* tip, bool en, void (*fn)(Tab&)) { Rect b = x.cutL(30); x.cutL(2); if (ui->button(uid(&t, 10, id), b, ic, {}, false, en)) w.deferred.push_back([&t, fn] { fn(t); }); ui->tooltip(b, tip); };
    nav(0, IC_BACK, tr(L"Précédent (Alt+Gauche)"), !t.back.empty() || t.viaIndex() || !t.kinds.empty(), goBack); if (r.w > 420) nav(1, IC_FWD, tr(L"Suivant (Alt+Droite)"), !t.fwd.empty(), goFwd); nav(2, IC_UP, tr(L"Dossier parent (Alt+Haut, Retour arrière)"), !t.path.empty(), goUp); nav(3, IC_HOME, tr(L"Accueil (Alt+Origine)"), !hub, [](Tab& t) { navigate(t, L""); }); x.cutL(6);
    bool sf = ui->focus == uid(&t, 5); float sw = std::clamp(r.w * (sf || t.searching() ? .46f : .28f), 130.f, sf || t.searching() ? 420.f : 240.f);
    if (hub) t.everywhere = true; else {
    Rect s = x.cutR(sw); x.cutR(6);
    if (!t.path.empty() && !isRemote(t.path) && r.w > 380) { Rect b = x.cutR(30); if (ui->button(uid(&t, 13), b, IC_FLAT, {}, t.flat)) w.deferred.push_back([&w, &t] { setFlat(w, t, !t.flat); }); ui->tooltip(b, t.flat ? tr(L"Revenir au dossier (Ctrl+Maj+E)") : tr(L"Tous les fichiers des sous-dossiers, dans une seule liste (Ctrl+Maj+E)")); x.cutR(6); }
    // --- recherche
    gfx.fill(s, th.field, 6); gfx.stroke(s, sf ? th.accent : th.line, 6); Rect q = s; gfx.text(q.cutL(28), IC_SEARCH, F_ICON_S, sf ? th.accent : th.dim, A_CENTER);
    if (t.searching()) { Rect c = q.cutR(24); if (ui->button(uid(&t, 12), c.inset(2, 4), IC_CLOSE)) { t.query.set(L""); runSearch(t, true); } }
    if (t.path.empty() && pathLike(t.query.s)) {  // depuis l'accueil, un chemin tapé s'ouvre avec Entrée
        const wchar_t* l = tr(L"Entrée : ouvrir"); Rect c = q.cutR(gfx.width(l, F_SMALL) + 16).inset(1, 4); gfx.fill(c, th.selDim, 3); gfx.text(c, l, F_SMALL, th.accent, A_CENTER);
        if (sf && ui->in.key == VK_RETURN && !ui->in.mods) { ui->in.key = 0; ui->focus = 0; wstring v = t.query.s; w.deferred.push_back([&w, &t, v] { goTo(w, t, v, true); }); }
    }
    if ((sf || t.searching()) && !t.path.empty()) {
        const wchar_t* l = t.everywhere ? tr(L"Partout") : tr(L"Ici"); Rect c = q.cutR(gfx.width(l, F_SMALL) + 16).inset(1, 4);
        if (ui->hover(c) && ui->in.pressed[0]) { t.everywhere = !t.everywhere; t.flat = false; runSearch(t, true); ui->in.pressed[0] = false; }
        gfx.fill(c, t.everywhere ? th.selDim : th.hover, 3); gfx.text(c, l, F_SMALL, t.everywhere ? th.accent : th.dim, A_CENTER); ui->tooltip(c, tr(L"Portée : ce dossier et ses sous-dossiers, ou tous les disques"));
    }
    if (sf && (ui->in.key == VK_DOWN || (ui->in.key == VK_RETURN && !ui->in.mods)) && rowCount(t)) { ui->focus = 0; ui->in.key = 0; setCursor(t, std::max(0, t.cursor), false); }
    if (t.path.empty()) t.everywhere = true;
    int e = ui->edit(uid(&t, 5), q, t.query, t.path.empty() ? tr(L"Rechercher partout") : t.flat ? tr(L"Filtrer") : tr(L"Rechercher"), F_UI, false);
    if (e & E_CHANGED) runSearch(t, true);
    if (e & E_ESC) { ui->focus = 0; if (t.searching()) { t.query.set(L""); runSearch(t, true); } }
    }
    // --- adresse
    Rect a = x; u64 pid = uid(&t, 4);
    if (t.editPath) {
        if (ui->focus != pid && ui->lastFocus != pid) ui->focus = pid;
        int k = ui->edit(pid, a, t.pathEdit, tr(L"Chemin d'un dossier ou d'un fichier"));
        if (k & E_ENTER) {
            wstring v = t.pathEdit.s; t.editPath = false; ui->focus = 0;
            w.deferred.push_back([&w, &t, v] { goTo(w, t, v); });
        } else if (k & (E_ESC | E_BLUR)) t.editPath = false, ui->focus = ui->focus == pid ? 0 : ui->focus;
        return;
    }
    gfx.fill(a, th.field, 6); gfx.stroke(a, ui->hover(a) ? th.faint : th.line, 6); a = a.inset(4, 0); ui->clip(a); bool used = false;  // un champ, comme la recherche : on voit qu'on peut y taper
    struct Seg { wstring name, path; }; vector<Seg> seg; for (wstring c = t.path; !c.empty(); c = parentOf(c)) { if (!isRemote(c) || !c.ends_with(L"\\~")) seg.push_back({showLeaf(c), c}); if (cfg.shortPaths && !app.places.empty() && same(c, app.places[0].path)) break; }  // le dossier personnel suffit comme point de départ
    for (auto& g : seg) if (g.name.size() == 3 && g.name[1] == L':') g.name.pop_back();
    if (t.flat && !seg.empty()) seg[0].name += L" […]"; std::reverse(seg.begin(), seg.end()); size_t first = 0; float tot = 0; vector<float> wd; for (auto& g : seg) { wd.push_back(gfx.width(g.name, F_UI) + 12); tot += wd.back() + 14; }
    if (tot > a.w && seg.size() > 1) {  // place comptée : on abrège les dossiers parents, puis on masque les premiers
        float fixed = 14.f * seg.size(), last = std::min(wd.back(), std::max(50.f, (a.w - fixed) * .5f)), rest = 0; for (size_t i = 0; i + 1 < seg.size(); i++) rest += wd[i]; float k = std::max(0.f, a.w - fixed - last) / std::max(1.f, rest); tot = fixed + last; wd.back() = last;
        for (size_t i = 0; i + 1 < seg.size(); i++) wd[i] = std::max(std::min(wd[i], 38.f), wd[i] * k), tot += wd[i];
    }
    while (tot + (first ? 26 : 0) > a.w + 1 && first + 1 < seg.size()) tot -= wd[first++] + 14;
    auto crumb = [&](int id, Rect b, const wstring& path, bool last) { bool h = ui->hover(b); if (h) gfx.fill(b.inset(0, 3), fade(th.hover, 1.6f), 5); ui->dropZone(b, path); if (ui->hover(b) && (ui->in.pressed[0] || ui->in.pressed[2])) used = true; if (ui->clicked(uid(&t, 30, id), b)) { if (last && t.flat) w.deferred.push_back([&w, &t] { setFlat(w, t, false); }); else if (last) { t.editPath = true; t.pathEdit.set(toUrl(t.path), true); ui->focus = pid; } else w.deferred.push_back([&t, path] { navigate(t, path); }); } if (ui->clicked(uid(&t, 30, id), b, 2)) goNewTab(w, path); };
    if (first) { Rect more = a.cutL(26); crumb(-1, more, seg[first - 1].path, false); gfx.text(more, IC_MORE, F_ICON, th.dim, A_CENTER); ui->tooltip(more, toUrl(seg[first - 1].path)); }  // dossiers parents masqués faute de place
    for (size_t i = first; i < seg.size(); i++) { if (i) gfx.text(a.cutL(14), IC_RIGHT, F_ICON_S, th.faint, A_CENTER); bool last = i + 1 == seg.size(); Rect b = a.cutL(std::min(wd[i], a.w)); crumb((int)i, b, seg[i].path, last); if (gfx.width(seg[i].name, F_UI) > b.w) ui->tooltip(b, seg[i].name); gfx.text(b.inset(std::max(0.f, std::min(5.f, (wd[i] - gfx.width(seg[i].name, F_UI)) / 2)), 0), seg[i].name, F_UI, last ? th.text : th.dim, A_CENTER); }
    if (seg.empty()) gfx.text(a.inset(4, 0), hub ? tr(L"Accueil") : tr(L"Tous les disques"), F_UI, th.text);
    ui->unclip();
    if (!used && ui->clicked(uid(&t, 31), x)) { t.editPath = true; t.pathEdit.set(toUrl(t.path), true); ui->focus = pid; }
}

// ================================================================ lignes : souris et clavier
static void rowInput(Win& w, Tab& t, int i, Rect r, const Row& row, float textRight) {
    bool h = ui->hover(r); u64 id = uid(&t, 1000, i); auto& in = ui->in; bool was = t.sel.count(row.key), ct = in.mods & M_CTRL, sh = in.mods & M_SHIFT;
    if (row.isDir) ui->dropZone(r, row.path);
    if (h && !ui->active && (in.pressed[0] || in.pressed[1])) {
        ui->focus = 0; bool again = t.pressKey == row.key; t.pressRow = i; t.pressSel = was; t.pressKey = row.key;
        if (in.pressed[1]) { ui->active = id; if (!was) selectOnly(t, i); else t.cursor = i, t.cursorKey = row.key; }
        else if (in.dbl && again && !ct && !sh && !cfg.oneClick) { selectOnly(t, i); w.deferred.push_back([&w, &t, row] { activate(w, t, row); }); ui->active = uid(&t, 998); }
        else if (sh) { ui->active = id; setCursor(t, i, true, ct); }
        else if (ct) { ui->active = id; if (was) t.sel.erase(row.key); else t.sel.insert(row.key); t.selVersion++; t.cursor = t.anchor = i; t.cursorKey = row.key; }
        else if (!was && in.mx > textRight) { ui->active = uid(&t, 999); t.band = true; t.bandX = in.mx; t.bandY = in.my + t.scroll; t.bandBase.clear(); }  // zone vide de la ligne : sélection élastique
        else { ui->active = id; if (!was) selectOnly(t, i); }
    }
    bool moved = std::abs(in.mx - ui->pressX) + std::abs(in.my - ui->pressY) > 6;
    if (ui->active == id && in.down[0] && moved && t.sel.count(row.key)) { ui->active = uid(&t, 998); w.deferred.push_back([&w, &t] {
        auto& c = app.carry; c.files = selectedPaths(t); c.on = !c.files.empty(); c.ole = false; c.win = &w; c.from = w.focus; c.over = nullptr; c.zone = -1; c.dirs = true;
        for (int i = 0, n = rowCount(t); i < n && c.dirs; i++) if (t.sel.count(rowKey(t, i)) && !rowAt(t, i).isDir) c.dirs = false; }); }
    if (cfg.oneClick && in.released[0] && ui->active == id && h && !ct && !sh && !moved) { selectOnly(t, i); w.deferred.push_back([&w, &t, row] { activate(w, t, row); }); }
    else if (in.released[0] && ui->active == id && h && t.pressSel && !ct && !sh && !moved) selectOnly(t, i);
    if (in.released[1] && ui->active == id && h) { float mx = in.mx, my = in.my; w.deferred.push_back([&w, &t, mx, my] { fileMenu(w, t, mx, my, false); }); }
    if (ui->clicked(uid(&t, 1001, i), r, 2) && row.isDir) goNewTab(w, row.path);
}
// Clic dans le vide, sélection élastique. cell(i) donne le rectangle d'un élément dans le contenu.
static void backgroundInput(Win& w, Tab& t, Rect body, const std::function<Rect(int)>& cell) {
    auto& in = ui->in; u64 id = uid(&t, 999); bool h = ui->hover(body);
    if (h && !ui->active && (in.pressed[0] || in.pressed[1])) {
        ui->focus = 0; bool ct = in.mods & M_CTRL; if (!ct) t.sel.clear(), t.selVersion++;
        if (in.pressed[0] && in.dbl && !t.path.empty() && !t.viaIndex()) { w.deferred.push_back([&t] { goUp(t); }); ui->active = uid(&t, 998); return; }
        ui->active = in.pressed[0] ? id : uid(&t, 997); t.pressRow = -1;
        if (in.pressed[0]) { t.band = true; t.bandX = in.mx; t.bandY = in.my + t.scroll; t.bandBase = ct ? t.sel : std::unordered_set<u64>{}; }
    }
    if (in.released[1] && ui->active == uid(&t, 997) && h) { float mx = in.mx, my = in.my; w.deferred.push_back([&w, &t, mx, my] { fileMenu(w, t, mx, my, true); }); }
    if (!t.band) return;
    if (ui->active != id) { t.band = false; return; }
    float my = in.my + t.scroll; Rect b{std::min(in.mx, t.bandX), std::min(my, t.bandY), std::abs(in.mx - t.bandX), std::abs(my - t.bandY)}; bool moved = b.w + b.h > 6;
    if (in.released[0]) { t.band = false; if (!moved && t.pressRow >= 0) selectOnly(t, t.pressRow); return; }
    if (!moved) return;
    if (in.my > body.b() - 16) t.target += 14, ui->anim = true; else if (in.my < body.y + 16) t.target -= 14, ui->anim = true;
    int n = rowCount(t), a = std::clamp((int)((b.y - body.y) / t.rowH) * t.cols, 0, n), z = std::clamp(((int)((b.b() - body.y) / t.rowH) + 1) * t.cols, 0, n);
    t.sel = t.bandBase; for (int i = a; i < z; i++) { Rect c = cell(i), o = c.isect(b); if (o.w > 0 && o.h > 0) t.sel.insert(rowKey(t, i)); } t.selVersion++;
    Rect d{b.x, b.y - t.scroll, b.w, b.h}; gfx.fill(d, fade(th.accent, .16f), 2); gfx.stroke(d, fade(th.accent, .7f), 2);
}
static void listKeys(Win& w, Tab& t) {
    auto& in = ui->in; int n = rowCount(t), page = std::max(1, (int)(t.viewH / t.rowH) - 1) * t.cols; bool sh = in.mods & M_SHIFT;
    if (in.mods & ~M_SHIFT) return;
    auto go = [&](int i) { setCursor(t, t.cursor < 0 && i != n - 1 ? 0 : i, sh); in.key = 0; };
    switch (in.key) {
    case VK_DOWN: if (n) go(std::min(n - 1, t.cursor + t.cols)); break;
    case VK_UP: if (n) go(std::max(0, t.cursor - t.cols)); break;
    case VK_RIGHT: if (n && t.cols > 1) go(std::min(n - 1, t.cursor + 1)); else if (n && t.cursor >= 0 && rowAt(t, t.cursor).isDir) { Row r = rowAt(t, t.cursor); w.deferred.push_back([&w, &t, r] { activate(w, t, r); }); in.key = 0; } break;
    case VK_LEFT: if (n && t.cols > 1) go(std::max(0, t.cursor - 1)); else { w.deferred.push_back([&t] { goUp(t); }); in.key = 0; } break;
    case VK_HOME: if (n) go(0); break;
    case VK_END: if (n) go(n - 1); break;
    case VK_PRIOR: if (n) go(std::max(0, t.cursor - page)); break;
    case VK_NEXT: if (n) go(std::min(n - 1, t.cursor + page)); break;
    case VK_BACK: w.deferred.push_back([&t] { goUp(t); }); in.key = 0; break;
    case VK_ESCAPE: if (t.viaIndex() || !t.kinds.empty()) w.deferred.push_back([&t] { clearStep(t); }); else t.sel.clear(), t.selVersion++; in.key = 0; break;
    case VK_RETURN: if (!sh && t.cursor >= 0 && t.cursor < n) {
        in.key = 0; Row r = rowAt(t, t.cursor);
        w.deferred.push_back([&w, &t, r] { if (t.sel.size() > 1) { auto v = selectedPaths(t); for (size_t i = 0; i < v.size() && i < 15; i++) openFile(w, v[i]); } else activate(w, t, r); });
    } break;
    }
    if (in.ch > 32 && cfg.charKey == 1) { t.query.set(wstring(1, in.ch)); t.everywhere = t.path.empty(); in.ch = 0; ui->focus = uid(&t, 5); runSearch(t, true); return; }
    if (in.ch > 32 && n && !cfg.charKey) {  // frappe directe : saute au premier nom correspondant
        double now = nowMs(); if (now - t.typedAt > 900) t.typed.clear(); t.typedAt = now; t.typed += foldWide({&in.ch, 1}); in.ch = 0;
        int m = std::min(n, 200000), from = t.typed.size() == 1 ? t.cursor + 1 : std::max(0, t.cursor);
        for (int k = 0; k < m; k++) { int i = (from + k) % m; if (foldWide(t.res || t.aliased ? shownName(rowAt(t, i)) : t.list.items[t.order[i]].name).rfind(t.typed, 0) == 0) { setCursor(t, i, false); break; } }
    }
}

// ================================================================ vue détails
// Dossier d'un résultat : relatif au dossier affiché s'il est dedans, sinon raccourci.
static wstring whereOf(const Tab& t, const Row& row) {
    size_t n = t.path.size(); if (!t.everywhere && n) { if (same(row.dir, t.path)) return L""; bool root = t.path.back() == L'\\'; if (row.dir.size() > n && (root || row.dir[n] == L'\\') && same(row.dir.substr(0, n), t.path)) return row.dir.substr(root ? n : n + 1); }
    return shortPath(row.dir, true);
}
// pc : couleur du dossier, affiché après le nom des résultats
static void drawName(Tab& t, const Row& row, Rect r, Color c, const Color* pc = nullptr) {
    wstring nm = shownName(row), at = t.res && pc ? whereOf(t, row) : L""; static const vector<wstring> none; auto& terms = t.res ? t.res->terms : none;
    Rect a = r; if (!at.empty()) a.w = std::min(gfx.width(nm, F_UI) + 1, std::max(r.w * .55f, r.w - gfx.width(at, F_SMALL) - 26)); float k = std::min(a.w, matchText(a, nm, terms, F_UI, c, false));
    if (!at.empty() && r.w - k > 70) { gfx.text({r.x + k + 5, r.y, 14, r.h}, IC_RIGHT, F_ICON_S, fade(th.faint, c.a), A_CENTER); matchText({r.x + k + 23, r.y, r.w - k - 23, r.h}, at, t.flat ? terms : none, F_SMALL, *pc, false); }
    else if (row.recent) gfx.text({r.x + k + 6, r.y, 14, r.h}, IC_CLOCK, F_ICON_S, fade(th.accent, c.a));
}
static void renameBox(Win& w, Tab& t, Rect r) {
    int e = ui->edit(uid(&t, 77), r, t.rename, L""); if (e & (E_ENTER | E_BLUR)) w.deferred.push_back([&w, &t] { commitRename(w, t); }); else if (e & E_ESC) t.renaming = 0, ui->focus = 0;
}
static bool isCut(const Row& r) { return !app.cut.empty() && std::find(app.cut.begin(), app.cut.end(), r.path) != app.cut.end(); }
static void rowBack(Rect bg, bool sel, bool hover, bool focused, bool cursor, bool odd, float rad) {
    if (odd && cfg.zebra) gfx.fill(bg, fade(th.hover, .55f), rad); if (sel) gfx.fill(bg, focused ? th.sel : th.selDim, rad); else if (hover) gfx.fill(bg, th.hover, rad);
    if (cursor) gfx.stroke(bg, fade(th.accent, .7f), rad);
}
// Chevron d'un dossier dépliable ; renvoie true si la souris est dessus (le clic ne doit pas toucher la ligne).
static bool expander(Win& w, Tab& t, const Row& row, Rect b, bool hover) {
    if (t.res || !row.isDir || (!row.open && !hover)) return false; Rect c{b.x, b.y, 15, b.h}; bool h = ui->hover(c); gfx.text(c, row.open ? IC_DOWN : IC_RIGHT, F_ICON_S, h ? th.text : th.faint, A_CENTER);
    if (ui->clicked(uid(&t, 1002, (int)row.key), c)) w.deferred.push_back([&w, &t, p = row.path] { toggleExpand(w, t, p); }); if (h) ui->tooltip(c, row.open ? tr(L"Replier (Ctrl+E)") : tr(L"Déplier (Ctrl+E)")); return h;
}
// Défilement commun aux listes ; step = hauteur d'un cran de molette.
static void scrollList(Tab& t, Rect body, float content, float step) {
    t.viewH = body.h; if (ui->hover(body) && !(ui->in.mods & M_CTRL)) t.target -= ui->in.wheel * step; if (t.wantReveal) { t.wantReveal = false; reveal(t, t.cursor); }
    bool bar = ui->scrollbar(uid(&t, 50), {body.r() - 10, body.y, 10, body.h}, content, body.h, t.target, t.scroll); t.scroll = bar ? t.target : ui->smooth(t.scroll, t.target);
    if (std::abs(t.scroll - t.target) > body.h * 3) t.scroll = t.target + (t.scroll > t.target ? 1 : -1) * body.h;  // un grand saut ne défile pas tout le contenu
}

// Largeur qu'il faut à la colonne Nom pour tout montrer : on ne mesure que les noms les plus longs.
static float nameNeed(Tab& t) {
    u64 tag = hashStr(cfg.font) ^ (cfg.showExt ? 1 : 2); if (t.nameNeed > 0 && t.nameTag == tag) return t.nameNeed; t.nameTag = tag;
    vector<std::pair<size_t, int>> v; v.reserve(t.order.size()); for (int i = 0; i < (int)t.order.size(); i++) { auto& it = t.list.items[t.order[i]]; v.push_back({it.name.size() + it.depth * 3, i}); }
    size_t k = std::min<size_t>(v.size(), 40); std::partial_sort(v.begin(), v.begin() + k, v.end(), std::greater<>()); float m = 0;
    for (size_t i = 0; i < k; i++) { Row r = rowAt(t, v[i].second); m = std::max(m, gfx.width(shownName(r), F_UI) + r.depth * 16 + (r.recent ? 20 : 0)); }
    return t.nameNeed = std::max(260.f, std::ceil(m) + 84);
}
static void drawDetails(Win& w, Tab& t, Rect r) {
    bool res = t.res != nullptr, dt = r.w > 400, ty = r.w > 540, sz = r.w > 290; Rect head = r.cutT(26);
    struct Col { const wchar_t* name; Sort s; float w; float* store; Align a; }; vector<Col> cols; float fixed = 14;
    if (dt) cols.push_back({tr(L"Modifié"), Sort::Date, app.colDate, &app.colDate, A_LEFT}); if (ty) cols.push_back({tr(L"Type"), Sort::Type, app.colType, &app.colType, A_LEFT}); if (sz) cols.push_back({tr(L"Taille"), Sort::Size, app.colSize, &app.colSize, A_RIGHT});
    for (auto& c : cols) fixed += c.w; const float avail = std::max(80.f, r.w - fixed); float nameW = avail;
    // les colonnes suivent le nom au lieu d'être collées au bord : sur un grand écran, l'œil garde la ligne
    nameW = std::min(avail, res ? 820.f : app.colName > 0 ? app.colName : nameNeed(t));
    const bool roomy = nameW < avail - 1;
    // --- en-tête
    gfx.fill({head.x + 1, head.b() - 1, head.w - 2, 1}, fade(th.line, .8f)); bool plain = res && !t.searching() && t.rsort == Sort::Relevance; Sort cur = plain ? Sort::Name : res ? t.rsort : t.sort; bool desc = res ? t.rdesc : t.desc;
    auto header = [&](const wchar_t* n, Sort s, Rect c, Align a) {
        if (ui->hover(c)) gfx.fill(c.inset(2, 1), th.hover, 5); Rect x = c.inset(8, 0); bool on = cur == s;
        if (a == A_RIGHT) { gfx.text(x, n, F_SMALL, on ? th.text : th.dim, A_RIGHT); if (on) gfx.text({x.r() - gfx.width(n, F_SMALL) - 16, x.y, 12, x.h}, desc ? IC_DOWN : IC_UPS, F_ICON_S, th.dim); }
        else { float k = gfx.text(x, n, F_SMALL, on ? th.text : th.dim); if (on) gfx.text({x.x + k + 5, x.y, 12, x.h}, desc ? IC_DOWN : IC_UPS, F_ICON_S, th.dim); }
        if (ui->clicked(uid(&t, 40, (int)s), c)) {
            bool firstDesc = s == Sort::Size || s == Sort::Date;  // les plus gros / récents d'abord
            if (plain) t.rsort = Sort::Name; if (res) { if (t.rsort != s) t.rsort = s, t.rdesc = firstDesc; else if (t.rdesc == firstDesc) t.rdesc = !firstDesc; else t.rsort = Sort::Relevance, t.rdesc = false; runSearch(t, false); }
            else { if (t.sort == s) t.desc = !t.desc; else t.sort = s, t.desc = firstDesc; rebuild(t); }
        }
    };
    Rect hx = head; vector<Rect> grips; Rect nm = hx.cutL(nameW); float gx = hx.x;
    for (auto& c : cols) { grips.push_back({gx, head.y, 1, head.h}); gx += c.w; } grips.push_back({gx, head.y, 1, head.h});
    static struct { float w = 0; bool right = false; } grab;  // état au moment où la poignée est prise
    auto grip = [&](int id, Rect g, float* store, float cw, bool right, float hi) {
        if (!splitter(uid(&t, 41, id), g, true)) return; if (ui->in.pressed[0]) grab = {cw, right}; float d = ui->in.mx - ui->pressX;
        if (id == 9 && ui->in.pressed[0] && ui->in.dbl) *store = 0, ui->active = 0; else if (std::abs(d) > 2) *store = std::clamp(grab.w + (grab.right ? d : -d), id == 9 ? 120.f : 56.f, hi); };
    for (size_t i = 0; i < cols.size() + roomy; i++) gfx.fill({grips[i].x, head.y + 6, 1, head.h - 12}, th.line);
    if (roomy && !res && !cols.empty()) { grip(9, grips[0], &app.colName, nameW, true, 1600); ui->tooltip({grips[0].x - 3, head.y, 7, head.h}, tr(L"Double-clic : ajuster au contenu")); }
    for (size_t i = 0; i < cols.size(); i++) grip((int)i, grips[i + roomy], cols[i].store, cols[i].w, roomy, 260);
    header(tr(L"Nom"), Sort::Name, nm, A_LEFT);
    for (auto& c : cols) {
        Rect x = hx.cutL(c.w); if (c.s == Sort::Type) {  // entonnoir : filtre par type
            Rect b = x.cutR(26); bool h = ui->hover(b.inset(2, 0)), on = !t.kinds.empty() || (w.overlay == Overlay::Kinds && w.zoomTab == &t); if (h) gfx.fill(b.inset(1), th.hover, 5); gfx.text(b, IC_FILTER, F_ICON_S, on ? th.accent : h ? th.text : th.faint, A_CENTER); ui->tooltip(b, tr(L"Filtrer par type (Ctrl+K)"));
            if (ui->clicked(uid(&t, 42), b.inset(2, 0))) { float mx = x.x, my = head.b() + 2; w.deferred.push_back([&w, &t, mx, my] { openKinds(w, t, mx, my); }); }
        }
        header(c.name, c.s, x, c.a);
    }
    // --- lignes
    Rect body = r; int n = rowCount(t); const float ROW = (float)cfg.row; t.cols = 1; t.rowH = ROW; ui->clip(body); scrollList(t, body, n * ROW + 8, ROW * 3);
    int a = std::max(0, (int)(t.scroll / ROW)), z = std::min(n, a + (int)(body.h / ROW) + 2); bool focused = &w.tab() == &t;
    u64 big = 0; if (sz && n && (res ? t.rsort : t.sort) == Sort::Size) big = std::max(rowAt(t, 0).size, rowAt(t, n - 1).size);  // trié par taille : une barre par ligne, le plus gros faisant toute la largeur
    for (int i = a; i < z; i++) {
        Rect b{body.x, body.y + i * ROW - t.scroll, body.w - 4, ROW}; Row row = rowAt(t, i); bool sel = t.sel.count(row.key), h = ui->hover(b) && !t.band; rowBack(b.inset(4, 0), sel, h, focused, focused && i == t.cursor && t.sel.size() != 1, i & 1, 5);
        float al = row.hidden || isCut(row) ? .5f : 1; Color tc = fade(th.text, al), dc = fade(sel ? th.text : th.dim, al * (sel ? .85f : 1)); Rect x = b;
        Rect nr = x.cutL(nameW); nr.cutL(20 + std::min(row.depth * 16.f, nameW * .6f)); nr.cutR(8); bool ex = expander(w, t, row, {nr.x - 16, nr.y, 16, nr.h}, h); Rect ic = nr.cutL(24); drawIcon(row.path, row.ext, row.isDir, {ic.x, ic.y + (ROW - 16) / 2, 16, 16}, al);
        bool ren = t.renaming && t.renaming == row.key; float tr = nr.x + std::min(nr.w, gfx.width(shownName(row), F_UI)) + 10;
        if (!ren && !ex) rowInput(w, t, i, b, row, tr);
        if (ren) renameBox(w, t, {nr.x - 6, nr.y + 1, std::min(nr.w + 6, std::max(180.f, gfx.width(t.rename.s, F_UI) + 40)), nr.h - 2}); else drawName(t, row, nr, tc, &dc);
        if (dt) { Rect c = x.cutL(app.colDate); gfx.text(c.inset(8, 0), cfg.nearDates ? fmtWhen(row.mtime) : fmtDate(row.mtime), F_SMALL, dc); if (cfg.nearDates) ui->tooltip(c, fmtDate(row.mtime)); }
        if (ty) { static const wstring dir = ::tr(L"Dossier"); gfx.text(x.cutL(app.colType).inset(8, 0), row.isDir ? dir : typeName(row.ext), F_SMALL, dc); }
        if (sz && row.sized && !isLink(row)) { Rect c = x.cutL(app.colSize).inset(8, 0); if (float bw = big ? (c.w + 8) * (float)((double)row.size / big) : 0; bw >= 3) gfx.fill({c.x - 4, c.y + 5, bw, c.h - 10}, fade(th.accent, .22f * al), 3); gfx.text(c, fmtSize(row.size), F_SMALL, dc, A_RIGHT); }
    }
    backgroundInput(w, t, body, [&](int i) { return Rect{body.x, body.y + i * ROW, body.w, ROW}; });
    ui->unclip();
}

// ================================================================ vues liste et colonnes
static void drawList(Win& w, Tab& t, Rect r, bool multi) {
    Rect body = r; body.cutT(4); int n = rowCount(t); const float H = (float)cfg.row; t.cols = multi ? std::max(1, (int)((body.w - 14) / 230)) : 1; t.rowH = H; float cw = (body.w - 14) / t.cols; ui->clip(body); scrollList(t, body, std::ceil((float)n / t.cols) * H + 8, H * 3);
    auto cell = [&](int i) { return Rect{body.x + 4 + (i % t.cols) * cw, body.y + (i / t.cols) * H, cw - (multi ? 6 : 0), H}; };
    int a = std::max(0, (int)(t.scroll / H)) * t.cols, z = std::min(n, a + ((int)(body.h / H) + 2) * t.cols); bool focused = &w.tab() == &t;
    for (int i = a; i < z; i++) {
        Rect b = cell(i); b.y -= t.scroll; Row row = rowAt(t, i); bool sel = t.sel.count(row.key), h = ui->hover(b) && !t.band; rowBack(b, sel, h, focused, focused && i == t.cursor && t.sel.size() != 1, (i / t.cols) & 1, 5);
        float al = row.hidden || isCut(row) ? .5f : 1; Rect nr = b; nr.cutL(16 + std::min(row.depth * 16.f, b.w * .6f)); nr.cutR(8); bool ex = !multi && expander(w, t, row, {nr.x - 16, nr.y, 16, nr.h}, h); Rect ic = nr.cutL(24); drawIcon(row.path, row.ext, row.isDir, {ic.x, ic.y + (H - 16) / 2, 16, 16}, al);
        if (t.renaming && t.renaming == row.key) { renameBox(w, t, {nr.x - 6, nr.y + 1, std::min(nr.w + 6, std::max(180.f, gfx.width(t.rename.s, F_UI) + 40)), nr.h - 2}); continue; }
        if (!ex) rowInput(w, t, i, b, row, nr.x + std::min(nr.w, gfx.width(shownName(row), F_UI)) + 10); Color pc = fade(sel ? th.text : th.dim, al); drawName(t, row, nr, fade(th.text, al), multi ? nullptr : &pc); if (t.res) ui->tooltip(b, row.path);
    }
    backgroundInput(w, t, body, cell); ui->unclip();
}

// ================================================================ vue icônes
static void drawGrid(Win& w, Tab& t, Rect r) {
    Rect body = r; int n = rowCount(t); ui->clip(body);
    float cw0 = t.icon + 32, ch = t.icon + 60; t.cols = std::max(1, (int)((body.w - 20) / cw0)); float cw = (body.w - 20) / t.cols; t.rowH = ch; scrollList(t, body, std::ceil((float)n / t.cols) * ch + 16, 90);
    auto cell = [&](int i) { return Rect{body.x + 6 + (i % t.cols) * cw, body.y + 6 + (i / t.cols) * ch, cw, ch}; };
    int a = std::max(0, (int)((t.scroll - 6) / ch)) * t.cols, z = std::min(n, a + ((int)(body.h / ch) + 2) * t.cols); bool focused = &w.tab() == &t;
    int px = 48; for (int s : {64, 96, 144, 192, 256, 384, 512}) { px = s; if (s >= t.icon * gfx.scale - 1) break; }
    for (int i = a; i < z; i++) {
        Rect c = cell(i); c.y -= t.scroll; Rect b = c.inset(3); Row row = rowAt(t, i); bool sel = t.sel.count(row.key), h = ui->hover(b) && !t.band;
        if (sel) gfx.fill(b, focused ? th.sel : th.selDim, 5); else if (h) gfx.fill(b, th.hover, 5); if (focused && i == t.cursor && t.sel.size() != 1) gfx.stroke(b, fade(th.accent, .7f), 5);
        float al = row.hidden || isCut(row) ? .5f : 1; Rect im{b.x + (b.w - t.icon) / 2, b.y + 6, t.icon, t.icon};
        if (auto* th_ = thumbFor(row.path, row.mtime, px)) gfx.image(*th_, im, al); else drawIcon(row.path, row.ext, row.isDir, im.inset(t.icon * .25f), al * .6f);
        Rect tx{b.x + 5, im.b() + 4, b.w - 10, 20}, sz{tx.x, tx.b() - 2, tx.w, 16};
        if (t.renaming && t.renaming == row.key) renameBox(w, t, tx.inset(-2, -1)); else { rowInput(w, t, i, b, row, b.r()); wstring nm = shownName(row); gfx.text(tx, nm, F_UI, fade(th.text, al), A_CENTER); if (row.sized && !isLink(row)) gfx.text(sz, fmtSize(row.size), F_SMALL, fade(sel ? th.dim : th.faint, al), A_CENTER); if (row.recent) gfx.text({b.r() - 20, b.y + 4, 16, 16}, IC_CLOCK, F_ICON_S, th.accent, A_CENTER); if (t.res || gfx.width(nm, F_UI) > tx.w) ui->tooltip(b, t.res ? row.path : row.name); }
    }
    backgroundInput(w, t, body, [&](int i) { return cell(i).inset(3); });
    ui->unclip();
}

// ================================================================ accueil
// Le point de départ : chercher, aller à un endroit connu, reprendre un travail en cours.
static void drawHome(Win& w, Tab& t, Rect r) {
    const Hub& hub = hubInfo(); const float pad = r.w > 760 ? 36.f : r.w > 480 ? 20.f : 12.f, WD = std::min(r.w - 2 * pad, 1180.f), L = r.x + (r.w - WD) / 2, GAP = 8;
    ui->clip(r); if (ui->hover(r)) t.target -= ui->in.wheel * 90; float y = r.y + (r.h > 520 ? 22 : 10) - t.scroll, y0 = y; int id = 0;
    // --- recherche : le même champ que celui de la barre d'outils, qui prend le relais dès la première lettre
    { Rect s{L, y, WD, 42}; u64 q = uid(&t, 5); bool on = ui->focus == q, h = ui->hover(s); gfx.fill(s, th.field, 8); gfx.stroke(s, on ? th.accent : h ? th.faint : th.line, 8, on ? 1.5f : 1); Rect x = s; gfx.text(x.cutL(42), IC_SEARCH, F_ICON, on ? th.accent : th.dim, A_CENTER);
      int e = ui->edit(q, x, t.query, tr(L"Rechercher partout"), F_UI, false);
      if (e & E_ESC) ui->focus = 0; if (e & E_CHANGED) { t.everywhere = true; runSearch(t, true); } y += 42 + 24; }
    auto title = [&](float x, float& at, const wchar_t* n) { gfx.text({x, at, 300, 24}, n, F_BOLD, th.text); at += 30; };
    auto act = [&](Rect b, const wstring& p, bool dir, int kind) {  // kind : 0 repère, 1 dossier récent, 2 fichier récent, 3 fichier modifié, 4 signet
        int n = id++; if (dir) ui->dropZone(b, p);
        if (ui->clicked(uid(&t, 60, n), b)) w.deferred.push_back([&w, &t, p, dir] { if (dir) navigate(t, p); else openFile(w, p); }); if (dir && ui->clicked(uid(&t, 60, n), b, 2)) goNewTab(w, p);
        if (kind >= 0 && ui->clicked(uid(&t, 62, n), b, 1)) { float mx = ui->in.mx, my = ui->in.my; w.deferred.push_back([&w, &t, p, dir, kind, mx, my] {
            if (p.size() == 3 && p[1] == L':') { driveMenu(w, p, mx, my); return; }  // carte d'un disque
            Win* W = &w; Tab* T = &t; vector<MenuItem> m; m.push_back({L"", tr(L"Ouvrir"), L"", [=] { if (dir) navigate(*T, p); else openFile(*W, p); }}); if (dir) m.push_back({IC_ADD, tr(L"Ouvrir dans un nouvel onglet"), L"Clic milieu", [=] { openTab(*W, *W->focus, p); }});
            if (p.size() > 3) m.push_back({IC_FOLDER, tr(L"Afficher dans son dossier"), L"", [=] { navigate(*T, parentOf(p)); T->wantSelect = {leafOf(p)}; refresh(*T); }});
            if (dir && p.size() > 3 && kind != 4) { bool mark = isBookmark(p); m.push_back({mark ? IC_STARF : IC_STAR, mark ? tr(L"Retirer des signets") : tr(L"Ajouter aux signets"), L"", [=] { toggleBookmark(p); }}); }
            if (kind && kind != 3) { m.push_back({.sep = true}); m.push_back({IC_CLOSE, kind == 4 ? tr(L"Retirer des signets") : tr(L"Retirer des récents"), L"", [=] { if (kind == 4) toggleBookmark(p); else std::erase_if(dir ? app.recents : app.recentFiles, [&](auto& r) { return same(r, p); }); }}); } openMenu(w, std::move(m), mx, my); }); } };
    auto grid = [&](size_t n, float min, float h, auto draw) { int c = std::max(1, (int)((WD + GAP) / (min + GAP))); c = std::max(1, std::min(c, (int)std::max<size_t>(n, 4))); float cw = (WD + GAP) / c; for (size_t i = 0; i < n; i++) { Rect b{L + (i % c) * cw, y + (i / c) * (h + GAP), cw - GAP, h}; if (b.b() > r.y && b.y < r.b()) { bool o = ui->hover(b); gfx.fill(b, o ? fade(th.hover, 1.9f) : fade(th.hover, .8f), 8); draw(i, b); } else id++; } y += std::ceil((float)n / c) * (h + GAP) + 18; };
    // --- accès rapide : signets, puis dossiers personnels
    vector<std::pair<Place, int>> quick; for (auto& b : app.bookmarks) quick.push_back({{showLeaf(b), b}, 4}); for (auto& p : app.places) if (!isProfile(p) && !isBookmark(p.path)) quick.push_back({p, 0});
    title(L, y, tr(L"Accès rapide")); const float QH = WD < 364 ? 40.f : 54.f; grid(quick.size(), 178, QH, [&](size_t i, Rect b) {
        auto& [p, kind] = quick[i]; Rect x = b.inset(12, 0); Rect ic = x.cutL(40); drawIcon(p.path, L"", true, {ic.x, ic.y + (QH - 30) / 2, 30, 30}); auto z = hub.sizes.find(p.path); wstring sub = z != hub.sizes.end() ? z->second : L"";
        if (sub.empty() || QH < 50) gfx.text(x, p.name, F_UI, th.text); else gfx.text({x.x, b.y + 9, x.w, 19}, p.name, F_UI, th.text), gfx.text({x.x, b.y + 27, x.w, 17}, sub, F_SMALL, th.faint); ui->tooltip(b, toUrl(p.path)); act(b, p.path, true, kind); });
    if (!sites.empty()) { title(L, y, tr(L"Serveurs")); grid(sites.size(), 178, 54, [&](size_t i, Rect b) {
        auto& s = sites[i]; wstring p = sitePath(s); Rect x = b.inset(12, 0); Rect ic = x.cutL(40); drawIcon(rootOf(s.at), L"", true, {ic.x, ic.y + 12, 30, 30}); gfx.text({x.x, b.y + 9, x.w, 19}, showLeaf(rootOf(s.at)), F_UI, th.text); gfx.text({x.x, b.y + 27, x.w, 17}, s.at.proto == Proto::Sftp ? L"SFTP" : s.at.proto == Proto::Ftps ? L"FTPS" : L"FTP", F_SMALL, th.faint);
        ui->tooltip(b, toUrl(rootOf(s.at))); if (ui->clicked(uid(&t, 63, (int)i), b, 1)) { float mx = ui->in.mx, my = ui->in.my; w.deferred.push_back([&w, i, mx, my] { serverMenu(w, (int)i, mx, my); }); } act(b, p, true, -1); }); }
    title(L, y, tr(L"Disques")); grid(app.drives.size(), 216, 70, [&](size_t i, Rect b) {
        auto& d = app.drives[i]; Rect x = b.inset(12, 0); Rect ic = x.cutL(40); drawIcon(d.path, L"", true, {ic.x, ic.y + 20, 30, 30}); gfx.text({x.x, b.y + 9, x.w, 19}, d.label, F_UI, th.text); double used = d.total ? 1 - (double)d.free / d.total : 0; bool low = d.total && used > .9;
        if (d.total) { Rect g{x.x, b.y + 33, x.w, 5}; gfx.fill(g, mix(th.panel, th.text, .14f), 2.5f); gfx.fill({g.x, g.y, std::max(5.f, g.w * (float)used), g.h}, low ? th.danger : th.accent, 2.5f); gfx.text({x.x, b.y + 43, x.w, 17}, trf(L"{} libres sur {}", {fmtSize(d.free), fmtSize(d.total)}), F_SMALL, low ? th.danger : th.faint); }
        else gfx.text({x.x, b.y + 30, x.w, 17}, d.full, F_SMALL, th.faint); ui->tooltip(b, d.full.empty() ? d.path : d.full); act(b, d.path, true, 0); });
    // --- reprendre : trois listes, chacune dans la colonne la moins remplie
    struct Line { wstring path; u32 at = 0; }; struct Block { const wchar_t* name; vector<Line> v; int kind; }; vector<Block> bl; const size_t MAXL = 8;
    { Block m{tr(L"Modifiés récemment"), {}, 3}, f{tr(L"Ouverts récemment"), {}, 2}, d{tr(L"Dossiers récents"), {}, 1}; for (auto& x : hub.fresh) if (m.v.size() < MAXL) m.v.push_back({x.path, x.mtime}); for (auto& p : app.recentFiles) if (f.v.size() < MAXL) f.v.push_back({p});
      for (auto& p : app.recents) if (d.v.size() < MAXL && p.size() > 3 && std::none_of(quick.begin(), quick.end(), [&](auto& q) { return same(q.first.path, p); })) d.v.push_back({p}); for (auto* b : {&m, &f, &d}) if (!b->v.empty()) bl.push_back(std::move(*b)); }
    int nc = std::clamp((int)((WD + 24) / 320), 1, std::max(1, (int)bl.size())); float cw = (WD + 24) / nc; vector<float> at(nc, y); const float LH = 42;  // deux lignes : nom, puis dossier et date
    for (auto& b : bl) {
        int c = (int)(std::min_element(at.begin(), at.end()) - at.begin()); float x0 = L + c * cw, w0 = cw - 24; title(x0, at[c], b.name); at[c] -= 2; bool dir = b.kind == 1;
        for (auto& l : b.v) {
            Rect q{x0 - 8, at[c], w0 + 16, LH}; at[c] += LH; if (q.b() < r.y || q.y > r.b()) { id++; continue; } if (ui->hover(q)) gfx.fill(q, th.hover, 6); Rect x = q.inset(8, 0), ic = x.cutL(34); drawIcon(l.path, dir ? L"" : extOf(l.path), dir, {ic.x, ic.y + 9, 24, 24});
            wstring n = dir ? showLeaf(l.path) : cfg.showExt && extOf(l.path) != L"lnk" && extOf(l.path) != L"url" ? leafOf(l.path) : withoutExt(leafOf(l.path)), sub = shortPath(parentOf(l.path), true), when = l.at ? fmtWhen(l.at) : L""; gfx.text({x.x, q.y + 4, x.w, 18}, n, F_UI, th.text);
            Rect u{x.x, q.y + 21, x.w, 17}; if (!when.empty()) { gfx.text(u.cutR(gfx.width(when, F_SMALL) + 8), when, F_SMALL, th.faint, A_RIGHT); } gfx.text(u, sub, F_SMALL, th.faint); ui->tooltip(q, toUrl(l.path)); act(q, l.path, dir, b.kind);
        }
        at[c] += 18;
    }
    y = *std::max_element(at.begin(), at.end()); float ch = y - y0 + (r.h > 520 ? 22 : 10);
    ui->scrollbar(uid(&t, 50), {r.r() - 10, r.y, 10, r.h}, ch, r.h, t.target, t.scroll); t.scroll = ui->smooth(t.scroll, t.target); ui->unclip();
}

// ================================================================ panneau
static void drawPanel(Win& w, Panel& p, Rect r, float W) {
    p.rect = r; if (ui->hover(r) && (ui->in.pressed[0] || ui->in.pressed[1] || ui->in.pressed[2])) w.focus = &p;
    Rect all = r; drawTabs(w, p, r.cutT(TOP), W); Tab& t = p.tab(); gfx.fill(r, th.panel, CARD); gfx.stroke(r, th.line, CARD);
    drawToolbar(w, p, t, r.cutT(BAR)); bool home = t.path.empty() && !t.searching(); Rect foot = r.cutB(home ? CARD / 2 : FOOT);
    if (w.focus == &p && !ui->focus && w.overlay == Overlay::None && !home) listKeys(w, t);
    if (home && w.focus == &p && !ui->focus && w.overlay == Overlay::None && ui->in.ch > 32 && !(ui->in.mods & (M_CTRL | M_ALT))) ui->focus = uid(&t, 5);  // à l'accueil, taper cherche
    const Rect body = r; if (!home && ui->hover(r) && ui->in.mods & M_CTRL && ui->in.wheel) { float z0 = zoomOf(t), d = ui->in.wheel > 0 ? 1.f : -1.f; setZoom(t, z0 + d * (z0 < 30 || (z0 <= 30 && d < 0) ? 10 : 6)); if (z0 > 30 && zoomOf(t) < 30) setZoom(t, 30); }
    if (!home) ui->dropZone(r, t.res ? L"" : t.path);
    int n = rowCount(t); bool scan = app.engine.scanning > 0 && !app.indexTotal;
    auto msg = [&](const wchar_t* ic, const wstring& s, const wstring& sub) { Rect m{r.x + 20, r.y + r.h * .36f, r.w - 40, 40}; gfx.text(m, ic, F_ICON_L, th.faint, A_CENTER); m.y += 40; m.h = 24; gfx.text(m, s, F_UI, th.dim, A_CENTER); m.y += 22; gfx.text(m, sub, F_SMALL, th.faint, A_CENTER); };
    if (home) drawHome(w, t, r);
    else if (n) { if (t.view == View::Grid) drawGrid(w, t, r); else if (t.view == View::Details) drawDetails(w, t, r); else drawList(w, t, r, t.view == View::Columns); }
    else {
        t.viewH = 0; if (!t.list.offline && t.list.errText.empty()) backgroundInput(w, t, r, [](int) { return Rect{}; });
        if (!t.kinds.empty() && (t.res || t.loaded)) msg(IC_FILTER, tr(L"Aucun élément de ce type"), tr(L"Échap pour retirer le filtre"));
        else if (t.flat && !t.searching()) { if (t.res) msg(IC_FOLDER, tr(L"Aucun fichier dans ce dossier ni dans ses sous-dossiers"), L""); else ui->anim = true; }
        else if (t.searching()) { if (scan) msg(IC_REFRESH, tr(L"Premier scan du disque en cours"), trf(L"{} éléments trouvés, la recherche sera prête dans quelques secondes", {fmtCount(app.engine.scanned())})); else if (t.res || (!t.everywhere && t.loaded)) msg(IC_SEARCH, tr(L"Aucun résultat"), t.flat ? tr(L"Échap pour revoir tous les fichiers") : t.everywhere || t.path.empty() ? tr(L"Essayez ext:pdf, taille:>10mo ou date:semaine") : tr(L"Cliquez sur « Ici » pour étendre la recherche à tous les disques")); }
        else if (!t.loaded) { if (nowMs() - t.jobAt > 200) msg(IC_REFRESH, isRemote(t.path) && !isZip(t.path) && !online(t.path) ? trf(L"Connexion à {}...", {showLeaf(remoteRoot(t.path))}) : wstring(tr(L"Chargement...")), L""); else ui->anim = true; }
        else if (t.list.offline || !t.list.errText.empty()) {  // serveur : pas encore connecté, ou connexion perdue
            const bool fresh = t.list.errText.empty(); wstring e = t.list.errText; if (!e.empty()) e[0] = (wchar_t)towupper(e[0]); msg(fresh ? IC_GLOBE : IC_INFO, fresh ? trf(L"Non connecté à {}", {showLeaf(remoteRoot(t.path))}) : t.list.offline ? trf(L"Pas de connexion à {}", {showLeaf(remoteRoot(t.path))}) : wstring(tr(L"Impossible d'ouvrir ce dossier")), L"");
            float tw = std::min(r.w - 40, 520.f), eh = e.empty() ? 0 : gfx.paragraph({0, 0, tw, 0}, e, F_SMALL, th.faint, false), ey = r.y + r.h * .36f + 66; if (eh) { float lw = std::min(tw, gfx.width(e, F_SMALL) + 2); gfx.paragraph({r.x + (r.w - lw) / 2, ey, lw, eh}, e, F_SMALL, th.faint); }
            const wchar_t* l = fresh ? tr(L"Se connecter") : tr(L"Réessayer"); float bw = gfx.width(l, F_UI) + 32; if (ui->button(uid(&t, 74), {r.x + (r.w - bw) / 2, ey + eh + 12, bw, 30}, nullptr, l, false, true, fresh)) w.deferred.push_back([&t] { refresh(t); }); }
        else if (t.list.err) msg(IC_INFO, tr(L"Impossible d'ouvrir ce dossier"), lastErrorText(t.list.err));
        else msg(IC_FOLDER, tr(L"Dossier vide"), L"");
    }
    if (w.focus != &p && cfg.inactive < 100) gfx.fill(body, fade(th.panel, 1 - cfg.inactive / 100.f));  // panneau inactif atténué
    // --- pied
    Rect f = foot.inset(12, 0); if (!home) gfx.fill({foot.x + 1, foot.y, foot.w - 2, 1}, fade(th.line, .8f));
    if (!home) {
        const wchar_t* vn = viewName(t); Rect zc = f.cutR(gfx.width(vn, F_SMALL) + 18).inset(0, 3); bool zo = w.overlay == Overlay::Zoom && w.zoomTab == &t, zh = ui->hover(zc); if (zo || zh) gfx.fill(zc, fade(th.hover, 2), 4); gfx.text(zc, vn, F_SMALL, zo || zh ? th.text : th.dim, A_CENTER);
        if (ui->clicked(uid(&t, 72), zc)) { float mx = zc.r(), my = foot.y; w.deferred.push_back([&w, &t, mx, my] { w.overlay = Overlay::Zoom; w.zoomTab = &t; w.menuX = mx; w.menuY = my; }); } ui->tooltip(zc, tr(L"Vue et taille (Ctrl+molette)")); f.cutR(8);
        if (t.selBytesVer != t.selVersion) { t.selBytesVer = t.selVersion; t.selBytes = 0; if (t.sel.size() < 50000) { size_t k = 0; for (int i = 0; i < n && k < t.sel.size(); i++) if (t.sel.count(rowKey(t, i))) t.selBytes += rowAt(t, i).size, k++; } }
        u64 nd = 0; if (!t.res && n < 200000) for (u32 k : t.order) nd += t.list.items[k].dir;
        wstring s = t.res ? plural(n, t.flat ? L"fichier" : L"résultat", t.flat ? L"fichiers" : L"résultats") + ((u32)n < t.res->total ? tr(L" sur ") + fmtCount(t.res->total) : L"") : !n ? tr(L"Vide") : (nd ? plural(nd, L"dossier", L"dossiers") : L"") + (nd && (u64)n > nd ? L", " : L"") + ((u64)n > nd ? plural(n - nd, L"fichier", L"fichiers") : L""); if (!t.sel.empty()) s += L"   ·   " + plural(t.sel.size(), L"sélectionné", L"sélectionnés") + (t.selBytes ? L" (" + fmtSize(t.selBytes) + L")" : L"");
        if (t.res) { wchar_t b[64]; swprintf_s(b, L"%.1f ms", t.res->ms); gfx.text(f.cutR(70), b, F_SMALL, th.faint, A_RIGHT); }
        if (!t.kinds.empty()) {  // rappel du filtre, qui se retire d'un clic
            vector<wstring> v(t.kinds.begin(), t.kinds.end()); std::sort(v.begin(), v.end()); wstring l = v[0]; if (v.size() > 1) l += L", " + v[1]; if (v.size() > 2) l += L" +" + std::to_wstring(v.size() - 2);
            float sw = std::min(gfx.width(s, F_SMALL) + 12, f.w * .6f); Rect a = f.cutL(sw); gfx.text(a, s, F_SMALL, th.dim); Rect c = f.cutL(std::min(f.w, gfx.width(l, F_SMALL) + 46)).inset(0, 3); bool h = ui->hover(c); gfx.fill(c, h ? fade(th.hover, 2) : th.hover, 4);
            gfx.text(c.cutL(22), IC_FILTER, F_ICON_S, th.accent, A_CENTER); gfx.text(c.cutR(20), IC_CLOSE, F_ICON_S, h ? th.text : th.faint, A_CENTER); gfx.text(c, l, F_SMALL, th.text); if (ui->clicked(uid(&t, 73), c)) w.deferred.push_back([&t] { t.kinds.clear(); kindsChanged(t); }); ui->tooltip(c, tr(L"Retirer le filtre par type"));
        } else gfx.text(f, s, F_SMALL, th.dim);
    }
    // --- zones de dépôt d'un onglet glissé
    if (app.drag.on && all.has(ui->in.mx, ui->in.my) && app.drag.zone != 4) if (int z = dropTargets(all, true, -1); z >= 0) app.drag.over = &p, app.drag.zone = z;
    // --- dossier glissé : mêmes cibles dans son panneau, et toute la partie droite l'ouvre à droite
    if (auto& c = app.carry; c.on && c.dirs && c.from == &p && c.zone != 4 && all.has(ui->in.mx, ui->in.my)) {
        float lim = all.x + all.w * .7f; bool row = ui->dropOk && !same(ui->dropPath, t.path), right = ui->in.mx > lim && ui->pressX < lim && ui->in.my > body.y && (!row || t.view == View::Details);
        if (int z = dropTargets(all, false, right ? 1 : -1); z >= 0) ui->dropOk = false, c.over = &p, c.zone = z;
    }
}
static void drawNode(Win& w, Node& n, Rect r, float W) {
    if (n.panel) { drawPanel(w, *n.panel, r, W); return; }
    float tot = n.horiz ? r.w : r.h, at = std::round(std::clamp(tot * n.ratio, std::min(160.f, tot / 2), std::max(tot - 160, tot / 2))); Rect a = r, b = r, s;
    if (n.horiz) { a = b.cutL(at); s = b.cutL(EDGE); } else { a = b.cutT(at); s = b.cutT(EDGE); }
    if (splitter(uid(&n, 1), s, n.horiz)) n.ratio = std::clamp(((n.horiz ? ui->in.mx - r.x : ui->in.my - r.y)) / tot, .08f, .92f);
    drawNode(w, *n.a, a, W); drawNode(w, *n.b, b, W); if (ui->hover(s.inset(n.horiz ? -3.f : 0, n.horiz ? 0 : -3.f))) splitter(uid(&n, 1), s, n.horiz);
}

// ================================================================ inspecteur
static void drawInspector(Win& w, Rect r, bool bottom) {
    if (!bottom) { Rect top = r.cutT(TOP); ui->caption.push_back({top.x, 0, top.w - CAPW + EDGE, top.h}); gfx.text(top.inset(8, 0), tr(L"Inspecteur"), F_BOLD, th.dim); }
    gfx.fill(r, th.side, CARD); gfx.stroke(r, th.line, CARD); r = r.inset(0, 8);
    Tab& t = w.tab(); int n = rowCount(t); Row row; bool ok = t.cursor >= 0 && t.cursor < n && !t.sel.empty(); if (ok) row = rowAt(t, t.cursor); if (ok && !t.sel.count(row.key)) ok = false;
    if (!ok) { gfx.text({r.x, r.y + r.h * .4f, r.w, 24}, tr(L"Sélectionnez un fichier"), F_SMALL, th.faint, A_CENTER); return; }
    wstring key = row.path + L"|" + std::to_wstring(row.mtime); if (w.previewKey != key) { w.previewKey = key; w.prevScroll = w.prevTarget = 0; w.preview = previewAsync(row.path, row.isDir); }
    r = r.inset(12, 4); Rect info = bottom ? r.cutR(std::min(320.f, r.w * .42f)) : r.cutB(128); if (bottom) info.cutL(14); auto& pv = *w.preview; bool done = pv.done; bool lines = done && pv.text && row.ext != L"svg";
    if (lines || (done && row.isDir)) {
        gfx.fill(r, th.dark ? th.bg : th.panel, 6); Rect b = r.inset(8, 6); float lh = lines ? std::round(cfg.monoSize * 1.36f) : 22.f; int c = (int)(lines ? pv.lines.size() : pv.items.size()); ui->clip(b); if (ui->hover(b)) w.prevTarget -= ui->in.wheel * lh * 4;
        for (int i = std::max(0, (int)(w.prevScroll / lh)), z = std::min(c, i + (int)(b.h / lh) + 2); i < z; i++) {
            Rect l{b.x, b.y + i * lh - w.prevScroll, b.w - 6, lh}; if (lines) { gfx.text({l.x, l.y, 100000, l.h}, pv.lines[i], F_MONO, th.text); continue; }
            auto& it = pv.items[i]; Rect ic = l.cutL(22); drawIcon(joinPath(row.path, it.name), it.ext, it.dir, {ic.x, ic.y + 3, 16, 16}); gfx.text(l, cfg.showExt || it.dir ? it.name : withoutExt(it.name), F_SMALL, th.text); }
        if (!c) gfx.text(b, lines ? tr(L"Fichier vide") : tr(L"Dossier vide"), F_SMALL, th.faint, A_CENTER);
        ui->unclip(); ui->scrollbar(uid(&w, 60), {r.r() - 9, r.y + 2, 8, r.h - 4}, c * lh, b.h, w.prevTarget, w.prevScroll); w.prevScroll = ui->smooth(w.prevScroll, w.prevTarget);
    } else if (!row.isDir) { if (auto* im = thumbFor(row.path, row.mtime, 768)) gfx.image(*im, r.inset(4)); else if (!done) {} else drawIcon(row.path, row.ext, false, {r.x + r.w / 2 - 32, r.y + r.h / 2 - 32, 64, 64}); }
    info.cutT(8); gfx.text(info.cutT(24), row.alias.empty() ? row.name : row.alias, F_BOLD, th.text); { Rect l = info.cutT(20); gfx.text(l, shortPath(row.dir, true), F_SMALL, th.faint); ui->tooltip(l, toUrl(row.dir)); }
    auto kv = [&](const wchar_t* k, const wstring& v) { if (v.empty()) return; Rect l = info.cutT(20); gfx.text(l.cutL(72), k, F_SMALL, th.faint); gfx.text(l, v, F_SMALL, th.text); };
    if (t.sel.size() > 1) kv(tr(L"Sélection"), plural(t.sel.size(), L"élément", L"éléments") + L", " + fmtSize(t.selBytes));
    if (row.mode) kv(tr(L"Droits"), modeText(row.mode) + (row.link ? tr(L" (lien)") : L""));
    if (row.sized) kv(tr(L"Taille"), fmtSize(row.size) + (row.isDir ? L"" : L" (" + fmtCount(row.size) + (english() ? L" B)" : L" o)"))); if (row.isDir && row.sized) kv(tr(L"Contient"), plural(row.files, L"fichier", L"fichiers")); kv(tr(L"Modifié"), fmtDate(row.mtime));
}

// ================================================================ superpositions
void closeOverlay(Win& w) { w.overlay = Overlay::None; ui->focus = 0; }
static void drawPaletteBox(Win& w, float W, float H) {
    static float lx, ly; auto& in = ui->in; gfx.fill({0, 0, W, H}, rgb(0, .25f)); if (w.palWait && w.palJob && w.palJob->done()) fillPalette(w);
    bool cmd = !w.pal.s.empty() && w.pal.s[0] == L'>', path = !cmd && w.palJob && !w.palDir.empty() && w.pal.s.size() > 1 && (w.pal.s[1] == L':' || w.pal.s[0] == L'\\' || w.pal.s[0] == L'%'); int n = (int)w.palItems.size(); const float rh = 32;
    float bw = std::min(800.f, W - 32), top = std::min(56.f, H * .08f), lh = std::min(n * rh + (n ? 10 : 0), std::max(rh + 10, std::min(H - top - 46 - 34 - 24, rh * 16 + 10))); Rect b{(W - bw) / 2, top, bw, 46 + lh + 34};
    if (in.pressed[0] && !b.has(in.mx, in.my)) { closeOverlay(w); ui->active = 1; return; }
    ui->sheet(b, th.line);
    // --- clavier
    auto toggleSec = [&](int s) { app.palClosed ^= 1 << s; float keep = w.palTarget; fillPalette(w); for (int i = 0; i < (int)w.palItems.size(); i++) if (w.palItems[i].sec == s) w.palSel = i; w.palTarget = keep; };
    auto expand = [&](int i) { if (i < 0 || i >= n) return; PalItem it = w.palItems[i]; if (it.sec >= 0) toggleSec(it.sec); else if (it.dir && !it.path.empty() && !isRemote(it.path)) palGo(w, it.path + (it.path.back() == L'\\' ? L"" : L"\\")); };
    int mv = in.key == VK_DOWN ? 1 : in.key == VK_UP && !in.mods ? -1 : in.key == VK_NEXT ? 10 : in.key == VK_PRIOR ? -10 : 0; if (mv) { in.key = 0; if (n) w.palSel = std::abs(mv) == 1 ? (w.palSel + mv + n) % n : std::clamp(w.palSel + mv, 0, n - 1); w.palReveal = true; }
    if (in.key == VK_TAB && !(in.mods & M_CTRL)) { bool up = in.mods & M_SHIFT; in.key = 0; if (up) palUp(w); else expand(w.palSel); return; }
    if (in.mods == M_ALT && (in.key == VK_LEFT || in.key == VK_RIGHT || in.key == VK_UP)) { int k = in.key; in.key = 0; if (k == VK_UP) palUp(w); else palStep(w, k == VK_LEFT ? -1 : 1); return; }
    int pick = -1; bool alt = false; if (in.key == VK_RETURN) { alt = in.mods & M_CTRL; if (n || (alt && path)) pick = w.palSel; in.key = 0; }
    // --- saisie
    Rect q = b.cutT(46).inset(10, 8); if (ui->button(uid(&w, 103), q.cutR(30), IC_CLOSE)) { closeOverlay(w); return; } q.cutR(8); gfx.fill({q.r() + 3, q.y + 6, 1, q.h - 12}, th.line); int act = 0;
    if (!cmd) { Rect u = q.cutR(30), fw = q.cutR(30), bk = q.cutR(30); if (ui->button(uid(&w, 106), u, IC_UP, {}, false, !w.pal.s.empty())) act = 3; if (ui->button(uid(&w, 105), fw, IC_FWD, {}, false, !w.palFwd.empty())) act = 2; if (ui->button(uid(&w, 104), bk, IC_BACK, {}, false, !w.palBack.empty())) act = 1; ui->tooltip(u, tr(L"Dossier parent (Alt+Haut)")); ui->tooltip(fw, tr(L"Suivant (Alt+Droite)")); ui->tooltip(bk, tr(L"Précédent (Alt+Gauche)")); }
    Rect ic = q.cutL(28); if (path) drawIcon(w.palDir, L"", true, {ic.x + 4, ic.y + (ic.h - 18) / 2, 18, 18}); else gfx.text(ic, cmd ? IC_CMD : IC_SEARCH, F_ICON, th.accent, A_CENTER);
    ui->focus = uid(&w, 101); int e = ui->edit(uid(&w, 101), q, w.pal, tr(L"Ouvrir ou développer un dossier, chercher un fichier, > pour une commande"), F_UI, false); ui->focus = uid(&w, 101);
    if (act) { if (act == 3) palUp(w); else palStep(w, act == 1 ? -1 : 1); return; } if (e & E_CHANGED) { fillPalette(w); w.palScroll = 0; return; } if (e & E_ESC) { closeOverlay(w); return; }
    // --- éléments
    gfx.fill({b.x, b.y, b.w, 1}, th.line); Rect foot = n ? Rect{b.x, b.b(), b.w, 0} : b.cutB(34); Rect l = b.inset(5); ui->clip(l); if (ui->hover(l)) w.palTarget -= in.wheel * rh * 3; bool moved = in.mx != lx || in.my != ly; lx = in.mx; ly = in.my;
    if (w.palReveal) { w.palReveal = false; float y = w.palSel * rh; if (w.palSel == 1 && w.palItems[0].sec >= 0) y = 0; if (y < w.palTarget) w.palTarget = y; if (w.palSel * rh + rh > w.palTarget + l.h) w.palTarget = w.palSel * rh + rh - l.h; }
    int tog = -1; for (int i = std::max(0, (int)(w.palScroll / rh)); i < n; i++) {
        auto& it = w.palItems[i]; Rect r{l.x, l.y + i * rh - w.palScroll, l.w - 8, rh}; if (r.y > l.b()) break; if (ui->hover(r)) { if (moved) w.palSel = i; if (in.pressed[0]) { ui->active = 1; if (it.sec >= 0) tog = i; else pick = i, alt = in.mods & M_CTRL; } if (in.pressed[2]) tog = i, ui->active = 1; }
        bool sel = i == w.palSel; if (sel) gfx.fill(r, th.sel, 5); else if (i + 1 < n && it.sec < 0) gfx.fill({r.x + 8, r.b() - 1, r.w - 16, 1}, fade(th.line, .45f)); Rect x = r.inset(10, 0);
        if (it.sec >= 0) { gfx.text(x.cutL(26), it.icon, F_ICON, th.dim); gfx.text(x.cutR(16), app.palClosed >> it.sec & 1 ? IC_RIGHT : IC_DOWN, F_ICON_S, th.dim, A_CENTER); gfx.text(x, it.title, F_BOLD, sel ? th.text : th.dim); continue; }
        float al = it.dim ? .5f : 1; if (w.pal.s.empty()) x.cutL(20); Rect ic = x.cutL(28); if (it.icon) gfx.text(ic, it.icon, F_ICON, sel ? th.text : th.dim); else drawIcon(it.path, it.dir ? L"" : extOf(it.title), it.dir, {ic.x, ic.y + (rh - 18) / 2, 18, 18}, al);
        if (!it.keys.empty()) x.cutR(ui->keycaps(x, it.keys, sel) + 10);
        wstring title = it.dir || cfg.showExt || it.icon ? it.title : withoutExt(it.title); float tw = matchText({x.x, x.y, it.sub.empty() ? x.w : std::max(60.f, x.w * .62f), x.h}, title, w.palTerms, F_UI, fade(th.text, al), true); x.cutL(tw + 6);
        if (!it.sub.empty() && x.w > 60) { gfx.text(x.cutL(16), IC_RIGHT, F_ICON_S, th.faint, A_CENTER); x.cutL(4); matchText(x, it.sub, w.palTerms, F_SMALL, sel ? th.dim : th.faint, false); }
    }
    ui->unclip(); if (n) { ui->scrollbar(uid(&w, 102), {b.r() - 11, l.y, 8, l.h}, n * rh, l.h, w.palTarget, w.palScroll); w.palScroll = ui->smooth(w.palScroll, w.palTarget); } if (w.palWait) ui->anim = true;
    if (tog >= 0) { expand(tog); return; }
    if (!n) gfx.text(foot, w.palWait ? tr(L"Lecture du dossier...") : path ? w.palJob->l.err ? tr(L"Dossier introuvable") : tr(L"Aucun élément") : tr(L"Aucun résultat"), F_SMALL, th.faint, A_CENTER);
    if (pick < 0) return; if (alt && path) { wstring d = w.palDir; if (w.palJob->done() && w.palJob->l.err) { toast(w, trf(L"Introuvable : {}", {d}), true); return; } closeOverlay(w); w.deferred.push_back([&w, d] { navigate(w.tab(), d); }); return; }
    if (pick >= n) return; PalItem it = w.palItems[pick]; if (it.sec >= 0) { toggleSec(it.sec); return; }
    closeOverlay(w); w.deferred.push_back([&w, it, alt] { if (alt && !it.path.empty()) { Tab& t = w.tab(); navigate(t, parentOf(it.path)); t.wantSelect = {leafOf(it.path)}; refresh(t); } else if (it.fn) it.fn(); });
}
// Vue et taille des éléments : un curseur continu, de la liste détaillée aux très grandes icônes.
static void drawZoomBox(Win& w, float W, float H) {
    auto& in = ui->in; bool alive = false; eachPanel(w.root.get(), [&](Panel& p) { alive |= &p.tab() == w.zoomTab; }); if (!alive) { closeOverlay(w); return; } Tab& t = *w.zoomTab;
    Rect b{std::max(4.f, w.menuX - 220), 0, 220, std::min(330.f, w.menuY - 8)}; b.y = w.menuY - 4 - b.h; if ((in.pressed[0] || in.pressed[1]) && !b.has(in.mx, in.my)) { closeOverlay(w); ui->active = 1; return; }
    if (in.key == VK_ESCAPE || in.key == VK_RETURN) { in.key = 0; closeOverlay(w); return; } float z = zoomOf(t);
    if (in.key == VK_UP || in.key == VK_DOWN) { setZoom(t, z + (in.key == VK_UP ? 10 : -10)); in.key = 0; } if (ui->hover(b) && in.wheel) setZoom(t, z + (in.wheel > 0 ? 1 : -1) * (z < 30 || (z <= 30 && in.wheel < 0) ? 10 : 5));
    ui->sheet(b, th.line); Rect x = b.inset(10, 14); Rect s = x.cutR(24); z = zoomOf(t); float k = s.h / 100; auto yOf = [&](float v) { return s.b() - v * k; };
    Rect tr{s.x + 9, s.y, 8, s.h}; u64 id = uid(&w, 501); if (ui->hover(s) && in.pressed[0] && !ui->active) ui->active = id; bool d = ui->dragging(id); if (ui->hover(s) || d) ui->cursor = IDC_HAND; if (d) { setZoom(t, (s.b() - in.my) / k); z = zoomOf(t); }
    gfx.fill(tr, mix(th.popup, th.text, .18f), 4); gfx.fill({tr.x, yOf(z), tr.w, s.b() - yOf(z)}, th.accent, 4); gfx.fill({tr.x - 5, yOf(z) - 9, 18, 18}, th.accent, 9);
    static const struct { float z; const wchar_t *ic, *n; } M[] = {{100, IC_PIC, ::tr(L"Très grandes icônes")}, {30, IC_GRID, ::tr(L"Petites icônes")}, {20, IC_COLUMNS, ::tr(L"Colonnes")}, {10, IC_ROWS, ::tr(L"Liste")}, {0, IC_LIST, ::tr(L"Détails")}}; int i = 0; x.cutR(4);
    for (auto& m : M) { Rect r{x.x, yOf(m.z) - 13, x.w, 26}; bool on = std::abs(z - m.z) < 2; if (on) gfx.fill(r, th.sel, 5); else if (ui->hover(r)) gfx.fill(r, th.hover, 5); Rect c = r.inset(6, 0); gfx.text(c.cutL(24), m.ic, F_ICON, on ? th.text : th.dim); gfx.text(c, m.n, F_UI, th.text); if (ui->clicked(uid(&w, 502, i++), r)) setZoom(t, m.z); }
    float cy = (yOf(100) + yOf(30)) / 2, cx = x.x + x.w / 2; if (b.h > 250) { for (int j = 0; j < 3; j++) { float a = 18.f + j * 12; gfx.stroke({cx - 34 + j * 14.f, cy + 26 - a - j * 8.f, a, a}, fade(th.dim, j == (z >= 75 ? 2 : z >= 50 ? 1 : z >= 30 ? 0 : 9) ? 1.f : .35f), 3, 2); } }
}
// Filtre par type : les types présents, du plus fréquent au plus rare, à cocher.
static void drawKindsBox(Win& w, float W, float H) {
    auto& in = ui->in; bool alive = false; eachPanel(w.root.get(), [&](Panel& p) { alive |= &p.tab() == w.zoomTab; }); if (!alive) { closeOverlay(w); return; } Tab& t = *w.zoomTab;
    struct Kind { wstring name; vector<wstring> exts; u64 n = 0; int score = 0; }; std::unordered_map<wstring, Kind> by; static const wstring DIR = tr(L"Dossier"); bool wait = t.viaIndex() && t.res && !t.res->tallied;
    auto add = [&](const wstring& name, const wstring& ext, u64 n) { auto& k = by[name]; k.n += n; if (std::find(k.exts.begin(), k.exts.end(), ext) == k.exts.end()) k.exts.push_back(ext); };
    if (t.res) { for (auto& [e, n] : t.res->exts) add(e == L"/" ? DIR : typeName(e), e, n); }
    else { wstring f = foldWide(t.query.s); for (size_t i = 0; i < t.base && i < t.list.items.size(); i++) { auto& it = t.list.items[i]; if (!isHidden(it) && (f.empty() || it.key.find(f) != wstring::npos)) add(it.dir ? DIR : typeName(it.ext), it.dir ? L"/" : it.ext, 1); } }
    for (auto& k : t.kinds) if (!by.count(k)) add(k, k == DIR ? wstring(L"/") : [&] { auto x = extsNamed(k); return x.empty() ? wstring() : x[0]; }(), 0);  // coché mais absent : il faut pouvoir le décocher
    wstring q = foldWide(w.kindQ.s); vector<Kind> v; for (auto& [name, k] : by) { k.name = name; std::sort(k.exts.begin(), k.exts.end()); if (!q.empty()) { int s = fuzzy(q, foldWide(name)); for (auto& e : k.exts) if (e.rfind(q, 0) == 0) s = s < 0 ? 1 : std::min(s, 1); if (s < 0 || (s >= 100 && q.size() < 2)) continue; k.score = s; } v.push_back(std::move(k)); }
    std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.score != b.score ? a.score < b.score : a.n != b.n ? a.n > b.n : a.name < b.name; });
    int n = (int)v.size(); const float rh = 28; bool some = !t.kinds.empty(); float bw = std::min(330.f, W - 8), list = std::clamp(n, 1, 14) * rh, bh = std::min(40 + list + 6 + (some ? 34 : 0), H - 8); Rect b{std::clamp(w.menuX, 4.f, std::max(4.f, W - bw - 4)), std::clamp(w.menuY, 4.f, std::max(4.f, H - bh - 4)), bw, bh};
    if ((in.pressed[0] || in.pressed[1]) && !b.has(in.mx, in.my)) { closeOverlay(w); ui->active = 1; return; }
    ui->sheet(b, th.line);
    Rect h = b.cutT(40).inset(8, 6); int e = ui->edit(uid(&w, 601), h, w.kindQ, wait ? tr(L"Comptage en cours...") : tr(L"Filtrer ") + plural(by.size(), L"type", L"types")); ui->focus = uid(&w, 601);
    if (e & E_ESC) { closeOverlay(w); return; } if (e & E_CHANGED) { w.kindSel = 0; w.kindTarget = 0; return; }
    if (some) { Rect f = b.cutB(34); gfx.fill({f.x + 1, f.y, f.w - 2, 1}, th.line); f = f.inset(8, 4); if (ui->button(uid(&w, 602), f.cutR(112), nullptr, tr(L"Tout afficher"))) { t.kinds.clear(); w.deferred.push_back([&t] { kindsChanged(t); }); } gfx.text(f.inset(6, 0), plural(t.kinds.size(), L"type coché", L"types cochés"), F_SMALL, th.dim); }
    Rect l = b.inset(5, 0); l.h -= 5; int mv = in.key == VK_DOWN ? 1 : in.key == VK_UP ? -1 : 0, pick = -1; w.kindSel = std::clamp(w.kindSel, 0, std::max(0, n - 1));
    if (mv && n) { w.kindSel = (w.kindSel + mv + n) % n; float y = w.kindSel * rh; w.kindTarget = std::clamp(w.kindTarget, y + rh - l.h, y); in.key = 0; } if (e & E_ENTER && n) pick = w.kindSel;
    static float lx, ly; bool moved = in.mx != lx || in.my != ly; lx = in.mx; ly = in.my; ui->clip(l); if (ui->hover(l)) w.kindTarget -= in.wheel * rh * 3; vector<wstring> terms; if (!q.empty()) terms = {q};
    if (!n) gfx.text({l.x, l.y, l.w, rh}, wait ? tr(L"Comptage en cours...") : tr(L"Aucun type ne correspond"), F_SMALL, th.faint, A_CENTER);
    for (int i = std::max(0, (int)(w.kindScroll / rh)); i < n; i++) {
        Rect r{l.x, l.y + i * rh - w.kindScroll, l.w, rh}; if (r.y > l.b()) break; auto& k = v[i]; if (ui->hover(r) && moved) w.kindSel = i; if (i == w.kindSel) gfx.fill(r, th.sel, 5); if (ui->clicked(uid(&w, 603, (int)hashStr(k.name)), r)) pick = i;
        Rect x = r.inset(8, 0), c = x.cutL(24); c = {c.x, c.y + (rh - 15) / 2, 15, 15}; bool on = t.kinds.count(k.name); if (on) gfx.fill(c, th.accent, 3), gfx.text(c, IC_CHECK, F_ICON_S, th.onAccent, A_CENTER); else gfx.stroke(c, i == w.kindSel ? th.dim : th.faint, 3);
        Rect ic = x.cutL(24); drawIcon(L"\\", k.exts[0], k.name == DIR, {ic.x, ic.y + (rh - 16) / 2, 16, 16}); if (n > 14) x.cutR(6); wstring cnt = fmtCount(k.n); gfx.text(x.cutR(gfx.width(cnt, F_SMALL) + 8), cnt, F_SMALL, i == w.kindSel ? th.text : th.faint, A_RIGHT);
        float nw = std::min(x.w, gfx.width(k.name, F_UI) + 10); matchText(x.cutL(nw), k.name, terms, F_UI, th.text, true);
        wstring ex; if (k.exts.size() < 12) for (auto& e : k.exts) if (wstring u = L"." + e; !e.empty() && e != L"/" && foldWide(k.name).find(e) == wstring::npos) ex += (ex.empty() ? L"" : L" ") + u; if (!ex.empty() && x.w > 30) gfx.text(x, ex, F_SMALL, i == w.kindSel ? th.dim : th.faint);
    }
    ui->unclip(); ui->scrollbar(uid(&w, 604), {l.r() - 5, l.y, 8, l.h}, n * rh, l.h, w.kindTarget, w.kindScroll); w.kindScroll = ui->smooth(w.kindScroll, w.kindTarget);
    if (pick >= 0 && pick < n) { if (!t.kinds.erase(v[pick].name)) t.kinds.insert(v[pick].name); w.deferred.push_back([&t] { kindsChanged(t); }); }
}
static void drawMenuBox(Win& w, float W, float H) {
    wstring f = foldWide(w.menuFilter.s); vector<int> vis; for (int i = 0; i < (int)w.menu.size(); i++) { auto& m = w.menu[i]; if (f.empty() ? true : !m.sep && foldWide(m.label).find(f) != wstring::npos) vis.push_back(i); }
    const bool filt = !w.menuFilter.s.empty(); float mw = 200, mh = filt ? 40.f : 10.f; for (auto& m : w.menu) if (!m.sep) mw = std::max(mw, gfx.width(m.label, F_UI) + ui->keycaps({}, m.keys, false, A_RIGHT, false) + 70); for (int i : vis) mh += w.menu[i].sep ? 9 : 28; mh += 5;  // le champ de filtre n'apparaît qu'à la première lettre tapée
    Rect b{std::clamp(w.menuX, 4.f, std::max(4.f, W - mw - 4)), w.menuY, mw, mh}; if (b.b() > H - 4) b.y = std::max(4.f, w.menuY - mh > 4 ? w.menuY - mh : H - mh - 4);
    auto& in = ui->in; if ((in.pressed[0] || in.pressed[1]) && !b.has(in.mx, in.my)) { closeOverlay(w); ui->active = 1; return; }
    ui->sheet(b, th.line);
    auto step = [&](int d) { if (vis.empty()) return; int at = (int)(std::find(vis.begin(), vis.end(), w.menuSel) - vis.begin()); if (at == (int)vis.size()) at = d > 0 ? -1 : 0; for (int k = 0; k < (int)vis.size(); k++) { at = (at + d + (int)vis.size()) % (int)vis.size(); if (!w.menu[vis[at]].sep && w.menu[vis[at]].enabled) break; } w.menuSel = vis[at]; };
    if (in.key == VK_DOWN) step(1), in.key = 0; if (in.key == VK_UP) step(-1), in.key = 0; int pick = -1; if (in.key == VK_RETURN) { pick = w.menuSel; in.key = 0; }
    if (!filt) { b.cutT(5); if (in.key == VK_ESCAPE) { in.key = 0; closeOverlay(w); return; } if (in.ch > 32 && !(in.mods & (M_CTRL | M_ALT))) { w.menuFilter.insert(wstring(1, in.ch)); in.ch = 0; f = foldWide(w.menuFilter.s); w.menuSel = -1; for (int i = 0; i < (int)w.menu.size() && w.menuSel < 0; i++) if (!w.menu[i].sep && w.menu[i].enabled && foldWide(w.menu[i].label).find(f) != wstring::npos) w.menuSel = i; return; } }
    Rect q = filt ? b.cutT(36).inset(8, 5) : Rect{}; int e = filt ? ui->edit(uid(&w, 201), q, w.menuFilter, tr(L"Filtrer les actions")) : 0; if (filt) ui->focus = uid(&w, 201); if (e & E_ESC) { closeOverlay(w); return; } if (e & E_CHANGED) { w.menuSel = -1; f = foldWide(w.menuFilter.s); for (int i = 0; i < (int)w.menu.size() && w.menuSel < 0; i++) if (!w.menu[i].sep && w.menu[i].enabled && foldWide(w.menu[i].label).find(f) != wstring::npos) w.menuSel = i; return; }
    static float lx, ly; bool moved = in.mx != lx || in.my != ly; lx = in.mx; ly = in.my;
    for (int i : vis) {
        auto& m = w.menu[i]; if (m.sep) { gfx.fill({b.x + 8, b.y + 4, b.w - 16, 1}, th.line); b.cutT(9); continue; } Rect r = b.cutT(28).inset(5, 0);
        if (ui->hover(r) && m.enabled) { if (moved) w.menuSel = i; if (in.released[0]) pick = i; } if (w.menuSel == i) gfx.fill(r, m.danger ? fade(th.danger, .3f) : th.sel, 4);
        Rect x = r.inset(8, 0); float a = m.enabled ? 1 : .4f; Rect ic = x.cutL(26); if (m.on) gfx.text(ic, IC_CHECK, F_ICON, th.accent); else if (m.icon) gfx.text(ic, m.icon, F_ICON, fade(m.danger ? th.danger : th.dim, a)); if (m.enabled) ui->keycaps(x, m.keys, w.menuSel == i); else gfx.text(x, wstring(m.keys).substr(0, m.keys.find(L'|')), F_SMALL, fade(th.faint, a), A_RIGHT); gfx.text(x, m.label, F_UI, fade(th.text, a));
    }
    if (pick >= 0 && pick < (int)w.menu.size()) { auto fn = w.menu[pick].fn; closeOverlay(w); if (fn) w.deferred.push_back(fn); }
}
static void drawBatch(Win& w, float W, float H) {
    gfx.fill({0, 0, W, H}, rgb(0, .38f)); Rect b{0, 0, std::min(760.f, W - 40), std::min(560.f, H - 40)}; b.x = (W - b.w) / 2; b.y = (H - b.h) / 2; gfx.fill(b, th.popup, 8); gfx.stroke(b, th.line, 8); b = b.inset(18, 14);
    gfx.text(b.cutT(30), tr(L"Renommer ") + plural(w.brPaths.size(), L"élément", L"éléments"), F_BOLD, th.text); b.cutT(4); bool ok; auto names = batchNames(w, ok); int ev = 0, changed = 0;
    auto field = [&](int id, Rect r, const wchar_t* label, TextEdit& t, const wchar_t* hint) { gfx.text(r.cutT(18), label, F_SMALL, th.dim); ev |= ui->edit(uid(&w, id), r.cutT(30), t, hint); };
    if (ui->in.key == VK_TAB) { int k = 0; for (int i = 0; i < 3; i++) if (ui->focus == uid(&w, 301 + i)) k = i; ui->focus = uid(&w, 301 + (k + (ui->in.mods & M_SHIFT ? 2 : 1)) % 3); ui->in.key = 0; }
    Rect f = b.cutT(50); float fw = (f.w - 20) / 3; field(301, f.cutL(fw), tr(L"Rechercher"), w.brFind, tr(L"texte à remplacer")); f.cutL(10); field(302, f.cutL(fw), tr(L"Remplacer par"), w.brRepl, tr(L"nouveau texte")); f.cutL(10); field(303, f, tr(L"Modèle"), w.brTpl, tr(L"{nom}"));
    gfx.text(b.cutT(28), tr(L"Modèle : {nom} nom actuel, {n} numéro, {n:3} numéro sur 3 chiffres, {date} date de modification"), F_SMALL, th.faint);
    Rect foot = b.cutB(40); gfx.fill(b, th.panel, 5); Rect l = b.inset(8, 4); ui->clip(l); if (ui->hover(l)) w.brTarget -= ui->in.wheel * 72; int n = (int)names.size();
    for (int i = 0; i < n; i++) { bool ch = leafOf(w.brPaths[i]) != names[i]; changed += ch; float y = l.y + i * 24 - w.brScroll; if (y + 24 < l.y || y > l.b()) continue; Rect r{l.x, y, l.w - 8, 24}; gfx.text(r.cutL(r.w / 2 - 14), leafOf(w.brPaths[i]), F_SMALL, th.dim); gfx.text(r.cutL(24), IC_RIGHT, F_ICON_S, th.faint, A_CENTER); gfx.text(r, names[i], F_SMALL, ch ? th.text : th.faint); }
    ui->unclip(); ui->scrollbar(uid(&w, 305), {b.r() - 9, b.y, 8, b.h}, n * 24.f, l.h, w.brTarget, w.brScroll); w.brScroll = ui->smooth(w.brScroll, w.brTarget); foot.cutT(10);
    bool go = ui->button(uid(&w, 306), foot.cutR(150), nullptr, tr(L"Renommer ") + std::to_wstring(changed), false, ok && changed, ok && changed); foot.cutR(8); if (ui->button(uid(&w, 307), foot.cutR(90), nullptr, tr(L"Annuler")) || ev & E_ESC || ui->key(VK_ESCAPE)) { closeOverlay(w); return; }
    if (!ok) gfx.text(foot, tr(L"Noms en double ou invalides"), F_SMALL, th.danger);
    if ((go || ev & E_ENTER) && ok && changed) w.deferred.push_back([&w] { applyBatchRename(w); });
}

// Comparaison de deux dossiers : les différences, et pour chacune le sens de la copie.
static void drawCompare(Win& w, float W, float H) {
    auto c = w.cmp; auto& in = ui->in; if (!c) { closeOverlay(w); return; }
    auto quit = [&] { c->stop = true; w.cmp.reset(); closeOverlay(w); };
    gfx.fill({0, 0, W, H}, rgb(0, .38f)); Rect b{0, 0, std::min(1000.f, W - 40), std::min(660.f, H - 40)}; b.x = (W - b.w) / 2; b.y = (H - b.h) / 2; gfx.fill(b, th.popup, 8); gfx.stroke(b, th.line, 8); b = b.inset(18, 14);
    gfx.text(b.cutT(30), tr(L"Comparer deux dossiers"), F_BOLD, th.text);
    { Rect h = b.cutT(46); const float hw = (h.w - 16) / 2; for (int k = 0; k < 2; k++) { Rect x{k ? h.r() - hw : h.x, h.y, hw, h.h}; wstring p = isRemote(c->root[k]) ? toUrl(c->root[k]) : c->root[k]; gfx.text(x.cutT(18), k ? tr(L"À droite") : tr(L"À gauche"), F_SMALL, th.dim); gfx.text(x.cutT(22), p, F_UI, th.text); ui->tooltip(x, p); } }
    Rect foot = b.cutB(40); b.cutB(8); foot.cutT(8);
    if (!c->done) {
        ui->anim = true; gfx.fill(b, th.panel, 5); gfx.text({b.x, b.y + b.h / 2 - 26, b.w, 24}, tr(L"Lecture des dossiers..."), F_UI, th.dim, A_CENTER); gfx.text({b.x, b.y + b.h / 2, b.w, 20}, plural(c->dirs, L"dossier lu", L"dossiers lus"), F_SMALL, th.faint, A_CENTER);
        if (ui->button(uid(&w, 801), foot.cutR(100), nullptr, tr(L"Annuler")) || ui->key(VK_ESCAPE)) quit();
        return;
    }
    auto& rows = c->rows; const int n = (int)rows.size(); const float rh = 30, iw = std::min(200.f, b.w * .22f), aw = 48;
    auto columns = [&](Rect r, Rect& L, Rect& A, Rect& Rt) { Rt = r.cutR(iw); A = r.cutR(aw); L = r.cutR(iw); return r; };
    { Rect L, A, Rt, r = b.cutT(24).inset(8, 0); r.cutR(10); r = columns(r, L, A, Rt); if (n) gfx.text(r.inset(32, 0), plural(n, L"différence", L"différences"), F_SMALL, th.dim); gfx.text(L.inset(6, 0), tr(L"Gauche"), F_SMALL, th.dim); gfx.text(Rt.inset(6, 0), tr(L"Droite"), F_SMALL, th.dim); }
    gfx.fill(b, th.panel, 5); Rect l = b.inset(6, 4);
    if (!n) gfx.text(l, c->errs.empty() ? wstring(c->rough ? tr(L"Aucune différence : mêmes fichiers, mêmes tailles.") : tr(L"Aucune différence : mêmes fichiers, mêmes tailles, mêmes dates.")) : c->errs[0], F_UI, c->errs.empty() ? th.dim : th.danger, A_CENTER);
    ui->clip(l); if (ui->hover(l)) c->target -= in.wheel * rh * 3; c->target = std::clamp(c->target, 0.f, std::max(0.f, n * rh - l.h));
    for (int i = std::max(0, (int)(c->scroll / rh)); i < n; i++) {
        Rect r{l.x, l.y + i * rh - c->scroll, l.w - 10, rh}; if (r.y > l.b()) break; auto& x = rows[i]; if (ui->hover(r)) gfx.fill(r, th.hover, 4);
        Rect L, A, Rt; r = columns(r, L, A, Rt).inset(8, 0); const int k0 = x.has[0] ? 0 : 1; const bool dir = x.dir[k0];
        Rect ic = r.cutL(24); drawIcon(L"\\", dir ? L"" : extOf(x.rel), dir, {ic.x, ic.y + (rh - 16) / 2, 16, 16}); ui->tooltip(r, prettyName(x.rel));
        const size_t s = x.rel.rfind(L'\\'); Rect nm = r; if (s != wstring::npos) nm.cutL(gfx.text(nm, prettyName(x.rel.substr(0, s + 1)), F_UI, th.faint)); gfx.text(nm, prettyName(x.rel.substr(s + 1)), F_UI, th.text);
        for (int k = 0; k < 2; k++) {
            Rect z = (k ? Rt : L).inset(6, 0); if (!x.has[k]) { gfx.text(z, tr(L"Absent"), F_SMALL, th.faint); continue; }
            const bool newer = x.has[1 - k] && !x.dir[0] && !x.dir[1] && x.mtime[k] > x.mtime[1 - k] + (c->rough ? 26 * 3600 : 2);
            gfx.text(z, x.dir[k] ? wstring(tr(L"Dossier")) : fmtSize(x.size[k]) + L"   " + fmtDate(x.mtime[k]), F_SMALL, newer ? th.text : th.dim);
        }
        Rect a{A.x + (A.w - 34) / 2, A.y + (rh - 24) / 2, 34, 24}; const bool clash = x.has[0] && x.has[1] && x.dir[0] != x.dir[1];
        if (ui->button(uid(&w, 802, i), a, x.way > 0 ? IC_FWD : x.way < 0 ? IC_BACK : nullptr, x.way ? L"" : L"–", x.way != 0, x.can != 0)) {
            const int seq[3] = {1, -1, 0}, from = x.way > 0 ? 0 : x.way < 0 ? 1 : 2;
            for (int m = 1; m <= 3; m++) if (int v = seq[(from + m) % 3]; !v || (v > 0 && x.can & 1) || (v < 0 && x.can & 2)) { x.way = v; break; }
        }
        ui->tooltip(a, clash ? tr(L"Un fichier d'un côté, un dossier de l'autre") : x.way > 0 ? tr(L"Copier vers la droite. Cliquez pour changer.") : x.way < 0 ? tr(L"Copier vers la gauche. Cliquez pour changer.") : x.has[0] && x.has[1] ? (c->rough ? tr(L"Tailles différentes, dates imprécises sur ce serveur. Cliquez pour choisir le sens.") : tr(L"Même date, tailles différentes. Cliquez pour choisir le sens.")) : tr(L"Ne rien copier. Cliquez pour changer."));
    }
    ui->unclip(); ui->scrollbar(uid(&w, 806), {b.r() - 9, b.y, 8, b.h}, n * rh, l.h, c->target, c->scroll); c->scroll = ui->smooth(c->scroll, c->target);
    int count[2]{}; u64 bytes[2]{}; for (auto& r : rows) if (r.way) { int k = r.way > 0 ? 0 : 1; count[k]++; if (!r.dir[k]) bytes[k] += r.size[k]; } const bool any = count[0] + count[1] > 0;
    bool go = ui->button(uid(&w, 803), foot.cutR(110), nullptr, tr(L"Copier"), false, any, any); foot.cutR(8);
    if (ui->button(uid(&w, 804), foot.cutR(90), nullptr, tr(L"Fermer")) || ui->key(VK_ESCAPE)) { quit(); return; }
    if (n) for (int k = 0; k < 2; k++) {
        Rect t = foot.cutL(40); foot.cutL(4); if (ui->button(uid(&w, 805, k), t, k ? IC_BACK : IC_FWD)) for (auto& r : rows) r.way = r.can & (k ? 2 : 1) ? (k ? -1 : 1) : 0;
        ui->tooltip(t, k ? tr(L"Tout copier vers la gauche") : tr(L"Tout copier vers la droite"));
    }
    foot.cutL(10); if (!c->errs.empty() && n) { wstring e = plural(c->errs.size(), L"dossier illisible", L"dossiers illisibles"), all; Rect er = foot.cutR(gfx.width(e, F_SMALL) + 16); gfx.text(er, e, F_SMALL, th.danger); for (auto& s : c->errs) all += (all.empty() ? L"" : L"\n") + s; ui->tooltip(er, all); }
    if (c->rough) { wstring s = tr(L"Comparé par la taille : dates imprécises sur ce serveur"); gfx.text(foot.cutR(gfx.width(s, F_SMALL) + 16), s, F_SMALL, th.faint); }
    wstring sum; for (int k = 0; k < 2; k++) if (count[k]) sum += (sum.empty() ? L"" : L"      ") + wstring(k ? L"← " : L"→ ") + plural(count[k], L"élément", L"éléments") + (bytes[k] ? L", " + fmtSize(bytes[k]) : L"");
    if (n) gfx.text(foot, any ? sum : wstring(tr(L"Rien à copier")), F_SMALL, th.dim);
    if ((go || ui->key(VK_RETURN)) && any) w.deferred.push_back([&w] { copyDifferences(w); w.cmp.reset(); closeOverlay(w); });
}

// ================================================================ fenêtre
static void drawCaption(Win& w, float W) {
    bool mx = IsZoomed(w.h); Rect r{W - CAPW, 0, CAPW, 34}; const wchar_t* ic[] = {IC_MIN, mx ? IC_RESTORE : IC_MAX, IC_CLOSE};
    for (int i = 0; i < 3; i++) {
        Rect b = r.cutL(46); bool h = ui->hover(b); if (h) gfx.fill(b, i == 2 ? rgb(0xC42B1C) : th.hover); gfx.text(b, ic[i], F_ICON_S, h && i == 2 ? rgb(0xFFFFFF) : th.dim, A_CENTER); if (i == 1) ui->maxBtn = b;
        if (i != 1 && ui->clicked(uid(&w, 2, i), b)) w.deferred.push_back([&w, i] { if (i == 0) ShowWindow(w.h, SW_MINIMIZE); else PostMessageW(w.h, WM_CLOSE, 0, 0); });
    }
}
void drawWindow(Win& w, float W, float H) {
    app.drag.over = nullptr; app.drag.zone = -1; app.carry.over = nullptr; app.carry.zone = -1; const bool carrying = app.carry.on && !app.carry.ole && app.carry.win == &w; if (carrying) ui->extDrag = true; Rect r{0, 0, W, H}; pumpAsks(w); bool over = w.overlay != Overlay::None; if (over) ui->nextTop = ui->topLayer = w.overlay == Overlay::Options && w.optPop >= 0 ? 2 : 1;
    if (w.overlay != w.lastOverlay) w.lastOverlay = w.overlay, w.overlayAt = nowMs();
    float sw = std::min(w.sideW, W * .5f), iw = std::min(w.inspW, W * .5f);
    if (w.sidebar) { Rect s = r.cutL(sw), g = r.cutL(EDGE - 2); if (splitter(uid(&w, 3), g, true)) w.sideW = std::clamp(ui->in.mx, 140.f, 460.f); drawSidebar(w, s); } else r.cutL(EDGE);
    r.cutR(EDGE); r.cutB(EDGE); if (float h = transfersHeight()) { drawTransfers(w, r.cutB(h)); r.cutB(EDGE); }
    bool ib = w.inspector && (cfg.inspector == 2 || (!cfg.inspector && r.w < 760));  // étroit : l'inspecteur passe en bas
    if (ib) { Rect s = r.cutB(std::min(w.inspH, H * .6f)), g = r.cutB(EDGE); if (splitter(uid(&w, 5), g, false)) w.inspH = std::clamp(H - ui->in.my, 120.f, H * .6f); drawInspector(w, s, true); }
    else if (w.inspector) { Rect s = r.cutR(iw), g = r.cutR(EDGE); if (splitter(uid(&w, 4), g, true)) w.inspW = std::clamp(W - ui->in.mx, 200.f, W * .6f); drawInspector(w, s, false); }
    drawNode(w, *w.root, r, W); drawCaption(w, W);
    if (over) {  // ouverture en fondu
        float a = cfg.anim ? (float)std::min(1.0, (nowMs() - w.overlayAt + 16) / 110) : 1; bool soft = a < 1 && gfx.on; if (a < 1) ui->anim = true; if (soft) gfx.pushAlpha(a); ui->layer = 1;
        switch (w.overlay) { case Overlay::Palette: drawPaletteBox(w, W, H); break; case Overlay::Menu: drawMenuBox(w, W, H); break; case Overlay::Options: drawOptions(w, W, H); break; case Overlay::Zoom: drawZoomBox(w, W, H); break; case Overlay::Kinds: drawKindsBox(w, W, H); break; case Overlay::Server: drawServer(w, W, H); break; case Overlay::Ask: drawAsk(w, W, H); break; case Overlay::Compare: drawCompare(w, W, H); break; default: drawBatch(w, W, H); }
        if (soft) gfx.popAlpha();
    }

    // onglet glissé : fantôme puis dépôt
    if (app.drag.on && app.drag.win == &w) {
        auto& d = app.drag; auto& in = ui->in;
        bool copy = in.mods & M_CTRL; ui->cursor = IDC_SIZEALL; bool stay = d.over == d.from && d.zone == 5 && !copy;
        // seul onglet de son panneau : le déplacer sur un côté ne laisserait rien, on l'y ouvre en double (comme Ctrl+D)
        bool twin = !copy && d.over == d.from && d.zone >= 0 && d.zone < 4 && d.from->tabs.size() == 1;
        if (d.idx < (int)d.from->tabs.size()) {  // l'onglet suit la souris
            Tab& t = *d.from->tabs[d.idx]; dragLabel(W, H, t.path, L"", true, tabTitle(t), copy ? tr(L"Copier l'onglet") : twin ? tr(L"Ouvrir aussi ici") : stay ? tr(L"Laisser ici") : tr(L"Déplacer (Ctrl pour copier)"), copy || twin);
        }
        if (in.released[0] || !in.down[0]) {
            d.on = false; copy |= twin; Panel *from = d.from, *to = d.over; int idx = d.idx, z = d.zone, at = d.at;
            if (to) w.deferred.push_back([=, &w] { if (z == 5) { if (from != to || copy) moveTab(w, from, idx, w, to, 4, (int)to->tabs.size(), copy); } else moveTab(w, from, idx, w, to, z, at, copy); });
            else w.deferred.push_back([=, &w] {  // hors de la fenêtre : autre fenêtre Filo, ou nouvelle fenêtre
                POINT c; GetCursorPos(&c); HWND t = GetAncestor(WindowFromPoint(c), GA_ROOT); if (t == w.h) return;  // lâché hors d'une cible : on annule
                RECT own; GetWindowRect(w.h, &own); bool inside = PtInRect(&own, c);
                for (auto& o : app.wins) if (o->h == t && o.get() != &w) { moveTab(w, from, idx, *o, o->focus, 4, (int)o->focus->tabs.size(), copy); invalidate(*o); return; }
                if (inside || (!copy && from->tabs.size() == 1 && w.root->panel)) return;
                std::unique_ptr<Tab> tab; if (copy) tab = cloneTab(*from->tabs[idx]); else { tab = std::move(from->tabs[idx]); from->tabs[idx] = newTab(L""); closeTab(w, *from, idx); } Win* n = createWindow(nullptr, std::move(tab)); SetWindowPos(n->h, nullptr, c.x - 160, c.y - 16, 0, 0, SWP_NOSIZE | SWP_NOZORDER); });
        }
    }
    // fichiers et dossiers glissés
    if (carrying) {
        auto& c = app.carry; auto& in = ui->in; ui->extDrag = false; DWORD k = (in.mods & M_CTRL ? MK_CONTROL : 0) | (in.mods & M_SHIFT ? MK_SHIFT : 0), e = c.zone < 0 && ui->dropOk ? dropEffect(c.files, ui->dropPath, k) : 0; if (!e) ui->dropOk = false;
        static const wchar_t* side[] = {tr(L"Ouvrir à gauche"), tr(L"Ouvrir à droite"), tr(L"Ouvrir en haut"), tr(L"Ouvrir en bas"), tr(L"Ouvrir dans un nouvel onglet"), tr(L"Ouvrir dans un nouvel onglet")};
        wstring title = c.files.size() == 1 ? showLeaf(c.files[0]) : plural(c.files.size(), c.dirs ? L"dossier" : L"élément", c.dirs ? L"dossiers" : L"éléments"); POINT s;
        dragLabel(W, H, c.files[0], c.dirs ? L"" : extOf(c.files[0]), c.dirs, title, c.zone >= 0 ? side[c.zone] : e ? (e == DROPEFFECT_MOVE ? tr(L"Déplacer vers ") : tr(L"Copier vers ")) + showLeaf(ui->dropPath) : c.dirs ? tr(L"Choisissez où l'ouvrir") : tr(L"Choisissez un dossier"), c.zone >= 0 || e);
        if (!isRemote(c.files[0]) && in.down[0] && GetKeyState(VK_LBUTTON) < 0 && GetCursorPos(&s) && GetAncestor(WindowFromPoint(s), GA_ROOT) != w.h) {  // sorti de la fenêtre : Windows prend le relais
            c.ole = true; ui->dropOk = false; auto ref = [](Color x) { return RGB((int)(x.r * 255 + .5f), (int)(x.g * 255 + .5f), (int)(x.b * 255 + .5f)); }; DragLook look{ref(th.popup), ref(th.text), ref(th.line)};
            w.deferred.push_back([&w, title, look] { auto f = app.carry.files; dragFiles(w.h, f, title, look); app.carry.on = app.carry.ole = false; w.ui.in.down[0] = false; ReleaseCapture(); });
        } else if (in.released[0] || !in.down[0]) {
            c.on = false; if (c.zone >= 0) w.deferred.push_back([&w, f = c.files, to = c.over, z = c.zone] { openDropped(w, to, z, f); }); else if (e) w.deferred.push_back([&w, f = c.files, d = ui->dropPath, k] { dropFiles(w, f, d, k); });
        }
    }
    // raccourcis globaux, seulement si aucun widget n'a consommé la touche
    auto& in = ui->in;
    if (in.key && !over) for (auto& c : commands) if (c.vk == in.key && c.mods == in.mods && c.vk) {
        bool plain = !(c.mods & (M_CTRL | M_ALT)) && !(c.vk >= VK_F1 && c.vk <= VK_F12); if (ui->focus && (c.listOnly || plain)) break;
        in.key = 0; auto fn = c.fn; w.deferred.push_back([&w, fn] { fn(w); }); break;
    }
    if (!w.toast.empty()) { double a = nowMs() - w.toastAt; if (a > 3600) w.toast.clear(); else { float o = (float)std::min(1.0, (3600 - a) / 300), bw = std::min(W - 40, gfx.width(w.toast, F_UI) + 32); Rect b{(W - bw) / 2, H - 78, bw, 36}; gfx.fill(b, fade(th.popup, o), 6); gfx.stroke(b, fade(w.toastErr ? th.danger : th.accent, o), 6); gfx.text(b.inset(12, 0), w.toast, F_UI, fade(th.text, o), A_CENTER); } }
    if (w.hud) { wchar_t b[160]; swprintf_s(b, L"image %.2f ms   index %s", w.frameMs, fmtCount(app.indexTotal).c_str()); Rect h{W - 270, H - 58, 260, 26}; gfx.fill(h, rgb(0, .75f), 4); gfx.text(h, b, F_MONO, rgb(0x7CFC9A), A_CENTER); }
}
