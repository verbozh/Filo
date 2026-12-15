// Filo - adresses de serveurs, noms de fichiers distants et lecture des réponses FTP.
#include "remote.h"

static const wchar_t* SCHEME[] = {L"sftp", L"ftps", L"ftp"};
static const wchar_t BSL = 0xF05C;       // « \ » dans un nom distant
static const wchar_t RAW = 0xF700;       // octet qui n'est pas de l'UTF-8 : RAW + octet

// ================================================================ noms
static bool validUtf8(const string& s) { return s.empty() || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(), nullptr, 0) > 0; }
wstring nameFromServer(const string& s) {
    wstring o; if (validUtf8(s)) o = toWide(s); else for (u8 c : s) o += c < 0x80 ? (wchar_t)c : (wchar_t)(RAW + c);
    for (auto& c : o) if (c == L'\\') c = BSL;
    return o;
}
string nameToServer(const wstring& s) {
    string o; size_t from = 0;
    for (size_t i = 0; i <= s.size(); i++) if (i == s.size() || s[i] == BSL || (s[i] >= RAW + 0x80 && s[i] <= RAW + 0xFF)) {
        appendUtf8(o, s.data() + from, i - from); if (i < s.size()) o += s[i] == BSL ? '\\' : (char)(s[i] - RAW); from = i + 1;
    }
    return o;
}
wstring prettyName(const wstring& s) { wstring o = s; for (auto& c : o) if (c == BSL) c = L'\\'; else if (c >= RAW + 0x80 && c <= RAW + 0xFF) c -= RAW; return o; }
wstring safeLocalName(const wstring& s) {
    wstring o = prettyName(s); for (auto& c : o) if (c < 32 || wcschr(L"<>:\"/\\|?*", c)) c = L'_';
    for (size_t i = o.size(); i && (o[i - 1] == L'.' || o[i - 1] == L' '); i--) o[i - 1] = L'_';
    if (o.empty()) return L"_";
    wstring b = foldWide(o.substr(0, o.find(L'.'))); while (!b.empty() && b.back() == L' ') b.pop_back();
    for (auto* r : {L"con", L"prn", L"aux", L"nul", L"conin$", L"conout$"}) if (b == r) return L"_" + o;
    if (b.size() == 4 && (!b.compare(0, 3, L"com") || !b.compare(0, 3, L"lpt")) && iswdigit(b[3])) return L"_" + o;
    return o;
}

// ================================================================ adresses
static int defaultPort(Proto p) { return p == Proto::Sftp ? 22 : 21; }
int portOf(const Address& a) { return a.port ? a.port : defaultPort(a.proto); }
wstring rootOf(const Address& a) {
    wstring u = a.user; for (auto& c : u) if (c == L'\\') c = BSL;
    return wstring(SCHEME[(int)a.proto]) + L":\\\\" + (u.empty() ? L"" : u + L"@") + a.host + (a.port && a.port != defaultPort(a.proto) ? L":" + std::to_wstring(a.port) : L"");
}
// Ces valeurs finissent sur la ligne de commande de ssh : rien qui puisse y passer pour une option ou fermer un guillemet.
static bool validHost(const wstring& h) { if (h.empty() || h.size() > 253 || h[0] == L'-') return false; for (wchar_t c : h) if (!(iswalnum(c) || wcschr(L".-_:[]", c))) return false; return true; }
static bool validUser(const wstring& u) { if (!u.empty() && u[0] == L'-') return false; for (wchar_t c : u) if (c < 32 || c == L'"' || c == L'/') return false; return u.size() < 200; }
bool addressOf(const wstring& path, Address& a) {
    size_t s = remoteScheme(path); if (!s || isZip(path)) return false;
    a = {}; a.proto = path[0] == L's' ? Proto::Sftp : path[3] == L's' ? Proto::Ftps : Proto::Ftp; wstring h = remoteRoot(path).substr(s);
    if (size_t at = h.rfind(L'@'); at != wstring::npos) { a.user = h.substr(0, at); h = h.substr(at + 1); for (auto& c : a.user) if (c == BSL) c = L'\\'; }
    size_t c = h.rfind(L':'), k = h.rfind(L']');
    if (c != wstring::npos && (k == wstring::npos || c > k)) {
        wstring p = h.substr(c + 1); h = h.substr(0, c); if (p.empty() || p.size() > 5 || p.find_first_not_of(L"0123456789") != wstring::npos) return false;
        a.port = _wtoi(p.c_str()); if (a.port < 1 || a.port > 65535) return false; if (a.port == defaultPort(a.proto)) a.port = 0;
    }
    a.host = h; return validHost(h) && validUser(a.user);
}
static wstring percent(const wstring& s) {
    string o;
    for (size_t i = 0; i < s.size(); i++) { unsigned v; if (s[i] == L'%' && i + 2 < s.size() && iswxdigit(s[i + 1]) && iswxdigit(s[i + 2]) && swscanf_s(s.c_str() + i + 1, L"%2x", &v) == 1) o += (char)v, i += 2; else appendUtf8(o, &s[i], 1); }
    return toWide(o);
}
bool fromUrl(const wstring& url, wstring& path, wstring& password) {
    wstring u = url; for (auto& c : u) if (c == L'/') c = L'\\';
    size_t e = u.find(L":\\\\"); if (e == wstring::npos || e < 3 || e > 4) return false;
    for (size_t i = 0; i < e; i++) u[i] = (wchar_t)towlower(u[i]);
    size_t s = remoteScheme(u); if (!s) return false;
    wstring root = remoteRoot(u), rest = u.substr(root.size()), h = root.substr(s), user; password.clear();
    if (size_t at = h.rfind(L'@'); at != wstring::npos) {
        user = h.substr(0, at); h = h.substr(at + 1); if (size_t c = user.find(L':'); c != wstring::npos) password = percent(user.substr(c + 1)), user = user.substr(0, c);
        user = percent(user);
    }
    for (auto& c : h) c = (wchar_t)towlower(c);
    Address a; if (!addressOf(u.substr(0, s) + h, a) || !validUser(user)) return false;
    a.user = user; wstring clean; for (wchar_t c : rest) if (c != L'\\' || clean.empty() || clean.back() != L'\\') clean += c;
    while (!clean.empty() && clean.back() == L'\\') clean.pop_back();
    path = rootOf(a) + clean; return true;
}
wstring toUrl(const wstring& p) { if (!isRemote(p)) return p; if (isZip(p)) return zipFile(p) + prettyName(p.substr(remoteRoot(p).size())); wstring o = p; for (auto& c : o) if (c == L'\\') c = L'/'; return prettyName(o); }
string serverPath(const wstring& p) {
    wstring r = p.substr(remoteRoot(p).size()); if (r.empty()) return "/";
    string o; for (size_t i = 1;;) { size_t e = r.find(L'\\', i); o += "/" + nameToServer(r.substr(i, e == wstring::npos ? e : e - i)); if (e == wstring::npos) return o; i = e + 1; }
}
string joinServer(const string& d, const string& n) { return d.empty() || d.back() == '/' ? d + n : d + "/" + n; }
string parentServer(const string& p) { size_t i = p.rfind('/'); return i == string::npos || !i ? "/" : p.substr(0, i); }

// ================================================================ listes FTP
static u32 utc(int y, int mo, int d, int h, int mi, int s) { SYSTEMTIME t{(WORD)y, (WORD)mo, 0, (WORD)d, (WORD)h, (WORD)mi, (WORD)s, 0}; FILETIME f; return SystemTimeToFileTime(&t, &f) ? ftToUnix((u64)f.dwHighDateTime << 32 | f.dwLowDateTime) : 0; }
static bool goodName(const string& n) { return !n.empty() && n != "." && n != ".." && n.find('/') == string::npos && n.find('\0') == string::npos; }
bool parseMlsdLine(const string& line, RItem& o) {
    o = {}; size_t sp = line.find(' '); if (sp == string::npos) return false;
    o.name = line.substr(sp + 1); bool skip = false;
    for (size_t i = 0; i < sp;) {
        size_t e = std::min(line.find(';', i), sp), q = line.find('=', i);
        if (q < e) {
            string k = line.substr(i, q - i), v = line.substr(q + 1, e - q - 1), lv = v; for (auto* s : {&k, &lv}) for (auto& c : *s) c = (char)tolower((u8)c);
            if (k == "type") { if (lv == "dir") o.dir = true; else if (lv == "cdir" || lv == "pdir") skip = true; else if (lv.find("link") != string::npos) o.link = true; }
            else if (k == "size") o.size = _strtoui64(v.c_str(), nullptr, 10);
            else if (k == "unix.mode") o.mode = (u32)strtoul(v.c_str(), nullptr, 8) & 07777;
            else if (k == "modify" && v.size() >= 14) { int y, mo, d, h, mi, s; if (sscanf_s(v.c_str(), "%4d%2d%2d%2d%2d%2d", &y, &mo, &d, &h, &mi, &s) == 6) o.mtime = utc(y, mo, d, h, mi, s); }
        }
        i = e + 1;
    }
    if (o.dir) o.size = 0;
    return !skip && goodName(o.name);
}
bool parseListLine(const string& l, RItem& o, int year, int month) {
    o = {}; vector<std::pair<size_t, size_t>> w;
    for (size_t i = 0; i < l.size() && w.size() < 9;) { while (i < l.size() && l[i] == ' ') i++; size_t e = i; while (e < l.size() && l[e] != ' ') e++; if (e > i) w.push_back({i, e}); i = e; }
    auto word = [&](size_t i) { return l.substr(w[i].first, w[i].second - w[i].first); }; if (w.size() < 4) return false;
    if (isdigit((u8)l[0])) {  // Windows : 01-31-24  10:33AM  <DIR>  nom
        int a, b, y, h, mi; char ap = 0; if (sscanf_s(word(0).c_str(), "%d-%d-%d", &a, &b, &y) != 3 || sscanf_s(word(1).c_str(), "%d:%d%c", &h, &mi, &ap, 1) < 2) return false;
        if (y < 100) y += y < 70 ? 2000 : 1900;
        if (ap == 'P' && h < 12) h += 12; else if (ap == 'A' && h == 12) h = 0;
        o.dir = word(2)[0] == '<'; o.link = o.dir && word(2) != "<DIR>"; if (!o.dir) o.size = _strtoui64(word(2).c_str(), nullptr, 10);
        o.mtime = utc(y, a, b, h, mi, 0); o.name = l.substr(w[3].first); return goodName(o.name);
    }
    if (!strchr("-dlbcps", l[0]) || w[0].second - w[0].first < 10) return false;
    static const char* M[] = {"jan", "feb", "mar", "apr", "may", "jun", "jul", "aug", "sep", "oct", "nov", "dec"};
    for (size_t k = 2; k + 3 < w.size() && k < 6; k++) {  // le mois repère les colonnes, quel que soit leur nombre avant lui
        string m = word(k + 1), sz = word(k), t = word(k + 3); for (auto& c : m) c = (char)tolower((u8)c);
        int mo = 0; for (int i = 0; i < 12; i++) if (m == M[i]) mo = i + 1;
        if (!mo || sz.find_first_not_of("0123456789") != string::npos) continue;
        int d = atoi(word(k + 2).c_str()), h = 0, mi = 0, y = year; if (sscanf_s(t.c_str(), "%d:%d", &h, &mi) == 2) { if (mo > month) y--; } else h = mi = 0, y = atoi(t.c_str());
        o.size = _strtoui64(sz.c_str(), nullptr, 10); o.mtime = utc(y, mo, d, h, mi, 0); o.dir = l[0] == 'd'; o.link = l[0] == 'l'; if (o.dir) o.size = 0;
        static const u32 B[] = {0400, 0200, 0100, 040, 020, 010, 04, 02, 01}; for (int i = 0; i < 9; i++) if (l[i + 1] != '-' && l[i + 1] != 'S' && l[i + 1] != 'T') o.mode |= B[i];
        o.name = l.substr(std::min(l.size(), w[k + 3].second + 1)); if (o.link) if (size_t a = o.name.find(" -> "); a != string::npos) o.name.resize(a);
        return goodName(o.name);
    }
    return false;
}
