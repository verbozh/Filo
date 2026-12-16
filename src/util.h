// Filo - types de base, chaînes, pool de threads.
#pragma once
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// Nom du produit : le seul endroit à changer pour renommer l'application.
#define APP_NAME L"Filo"
#define APP_VERSION L"0.4.1"

using u8 = uint8_t; using u16 = uint16_t; using u32 = uint32_t; using u64 = uint64_t;
using i32 = int32_t; using i64 = int64_t;
using std::string; using std::string_view; using std::wstring; using std::wstring_view; using std::vector;

// ---------------------------------------------------------------- temps
inline double nowMs() {
    static const double k = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return 1000.0 / f.QuadPart; }();
    LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart * k;
}
// FILETIME (100 ns depuis 1601) <-> secondes Unix sur 32 bits
inline u32 ftToUnix(u64 ft) { const u64 e = 116444736000000000ull; return ft <= e ? 0 : (u32)std::min<u64>((ft - e) / 10000000, 0xFFFFFFFFu); }
inline u64 unixToFt(u32 s) { return (u64)s * 10000000ull + 116444736000000000ull; }

// ---------------------------------------------------------------- verrous
struct RWLock { SRWLOCK l = SRWLOCK_INIT; };
struct ReadGuard { RWLock& r; ReadGuard(RWLock& x) : r(x) { AcquireSRWLockShared(&r.l); } ~ReadGuard() { ReleaseSRWLockShared(&r.l); } };
struct WriteGuard { RWLock& r; WriteGuard(RWLock& x) : r(x) { AcquireSRWLockExclusive(&r.l); } ~WriteGuard() { ReleaseSRWLockExclusive(&r.l); } };
struct Handle {
    HANDLE h = INVALID_HANDLE_VALUE;
    Handle() {} Handle(HANDLE x) : h(x) {}
    Handle(const Handle&) = delete; Handle& operator=(const Handle&) = delete;
    ~Handle() { close(); }
    void close() { if (*this) CloseHandle(h); h = INVALID_HANDLE_VALUE; }
    explicit operator bool() const { return h && h != INVALID_HANDLE_VALUE; }
};

// ---------------------------------------------------------------- UTF-16 <-> (W)UTF-8
// Les noms NTFS peuvent contenir des surrogates isolés : on les encode tels quels
// (WTF-8) pour que l'aller-retour soit toujours exact.
inline void putUtf8(string& o, u32 c) {
    if (c < 0x80) o += (char)c;
    else if (c < 0x800) { o += (char)(0xC0 | c >> 6); o += (char)(0x80 | (c & 63)); }
    else if (c < 0x10000) { o += (char)(0xE0 | c >> 12); o += (char)(0x80 | ((c >> 6) & 63)); o += (char)(0x80 | (c & 63)); }
    else { o += (char)(0xF0 | c >> 18); o += (char)(0x80 | ((c >> 12) & 63)); o += (char)(0x80 | ((c >> 6) & 63)); o += (char)(0x80 | (c & 63)); }
}
inline void appendUtf8(string& o, const wchar_t* s, size_t n) {
    for (size_t i = 0; i < n; i++) {
        u32 c = s[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < n && s[i + 1] >= 0xDC00 && s[i + 1] < 0xE000) c = 0x10000 + ((c - 0xD800) << 10) + (s[++i] - 0xDC00);
        putUtf8(o, c);
    }
}
inline string toUtf8(wstring_view s) { string o; o.reserve(s.size() + 8); appendUtf8(o, s.data(), s.size()); return o; }
inline u32 nextUtf8(const char*& p, const char* e) {
    u8 c = (u8)*p++;
    if (c < 0x80) return c;
    int n = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
    u32 r = c & (0x3F >> n);
    while (n-- && p < e) r = r << 6 | ((u8)*p++ & 63);
    return r;
}
inline wstring toWide(string_view s) {
    wstring o; o.reserve(s.size());
    for (const char *p = s.data(), *e = p + s.size(); p < e;) {
        u32 c = nextUtf8(p, e);
        if (c >= 0x10000) { c -= 0x10000; o += (wchar_t)(0xD800 + (c >> 10)); o += (wchar_t)(0xDC00 + (c & 1023)); }
        else o += (wchar_t)c;
    }
    return o;
}

// ---------------------------------------------------------------- repli (minuscules + sans accents)
// « Élève » et « eleve » se replient sur la même chaîne : la recherche ignore casse et accents.
const u16* foldTable();
inline void foldAppend(string& o, string_view s) {
    const u16* t = foldTable();
    for (const char *p = s.data(), *e = p + s.size(); p < e;) {
        u8 b = (u8)*p;
        if (b < 0x80) { o += (char)t[b]; p++; continue; }
        u32 c = nextUtf8(p, e);
        if (c < 0x10000) { c = t[c]; if (!c) continue; }
        putUtf8(o, c);
    }
}
inline string foldUtf8(wstring_view s) { string o; foldAppend(o, toUtf8(s)); return o; }
inline wstring foldWide(wstring_view s) {
    const u16* t = foldTable(); wstring o; o.reserve(s.size());
    for (wchar_t c : s) if (wchar_t f = t[(u16)c]) o += f;
    return o;
}

// ---------------------------------------------------------------- parallélisme
// Pool minimal : parallelFor(n, f) exécute f(i) pour i dans [0,n) sur tous les cœurs.
void parallelFor(int n, const std::function<void(int)>& f, int maxThreads = 0);
int cpuCount();

// ---------------------------------------------------------------- formatage (français)
wstring fmtSize(u64 b);
wstring fmtCount(u64 n);
wstring fmtDate(u32 unixTime);
wstring fmtWhen(u32 unixTime);                       // « Aujourd'hui 13:49 », « Hier 18:02 », sinon la date seule
const wstring& typeName(const wstring& ext);         // « lnk » -> « Raccourci » ; thread d'interface
vector<wstring> extsNamed(const wstring& type);      // l'inverse, parmi les extensions connues ou déjà rencontrées
int naturalCmp(const wchar_t* a, const wchar_t* b);  // « 2 » avant « 10 », sur chaînes déjà repliées
wstring lastErrorText(DWORD e);
wstring appDataDir(bool local);
const wstring& profileName();  // variable FILO_PROFILE : réglages, index et instance séparés (tests)
bool newerVersion(const wstring& tag, const wstring& mine);  // « v0.4.0 » après « 0.3.0 » ; faux si l'une est illisible
wstring latestRelease();       // dernière version publiée sur GitHub (« v0.4.0 »), vide si injoignable

// Langue de l'interface : le français si Windows est en français, l'anglais sinon (FILO_LANG=fr ou en pour forcer).
bool english();
bool hasTranslation(const wchar_t* fr);                        // pour les tests
const wchar_t* tr(const wchar_t* fr);                          // texte affiché ; la table est dans lang.cpp
wstring trf(const wchar_t* fr, std::initializer_list<wstring> a);  // « {} » remplacés dans l'ordre : trf(L"Ouvrir {} ?", {q(nom)})
wstring q(const wstring& s);                                   // « nom » ou “name”
wstring keysText(const wstring& k);                            // « Ctrl+Maj+E » -> « Ctrl+Shift+E »

inline wstring extOf(wstring_view n) {  // extension en minuscules, sans le point
    size_t d = n.rfind(L'.');
    if (d == wstring_view::npos || d == 0 || d + 1 >= n.size()) return L"";
    return foldWide(n.substr(d + 1));
}
// Serveurs : « sftp:\\moi@hote:22\var\www ». Même forme qu'un chemin Windows, pour que parentOf, leafOf et joinPath s'appliquent.
// Une archive .zip est traitée comme un serveur : « zip:\\ » suivi du chemin de l'archive, ses « \ » remplacés par U+F05C.
inline size_t remoteScheme(wstring_view p) { for (wstring_view s : {L"sftp:\\\\", L"ftps:\\\\", L"ftp:\\\\", L"zip:\\\\"}) if (p.size() > s.size() && !p.compare(0, s.size(), s)) return s.size(); return 0; }
inline bool isRemote(wstring_view p) { return p.size() > 6 && (p[0] == L's' || p[0] == L'f' || p[0] == L'z') && remoteScheme(p); }
inline bool isZip(wstring_view p) { return p.size() > 6 && !p.compare(0, 6, L"zip:\\\\"); }
inline wstring remoteRoot(const wstring& p) { size_t s = remoteScheme(p); return s ? p.substr(0, p.find(L'\\', s)) : L""; }
inline wstring zipFile(const wstring& p) { wstring f = remoteRoot(p).substr(6); for (auto& c : f) if (c == 0xF05C) c = L'\\'; return f; }  // l'archive elle-même
inline wstring zipPath(wstring f) { for (auto& c : f) if (c == L'\\') c = 0xF05C; return L"zip:\\\\" + f; }
inline bool isServerRoot(const wstring& p) { return p.size() > 2 && p.rfind(L"\\\\", 0) == 0 && p.find(L'\\', 2) == wstring::npos && p[2] != L'?' && p[2] != L'.'; }  // « \\serveur » : on y voit ses partages
inline wstring parentOf(const wstring& p) {
    if (isRemote(p)) { size_t r = remoteRoot(p).size(), i = p.find_last_of(L'\\'); return p.size() > r ? p.substr(0, std::max(i, r)) : isZip(p) ? parentOf(zipFile(p)) : L""; }
    if (p.size() <= 3) return L"";
    size_t i = p.find_last_of(L'\\');
    if (i == wstring::npos) return L"";
    if (p.rfind(L"\\\\", 0) == 0) { size_t a = p.find(L'\\', 2); if (a == wstring::npos || i <= a) return L""; }
    return i == 2 ? p.substr(0, 3) : p.substr(0, i);
}
inline wstring leafOf(const wstring& p) { size_t i = p.find_last_of(L'\\'); return i == wstring::npos || i + 1 >= p.size() ? p : p.substr(i + 1); }
inline wstring joinPath(const wstring& a, const wstring& b) { return a.empty() ? b : a.back() == L'\\' ? a + b : a + L"\\" + b; }
