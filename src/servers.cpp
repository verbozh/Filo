// Filo - serveurs enregistrés, réserve de connexions, mots de passe et boîtes de dialogue.
#include "servers.h"
#include <wincred.h>
#include <shobjidl.h>
#include <deque>
#include <fstream>
#include <future>
#include <sstream>

vector<Site> sites;

// ================================================================ passage d'un thread à l'autre
void onUi(std::function<void()> f) { auto* p = new std::function<void()>(std::move(f)); if (!PostMessageW(wakeWnd, WM_APP_WAKE, 4, (LPARAM)p)) delete p; }
Win* frontWin() { HWND f = GetForegroundWindow(); for (auto& w : app.wins) if (w->h == f) return w.get(); return app.wins.empty() ? nullptr : app.wins.front().get(); }

// ================================================================ questions
static std::deque<std::shared_ptr<Ask>> asks;
std::shared_ptr<Ask> makeAsk(const wstring& title, const wstring& text, vector<wstring> buttons, bool danger) { auto a = std::make_shared<Ask>(); a->title = title; a->text = text; a->buttons = std::move(buttons); a->danger = danger; return a; }
void ask(std::shared_ptr<Ask> a) { asks.push_back(std::move(a)); invalidateAll(); }
int askWait(std::shared_ptr<Ask> a, wstring* text, bool* checked) {
    struct R { int b = -1; wstring t; bool c = false; }; auto p = std::make_shared<std::promise<R>>(); auto f = p->get_future();
    a->done = [p](int b, const wstring& t, bool c) { p->set_value({b, t, c}); }; onUi([a] { ask(a); }); R r = f.get(); if (text) *text = r.t; if (checked) *checked = r.c; return r.b;
}
static void answer(Win& w, int b) { auto a = std::move(w.ask); w.ask = nullptr; if (!a) return; if (a->done) a->done(b, a->edit.s, a->checked); SecureZeroMemory(a->edit.s.data(), a->edit.s.size() * 2); }
void pumpAsks(Win& w) {
    if (w.ask && w.overlay != Overlay::Ask) answer(w, -1);
    if (asks.empty() || w.overlay != Overlay::None || frontWin() != &w) return;
    w.ask = asks.front(); asks.pop_front(); w.overlay = Overlay::Ask; w.ui.active = 0; w.ui.focus = w.ask->hasEdit ? uid(&w, 751) : 0;
}
void forgetWindow(Win* w) { answer(*w, -1); if (app.wins.size() > 1) return; auto q = std::move(asks); asks.clear(); for (auto& a : q) if (a->done) a->done(-1, L"", false); }

void drawAsk(Win& w, float W, float H) {
    gfx.fill({0, 0, W, H}, rgb(0, .38f)); if (!w.ask) { closeOverlay(w); return; } auto a = w.ask; const float bw = std::min(470.f, W - 32), tw = bw - 40;
    float th_ = a->text.empty() ? 0 : gfx.paragraph({0, 0, tw, 0}, a->text, F_UI, th.text, false) + 12, ph = a->print.empty() ? 0 : gfx.paragraph({0, 0, tw - 20, 0}, a->print, F_MONO, th.text, false) + 28;
    Rect b{0, 0, bw, 18 + 30 + th_ + ph + (a->hasEdit ? 20 + 32 + 12 : 0) + (a->check.empty() ? 0 : 32) + 32 + 18}; b.x = std::round((W - b.w) / 2); b.y = std::round(std::max(8.f, (H - b.h) / 2.4f)); ui->sheet(b, th.line); b = b.inset(20, 18);
    gfx.text(b.cutT(30), a->title, F_BOLD, th.text); if (th_) gfx.paragraph(b.cutT(th_), a->text, F_UI, th.dim);
    if (ph) { Rect p = b.cutT(ph); p.h -= 12; gfx.fill(p, th.field, 6); gfx.paragraph(p.inset(10, 8), a->print, F_MONO, th.text); }
    int res = -2, e = 0; const bool settled = nowMs() - w.overlayAt > 400;  // une touche frappée juste avant l'ouverture ne doit pas répondre
    if (a->hasEdit) { a->edit.secret = a->secret; gfx.text(b.cutT(20), a->label, F_SMALL, th.dim); e = ui->edit(uid(&w, 751), b.cutT(32), a->edit, L""); if (ui->focus != uid(&w, 751)) ui->focus = uid(&w, 751); b.cutT(12); }
    if (!a->check.empty()) { Rect c = b.cutT(32); c.h = 24; gfx.text(c, a->check, F_UI, th.text); if (ui->toggle(uid(&w, 752), c, a->checked)) a->checked = !a->checked; }
    Rect f = b.cutB(32); for (int i = (int)a->buttons.size() - 1; i >= 0; i--) {
        Rect r = f.cutR(std::max(90.f, gfx.width(a->buttons[i], F_UI) + 28)); f.cutR(8); bool main = !i;
        if (main && a->danger) { bool h = ui->hover(r); gfx.fill(r, h ? mix(th.danger, rgb(0xFFFFFF), .12f) : th.danger, 6); gfx.text(r, a->buttons[i], F_UI, rgb(0xFFFFFF), A_CENTER); if (ui->clicked(uid(&w, 760, i), r)) res = i; }
        else if (ui->button(uid(&w, 760, i), r, nullptr, a->buttons[i], false, true, main)) res = i;
    }
    if ((e & E_ESC) || ui->key(VK_ESCAPE)) res = -1;
    if (((e & E_ENTER) || ui->key(VK_RETURN)) && a->print.empty() && settled) res = 0;  // une empreinte se valide d'un clic, pas d'un réflexe
    ui->in.key = 0; if (res == -2) return;
    if (res == (int)a->buttons.size() - 1 && res > 0) res = -1;  // le dernier bouton annule toujours
    closeOverlay(w); w.deferred.push_back([&w, res] { answer(w, res); });
}

// ================================================================ mots de passe
// Gardés par Windows (Gestionnaire d'identification), jamais dans les fichiers de Filo.
static wstring credName(const wstring& key) { return APP_NAME + profileName() + L":" + key; }
static bool credRead(const wstring& key, wstring& o) { PCREDENTIALW c; if (!CredReadW(credName(key).c_str(), CRED_TYPE_GENERIC, 0, &c)) return false; o.assign((wchar_t*)c->CredentialBlob, c->CredentialBlobSize / 2); SecureZeroMemory(c->CredentialBlob, c->CredentialBlobSize); CredFree(c); return true; }
static void credWrite(const wstring& key, const wstring& v) {
    Address a; addressOf(key, a); wstring n = credName(key), u = a.user, b = v; CREDENTIALW c{}; c.Type = CRED_TYPE_GENERIC; c.TargetName = n.data(); c.UserName = u.data(); c.CredentialBlob = (BYTE*)b.data(); c.CredentialBlobSize = (DWORD)b.size() * 2; c.Persist = CRED_PERSIST_LOCAL_MACHINE;
    CredWriteW(&c, 0); SecureZeroMemory(b.data(), b.size() * 2);
}
static void credErase(const wstring& root) { CredDeleteW(credName(root).c_str(), CRED_TYPE_GENERIC, 0); CredDeleteW(credName(root + L"#cle").c_str(), CRED_TYPE_GENERIC, 0); }

// ================================================================ connexions
namespace {
struct Root { std::mutex dialing; vector<std::pair<std::unique_ptr<Conn>, double>> idle; int live = 0; double canceledAt = 0; };
std::mutex pm;  // protège tout ce qui suit, ainsi que les modifications de sites
std::unordered_map<wstring, std::shared_ptr<Root>> roots; std::unordered_map<wstring, wstring> secrets, certs;  // secrets : pour cette session
std::shared_ptr<Root> rootAt(const wstring& r) { std::lock_guard g(pm); auto& p = roots[r]; if (!p) p = std::make_shared<Root>(); return p; }
void drop(const std::shared_ptr<Root>& r, std::unique_ptr<Conn> c) { { std::lock_guard g(pm); r->live--; } c.reset(); PostMessageW(wakeWnd, WM_APP_WAKE, 0, 0); }

std::unique_ptr<Conn> dial(const wstring& root, Root& R, const std::function<void(Conn*)>& opening) {
    if (isZip(root)) { auto c = zipConn(zipFile(root)); if (opening) opening(c.get()); try { c->open(); } catch (...) { if (opening) opening(nullptr); throw; } std::lock_guard g(pm); R.live++; return c; }
    const double t0 = nowMs(); Login l; if (!addressOf(root, l.at)) throw RemoteError{tr(L"Adresse de serveur invalide"), true};
    std::lock_guard one(R.dialing); if (R.canceledAt > t0) throw RemoteError{tr(L"Connexion annulée"), true, true};  // une seule question à la fois par serveur
    struct Try { std::unordered_set<wstring> used; std::unordered_map<wstring, std::pair<wstring, bool>> given; bool canceled = false; }; auto st = std::make_shared<Try>(); bool known = false, keep = false;
    { std::lock_guard g(pm); for (auto& s : sites) if (rootOf(s.at) == root) { known = true; keep = s.keep; l.key = s.key; l.cert = s.cert; break; } }
    if (!profileName().empty()) l.knownHosts = appDataDir(false) + L"\\known_hosts";
    const wstring who = siteName(root);
    l.ask.secret = [=, proto = l.at.proto](const wstring& label, bool password, wstring& ans) {
        const wstring key = !password ? L"" : label.rfind(L"Phrase", 0) == 0 ? root + L"#cle" : root; bool again = password && !st->used.insert(key).second;
        if (password && !again) { { std::lock_guard g(pm); if (auto s = secrets.find(key); s != secrets.end()) { ans = s->second; return true; } } if (keep && credRead(key, ans)) return true; }
        auto a = makeAsk(trf(L"Connexion à {}", {who}), again ? tr(L"Refusé par le serveur. Réessayez.") : proto == Proto::Ftp && password ? tr(L"Cette connexion n'est pas chiffrée : le mot de passe peut être lu sur le réseau.") : L"", {tr(L"Se connecter"), tr(L"Annuler")}); a->hasEdit = true; a->secret = password; a->label = tr(label.c_str());
        if (password && known) a->check = tr(L"Enregistrer le mot de passe"), a->checked = keep;
        bool save = false; if (askWait(a, &ans, &save)) { st->canceled = true; return false; } if (password) st->given[key] = {ans, save}; return true;
    };
    l.ask.trust = [=](const wstring& title, const wstring& text, const wstring& print) { auto a = makeAsk(title, text, {tr(L"Faire confiance"), tr(L"Annuler")}); a->print = print; if (!askWait(a)) return true; st->canceled = true; return false; };
    l.certAccepted = [=](const wstring& p) { { std::lock_guard g(pm); certs[root] = p; } onUi([=] { { std::lock_guard g(pm); for (auto& s : sites) if (rootOf(s.at) == root) s.cert = p; } saveSites(); }); };
    for (int n = 0;; n++) {
        { std::lock_guard g(pm); if (auto c = certs.find(root); c != certs.end()) l.cert = c->second; }  // accepté pendant cette session
        auto c = l.at.proto == Proto::Sftp ? sftpConn(l) : ftpConn(l); if (opening) opening(c.get());
        try { c->open(); }
        catch (RemoteError& e) {
            if (opening) opening(nullptr); if (st->canceled) { R.canceledAt = nowMs(); throw RemoteError{tr(L"Connexion annulée"), true, true}; }
            if (e.auth) { { std::lock_guard g(pm); secrets.erase(root); secrets.erase(root + L"#cle"); } st->given.clear(); if (l.at.proto != Proto::Sftp && n < 2) continue; } throw;  // ssh repose la question de lui-même
        }
        for (auto& [k, v] : st->given) {
            { std::lock_guard g(pm); secrets[k] = v.first; } if (!known || v.second == keep) { if (known && keep) credWrite(k, v.first); continue; }
            if (v.second) credWrite(k, v.first); else credErase(root); onUi([=, on = v.second] { { std::lock_guard g(pm); for (auto& s : sites) if (rootOf(s.at) == root) s.keep = on; } saveSites(); });
        }
        std::lock_guard g(pm); R.live++; return c;
    }
}
}
Lease::Lease(const wstring& r, const std::function<void(Conn*)>& opening) : root(r) {
    auto R = rootAt(r);
    for (;;) {
        double at = 0; { std::lock_guard g(pm); if (!R->idle.empty()) c = std::move(R->idle.back().first), at = R->idle.back().second, R->idle.pop_back(); }
        if (!c) { c = dial(r, *R, opening); PostMessageW(wakeWnd, WM_APP_WAKE, 0, 0); return; }
        if (nowMs() - at < 15000) return;
        try { c->home(); return; } catch (RemoteError&) { drop(R, std::move(c)); }  // coupée pendant qu'elle ne servait pas
    }
}
Lease::~Lease() { if (!c) return; auto R = rootAt(root); c->strict = false; if (bad || c->aborted) { drop(R, std::move(c)); return; } std::lock_guard g(pm); R->idle.push_back({std::move(c), nowMs()}); }

bool online(const wstring& p) { std::lock_guard g(pm); auto r = roots.find(remoteRoot(p)); return r != roots.end() && r->second->live > 0; }
static void closeIdle(const std::function<bool(const wstring&, double age, size_t left)>& pick) {
    vector<std::pair<std::shared_ptr<Root>, std::unique_ptr<Conn>>> out; { std::lock_guard g(pm); double now = nowMs(); for (auto& [k, r] : roots) for (size_t i = r->idle.size(); i--;) if (pick(k, now - r->idle[i].second, r->idle.size())) out.push_back({r, std::move(r->idle[i].first)}), r->idle.erase(r->idle.begin() + i); }
    if (!out.empty()) std::thread([o = std::move(out)]() mutable { for (auto& [r, c] : o) drop(r, std::move(c)); }).detach();
}
void closeOldConns() { static double last = 0; if (nowMs() - last < 5000) return; last = nowMs(); closeIdle([](const wstring&, double age, size_t left) { return age > (left > 1 ? 60000 : 900000); }); }
void setPassword(const wstring& path, const wstring& pw) { std::lock_guard g(pm); secrets[remoteRoot(path)] = pw; }
static void disconnect(const wstring& root) {
    { std::lock_guard g(pm); secrets.erase(root); secrets.erase(root + L"#cle"); } closeIdle([&](const wstring& k, double, size_t) { return k == root; });
    for (auto& w : app.wins) eachPanel(w->root.get(), [&](Panel& p) { for (auto& t : p.tabs) if (remoteRoot(t->path) == root) { wstring p0 = t->path; t->list = {}; t->list.path = p0; t->list.offline = true; t->base = 0; t->subs.clear(); t->sel.clear(); t->selVersion++; rebuild(*t); } });
    invalidateAll();
}

// ================================================================ lecture
wstring fromServer(const wstring& root, const string& p) { wstring o = root; for (size_t i = 0; i < p.size();) { size_t e = p.find('/', i); if (e == string::npos) e = p.size(); if (e > i) o += L'\\' + nameFromServer(p.substr(i, e - i)); i = e + 1; } return o; }
wstring resolveHome(Conn& c, const wstring& path) { wstring root = remoteRoot(path), r = path.substr(root.size()); return r == L"\\~" || r.rfind(L"\\~\\", 0) == 0 ? fromServer(root, c.home()) + r.substr(2) : path; }
void remoteList(const wstring& path, Listing& o) {
    o.path = path; o.items.clear(); o.err = 0;
    try {
        withConn(path, [&](Conn& c) {
            o.path = resolveHome(c, path);
            for (auto& r : c.list(serverPath(o.path))) { Item i; i.name = nameFromServer(r.name); i.key = foldWide(prettyName(i.name)); i.hid = hashStr(i.name) | 1; i.dir = r.dir; i.link = r.link; i.mode = (u16)r.mode; i.mtime = r.mtime; i.hidden = i.name[0] == L'.'; if (!r.dir) i.ext = extOf(i.name), i.size = r.size, i.sized = true; o.items.push_back(std::move(i)); }
        });
    } catch (RemoteError& e) { o.items.clear(); o.errText = tr(e.text.c_str()); o.offline = e.lost; }
}
void remoteHead(const wstring& path, size_t max, string& out) { try { withConn(path, [&](Conn& c) { c.get(serverPath(path), [&](const char* p, size_t n) { out.append(p, std::min(n, max - out.size())); return out.size() < max; }); }); } catch (RemoteError&) { out.clear(); } }

// ================================================================ serveurs enregistrés
static wstring sitesFile() { return appDataDir(false) + L"\\serveurs.txt"; }
void saveSites() {
    std::ostringstream o; o << "filo 1\n"; for (auto& s : sites) { o << "server " << toUtf8(rootOf(s.at)) << "\nname " << toUtf8(s.name) << "\ndir " << toUtf8(s.dir) << "\nkey " << toUtf8(s.key) << "\ncert " << toUtf8(s.cert) << "\nkeep " << s.keep << '\n'; }
    writeFile(sitesFile(), o.str());
}
void loadSites() {
    std::ifstream in(sitesFile().c_str(), std::ios::binary); string l; if (!in || !std::getline(in, l) || l.rfind("filo 1", 0)) return; bool ok = false;
    while (std::getline(in, l)) { size_t sp = l.find(' '); string k = l.substr(0, sp); wstring v = sp == string::npos ? L"" : toWide(l.substr(sp + 1)); if (k == "server") { Site s; ok = addressOf(v, s.at); if (ok) sites.push_back(s); } else if (ok) { auto& s = sites.back(); if (k == "name") s.name = v; else if (k == "dir") s.dir = v; else if (k == "key") s.key = v; else if (k == "cert") s.cert = v; else if (k == "keep") s.keep = v == L"1"; } }
}
const Site* siteOf(const wstring& p) { wstring r = remoteRoot(p); for (auto& s : sites) if (rootOf(s.at) == r) return &s; return nullptr; }
wstring sitePath(const Site& s) { wstring r = rootOf(s.at); string d = toUtf8(s.dir); if (d.empty()) return r + L"\\~"; return fromServer(r, d); }
wstring siteName(const wstring& p) { if (isZip(p)) return leafOf(zipFile(p)); { std::lock_guard g(pm); wstring r = remoteRoot(p); for (auto& s : sites) if (rootOf(s.at) == r && !s.name.empty()) return s.name; } Address a; return addressOf(p, a) ? a.host : p; }
static void removeSite(int i) { wstring r; { std::lock_guard g(pm); r = rootOf(sites[i].at); sites.erase(sites.begin() + i); } if (!siteOf(r)) credErase(r); saveSites(); invalidateAll(); }
void serverMenu(Win& w, int i, float x, float y) {
    if (i < 0 || i >= (int)sites.size()) return; Win* W = &w; const Site s = sites[i]; wstring p = sitePath(s), r = rootOf(s.at); vector<MenuItem> m;
    m.push_back({L"", tr(L"Ouvrir"), L"", [=] { navigate(W->tab(), p); }}); m.push_back({IC_ADD, tr(L"Ouvrir dans un nouvel onglet"), L"Clic milieu", [=] { openTab(*W, *W->focus, p); }}); m.push_back({.sep = true});
    if (s.at.proto == Proto::Sftp) m.push_back({IC_TERMINAL, tr(L"Ouvrir un terminal SSH"), L"", [=] { remoteTerminal(*W, p); }}); m.push_back({IC_LINK, tr(L"Copier l'adresse"), L"", [=] { clipSetText(W->h, toUrl(r)); toast(*W, tr(L"Adresse copiée")); }});
    if (online(r)) m.push_back({IC_CLOSE, tr(L"Se déconnecter"), L"", [=] { disconnect(r); }}); m.push_back({.sep = true});
    m.push_back({IC_RENAME, tr(L"Modifier..."), L"", [=] { editServer(*W, i); }});
    m.push_back({IC_DELETE, tr(L"Retirer de la liste"), L"", [=] { auto a = makeAsk(trf(L"Retirer {} ?", {q(siteName(r))}), tr(L"Le serveur quitte la liste de Filo et son mot de passe enregistré est effacé. Rien ne change sur le serveur."), {tr(L"Retirer"), tr(L"Annuler")}); a->done = [=](int b, const wstring&, bool) { if (!b && i < (int)sites.size() && rootOf(sites[i].at) == r) removeSite(i); }; ask(a); }, false, true, true});
    openMenu(w, std::move(m), x, y);
}

// ================================================================ import de WinSCP : adresses seulement, jamais les mots de passe
static wstring unescape(const wstring& s) { string o; for (size_t i = 0; i < s.size(); i++) { unsigned v; if (s[i] == L'%' && i + 2 < s.size() && swscanf_s(s.c_str() + i + 1, L"%2x", &v) == 1) o += (char)v, i += 2; else appendUtf8(o, &s[i], 1); } wstring w = toWide(o); if (!w.empty() && w[0] == 0xFEFF) w.erase(0, 1); return w; }
static vector<Site> winscpSites() {
    vector<Site> v; auto add = [&](const wstring& name, const std::function<wstring(const wchar_t*)>& get) {
        Site s; s.at.host = foldWide(unescape(get(L"HostName"))); s.at.user = unescape(get(L"UserName")); int fs = get(L"FSProtocol").empty() ? 1 : _wtoi(get(L"FSProtocol").c_str()), tls = _wtoi(get(L"Ftps").c_str()), port = _wtoi(get(L"PortNumber").c_str()); if (s.at.host.empty() || fs > 5 || name == L"Default Settings") return;
        s.at.proto = fs != 5 ? Proto::Sftp : tls ? Proto::Ftps : Proto::Ftp; s.at.port = port; s.dir = unescape(get(L"RemoteDirectory")); size_t k = name.rfind(L'/'); s.name = k == wstring::npos ? name : name.substr(k + 1); Address a; if (addressOf(rootOf(s.at), a)) s.at = a, v.push_back(s); };
    const wstring base = profileName().empty() ? L"Software\\Martin Prikryl\\WinSCP 2\\Sessions" : L"Software\\Filo-test\\Sessions"; HKEY h;
    if (!RegOpenKeyExW(HKEY_CURRENT_USER, base.c_str(), 0, KEY_READ, &h)) {
        wchar_t n[512]; for (DWORD i = 0, c = 512; !RegEnumKeyExW(h, i, n, &c, nullptr, nullptr, nullptr, nullptr); i++, c = 512) { wstring sub = n; add(unescape(sub), [&](const wchar_t* k) -> wstring { wchar_t b[2048]; DWORD t, z = sizeof b - 2; if (RegGetValueW(h, sub.c_str(), k, RRF_RT_REG_SZ | RRF_RT_REG_DWORD, &t, b, &z)) return L""; return t == REG_DWORD ? std::to_wstring(*(DWORD*)b) : wstring(b); }); }
        RegCloseKey(h);
    }
    if (v.empty() && profileName().empty()) {
        wchar_t f[MAX_PATH]; ExpandEnvironmentStringsW(L"%APPDATA%\\WinSCP.ini", f, MAX_PATH); std::ifstream in(f, std::ios::binary); string l; wstring name; std::unordered_map<wstring, wstring> kv; auto flush = [&] { if (!name.empty()) add(name, [&](const wchar_t* k) { auto i = kv.find(k); return i == kv.end() ? L"" : i->second; }); name.clear(); kv.clear(); };
        while (in && std::getline(in, l)) { while (!l.empty() && l.back() == '\r') l.pop_back(); if (!l.empty() && l[0] == '[') { flush(); if (l.rfind("[Sessions\\", 0) == 0) name = unescape(toWide(l.substr(10, l.size() - 11))); } else if (size_t e = l.find('='); e != string::npos) kv[toWide(l.substr(0, e))] = toWide(l.substr(e + 1)); } flush();
    }
    return v;
}

// ================================================================ ajouter ou modifier un serveur
struct ServerForm { int index = -1; Site s; TextEdit host, port, user, pass, key, dir, name; wstring err; vector<Site> import; };
void editServer(Win& w, int index) {  // -1 : nouveau ; -2 : celui de l'onglet courant
    auto f = std::make_shared<ServerForm>(); f->index = index; Address a;
    if (index >= 0) f->s = sites[index]; else if (index == -1) f->import = winscpSites(); else if (addressOf(w.tab().path, a)) f->s.at = a, f->s.dir = toWide(serverPath(w.tab().path));
    auto& s = f->s; f->host.set(s.at.host, true); f->port.set(s.at.port ? std::to_wstring(s.at.port) : L""); f->user.set(s.at.user); f->key.set(s.key); f->dir.set(s.dir); f->name.set(s.name); f->pass.secret = true; w.srv = f; w.overlay = Overlay::Server; w.ui.focus = uid(&w, 701); invalidate(w);
}
static bool storeServer(ServerForm& f, wstring& path) {
    Site s = f.s; auto trim = [](wstring v) { while (!v.empty() && iswspace(v.back())) v.pop_back(); while (!v.empty() && iswspace(v[0])) v.erase(0, 1); return v; }; s.at.host = foldWide(trim(f.host.s)); s.at.user = trim(f.user.s); s.dir = trim(f.dir.s); s.name = trim(f.name.s); s.key = s.at.proto == Proto::Sftp ? trim(f.key.s) : L""; wstring port = trim(f.port.s);
    if (s.at.host.find(L':') != wstring::npos && s.at.host[0] != L'[') s.at.host = L"[" + s.at.host + L"]";  // IPv6
    s.at.port = port.empty() ? 0 : port.find_first_not_of(L"0123456789") == wstring::npos && port.size() < 6 ? _wtoi(port.c_str()) : -1; Address a;
    if (s.at.host.empty()) { f.err = tr(L"Indiquez l'adresse du serveur"); return false; } if (s.at.port < 0 || !addressOf(rootOf(s.at), a)) { f.err = tr(L"Adresse, port ou utilisateur invalide"); return false; }
    if (!s.key.empty() && GetFileAttributesW(s.key.c_str()) == INVALID_FILE_ATTRIBUTES) { f.err = tr(L"Clé privée introuvable"); return false; }
    s.at = a; wstring root = rootOf(a), old = f.index >= 0 ? rootOf(f.s.at) : L""; if (f.index >= 0) old = rootOf(sites[f.index].at); if (old != root) s.cert.clear();
    { std::lock_guard g(pm); if (f.index >= 0) sites[f.index] = s; else sites.push_back(s); if (!f.pass.s.empty()) secrets[root] = f.pass.s; }
    if (!old.empty() && old != root && !siteOf(old)) credErase(old); if (!s.keep) credErase(root); else if (!f.pass.s.empty()) credWrite(root, f.pass.s);
    saveSites(); path = sitePath(s); return true;
}
static void pickKey(Win& w) {
    ComPtr<IFileOpenDialog> d; if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return; wchar_t b[MAX_PATH]; ExpandEnvironmentStringsW(L"%USERPROFILE%\\.ssh", b, MAX_PATH); ComPtr<IShellItem> at; if (SUCCEEDED(SHCreateItemFromParsingName(b, nullptr, IID_PPV_ARGS(&at)))) d->SetFolder(at.Get());
    d->SetTitle(tr(L"Clé privée SSH")); ComPtr<IShellItem> r; PWSTR p = nullptr; if (FAILED(d->Show(w.h)) || FAILED(d->GetResult(&r)) || FAILED(r->GetDisplayName(SIGDN_FILESYSPATH, &p))) return; if (w.srv) w.srv->key.set(p); CoTaskMemFree(p); invalidate(w);
}
void drawServer(Win& w, float W, float H) {
    gfx.fill({0, 0, W, H}, rgb(0, .38f)); if (!w.srv) { closeOverlay(w); return; } auto f = w.srv; auto& s = f->s; const bool sftp = s.at.proto == Proto::Sftp; const float gap = 12, row = 18 + 32 + gap;
    Rect b{0, 0, std::min(500.f, W - 32), 18 + 34 + 32 + gap + row * (sftp ? 4 : 3) + 30 + 24 + 32 + 18}; b.x = std::round((W - b.w) / 2); b.y = std::round(std::max(8.f, (H - b.h) / 2)); ui->sheet(b, th.line); b = b.inset(20, 18);
    gfx.text(b.cutT(34), f->index < 0 ? tr(L"Ajouter un serveur") : tr(L"Modifier le serveur"), F_BOLD, th.text); int ev = 0; vector<u64> order;
    { Rect p = b.cutT(32); b.cutT(gap); gfx.fill(p, th.field, 6); static const wchar_t *N[] = {L"SFTP", L"FTPS", L"FTP"}, *T[] = {tr(L"Chiffré, par SSH"), tr(L"FTP chiffré par TLS"), tr(L"Non chiffré")}; float cw = p.w / 3; for (int i = 0; i < 3; i++) { Rect c = p.cutL(cw).inset(2); bool on = (int)s.at.proto == i; if (on) gfx.fill(c, th.sel, 5); else if (ui->hover(c)) gfx.fill(c, th.hover, 5); gfx.text(c, N[i], F_UI, on ? th.text : th.dim, A_CENTER); ui->tooltip(c, T[i]); if (ui->clicked(uid(&w, 720, i), c)) s.at.proto = (Proto)i; } }
    auto field = [&](int id, Rect r, const wchar_t* label, TextEdit& t, const wchar_t* hint) { gfx.text(r.cutT(18), label, F_SMALL, th.dim); order.push_back(uid(&w, id)); int e = ui->edit(uid(&w, id), r.cutT(32), t, hint); ev |= e; return e; };
    Rect r = b.cutT(row), q = r.cutR(86); r.cutR(gap);
    auto split = [&] {  // « utilisateur@hôte:port/dossier », avec ou sans « sftp:// »
        wstring h = f->host.s, path, pw; if (h.find(L"://") == wstring::npos) { if (h.find_first_of(L"@/") == wstring::npos && std::count(h.begin(), h.end(), L':') != 1) return; h = toUrl(rootOf({s.at.proto, L"", L"x"})).substr(0, s.at.proto == Proto::Ftp ? 6 : 7) + h; }
        if (!fromUrl(h, path, pw)) return; addressOf(path, s.at); f->host.set(s.at.host); if (s.at.port) f->port.set(std::to_wstring(s.at.port)); if (!s.at.user.empty()) f->user.set(s.at.user); if (!pw.empty()) f->pass.set(pw); if (path.size() > remoteRoot(path).size() && !path.ends_with(L"\\~")) f->dir.set(toWide(serverPath(path))); };
    field(701, r, tr(L"Serveur"), f->host, tr(L"exemple.fr")); if (ui->focus != uid(&w, 701)) split();
    field(702, q, tr(L"Port"), f->port, sftp ? L"22" : L"21"); r = b.cutT(row); q = r.cutR((r.w - gap) / 2); r.cutR(gap); field(703, r, tr(L"Utilisateur"), f->user, L""); field(704, q, tr(L"Mot de passe"), f->pass, f->index >= 0 && s.keep ? tr(L"Enregistré") : tr(L"Demandé à la connexion"));
    if (sftp) { r = b.cutT(row); q = r.cutR(104); q.cutT(18); q.h = 32; r.cutR(8); field(705, r, tr(L"Clé privée (facultative)"), f->key, tr(L"Les clés de votre dossier .ssh sont essayées d'office")); if (ui->button(uid(&w, 721), q, nullptr, tr(L"Parcourir..."))) w.deferred.push_back([&w] { pickKey(w); }); }
    r = b.cutT(row); q = r.cutR((r.w - gap) / 2); r.cutR(gap); field(706, r, tr(L"Dossier de départ"), f->dir, tr(L"Celui du serveur")); field(707, q, tr(L"Nom affiché"), f->name, f->host.s.empty() ? L"" : f->host.s.c_str());
    r = b.cutT(30); r.h = 24; gfx.text(r, tr(L"Enregistrer le mot de passe dans Windows"), F_UI, th.text); if (ui->toggle(uid(&w, 722), r, s.keep)) s.keep = !s.keep;
    r = b.cutT(24); if (!f->err.empty()) gfx.text(r, f->err, F_SMALL, th.danger); else if (s.at.proto == Proto::Ftp) gfx.text(r, tr(L"FTP simple : mot de passe et fichiers circulent en clair. Préférez SFTP ou FTPS."), F_SMALL, th.dim);
    if (ui->in.key == VK_TAB) { int k = (int)(std::find(order.begin(), order.end(), ui->focus) - order.begin()), n = (int)order.size(); ui->focus = order[(k + (ui->in.mods & M_SHIFT ? n - 1 : 1)) % n]; ui->in.key = 0; for (auto* t : {&f->host, &f->port, &f->user, &f->pass, &f->key, &f->dir, &f->name}) t->anchor = 0, t->caret = (int)t->s.size(); }
    Rect foot = b.cutB(32); int act = 0; if (ui->button(uid(&w, 723), foot.cutR(116), nullptr, tr(L"Se connecter"), false, true, true)) act = 1; foot.cutR(8); if (ui->button(uid(&w, 724), foot.cutR(100), nullptr, tr(L"Enregistrer"))) act = 2; foot.cutR(8); if (ui->button(uid(&w, 725), foot.cutR(84), nullptr, tr(L"Annuler"))) act = 3;
    if (size_t n = f->import.size(); n && foot.w > 130 && ui->button(uid(&w, 726), foot.cutL(std::min(foot.w - 8, 150.f)), nullptr, tr(L"Importer de WinSCP"))) act = 4; if (!f->import.empty()) ui->tooltip({b.x, foot.y, 150, 32}, trf(f->import.size() > 1 ? L"{} serveurs trouvés. Les mots de passe ne sont pas repris." : L"{} serveur trouvé. Les mots de passe ne sont pas repris.", {std::to_wstring(f->import.size())}));
    if (ev & E_ENTER) act = 1; if (ev & E_ESC || ui->key(VK_ESCAPE)) act = 3; ui->in.key = 0; if (!act) return;
    if (act == 4) { w.deferred.push_back([&w, f] { int n = 0; { std::lock_guard g(pm); for (auto& x : f->import) if (std::none_of(sites.begin(), sites.end(), [&](auto& o) { return rootOf(o.at) == rootOf(x.at) && o.dir == x.dir; })) sites.push_back(x), n++; } saveSites(); toast(w, n > 1 ? trf(L"{} serveurs ajoutés", {std::to_wstring(n)}) : wstring(tr(n ? L"Serveur ajouté" : L"Ces serveurs sont déjà dans la liste"))); }); closeOverlay(w); w.srv = nullptr; return; }
    if (act < 3) split(); wstring path; if (act < 3 && !storeServer(*f, path)) return; closeOverlay(w); SecureZeroMemory(f->pass.s.data(), f->pass.s.size() * 2); w.srv = nullptr; if (act == 1) w.deferred.push_back([&w, path] { navigate(w.tab(), path); });
}
