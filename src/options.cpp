// Filo - options : table des réglages, fichier options.txt et panneau de réglage.
#include "app.h"
#include <cmath>
#include <dwmapi.h>
#include <fstream>

Settings cfg;
static const Settings DEF;

static const vector<Scheme> BUILTIN = {
    {L"Craie", 0xFCFCFC, 0x1B1B1B}, {L"Lin", 0xFAF4E6, 0x3A3226}, {L"Ardoise", 0x34363B, 0xE8E8EA},
    {L"Nuit", 0x1A1A1A, 0xE4E4E4}, {L"Lagon", 0x0B2C35, 0xDCEAEC}, {L"Abysse", 0x0E1C3C, 0xDDE4F4}};
static const int NB = (int)BUILTIN.size();
static const u32 ACCENTS[] = {0x2E8BC9, 0xF2A626, 0x8B6CEF, 0x2FA572, 0xE0607E};
vector<Scheme> schemes() { auto v = BUILTIN; v.insert(v.end(), cfg.custom.begin(), cfg.custom.end()); return v; }
static bool isDark(const Scheme& s) { return luma(rgb(s.panel)) < .5f; }
static Scheme* customScheme() { int i = cfg.scheme - NB; return i >= 0 && i < (int)cfg.custom.size() ? &cfg.custom[i] : nullptr; }

// ================================================================ table
enum class OptK : u8 { Toggle, Step, Slide, Choice, Font, Scheme, Accent, Panel, Text, Network, Turbo };
struct Opt {
    OptK k; const char* key; const wchar_t *name, *desc;
    bool Settings::*b = nullptr; int Settings::*i = nullptr; wstring Settings::*s = nullptr;
    int lo = 0, hi = 0, step = 1; const wchar_t* unit = L""; vector<const wchar_t*> labels;
};
static Opt T(const char* key, const wchar_t* n, const wchar_t* d, bool Settings::*b) { return {.k = OptK::Toggle, .key = key, .name = n, .desc = d, .b = b}; }
static Opt N(OptK k, const char* key, const wchar_t* n, const wchar_t* d, int Settings::*i, int lo, int hi, int step = 1, const wchar_t* u = L"") { return {.k = k, .key = key, .name = n, .desc = d, .i = i, .lo = lo, .hi = hi, .step = step, .unit = u}; }
static Opt C(const char* key, const wchar_t* n, const wchar_t* d, int Settings::*i, vector<const wchar_t*> l) { int hi = (int)l.size() - 1; return {.k = OptK::Choice, .key = key, .name = n, .desc = d, .i = i, .lo = 0, .hi = hi, .labels = std::move(l)}; }
static Opt F(const char* key, const wchar_t* n, const wchar_t* d, wstring Settings::*s) { return {.k = OptK::Font, .key = key, .name = n, .desc = d, .s = s}; }

static const vector<Opt> OPTS = {
    F("police", L"Police", L"Police utilisée dans toute l'interface.", &Settings::font),
    N(OptK::Step, "taille", L"Taille de l'interface", L"Agrandit ou réduit toute l'interface.", &Settings::zoom, 70, 200, 5, L" %"),
    F("police-apercu", L"Police de l'inspecteur", L"Utilisée pour l'aperçu des fichiers texte.", &Settings::mono),
    N(OptK::Step, "taille-apercu", L"Taille dans l'inspecteur", L"Taille du texte dans l'aperçu.", &Settings::monoSize, 8, 24),
    N(OptK::Slide, "espacement", L"Espacement", L"Hauteur des lignes dans les listes.", &Settings::row, 20, 44, 1, L" px"),
    T("animations", L"Animations", L"Défilement et ouverture des menus progressifs.", &Settings::anim),
    T("coins-arrondis", L"Coins arrondis", L"Arrondit les boutons, les sélections et les fenêtres.", &Settings::round),
    T("theme-windows", L"Suivre le thème de Windows", L"Passe du clair au sombre en même temps que Windows.", &Settings::system),
    N(OptK::Scheme, "theme", L"Thème de couleurs", L"Couleurs de toute l'interface. Dupliquez un thème pour le modifier.", &Settings::scheme, 0, 999),
    {.k = OptK::Panel, .key = "", .name = L"Couleur de fond", .desc = L"Du thème personnel. Les autres teintes en découlent."},
    {.k = OptK::Text, .key = "", .name = L"Couleur du texte", .desc = L"Du thème personnel."},
    N(OptK::Accent, "accent", L"Couleur d'accent", L"Sélection, boutons actifs, panneau actif.", &Settings::accent, 0, 0xFFFFFF),
    T("lignes-alternees", L"Lignes alternées", L"Teinte une ligne sur deux pour mieux les suivre.", &Settings::zebra),
    N(OptK::Slide, "panneau-inactif", L"Opacité des panneaux inactifs", L"Atténue les autres panneaux pour faire ressortir le panneau actif.", &Settings::inactive, 30, 100, 5, L" %"),
    T("extensions", L"Afficher les extensions", L"Montre « .pdf », « .xlsx »... à la fin des noms.", &Settings::showExt),
    T("chemins-courts", L"Raccourcir les chemins", L"Commence les chemins au premier dossier connu : Bureau, Documents...", &Settings::shortPaths),
    T("dates-relatives", L"Dates relatives", L"Affiche « Aujourd'hui » et « Hier ». La date complète apparaît au survol.", &Settings::nearDates),
    T("fichiers-caches", L"Afficher les fichiers cachés", L"Aussi avec Ctrl+H.", &Settings::showHidden),
    T("fichiers-systeme", L"Afficher les fichiers système", L"Fichiers protégés que Windows masque toujours.", &Settings::showSystem),
    T("recents-en-tete", L"Récents en tête", L"Signale ce que vous avez ouvert récemment et le place en premier.", &Settings::recentFirst),
    C("taille-dossiers", L"Taille des dossiers", L"Fournie par l'index, sans calcul supplémentaire.", &Settings::folderSize, {L"Toujours", L"Disques locaux", L"Jamais"}),
    T("agir-appui", L"Agir dès l'appui", L"Les boutons répondent quand on appuie, sans attendre le relâchement.", &Settings::onPress),
    T("clic-simple", L"Ouvrir d'un seul clic", L"Un clic ouvre l'élément. Ctrl ou Maj pour sélectionner.", &Settings::oneClick),
    T("defilement-inverse", L"Inverser le défilement", L"Inverse le sens de la molette.", &Settings::reverse),
    C("touche-lettre", L"Taper une lettre", L"Effet d'une lettre tapée dans une liste.", &Settings::charKey, {L"Aller au nom", L"Filtrer", L"Ne rien faire"}),
    C("inspecteur", L"Place de l'inspecteur", L"Automatique : en bas quand la fenêtre est étroite.", &Settings::inspector, {L"Automatique", L"À droite", L"En bas"}),
    C("demarrage", L"Au démarrage", L"Ce que Filo affiche à l'ouverture.", &Settings::startup, {L"Dernière session", L"Accueil", L"Le dossier actuel", L"La disposition actuelle"}),
    C("nouvel-onglet", L"Nouvel onglet", L"Ce qu'affiche un nouvel onglet.", &Settings::newTab, {L"Accueil", L"Dossier actuel"}),
    T("nouvelles-versions", L"Signaler les nouvelles versions", L"Consulte GitHub une fois par jour au plus.", &Settings::updates),
    {.k = OptK::Network, .key = "", .name = L"Indexer les lecteurs réseau", .desc = L"La recherche porte aussi sur les partages qui ont une lettre."},
    {.k = OptK::Turbo, .key = "", .name = L"Indexation turbo", .desc = L"Relit tout de suite la table NTFS. Windows demandera une autorisation administrateur."},
};
static constexpr int VOL = 1000;  // lignes d'état de l'index, après les options : VOL + rang du disque

// État d'un disque dans l'index, en une phrase.
static wstring volumeState(const VolStatus& s) {
    if (s.net && s.state != VolState::Ready) return s.offline ? tr(L"Serveur injoignable, nouvel essai toutes les 30 secondes") : s.scanning ? trf(L"Premier scan en cours, {} éléments trouvés", {fmtCount(s.progress)}) : wstring(tr(L"En attente du scan"));
    if (s.net) return trf(L"{} éléments", {fmtCount(s.count)}) + tr(s.offline ? L", serveur injoignable : la recherche utilise le dernier état connu" : s.scanning ? L", vérification en cours" : s.live ? L", suivi en direct" : L", relu toutes les 30 minutes");
    if (s.state != VolState::Ready) return trf(L"Premier scan en cours, {} éléments trouvés", {fmtCount(s.progress)});
    wchar_t ms[64]; if (s.buildMs < 1000) swprintf_s(ms, L"%.0f ms", s.buildMs); else { swprintf_s(ms, L"%.1f s", s.buildMs / 1000); if (!english()) for (auto& c : ms) if (c == L'.') c = L','; }
    return trf(s.fromCache ? L"{} éléments, rechargés en {}" : L"{} éléments, indexés en {}", {fmtCount(s.count), ms}) + (s.live ? tr(L", suivi en direct") : L"");
}

// ================================================================ application des réglages
float winScale(HWND h) { return GetDpiForWindow(h) / 96.f * cfg.zoom / 100; }
static bool windowsDark() { DWORD v = 1, n = sizeof v; RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &n); return !v; }
void applySettings() {
    static Settings last; static bool first = true; auto all = schemes(); int n = (int)all.size();
    for (auto& o : OPTS) if (o.i) cfg.*o.i = std::clamp(cfg.*o.i, o.lo, o.hi);
    if (cfg.light < 0 || cfg.light >= n || isDark(all[cfg.light])) cfg.light = DEF.light;
    if (cfg.dark < 0 || cfg.dark >= n || !isDark(all[cfg.dark])) cfg.dark = DEF.dark;
    if (cfg.scheme >= n) cfg.scheme = cfg.dark;
    if (cfg.system) cfg.scheme = windowsDark() ? cfg.dark : cfg.light;
    (isDark(all[cfg.scheme]) ? cfg.dark : cfg.light) = cfg.scheme;
    th = makeTheme(all[cfg.scheme].panel, all[cfg.scheme].text, cfg.accent); gfx.round = cfg.round; UI::animate = cfg.anim; UI::onPress = cfg.onPress;
    if (first || last.font != cfg.font || last.mono != cfg.mono || last.monoSize != cfg.monoSize) gfx.setFonts(cfg.font, cfg.mono, (float)cfg.monoSize);
    for (auto& w : app.wins) {
        w->scale = winScale(w->h); BOOL d = th.dark; DwmSetWindowAttribute(w->h, 20 /*IMMERSIVE_DARK_MODE*/, &d, sizeof d);
        int c = cfg.round ? 0 : 1; DwmSetWindowAttribute(w->h, 33 /*WINDOW_CORNER_PREFERENCE*/, &c, sizeof c);
    }
    if (!first && (last.showHidden != cfg.showHidden || last.showSystem != cfg.showSystem || last.recentFirst != cfg.recentFirst || last.folderSize != cfg.folderSize)) { rebuildAll(); for (auto& w : app.wins) eachPanel(w->root.get(), [](Panel& p) { for (auto& t : p.tabs) if (t->flat) runSearch(*t, false); }); }
    last = cfg; first = false; invalidateAll();
}

// ================================================================ fichier
static wstring optionsFile() { return appDataDir(false) + L"\\options.txt"; }
void saveSettings() {
    string o = "# " + toUtf8(tr(L"Options de Filo. Les modifications faites ici sont lues au prochain lancement.")) + "\r\n"; char b[64];
    for (auto& t : OPTS) if (*t.key) {
        o += "\r\n# " + toUtf8(tr(t.name)) + (english() ? ": " : " : ") + toUtf8(tr(t.desc));
        for (size_t i = 0; i < t.labels.size(); i++) o += (i ? ", " : " ") + std::to_string(i) + " = " + toUtf8(tr(t.labels[i]));
        if (t.k == OptK::Step || t.k == OptK::Slide) o += toUtf8(trf(L" De {} à {}.", {std::to_wstring(t.lo), std::to_wstring(t.hi)}));
        if (t.k == OptK::Scheme) { auto all = schemes(); for (size_t i = 0; i < all.size(); i++) o += (i ? ", " : " ") + std::to_string(i) + " = " + toUtf8(tr(all[i].name.c_str())); }
        o += "\r\n" + string(t.key) + " = ";
        if (t.b) o += cfg.*t.b ? "oui" : "non"; else if (t.s) o += toUtf8(cfg.*t.s); else if (t.k == OptK::Accent) sprintf_s(b, "%06X", cfg.accent), o += b; else o += std::to_string(cfg.*t.i);
        o += "\r\n";
    }
    o += "\r\n# " + toUtf8(tr(L"Thèmes personnels : nom, fond, texte")) + "\r\n"; for (auto& c : cfg.custom) { sprintf_s(b, ", %06X, %06X\r\n", c.panel, c.text); o += "theme-perso = " + toUtf8(c.name) + b; }
    o += "\r\nversion = 2\r\ntheme-clair = " + std::to_string(cfg.light) + "\r\ntheme-sombre = " + std::to_string(cfg.dark) + "\r\ndossier-demarrage = " + toUtf8(cfg.startPath) + "\r\n";
    wstring f = optionsFile(), tmp = f + L".tmp"; bool ok; { Handle h(CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr)); DWORD n = 0; ok = h && WriteFile(h.h, o.data(), (DWORD)o.size(), &n, nullptr) && n == o.size(); }
    if (ok) MoveFileExW(tmp.c_str(), f.c_str(), MOVEFILE_REPLACE_EXISTING);
}
void loadSettings() {
    std::ifstream in(optionsFile().c_str(), std::ios::binary); string l;
    auto trim = [](const string& s) { size_t a = s.find_first_not_of(" \t\r\xEF\xBB\xBF"), b = s.find_last_not_of(" \t\r"); return a == string::npos ? string() : s.substr(a, b - a + 1); };
    auto num = [](const string& s, int base = 10) { return (int)strtol(s.c_str(), nullptr, base); };
    int version = in ? 1 : 2;
    while (std::getline(in, l)) {
        l = trim(l); size_t e = l.find('='); if (l.empty() || l[0] == '#' || e == string::npos) continue; string k = trim(l.substr(0, e)), v = trim(l.substr(e + 1));
        for (auto& t : OPTS) if (*t.key && k == t.key) { if (t.b) cfg.*t.b = v == "oui" || v == "1"; else if (t.s) { if (!v.empty()) cfg.*t.s = toWide(v); } else cfg.*t.i = num(v, t.k == OptK::Accent ? 16 : 10); }
        if (k == "version") version = num(v); else if (k == "theme-clair") cfg.light = num(v); else if (k == "theme-sombre") cfg.dark = num(v); else if (k == "dossier-demarrage") cfg.startPath = toWide(v);
        else if (k == "theme-perso") { size_t b = v.rfind(','), a = b == string::npos || !b ? b : v.rfind(',', b - 1); if (a != string::npos && b != string::npos) cfg.custom.push_back({toWide(trim(v.substr(0, a))), (u32)num(trim(v.substr(a + 1, b - a - 1)), 16) & 0xFFFFFF, (u32)num(trim(v.substr(b + 1)), 16) & 0xFFFFFF}); }
    }
    if (version < 2 && cfg.row == 26) cfg.row = DEF.row;  // l'ancien espacement d'origine, écrit d'office dans le fichier
}

// ================================================================ panneau
static constexpr float ROWH = 50;
void openOptions(Win& w, const wstring& find) { w.opt.set(find); w.optPop = -1; w.optSel = 0; w.optScroll = w.optTarget = 0; w.overlay = Overlay::Options; w.ui.focus = uid(&w, 401); }
static void changed(Win& w) { w.optDirty = true; w.deferred.push_back([] { applySettings(); }); }  // après l'image : l'échelle ou les polices peuvent changer
static bool isDefault(const Opt& o) { return o.b ? cfg.*o.b == DEF.*o.b : o.s ? cfg.*o.s == DEF.*o.s : o.i ? cfg.*o.i == DEF.*o.i : true; }
static void pickScheme(int i) { cfg.scheme = i; bool d = isDark(schemes()[i]); (d ? cfg.dark : cfg.light) = i; if (cfg.system && d != windowsDark()) cfg.system = false; }
static void setChoice(Win& w, const Opt& o, int v) {
    cfg.*o.i = v;
    if (o.i == &Settings::startup) { if (v == 2) cfg.startPath = w.tab().path; if (v == 3) w.deferred.push_back([&w] { saveLayout(); toast(w, tr(L"Disposition actuelle enregistrée pour le démarrage")); }); }
    changed(w);
}
static void reset(Win& w, const Opt& o) { if (o.b) cfg.*o.b = DEF.*o.b; else if (o.s) cfg.*o.s = DEF.*o.s; else if (o.k == OptK::Scheme) pickScheme(DEF.scheme); else cfg.*o.i = DEF.*o.i; changed(w); }
static void bump(Win& w, const Opt& o, int d) {
    switch (o.k) {
    case OptK::Toggle: cfg.*o.b = d > 0; break;
    case OptK::Step: case OptK::Slide: cfg.*o.i = std::clamp(cfg.*o.i + d * o.step, o.lo, o.hi); break;
    case OptK::Choice: if (o.i == &Settings::startup) return; setChoice(w, o, (cfg.*o.i + d + o.hi + 1) % (o.hi + 1)); return;
    case OptK::Scheme: { int c = (int)schemes().size(); pickScheme((cfg.scheme + d + c) % c); } break;
    default: return;
    }
    changed(w);
}
static wstring valueName(const Opt& o) {
    if (o.k == OptK::Font) return cfg.*o.s;
    if (o.k == OptK::Scheme) return tr(schemes()[cfg.scheme].name.c_str());
    if (o.i == &Settings::startup && cfg.startup == 2) return cfg.startPath.empty() ? tr(L"Accueil") : leafOf(cfg.startPath);
    if (o.i == &Settings::startup && cfg.startup == 3) return tr(L"Disposition enregistrée");
    return tr(o.labels[cfg.*o.i]);
}
// pastille de couleur + code hexadécimal
static void colorField(Win& w, Rect c, int slot, u32 val, const std::function<void(u32)>& set) {
    u64 id = uid(&w, 410 + slot); TextEdit& t = w.optHex[slot]; wchar_t b[8]; swprintf_s(b, L"%06X", val & 0xFFFFFF); if (ui->focus != id) t.set(b);
    Rect f = c.cutR(84); Rect sw{f.x - 30, f.y + 3, 22, 22}; gfx.fill(sw, rgb(val), 11); gfx.stroke(sw, th.faint, 11);
    int e = ui->edit(id, f, t, english() ? L"RRGGBB" : L"RRVVBB"); if (e & (E_ENTER | E_ESC)) ui->focus = uid(&w, 401);
    if (e & E_CHANGED) { const wchar_t* s = t.s.c_str(); if (*s == L'#') s++; wchar_t* end; u32 v = (u32)wcstoul(s, &end, 16); if (wcslen(s) == 6 && !*end) set(v); }
}
static void drawPopup(Win& w, const Opt& o, float H) {
    static vector<wstring> fonts; static float lx, ly; auto& in = ui->in; bool font = o.k == OptK::Font, sch = o.k == OptK::Scheme; if (font && fonts.empty()) fonts = gfx.families();
    auto sc = schemes(); vector<std::pair<int, wstring>> v; int cur = font ? -1 : cfg.*o.i; wstring q = foldWide(w.optPopQ.s);
    if (font) { for (int i = 0; i < (int)fonts.size(); i++) if (q.empty() || foldWide(fonts[i]).find(q) != wstring::npos) { if (fonts[i] == cfg.*o.s) cur = i; v.push_back({i, fonts[i]}); } }
    else if (sch) { for (int i = 0; i < (int)sc.size(); i++) v.push_back({i, tr(sc[i].name.c_str())}); }
    else for (int i = 0; i < (int)o.labels.size(); i++) v.push_back({i, tr(o.labels[i])});
    int n = (int)v.size(); const float rh = 30; float gap = sch && n > NB ? 7.f : 0, list = std::min(n, font ? 9 : 12) * rh + gap, h = list + 10 + (font ? 38 : 0), wd = std::max(w.optPopAt.w, sch ? 230.f : 200.f);
    Rect b{w.optPopAt.r() - wd, w.optPopAt.b() + 4, wd, h}; if (b.b() > H - 6) b.y = std::max(6.f, w.optPopAt.y - 4 - h);
    auto close = [&] { w.optPop = -1; ui->focus = uid(&w, 401); }; if ((in.pressed[0] || in.pressed[1]) && !b.has(in.mx, in.my)) { close(); ui->active = 1; return; }
    ui->sheet(b, th.line); Rect l = b.inset(5); bool enter = false;
    if (font) {
        Rect s = l.cutT(38).inset(3, 4); ui->focus = uid(&w, 402); int e = ui->edit(uid(&w, 402), s, w.optPopQ, tr(L"Chercher une police")); ui->focus = uid(&w, 402); enter = e & E_ENTER;
        if (e & E_CHANGED) { w.optPopSel = 0; w.optPopTarget = 0; return; } if (e & E_ESC) { close(); return; }
    } else ui->focus = ui->seen = uid(&w, 403);
    if (in.key == VK_ESCAPE) { in.key = 0; close(); return; }
    int mv = in.key == VK_DOWN ? 1 : in.key == VK_UP ? -1 : 0, pick = -1; if (mv && n) { w.optPopSel = (w.optPopSel + mv + n) % n; in.key = 0; w.optReveal = true; }
    if (in.key == VK_RETURN) enter = true, in.key = 0; if (enter && w.optPopSel < n) pick = w.optPopSel;
    if (w.optReveal && n) { float y = w.optPopSel * rh; w.optPopTarget = std::clamp(w.optPopTarget, y + rh + gap - l.h, y); w.optReveal = false; }
    ui->clip(l); if (ui->hover(l)) w.optPopTarget -= in.wheel * rh * 3; bool moved = in.mx != lx || in.my != ly; lx = in.mx; ly = in.my; float y = l.y - w.optPopScroll; int dup = -1, del = -1;
    for (int i = 0; i < n; i++) {
        if (sch && i == NB) { gfx.fill({l.x + 4, y + 3, l.w - 8, 1}, th.line); y += gap; }
        Rect r{l.x, y, l.w, rh}; y += rh; if (r.b() < l.y || r.y > l.b()) continue; if (ui->hover(r) && moved) w.optPopSel = i; bool sel = i == w.optPopSel; if (sel) gfx.fill(r, th.sel, 5);
        Rect x = r.inset(6, 0); Rect ck = x.cutL(22); if (v[i].first == cur) gfx.text(ck, IC_CHECK, F_ICON_S, th.text, A_CENTER);
        if (sch) {
            Rect c = x.cutL(24); gfx.fill({c.x, c.y + 8, 14, 14}, rgb(sc[i].panel), 7); gfx.stroke({c.x, c.y + 8, 14, 14}, th.faint, 7);
            if (sel) {
                Rect a = x.cutR(26).inset(0, 3); if (ui->button(uid(&w, 420, i), a, IC_COPY)) dup = i; ui->tooltip(a, tr(L"Dupliquer pour le modifier"));
                if (i >= NB) { Rect d = x.cutR(26).inset(0, 3); if (ui->button(uid(&w, 421, i), d, IC_DELETE)) del = i; ui->tooltip(d, tr(L"Supprimer ce thème")); }
            }
        }
        gfx.text(x, v[i].second, F_UI, th.text); if (dup < 0 && del < 0 && ui->clicked(uid(&w, 422, i), r)) pick = i;
    }
    ui->unclip(); ui->scrollbar(uid(&w, 404), {l.r() - 7, l.y, 8, l.h}, n * rh + gap, l.h, w.optPopTarget, w.optPopScroll); w.optPopScroll = ui->smooth(w.optPopScroll, w.optPopTarget);
    if (dup >= 0) { Scheme s = sc[dup]; s.name = tr(L"Perso ") + std::to_wstring(cfg.custom.size() + 1); cfg.custom.push_back(s); pickScheme((int)sc.size()); changed(w); close(); return; }
    if (del >= 0) { cfg.custom.erase(cfg.custom.begin() + (del - NB)); for (int* s : {&cfg.scheme, &cfg.dark, &cfg.light}) if (*s == del) *s = s == &cfg.light ? 0 : 3; else if (*s > del) --*s; w.optPopSel = 0; changed(w); return; }
    if (pick >= 0) { int id = v[pick].first; if (font) cfg.*o.s = fonts[id], changed(w); else if (sch) pickScheme(id), changed(w); else setChoice(w, o, id); close(); }
}

void drawOptions(Win& w, float W, float H) {
    static float lx, ly; auto& in = ui->in; bool pop = w.optPop >= 0; gfx.fill({0, 0, W, H}, rgb(0, .25f)); wstring f = foldWide(w.opt.s); vector<int> vis;
    for (int i = 0; i < (int)OPTS.size(); i++) { auto& o = OPTS[i]; if ((o.k == OptK::Panel || o.k == OptK::Text) && !customScheme()) continue; if (f.empty() || foldWide(tr(o.name)).find(f) != wstring::npos || foldWide(tr(o.desc)).find(f) != wstring::npos) vis.push_back(i); }
    auto vols = app.engine.status(); auto volName = [&](wchar_t l) { for (auto& d : app.drives) if (towupper(d.path[0]) == towupper(l)) return trf(L"Index de {}", {d.label}); return trf(L"Index de {}", {wstring(1, l) + L":"}); };
    for (int i = 0; i < (int)vols.size(); i++) if (f.empty() || foldWide(volName(vols[i].letter)).find(f) != wstring::npos) vis.push_back(VOL + i);
    int n = (int)vis.size(); w.optSel = std::clamp(w.optSel, 0, std::max(0, n - 1));
    float bh = std::min({H - 40, 620.f, 46 + 34 + std::max(1, n) * ROWH + 8}); Rect b{0, std::min(56.f, (H - bh) / 2), std::min(780.f, W - 32), bh}; b.x = (W - b.w) / 2; const Rect box = b;
    auto quit = [&] { if (w.optDirty) { w.optDirty = false; w.deferred.push_back([] { saveSettings(); }); } closeOverlay(w); };
    if (!pop && in.pressed[0] && !b.has(in.mx, in.my)) { quit(); ui->active = 1; return; }
    ui->sheet(b, th.line);
    u64 qid = uid(&w, 401); bool hex = false, use = false; for (int k = 0; k < 3; k++) hex |= ui->focus == uid(&w, 410 + k);
    if (!pop && !hex) {
        int mv = in.key == VK_DOWN ? 1 : in.key == VK_UP ? -1 : in.key == VK_NEXT ? 6 : in.key == VK_PRIOR ? -6 : 0;
        if (mv && n) { w.optSel = std::abs(mv) == 1 ? (w.optSel + mv + n) % n : std::clamp(w.optSel + mv, 0, n - 1); w.optReveal = true; in.key = 0; }
        if (n && vis[w.optSel] < VOL && (in.key == VK_LEFT || in.key == VK_RIGHT) && !in.mods) { bump(w, OPTS[vis[w.optSel]], in.key == VK_RIGHT ? 1 : -1); in.key = 0; }
        if (in.key == VK_RETURN) use = true, in.key = 0;
    }
    // --- en-tête : recherche
    Rect q = b.cutT(46).inset(10, 8); if (ui->button(uid(&w, 405), q.cutR(30), IC_CLOSE)) { quit(); return; } q.cutR(6);
    Rect fb = q.cutR(30); if (ui->button(uid(&w, 406), fb, IC_DOC)) { w.optDirty = false; w.deferred.push_back([&w] { saveSettings(); openPath(w.h, optionsFile()); }); } ui->tooltip(fb, tr(L"Ouvrir le fichier des options"));
    gfx.text(q.cutL(28), IC_SEARCH, F_ICON, th.dim, A_CENTER); if (!pop && !hex) ui->focus = qid;
    int e = ui->edit(qid, q, w.opt, tr(L"Chercher une option"), F_UI, false); if (e & E_CHANGED) { w.optSel = 0; w.optTarget = 0; } if (e & E_ESC) { quit(); return; }
    gfx.fill({b.x, b.y, b.w, 1}, th.line); Rect foot = b.cutB(34); gfx.fill({foot.x, foot.y, foot.w, 1}, th.line);
    keyHints(foot, {{L"↑|↓", L"naviguer"}, {L"←|→", L"régler"}, {L"Entrée", L"changer"}, {L"Échap", L"fermer"}});
    // --- lignes
    Rect l = b.inset(6, 4); ui->clip(l); if (ui->hover(l)) w.optTarget -= in.wheel * ROWH * 2; bool moved = in.mx != lx || in.my != ly; if (!pop) lx = in.mx, ly = in.my;
    if (w.optReveal && !pop) { float y = w.optSel * ROWH; w.optTarget = std::clamp(w.optTarget, y + ROWH - l.h, y); w.optReveal = false; }
    if (!n) gfx.text(l, tr(L"Aucune option ne correspond"), F_UI, th.faint, A_CENTER);
    for (int i = std::max(0, (int)(w.optScroll / ROWH)); i < n; i++) {
        Rect r{l.x, l.y + i * ROWH - w.optScroll, l.w - 10, ROWH}; if (r.y > l.b()) break; int idx = vis[i]; auto& o = OPTS[idx < VOL ? idx : 0]; if (ui->hover(r) && moved && !ui->active) w.optSel = i; bool sel = i == w.optSel, go = use && sel; u64 id = uid(&w, 430, idx);
        gfx.fill({r.x + 8, r.b() - 1, r.w - 16, 1}, fade(th.line, .6f)); if (sel) { gfx.fill(r, fade(th.accent, .08f), 5); gfx.stroke(r, fade(th.accent, .8f), 5); }
        if (idx >= VOL) { auto& s = vols[idx - VOL]; Rect x = r.inset(10, 0); gfx.text({x.x, x.y + 7, x.w, 18}, volName(s.letter), F_UI, th.text); gfx.text({x.x, x.y + 25, x.w, 17}, volumeState(s), F_SMALL, th.faint); continue; }
        Rect x = r.inset(10, 0), c = x.cutR(std::min(190.f, x.w * .45f)), m{c.x, c.y + (c.h - 28) / 2, c.w, 28};
        Rect u = x.cutR(34); if (!isDefault(o)) { u = {u.x, u.y + 11, 28, 28}; if (ui->button(uid(&w, 431, idx), u, IC_RESET)) reset(w, o); ui->tooltip(u, tr(L"Valeur d'origine")); }
        gfx.text({x.x, x.y + 7, x.w, 18}, tr(o.name), F_UI, th.text); gfx.text({x.x, x.y + 25, x.w, 17}, tr(o.desc), F_SMALL, th.faint);
        switch (o.k) {
        case OptK::Toggle: if (ui->toggle(id, m, cfg.*o.b) || go) { cfg.*o.b = !(cfg.*o.b); changed(w); } break;
        case OptK::Step: {
            gfx.fill(m, th.hover, 5); gfx.stroke(m, th.line, 5); Rect t = m, a = t.cutL(32), z = t.cutR(32); gfx.text(t, std::to_wstring(cfg.*o.i) + o.unit, F_UI, th.text, A_CENTER);
            if (ui->button(uid(&w, 432, idx), a.inset(2), nullptr, L"−")) bump(w, o, -1); if (ui->button(uid(&w, 433, idx), z.inset(2), nullptr, L"+")) bump(w, o, 1); } break;
        case OptK::Slide: {
            Rect t = m; gfx.text(t.cutR(46), std::to_wstring(cfg.*o.i) + o.unit, F_SMALL, th.dim, A_RIGHT); t = t.inset(8, 0); Rect tr{t.x, t.y + 11, t.w, 6}; bool h = ui->hover(t); if (h && in.pressed[0] && !ui->active) ui->active = id;
            bool d = ui->dragging(id); if (h || d) ui->cursor = IDC_HAND; if (d) { int v = o.lo + (int)std::round(std::clamp((in.mx - tr.x) / tr.w, 0.f, 1.f) * (o.hi - o.lo) / o.step) * o.step; if (v != cfg.*o.i) cfg.*o.i = v, changed(w); }
            float kx = tr.x + (float)(cfg.*o.i - o.lo) / (o.hi - o.lo) * tr.w, rr = h || d ? 8.f : 7.f; gfx.fill(tr, mix(th.popup, th.text, .2f), 3); gfx.fill({tr.x, tr.y, kx - tr.x, tr.h}, th.accent, 3); gfx.fill({kx - rr, tr.y + 3 - rr, rr * 2, rr * 2}, th.accent, rr); } break;
        case OptK::Choice: case OptK::Font: case OptK::Scheme: {
            bool op = w.optPop == idx; gfx.fill(m, op ? th.accent : mix(th.popup, th.text, ui->hover(m) ? .16f : .08f), 5); if (!op) gfx.stroke(m, th.line, 5); Rect t = m.inset(10, 0); Color tc = op ? th.onAccent : th.text;
            gfx.text(t.cutR(14), op ? IC_DOWN : IC_RIGHT, F_ICON_S, tc, A_CENTER); gfx.text(t, valueName(o), F_UI, tc, A_CENTER); if (op) w.optPopAt = m;
            if (ui->clicked(id, m) || go) { w.optPopAt = m; w.optPop = idx; w.optPopQ.set(L""); w.optPopSel = o.i ? cfg.*o.i : 0; w.optPopScroll = w.optPopTarget = 0; w.optReveal = true; } } break;
        case OptK::Accent: {
            colorField(w, m, 0, cfg.accent, [&](u32 v) { cfg.accent = (int)v; changed(w); }); int k = 0;
            for (u32 a : ACCENTS) { Rect s{m.x + k * 15.f, m.y + 8, 12, 12}; if (s.r() > m.r() - 116) break; gfx.fill(s, rgb(a), 6); if (ui->clicked(uid(&w, 434, k++), s.inset(-1, -6))) cfg.accent = (int)a, changed(w); }
            if (go) { for (k = 0; k < 4 && ACCENTS[k] != (u32)cfg.accent; k++); cfg.accent = (int)ACCENTS[(k + 1) % 5]; changed(w); } } break;
        case OptK::Network: if (ui->toggle(id, m, app.engine.network) || go) w.deferred.push_back([&w] { for (auto& c : commands) if (c.icon && !wcscmp(c.icon, IC_NET)) c.fn(w); }); break;
        case OptK::Turbo: if (ui->button(id, m, IC_BOLT, tr(L"Lancer"), false, app.engine.scanning == 0) || go) w.deferred.push_back([&w] { w.overlay = Overlay::None; w.ui.focus = 0; turboIndex(w); }); break;
        case OptK::Panel: colorField(w, m, 1, customScheme()->panel, [&](u32 v) { customScheme()->panel = v; pickScheme(cfg.scheme); changed(w); }); break;
        case OptK::Text: colorField(w, m, 2, customScheme()->text, [&](u32 v) { customScheme()->text = v; changed(w); }); break;
        }
    }
    ui->unclip(); ui->scrollbar(uid(&w, 407), {l.r() - 7, l.y, 8, l.h}, n * ROWH, l.h, w.optTarget, w.optScroll); w.optScroll = ui->smooth(w.optScroll, w.optTarget); (void)box;
    if (pop) { ui->layer = 2; drawPopup(w, OPTS[w.optPop], H); ui->layer = 1; }
    if (w.optDirty && !in.down[0]) { w.optDirty = false; w.deferred.push_back([] { saveSettings(); }); }
}
