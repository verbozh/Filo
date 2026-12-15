// Banc d'essai + tests du moteur d'index (sans interface).
//   filo-bench test           tests unitaires
//   filo-bench walk C         scan complet, recherches, vérification, cache
//   filo-bench mft C          idem par la MFT (demande l'élévation)
//   filo-bench live C         cache + rattrapage du journal + suivi en direct
//   filo-bench net N [6]      scan d'un lecteur réseau (lecture seule), avec 6 threads
//   filo-bench zip a.zip [dossier]  lit toute l'archive (contrôle CRC), l'extrait si un dossier est donné
//   filo-bench zipw dossier a.zip   compresse un dossier, pour mesurer
//   filo-bench notify Q       suivi par notifications sur Q:, un disque local d'essai (subst) traité comme un partage
#include "../src/index.h"
#include "../src/remote.h"
#include <cstdio>
#include <filesystem>
#include <fstream>

static int failed = 0, passed = 0;
#define CHECK(x) do { if (x) passed++; else { failed++; printf("  ECHEC ligne %d : %s\n", __LINE__, #x); } } while (0)

static void add(Batch& b, u32 id, u32 parent, const wchar_t* name, u64 size, u8 attr = 0, u32 t = 1000) {
    string n = toUtf8(name); b.recs.push_back({size, id, parent, t, (u16)n.size(), attr, 0}); b.names += n;
}
static vector<wstring> find(Engine& e, const wchar_t* q, Sort s = Sort::Relevance, bool desc = false, u32 scope = 0) {
    SearchReq r; r.text = q; r.sort = s; r.desc = desc; if (scope) r.scoped = true, r.scopeVol = 'C', r.scopeId = scope;
    SearchRes o; e.search(r, o); vector<wstring> v; for (u32 x : o.refs) v.push_back(o.vol(x).path(SearchRes::ent(x))); return v;
}
static void remote() {
    Address a; wstring p, pw;
    CHECK(fromUrl(L"sftp://moi:a%40b@Exemple.fr:2222/var//www/", p, pw) && p == L"sftp:\\\\moi@exemple.fr:2222\\var\\www" && pw == L"a@b" && serverPath(p) == "/var/www" && toUrl(p) == L"sftp://moi@exemple.fr:2222/var/www");
    CHECK(addressOf(p, a) && a.proto == Proto::Sftp && a.user == L"moi" && a.host == L"exemple.fr" && portOf(a) == 2222 && rootOf(a) == remoteRoot(p));
    CHECK(fromUrl(L"ftp://hote:21", p, pw) && p == L"ftp:\\\\hote" && serverPath(p) == "/" && fromUrl(L"FTPS://hote", p, pw) && addressOf(p, a) && a.proto == Proto::Ftps);
    for (auto* u : {L"http://hote/", L"sftp://", L"sftp://-oProxyCommand=x/", L"sftp://-l@hote/", L"sftp://a\"b@hote/", L"sftp://hote:0/", L"sftp://hote:99999/", L"sftp://ho te/"}) CHECK(!fromUrl(u, p, pw));
    CHECK(isRemote(L"sftp:\\\\h\\a") && !isRemote(L"C:\\a") && !isRemote(L"\\\\srv\\part") && parentOf(L"sftp:\\\\h\\a\\b") == L"sftp:\\\\h\\a" && parentOf(L"sftp:\\\\h\\a") == L"sftp:\\\\h" && parentOf(L"sftp:\\\\h").empty());
    for (string n : {string("été"), string("a\\b"), string("\xE9t\xE9.txt"), string("\xff\\\x80")}) CHECK(nameToServer(nameFromServer(n)) == n && nameFromServer(n).find(L'\\') == wstring::npos);
    CHECK(safeLocalName(nameFromServer("..\\..\\x.txt")).find(L'\\') == wstring::npos && safeLocalName(L"..") == L"__" && safeLocalName(L"a:b") == L"a_b" && safeLocalName(L"con.txt") == L"_con.txt" && safeLocalName(L"fin. ") == L"fin__" && safeLocalName(L"ok.txt") == L"ok.txt");
    RItem i; CHECK(parseListLine("-rw-r--r--   1 moi  www   1234 Mar  5 09:07 un  nom.txt", i, 2026, 12) && i.name == "un  nom.txt" && i.size == 1234 && !i.dir && i.mode == 0644 && fmtDate(i.mtime).find(L"2026") != wstring::npos);
    CHECK(parseListLine("drwxr-xr-x 2 moi 4096 Dec 31  2019 dossier", i, 2026, 1) && i.dir && i.name == "dossier" && !i.size); CHECK(parseListLine("lrwxrwxrwx 1 a b 9 Jan 1 2020 lien -> /etc", i, 2026, 1) && i.link && i.name == "lien");
    CHECK(parseListLine("-rw-r--r-- 1 a b 1 Nov 5 09:07 x", i, 2026, 2) && fmtDate(i.mtime).find(L"2025") != wstring::npos);  // sans année : la plus récente
    CHECK(parseListLine("01-31-24  10:33PM       <DIR>          Mes documents", i, 2026, 1) && i.dir && i.name == "Mes documents" && parseListLine("01-31-2024  10:33AM   42 a b.txt", i, 2026, 1) && i.size == 42 && i.name == "a b.txt");
    for (string l : {string("total 12"), string(""), string("drwxr-xr-x 2 a b 1 Jan 1 2020 .."), string("-rw-r--r-- 1 a b 1 Jan 1 2020 ../x")}) CHECK(!parseListLine(l, i, 2026, 1));
    CHECK(parseMlsdLine("type=file;size=7;modify=20240131103300;UNIX.mode=0640; a; b.txt", i) && i.name == "a; b.txt" && i.size == 7 && i.mode == 0640 && i.mtime && parseMlsdLine("Type=dir; d", i) && i.dir && !parseMlsdLine("type=cdir; .", i) && !parseMlsdLine("type=file; a/b", i));
    CHECK(joinServer("/", "a") == "/a" && joinServer("/a", "b") == "/a/b" && parentServer("/a/b") == "/a" && parentServer("/a") == "/");
}
static int zipWriteMain(const wstring& dir, const wstring& file) {
    namespace fs = std::filesystem; Handle h(CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr)); if (!h) { printf("sortie impossible\n"); return 1; }
    ZipWriter z(h.h); std::atomic<bool> stop{false}; u64 bytes = 0, files = 0; double t0 = nowMs();
    for (auto& e : fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied)) {
        string n = toUtf8(fs::relative(e.path(), dir).wstring()); for (auto& c : n) if (c == '\\') c = '/';
        if (e.is_directory()) { z.dir(n + "/", 0); continue; } if (!e.is_regular_file()) continue;
        Handle s(CreateFileW(e.path().c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr)); if (!s) continue;
        try { z.file(n, 0, s.h, stop, [&](u64 k) { bytes += k; }); files++; } catch (RemoteError& x) { printf("  %s : %ls\n", n.c_str(), x.text.c_str()); }
    }
    z.finish(); double s = (nowMs() - t0) / 1000; LARGE_INTEGER sz; GetFileSizeEx(h.h, &sz);
    printf("%llu fichiers, %.1f Mo -> %.1f Mo (%.0f %%) en %.2f s, %.0f Mo/s\n", files, bytes / 1048576.0, sz.QuadPart / 1048576.0, bytes ? 100.0 * sz.QuadPart / bytes : 0, s, bytes / 1048576.0 / std::max(s, 1e-3)); return 0;
}
// Écriture puis relecture d'une archive : morceaux parallèles, fin exacte sur un morceau, données incompressibles, fichier vide.
static void zipRoundTrip() {
    namespace fs = std::filesystem; fs::path d = fs::temp_directory_path() / L"filo-zip-test"; fs::remove_all(d); fs::create_directories(d);
    u32 r = 7; auto rnd = [&] { r = r * 1664525 + 1013904223; return (char)(r >> 24); };
    string text; while (text.size() < 3500000) text += "Ligne " + std::to_string(text.size() % 977) + " : le renard brun saute par-dessus le chien.\n";
    string noise(2300000, 0); for (auto& c : noise) c = rnd();
    string mixed; for (int i = 0; i < 400; i++) mixed += i % 3 ? noise.substr(i * 997, 3000) : text.substr(i * 131, 5000);
    vector<std::pair<string, string>> files = {{"vide.txt", ""}, {"a.txt", "a"}, {"texte.txt", text}, {"bruit.bin", noise}, {"melange.bin", mixed}, {"zeros.bin", string(1 << 20, '\0')}, {toUtf8(L"sous/été.txt"), "accents"}};
    const wstring zp = (d / L"t.zip").wstring(); u64 raw = 0;
    try {
        { Handle h(CreateFileW(zp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr)); ZipWriter z(h.h); std::atomic<bool> stop{false}; z.dir("sous/", 1700000000);
          for (auto& [n, data] : files) { fs::path f = d / L"src.tmp"; { std::ofstream o(f, std::ios::binary); o << data; } Handle s(CreateFileW(f.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr)); z.file(n, 1700000000, s.h, stop, [&](u64 k) { raw += k; }); }
          z.finish(); }
        auto c = zipConn(zp); c->open();
        for (auto& [n, data] : files) { string got; c->get("/" + n, [&](const char* p, size_t k) { got.append(p, k); return true; }); CHECK(got == data); }
        RItem i; CHECK(c->stat("/texte.txt", i) && i.mtime == 1700000000 && i.size == text.size()); CHECK(c->list("/").size() == 7);
        const u64 packed = fs::file_size(zp); CHECK(raw == text.size() + noise.size() + mixed.size() + (1 << 20) + 8); CHECK(packed < noise.size() + mixed.size());
        printf("  zip : %.1f Mo -> %.1f Mo\n", raw / 1048576.0, packed / 1048576.0);
    } catch (RemoteError& e) { printf("  zip : %ls\n", e.text.c_str()); CHECK(false); }
    fs::remove_all(d);
}
static int zipMain(const wstring& file, const wstring& out) {
    auto c = zipConn(file); u64 files = 0, bytes = 0, bad = 0; double t0 = nowMs();
    try { c->open(); } catch (RemoteError& e) { printf("%ls\n", e.text.c_str()); return 1; }
    std::function<void(const string&, const wstring&)> walk = [&](const string& dir, const wstring& to) {
        if (!to.empty()) CreateDirectoryW(to.c_str(), nullptr);
        for (auto& i : c->list(dir)) {
            string p = joinServer(dir, i.name); wstring dst = to.empty() ? L"" : to + L"\\" + safeLocalName(nameFromServer(i.name));
            if (i.dir) { walk(p, dst); continue; }
            Handle h; if (!dst.empty()) h.h = CreateFileW(dst.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
            try { c->get(p, [&](const char* b, size_t n) { DWORD k; if (h) WriteFile(h.h, b, (DWORD)n, &k, nullptr); bytes += n; return true; }); files++; }
            catch (RemoteError& e) { bad++; printf("  %s : %ls\n", p.c_str(), e.text.c_str()); }
        }
    };
    try { walk("/", out); } catch (RemoteError& e) { printf("%ls\n", e.text.c_str()); return 1; }
    double s = (nowMs() - t0) / 1000; printf("%llu fichiers, %.1f Mo en %.2f s (%.0f Mo/s), %llu erreurs\n", files, bytes / 1e6, s, bytes / 1e6 / std::max(s, 0.001), bad); return bad ? 1 : 0;
}
// Chaque texte passé à tr(), trf() ou plural() doit avoir sa traduction dans lang.cpp. Les sources sont lues à côté de bin\.
static void translations() {
    wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH); auto dir = std::filesystem::path(exe).parent_path().parent_path() / L"src"; int missing = 0;
    if (!std::filesystem::exists(dir)) { printf("  sources introuvables, traductions non vérifiées\n"); return; }
    for (auto& f : std::filesystem::directory_iterator(dir)) {
        if (f.path().extension() != L".cpp" || f.path().filename() == L"lang.cpp") continue;
        std::ifstream in(f.path(), std::ios::binary); wstring s = toWide(string(std::istreambuf_iterator<char>(in), {}));
        for (const wchar_t* fn : {L"tr(", L"trf(", L"plural("}) for (size_t at = s.find(fn); at != wstring::npos; at = s.find(fn, at + 1)) {
            if (at && (iswalnum(s[at - 1]) || s[at - 1] == L'_' || s[at - 1] == L':')) continue;
            if (s.compare(at - (at >= 7 ? 7 : 0), 7, L"wstring") == 0) continue;  // la définition de plural
            int depth = 1, arg = 0; const int want = fn[0] == L'p' ? 1 : 0; bool firstOnly = fn[1] == L'r' && fn[2] == L'f';
            for (size_t i = at + wcslen(fn); i < s.size() && depth; i++) {
                wchar_t c = s[i];
                if (c == L'(' || c == L'{') depth++; else if (c == L')' || c == L'}') depth--; else if (c == L',' && depth == 1) arg++;
                else if (c == L'"') { bool wide = s[i - 1] == L'L'; wstring lit; for (i++; i < s.size() && s[i] != L'"'; i++) { if (s[i] == L'\\') { i++; lit += s[i] == L'n' ? L'\n' : s[i]; } else lit += s[i]; }
                    if (wide && depth == 1 && (fn[0] == L'p' ? arg >= want : !firstOnly || arg == 0) && !lit.empty() && !hasTranslation(lit.c_str())) { if (missing++ < 20) printf("  sans traduction (%s) : %s\n", toUtf8(f.path().filename().wstring()).c_str(), toUtf8(lit).c_str()); } }
                else if (c == L'\'') { i++; if (s[i] == L'\\') i++; i++; }
            }
        }
    }
    CHECK(missing == 0);
}
static void unit() {
    remote();
    Engine e; auto v = std::make_shared<Volume>(); vector<Batch> b(2);
    add(b[0], 100, 5, L"Projets", 0, A_DIR); add(b[0], 101, 100, L"Élève.txt", 10); add(b[0], 102, 100, L"rapport final.PDF", 5000000);
    add(b[0], 103, 100, L"rapport.docx", 20); add(b[1], 104, 5, L"Windows", 0, A_DIR); add(b[1], 105, 104, L"rapport.log", 30);
    add(b[1], 106, 100, L"sous", 0, A_DIR); add(b[1], 107, 106, L"img10.png", 7); add(b[1], 108, 106, L"mon rapport.txt", 8); add(b[1], 109, 999, L"orphelin rapport", 8);
    add(b[1], 110, 5, L"$Recycle.Bin", 0, A_DIR); add(b[1], 111, 110, L"rapport supprimé", 1);
    v->build(b); e.vols.push_back(v);
    auto r = find(e, L"rapport");
    CHECK(r.size() == 4);  // ni orphelin ni corbeille
    CHECK(r[0] == L"C:\\Projets\\rapport.docx" && r[1] == L"C:\\Projets\\rapport final.PDF" && r[2] == L"C:\\Projets\\sous\\mon rapport.txt" && r[3] == L"C:\\Windows\\rapport.log");
    CHECK(find(e, L"eleve").size() == 1 && find(e, L"ÉLÈVE").size() == 1);
    CHECK(find(e, L"ext:pdf").size() == 1 && find(e, L"*.pdf").size() == 1 && find(e, L"ext:pdf;docx").size() == 2);
    CHECK(find(e, L"rapport !final").size() == 3 && find(e, L"final rapport").size() == 1 && find(e, L"\"rapport final\"").size() == 1);
    CHECK(find(e, L"img*.png").size() == 1 && find(e, L"img??.png").size() == 1 && find(e, L"img?.png").empty());
    CHECK(find(e, L"taille:>1mo").size() == 1 && find(e, L"taille:<15 type:fichier").size() == 3);
    { FILETIME f; GetSystemTimeAsFileTime(&f); u32 now = ftToUnix((u64)f.dwHighDateTime << 32 | f.dwLowDateTime); CHECK(fmtWhen(now).rfind(L"Aujourd'hui ", 0) == 0); CHECK(fmtWhen(now - 86400).rfind(L"Hier ", 0) == 0); CHECK(fmtWhen(now - 40 * 86400) == fmtDate(now - 40 * 86400).substr(0, 10)); }
    CHECK(typeName(L"lnk") == L"Raccourci" && typeName(L"png") == L"Image PNG" && typeName(L"xyz") == L"XYZ" && typeName(L"") == L"Fichier"); { auto x = extsNamed(L"Word"); CHECK(x.size() == 4 && std::count(x.begin(), x.end(), L"docx") && extsNamed(L"XYZ") == vector<wstring>{L"xyz"}); }
    CHECK(find(e, L"projets\\sous").size() == 3 && find(e, L"dossier:").size() == 3);
    CHECK(find(e, L"rapport", Sort::Name, false, 106).size() == 1 && find(e, L"", Sort::Size, true)[0] == L"C:\\Projets" && find(e, L"zzz").empty());
    CHECK(v->size[v->find(100)] == 5000045 && v->files[v->find(100)] == 5 && v->size[0] == 5000076);
    // à plat : les fichiers seulement, le terme peut être dans le chemin relatif, les noms d'abord
    { SearchReq r; r.scoped = r.flat = r.tally = true; r.scopeVol = 'C'; r.scopeId = 100; auto go = [&] { SearchRes o; e.search(r, o); return o; };
      auto o = go(); CHECK(o.refs.size() == 5 && o.total == 5 && o.exts.size() == 4);
      r.text = L"sous"; o = go(); CHECK(o.refs.size() == 2 && o.total == 5); r.text = L"projets"; CHECK(go().refs.empty());  // le nom du dossier affiché ne compte pas
      r.text = L"rapport !sous"; CHECK(go().refs.size() == 2); r.text = L""; r.kinds = {"txt"}; o = go(); CHECK(o.refs.size() == 2 && o.exts.size() == 4); r.scopeId = ROOT_ID; CHECK(go().total == 6);
      SearchReq k; k.text = L"rapport"; k.kinds = {"docx"}; SearchRes p; e.search(k, p); CHECK(p.refs.size() == 1 && p.total == 4); k.text = L""; k.kinds = {"/"}; e.search(k, p); CHECK(p.refs.size() == 3); }
    // mises à jour
    Delta d; d.id = 106; d.parent = 5; d.name = "deplace"; d.attr = A_DIR; v->apply(d);
    CHECK(find(e, L"img10")[0] == L"C:\\deplace\\img10.png" && v->size[v->find(100)] == 5000030 && v->size[v->find(106)] == 15 && v->size[0] == 5000076);
    d = {}; d.id = 102; d.removed = true; v->apply(d);
    CHECK(find(e, L"final").empty() && v->size[0] == 76 && v->files[v->find(100)] == 2);
    d = {}; d.id = 200; d.parent = 106; d.name = toUtf8(L"nouveau é.txt"); d.size = 4; v->apply(d);
    CHECK(find(e, L"nouveau e").size() == 1 && v->size[v->find(106)] == 19);
    d = {}; d.id = 200; d.metaOnly = true; d.size = 104; v->apply(d); CHECK(v->size[v->find(106)] == 119);
    // cache aller-retour + compactage
    wchar_t tmp[MAX_PATH]; GetTempPathW(MAX_PATH, tmp); wstring f = wstring(tmp) + L"filo-test.bin"; v->serial = 42; v->journalId = 7; v->nextUsn = 9;
    CHECK(v->save(f)); auto w = std::make_shared<Volume>(); w->serial = 42; CHECK(w->load(f) && w->nextUsn == 9 && w->live() == v->live());
    w->compact(); Engine e2; e2.vols.push_back(w); CHECK(w->dead == 0 && find(e2, L"") == find(e, L"") && w->size[0] == v->size[0]);
    { std::fstream s(f, std::ios::in | std::ios::out | std::ios::binary); s.seekp(120); s.write("\xff\xff\xff\xff\xff\xff\xff\xff", 8); }
    Volume bad; bad.serial = 42; CHECK(!bad.load(f)); bad.serial = 1; CHECK(!bad.load(f)); DeleteFileW(f.c_str());
    // volumes sans journal : accès par chemin
    { auto p = std::make_shared<Volume>(); p->ntfs = false; vector<Batch> k(1); add(k[0], 16, 5, L"Été", 0, A_DIR); add(k[0], 17, 5, L"ete", 0, A_DIR); add(k[0], 18, 16, L"Note.TXT", 3); add(k[0], 19, 17, L"b.txt", 4); p->build(k); p->indexKids();
      CHECK(p->findPath(L"") == 0 && p->id[p->findPath(L"Été\\note.txt")] == 18 && p->id[p->findPath(L"ETE\\B.txt")] == 19 && p->findPath(L"ete\\note.txt") == NONE && p->nextId == 20);
      for (u32 i = 0; i < 5000; i++) { Delta x; x.id = p->nextId; x.parent = 16; x.name = "f" + std::to_string(i); x.size = 1; p->apply(x); }
      CHECK(p->files[p->find(16)] == 5001 && p->findPath(L"été\\F4999") != NONE);
      Delta x; x.id = 16; x.parent = 17; x.name = toUtf8(L"Été"); x.attr = A_DIR; p->apply(x); CHECK(p->findPath(L"été\\note.txt") == NONE && p->id[p->findPath(L"ete\\été\\note.txt")] == 18 && p->size[p->find(17)] == 5007);
      x = {}; x.id = 17; x.removed = true; p->apply(x); CHECK(p->prune() == 5003 && p->live() == 1 && p->size[0] == 0); p->compact(); CHECK(p->count() == 1 && p->findPath(L"ete") == NONE); }
    // chaînes
    CHECK(toWide(toUtf8(L"aé€\U0001F600")) == L"aé€\U0001F600" && naturalCmp(L"img2", L"img10") < 0 && naturalCmp(L"a", L"a") == 0 && naturalCmp(L"a02", L"a2") == 0);
    CHECK(parentOf(L"C:\\a\\b") == L"C:\\a" && parentOf(L"C:\\a") == L"C:\\" && parentOf(L"C:\\").empty() && parentOf(L"\\\\srv\\part").empty() && parentOf(L"\\\\srv\\part\\x") == L"\\\\srv\\part");
    // balayage vectoriel contre version naïve
    vector<Batch> rb(1); u32 rng = 1; auto rnd = [&] { rng = rng * 1664525 + 1013904223; return rng >> 16; };
    vector<string> names; for (u32 i = 0; i < 60000; i++) { wstring n; for (u32 k = 1 + rnd() % 40; k--;) n += L"abc"[rnd() % 3]; names.push_back(toUtf8(n)); add(rb[0], 100 + i, 5, n.c_str(), 1); }
    auto rv = std::make_shared<Volume>(); rv->build(rb); Engine e3; e3.vols.push_back(rv);
    for (auto* q : {L"a", L"ab", L"abc", L"aabbcc", L"abcabcabc", L"cccccccccccc"}) { size_t k = 0; for (auto& n : names) k += n.find(toUtf8(q)) != string::npos; CHECK(find(e3, q).size() == k); }
    CHECK(newerVersion(L"v0.4.0", L"0.3.0") && newerVersion(L"0.3.1", L"0.3") && newerVersion(L"v0.10.0", L"0.9.9") && !newerVersion(L"v0.3.0", L"0.3.0") && !newerVersion(L"v0.3", L"0.3.0") && !newerVersion(L"v0.2.9", L"0.3.0") && !newerVersion(L"latest", L"0.3.0") && !newerVersion(L"v1.", L"0.3.0") && !newerVersion(L"", L"0.3.0"));
    translations(); zipRoundTrip();
    printf("%d verifications, %d echecs\n", passed, failed);
}
static void queries(Engine& e) {
    printf("%-28s %10s %9s\n", "requete", "resultats", "ms (med.)");
    for (auto* q : {L"e", L"rapport", L"rapport final", L"ext:pdf", L"*.dll", L"system32\\drivers", L"taille:>100mo", L"date:semaine type:doc", L"introuvablexyz", L""}) {
        SearchReq r; r.text = q; SearchRes o; vector<double> t;
        for (int i = 0; i < 15; i++) { e.search(r, o); t.push_back(o.ms); }
        std::sort(t.begin(), t.end()); printf("%-28ls %10zu %9.2f\n", *q ? q : L"(tout)", o.refs.size(), t[7]);
    }
}
static void verify(Volume& v) {  // l'index doit désigner des fichiers réels
    int ok = 0, n = 0; u32 rng = 12345;
    while (n < 2000) { rng = rng * 1664525 + 1013904223; u32 e = 1 + rng % (v.count() - 1); if (v.attr[e] & A_DEAD || !v.reach(e)) continue; n++; ok += GetFileAttributesW((L"\\\\?\\" + v.path(e)).c_str()) != INVALID_FILE_ATTRIBUTES; }
    printf("echantillon verifie sur disque : %d/%d chemins valides\n", ok, n);
}
int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8); foldTable();
    wstring cmd = argc > 1 ? argv[1] : L"test"; wchar_t L = argc > 2 ? towupper(argv[2][0]) : 'C';
    if (cmd == L"--mft" && argc > 3) return mftHelperMain(L, argv[3]);
    if (cmd == L"zip" && argc > 2) return zipMain(argv[2], argc > 3 ? argv[3] : L"");
    if (cmd == L"zipw" && argc > 3) return zipWriteMain(argv[2], argv[3]);
    if (cmd == L"version") { double t = nowMs(); wstring v = latestRelease(); printf("GitHub : %s (%.0f ms), plus récente que " "%s : %s\n", v.empty() ? "injoignable" : toUtf8(v).c_str(), nowMs() - t, toUtf8(APP_VERSION).c_str(), newerVersion(v, APP_VERSION) ? "oui" : "non"); return v.empty(); }
    if (cmd == L"test") { unit(); return failed; }
    if (cmd == L"walk" || cmd == L"mft") {
        Engine e; auto v = std::make_shared<Volume>(); v->letter = L; vector<Batch> b; wstring err; double t0 = nowMs();
        if (cmd == L"walk" ? !walkVolume(L, true, cpuCount(), b, nullptr) : !mftFromHelper(nullptr, L, b, err)) { printf("echec : %s\n", toUtf8(err).c_str()); return 1; }
        double t1 = nowMs(); v->build(b); double t2 = nowMs(); e.vols.push_back(v);
        printf("%u entrees | lecture %.0f ms | construction %.0f ms | noms %.1f Mo\n", v->live(), t1 - t0, t2 - t1, v->names.size() / 1048576.0);
        verify(*v); wstring f = appDataDir(true) + L"\\bench.bin"; t0 = nowMs(); v->save(f); t1 = nowMs(); Volume w; bool ok = w.load(f); printf("cache : ecriture %.0f ms, lecture %.0f ms (%s)\n", t1 - t0, nowMs() - t1, ok ? "ok" : "ECHEC"); DeleteFileW(f.c_str());
        queries(e); return 0;
    }
    if (cmd == L"net") {
        auto v = std::make_shared<Volume>(); v->letter = L; v->ntfs = false; vector<Batch> b; int th = argc > 3 ? _wtoi(argv[3]) : 6; double t0 = nowMs(); std::atomic<u32> n{0}; std::atomic<bool> end{false};
        std::thread p([&] { for (int i = 1; !end; i++) { Sleep(100); if (i % 100 == 0) { printf("  %5.0f s  %u\n", (nowMs() - t0) / 1000, n.load()); fflush(stdout); } } });
        bool ok = walkShare(wstring(1, L) + L":\\", ROOT_ID, 16, th, b, &n, nullptr); end = true; p.join(); double t1 = nowMs(); if (!ok) { printf("connexion perdue\n"); return 1; }
        v->build(b); v->indexKids(); printf("%c: %u entrees en %.1f s (%d threads), construction %.0f ms\n", (char)L, v->live(), (t1 - t0) / 1000, th, nowMs() - t1); verify(*v); return 0;
    }
    if (cmd == L"notify") {
        namespace fs = std::filesystem; Engine e; e.pretendNet = e.only = L; fs::path d = wstring(1, L) + L":\\"; e.start();
        auto wait = [&](const char* what, auto f, int ms = 8000) { double t = nowMs(); while (nowMs() - t < ms) { if (f()) { printf("%-44s %5.0f ms\n", what, nowMs() - t); return; } Sleep(5); } printf("%-44s ECHEC\n", what); failed++; };
        auto is = [&](const wchar_t* q, std::initializer_list<const wchar_t*> w) { auto r = find(e, q); if (r.size() != w.size()) return false; for (auto* x : w) if (std::find(r.begin(), r.end(), wstring(1, L) + L":\\" + x) == r.end()) return false; return true; };
        auto live = [&] { for (auto& s : e.status()) if (s.letter == L) return s.live; return false; }; wait("scan et ecoute", live);
        auto put = [&](const fs::path& p, int n) { std::ofstream(p) << string(n, 'x'); }; auto root = [&] { ReadGuard g(e.lock); return e.vols[0]->size[0]; };
        fs::create_directories(d / L"zq-un" / L"deux"); put(d / L"zq-un" / L"deux" / L"zq-été.txt", 10); wait("creation de dossiers et fichier", [&] { return is(L"zq-ete", {L"zq-un\\deux\\zq-été.txt"}) && root() == 10; });
        put(d / L"zq-un" / L"deux" / L"zq-été.txt", 70); wait("changement de taille", [&] { return root() == 70; });
        fs::rename(d / L"zq-un", d / L"zq-trois"); wait("renommage d'un dossier plein", [&] { return is(L"zq-ete", {L"zq-trois\\deux\\zq-été.txt"}) && is(L"zq-un", {}); });
        fs::create_directory(d / L"zq-autre"); fs::rename(d / L"zq-trois" / L"deux", d / L"zq-autre" / L"bougé"); wait("deplacement d'un dossier plein", [&] { return is(L"zq-ete", {L"zq-autre\\bougé\\zq-été.txt"}) && root() == 70; });
        fs::rename(d / L"zq-autre", d / L"ZQ-AUTRE"); wait("changement de casse", [&] { return is(L"dossier:zq-autre", {L"ZQ-AUTRE"}); });
        fs::create_directory(d / L"zq-lot"); for (int i = 0; i < 3000; i++) put(d / L"zq-lot" / (L"zq-f" + std::to_wstring(i)), 1); wait("3000 fichiers crees", [&] { return find(e, L"zq-f").size() == 3000 && root() == 3070; });
        fs::remove_all(d / L"zq-lot"); wait("3000 fichiers supprimes", [&] { return find(e, L"zq-f").empty() && root() == 70; });
        fs::remove_all(d / L"zq-autre"); fs::remove_all(d / L"zq-trois"); wait("suppression", [&] { return find(e, L"zq-").empty() && root() == 0 && e.total() == 1; });
        // coupure : le dossier derrière le disque d'essai disparaît puis revient avec un contenu différent
        put(d / L"zq-avant.txt", 5); wait("fichier avant coupure", [&] { return is(L"zq-avant", {L"zq-avant.txt"}); });
        wchar_t dev[] = {L, L':', 0}, real[1024]; QueryDosDeviceW(dev, real, 1024); fs::path back = wstring(real).substr(4);  // \??\C:\...
        auto off = [&] { for (auto& s : e.status()) if (s.letter == L) return s.offline; return false; };
        fs::remove_all(back); wait("coupure detectee", off, 15000); printf("%-44s %s\n", "ancien index garde", is(L"zq-avant", {L"zq-avant.txt"}) ? "oui" : "non");
        fs::create_directory(back); put(back / L"zq-apres.txt", 5); wait("reconnexion et nouveau scan", [&] { return live() && is(L"zq-a", {L"zq-apres.txt"}); }, 330000); fs::remove(back / L"zq-apres.txt");
        printf("%d echec(s)\n", failed); return failed;
    }
    if (cmd == L"live") {
        Engine e; double t0 = nowMs(); e.start(); auto wait = [&](auto f, int ms) { double t = nowMs(); while (nowMs() - t < ms) { if (f()) return nowMs() - t; Sleep(5); } return -1.0; };
        wait([&] { return e.total() > 0; }, 300000); printf("index utilisable apres %.0f ms (%s entrees)\n", nowMs() - t0, toUtf8(fmtCount(e.total())).c_str());
        wait([&] { for (auto& s : e.status()) if (s.letter == L) return s.live; return false; }, 60000); printf("journal rattrape apres %.0f ms\n", nowMs() - t0);
        wchar_t tmp[MAX_PATH]; GetTempPathW(MAX_PATH, tmp); std::filesystem::path d = std::filesystem::canonical(tmp) / L"filo-live-tést"; std::filesystem::remove_all(d); std::filesystem::create_directory(d);
        auto n = [&](const wchar_t* q) { return find(e, q).size(); };
        std::ofstream(d / L"zqx-création.txt") << "hello"; printf("creation vue en %.0f ms\n", wait([&] { return n(L"zqx-creation") == 1; }, 5000));
        std::filesystem::rename(d / L"zqx-création.txt", d / L"zqx-renommé.txt"); printf("renommage vu en %.0f ms\n", wait([&] { return n(L"zqx-renomme") == 1 && n(L"zqx-creation") == 0; }, 5000));
        std::filesystem::rename(d, d.parent_path() / L"filo-live-bougé"); d = d.parent_path() / L"filo-live-bougé";
        printf("deplacement du dossier vu en %.0f ms\n", wait([&] { auto r = find(e, L"zqx-renomme"); return r.size() == 1 && r[0].find(L"bougé") != wstring::npos; }, 5000));
        std::filesystem::remove_all(d); printf("suppression vue en %.0f ms\n", wait([&] { return n(L"zqx-") == 0; }, 5000));
        e.saveAll(); queries(e); return 0;
    }
    return 1;
}
