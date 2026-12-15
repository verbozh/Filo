#include "util.h"
#include <shlobj.h>
#include <winhttp.h>

const u16* foldTable() {
    static const vector<u16> table = [] {
        vector<wchar_t> in(65536), low(65536);
        for (int i = 0; i < 65536; i++) in[i] = (wchar_t)i;
        in[0] = L' ';
        LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, in.data(), 65536, low.data(), 65536, nullptr, nullptr, 0);
        vector<u16> t(65536);
        for (int i = 0; i < 65536; i++) t[i] = low[i];
        auto strip = [&](int a, int b) {  // lettre accentuée -> lettre de base
            for (int i = a; i <= b; i++) {
                wchar_t c = low[i], d[8];
                if (FoldStringW(MAP_COMPOSITE, &c, 1, d, 8) > 1) t[i] = d[0];
            }
        };
        strip(0xC0, 0x24F); strip(0x1E00, 0x1EFF);
        for (int i = 0x300; i <= 0x36F; i++) t[i] = 0;  // diacritiques combinants (noms venant de macOS)
        t[0x2019] = t[0x2018] = '\''; t[0xA0] = ' ';
        return t;
    }();
    return table.data();
}

int cpuCount() { static int n = std::max(1u, std::thread::hardware_concurrency()); return n; }

namespace {
struct Pool {
    struct Job { const std::function<void(int)>* f; int n; std::atomic<int> next{0}, done{0}, users{0}; int limit; };
    std::mutex m; std::condition_variable cv; std::condition_variable fin; vector<Job*> jobs;
    Pool() { for (int i = 0; i < cpuCount() - 1; i++) std::thread([this] { run(); }).detach(); }
    static void work(Job& j) { for (int i; (i = j.next++) < j.n;) { (*j.f)(i); j.done++; } }
    Job* pick() { for (Job* j : jobs) if (j->next < j->n && j->users < j->limit) return j; return nullptr; }
    void run() {
        std::unique_lock l(m);
        for (;;) {
            Job* j = nullptr;
            cv.wait(l, [&] { return (j = pick()) != nullptr; });
            j->users++; l.unlock(); work(*j); l.lock(); j->users--; fin.notify_all();
        }
    }
};
}
void parallelFor(int n, const std::function<void(int)>& f, int maxThreads) {
    if (n <= 0) return;
    if (n == 1 || maxThreads == 1) { for (int i = 0; i < n; i++) f(i); return; }
    static Pool* pool = new Pool;  // jamais détruit : les threads vivent jusqu'à la fin du processus
    Pool::Job j; j.f = &f; j.n = n; j.limit = maxThreads ? maxThreads - 1 : 1 << 20;
    { std::lock_guard l(pool->m); pool->jobs.push_back(&j); }
    pool->cv.notify_all();
    Pool::work(j);
    std::unique_lock l(pool->m);
    std::erase(pool->jobs, &j);
    pool->fin.wait(l, [&] { return j.users == 0 && j.done == j.n; });
}

wstring fmtCount(u64 n) {
    wstring d = std::to_wstring(n), o; const wchar_t sep = english() ? L',' : 0x202F;
    for (size_t i = 0; i < d.size(); i++) { if (i && (d.size() - i) % 3 == 0) o += sep; o += d[i]; }
    return o;
}
wstring fmtSize(u64 b) {
    if (b < 1024) return std::to_wstring(b) + (english() ? L" B" : L" o");
    static const wchar_t* U[] = {L"Ko", L"Mo", L"Go", L"To", L"Po"}, *E[] = {L"KB", L"MB", L"GB", L"TB", L"PB"};
    double v = b / 1024.0; int u = 0;
    while (v >= 999.5 && u < 4) v /= 1024, u++;
    wchar_t s[32]; swprintf_s(s, v < 9.995 ? L"%.2f %s" : v < 99.95 ? L"%.1f %s" : L"%.0f %s", v, english() ? E[u] : U[u]);
    if (!english()) for (wchar_t* p = s; *p; p++) if (*p == '.') *p = ',';
    return s;
}
// En anglais, les formats courts de Windows : l'ordre jour/mois et l'heure sur 12 ou 24 h varient d'un pays à l'autre.
static wstring localDate(const SYSTEMTIME& s) { wchar_t b[64]; return GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &s, nullptr, b, 64, nullptr) ? b : L""; }
static wstring localTime(const SYSTEMTIME& s) { wchar_t b[64]; return GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &s, nullptr, b, 64) ? b : L""; }
wstring fmtDate(u32 t) {
    if (!t) return L"";
    u64 ft = unixToFt(t); SYSTEMTIME u, s;
    FileTimeToSystemTime((FILETIME*)&ft, &u); SystemTimeToTzSpecificLocalTime(nullptr, &u, &s);
    if (english()) return localDate(s) + L" " + localTime(s);
    wchar_t b[32]; swprintf_s(b, L"%02d/%02d/%04d %02d:%02d", s.wDay, s.wMonth, s.wYear, s.wHour, s.wMinute);
    return b;
}
wstring fmtWhen(u32 t) {
    if (!t) return L""; u64 ft = unixToFt(t), now; GetSystemTimePreciseAsFileTime((FILETIME*)&now); SYSTEMTIME u, s, n; i64 day[2]; int k = 0;
    for (u64* v : {&ft, &now}) { FileTimeToSystemTime((FILETIME*)v, &u); SYSTEMTIME& o = k ? n : s; SystemTimeToTzSpecificLocalTime(nullptr, &u, &o); SYSTEMTIME d{o.wYear, o.wMonth, 0, o.wDay}; FILETIME f; SystemTimeToFileTime(&d, &f); day[k++] = *(i64*)&f / 864000000000; }
    i64 ago = day[1] - day[0]; wchar_t b[40];
    if (english()) return ago == 0 || ago == 1 ? wstring(ago ? L"Yesterday " : L"Today ") + localTime(s) : localDate(s);
    if (ago == 0 || ago == 1) swprintf_s(b, L"%s %02d:%02d", ago ? L"Hier" : L"Aujourd'hui", s.wHour, s.wMinute); else swprintf_s(b, L"%02d/%02d/%04d", s.wDay, s.wMonth, s.wYear);
    return b;
}
static std::unordered_map<wstring, wstring>& typeNames() {
    static std::unordered_map<wstring, wstring> names = [] {
        std::unordered_map<wstring, wstring> m; m[L""] = tr(L"Fichier");
        auto add = [&](std::initializer_list<const wchar_t*> e, const wchar_t* fr, bool tag = false) {  // « Image PNG », “PNG image”
            const wstring n = tr(fr); for (auto* x : e) { wstring u = x; for (auto& c : u) c = towupper(c); if (!tag) m[x] = n; else if (english()) { wstring l = n; l[0] = towlower(l[0]); m[x] = u + L" " + l; } else m[x] = n + L" " + u; }
        };
        add({L"lnk"}, L"Raccourci"); add({L"url", L"website"}, L"Lien web"); add({L"txt", L"log"}, L"Texte"); add({L"md"}, L"Markdown"); add({L"ini", L"cfg", L"conf", L"inf"}, L"Configuration"); add({L"csv"}, L"Tableau CSV"); add({L"rtf"}, L"Texte RTF");
        add({L"doc", L"docx", L"docm", L"dotx"}, L"Word"); add({L"xls", L"xlsx", L"xlsm", L"xlsb", L"xltx"}, L"Excel"); add({L"ppt", L"pptx", L"pptm", L"ppsx"}, L"PowerPoint"); add({L"vsd", L"vsdx"}, L"Visio"); add({L"one"}, L"OneNote"); add({L"accdb", L"mdb"}, L"Access"); add({L"msg", L"eml"}, L"E-mail"); add({L"pst", L"ost"}, L"Données Outlook");
        add({L"jpg", L"jpeg", L"png", L"gif", L"bmp", L"webp", L"tif", L"tiff", L"svg", L"heic", L"psd"}, L"Image", true); add({L"ico"}, L"Icône"); add({L"mp4", L"mkv", L"avi", L"mov", L"wmv", L"webm"}, L"Vidéo", true); add({L"mp3", L"wav", L"flac", L"m4a", L"ogg", L"wma"}, L"Audio", true);
        add({L"zip", L"7z", L"rar", L"tar", L"gz", L"cab"}, L"Archive", true); add({L"iso", L"vhd", L"vhdx"}, L"Disque", true); add({L"exe", L"com"}, L"Application"); add({L"msi", L"msix", L"appx"}, L"Installeur"); add({L"dll"}, L"Bibliothèque"); add({L"sys"}, L"Pilote"); add({L"ttf", L"otf", L"ttc"}, L"Police");
        add({L"ps1", L"psm1"}, L"PowerShell"); add({L"bat", L"cmd"}, L"Script Windows"); add({L"vbs"}, L"Script VBS"); add({L"reg"}, L"Registre"); add({L"rdp"}, L"Bureau à distance"); add({L"html", L"htm"}, L"Page web"); add({L"tmp"}, L"Temporaire"); add({L"bak"}, L"Sauvegarde");
        return m;
    }();
    return names;
}
vector<wstring> extsNamed(const wstring& type) { vector<wstring> v; for (auto& [e, n] : typeNames()) if (n == type) v.push_back(e); std::sort(v.begin(), v.end()); return v; }
const wstring& typeName(const wstring& ext) {
    auto& names = typeNames(); auto i = names.find(ext); if (i == names.end()) { wstring u = ext; for (auto& c : u) c = towupper(c); if (u.size() > 12) u = tr(L"Fichier"); i = names.emplace(ext, u).first; }  // inconnu : l'extension elle-même
    return i->second;
}
int naturalCmp(const wchar_t* a, const wchar_t* b) {
    auto dig = [](wchar_t c) { return c >= '0' && c <= '9'; };
    for (;;) {
        if (dig(*a) && dig(*b)) {
            while (*a == '0' && dig(a[1])) a++;
            while (*b == '0' && dig(b[1])) b++;
            const wchar_t *x = a, *y = b;
            while (dig(*x)) x++;
            while (dig(*y)) y++;
            if (x - a != y - b) return x - a < y - b ? -1 : 1;
            for (; a < x; a++, b++) if (*a != *b) return *a < *b ? -1 : 1;
            continue;
        }
        if (*a != *b) return *a < *b ? -1 : 1;
        if (!*a) return 0;
        a++; b++;
    }
}
wstring lastErrorText(DWORD e) {
    wchar_t b[512] = {};
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, e, 0, b, 512, nullptr);
    wstring s = b;
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    return s;
}
const wstring& profileName() {
    static const wstring p = [] { wchar_t b[64]; DWORD n = GetEnvironmentVariableW(L"FILO_PROFILE", b, 64); return n && n < 64 ? L"-" + wstring(b, n) : wstring(); }();
    return p;
}
static vector<int> versionParts(const wstring& v) {
    vector<int> o; size_t i = !v.empty() && (v[0] == L'v' || v[0] == L'V');
    while (i < v.size()) { if (!iswdigit(v[i]) || o.size() > 8) return {}; int n = 0; while (i < v.size() && iswdigit(v[i]) && n < 100000) n = n * 10 + (v[i++] - L'0'); o.push_back(n); if (i < v.size() && (v[i++] != L'.' || i == v.size())) return {}; }
    return o;
}
bool newerVersion(const wstring& tag, const wstring& mine) { auto a = versionParts(tag), b = versionParts(mine); if (a.empty() || b.empty()) return false; a.resize(std::max(a.size(), b.size())); b.resize(a.size()); return a > b; }
// Une requête à l'API publique de GitHub. Elle ne transmet que « Filo/version » comme nom de programme.
wstring latestRelease() {
    string body; HINTERNET s = WinHttpOpen(L"Filo/" APP_VERSION, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0), c = nullptr, r = nullptr;
    if (s) WinHttpSetTimeouts(s, 10000, 10000, 10000, 10000), c = WinHttpConnect(s, L"api.github.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (c) r = WinHttpOpenRequest(c, L"GET", L"/repos/verbozh/Filo/releases/latest", nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (r && WinHttpSendRequest(r, L"Accept: application/vnd.github+json\r\n", (DWORD)-1, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(r, nullptr)) {
        DWORD code = 0, n = sizeof code; WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &code, &n, WINHTTP_NO_HEADER_INDEX);
        if (code == 200) for (char b[8192]; body.size() < (1 << 20);) { DWORD k = 0; if (!WinHttpReadData(r, b, sizeof b, &k) || !k) break; body.append(b, k); }
    }
    for (HINTERNET h : {r, c, s}) if (h) WinHttpCloseHandle(h);
    size_t a = body.find("\"tag_name\""); if (a == string::npos) return L""; a = body.find('"', body.find(':', a)); if (a == string::npos) return L"";
    size_t e = body.find('"', a + 1); if (e == string::npos || e - a > 32) return L""; wstring t = toWide(body.substr(a + 1, e - a - 1));
    return versionParts(t).empty() ? L"" : t;
}

wstring appDataDir(bool local) {
    PWSTR p = nullptr; wstring r;
    if (SUCCEEDED(SHGetKnownFolderPath(local ? FOLDERID_LocalAppData : FOLDERID_RoamingAppData, 0, nullptr, &p))) r = p;
    CoTaskMemFree(p);
    r += L"\\" APP_NAME + profileName(); CreateDirectoryW(r.c_str(), nullptr);
    return r;
}
