// Filo - SFTP. Windows fournit le client SSH (chiffrement, clés, ~/.ssh/config, hôtes connus) ; Filo parle le protocole SFTP v3 dans ses tuyaux.
#include "remote.h"
#include <map>
#include <sddl.h>
#include <wincrypt.h>

namespace {
enum : u8 { INIT = 1, VERSION = 2, OPEN = 3, CLOSE = 4, READ = 5, WRITE = 6, LSTAT = 7, FSTAT = 8, SETSTAT = 9, OPENDIR = 11, READDIR = 12, REMOVE = 13, MKDIR = 14, RMDIR = 15, REALPATH = 16, STAT = 17, RENAME = 18, READLINK = 19, STATUS = 101, HANDLE_ = 102, DATA = 103, NAME = 104, ATTRS = 105, EXTENDED = 200 };
constexpr u32 CHUNK = 32768, WINDOW = 64;

struct Buf {
    string s;
    Buf& b(u8 v) { s += (char)v; return *this; }
    Buf& n(u32 v) { for (int i = 24; i >= 0; i -= 8) s += (char)(v >> i); return *this; }
    Buf& q(u64 v) { return n((u32)(v >> 32)).n((u32)v); }
    Buf& str(string_view v) { n((u32)v.size()); s += v; return *this; }
};
[[noreturn]] void garbled() { throw RemoteError{L"Réponse du serveur illisible", true}; }
struct Rd {
    const string& s; size_t i = 0;
    void need(size_t n) const { if (s.size() - i < n) garbled(); }
    u32 n() { need(4); u32 v = 0; for (int k = 0; k < 4; k++) v = v << 8 | (u8)s[i++]; return v; }
    u64 q() { u64 h = n(); return h << 32 | n(); }
    string str() { u32 k = n(); need(k); string o = s.substr(i, k); i += k; return o; }
};
void attrs(Rd& r, RItem& o) {
    u32 f = r.n(); if (f & 1) o.size = r.q();
    if (f & 2) { o.uid = r.n(); o.gid = r.n(); }
    if (f & 4) { u32 m = r.n(); o.dir = (m & 0170000) == 0040000; o.link = (m & 0170000) == 0120000; o.mode = m & 07777; }
    if (f & 8) { r.n(); o.mtime = r.n(); }
    if (f & 0x80000000) for (u32 k = r.n(); k; k--) { r.str(); r.str(); }
    if (o.dir) o.size = 0;
}
wstring codeText(u32 c, const string& msg) {
    switch (c) { case 2: return L"introuvable"; case 3: return L"accès refusé"; case 8: return L"opération non prise en charge par le serveur"; }
    return msg.empty() || msg == "Failure" ? L"refusé par le serveur" : toWide(msg);
}
wstring sshPath() {
    wchar_t b[MAX_PATH]; GetSystemDirectoryW(b, MAX_PATH); wstring p = wstring(b) + L"\\OpenSSH\\ssh.exe"; if (GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) return p;
    return SearchPathW(nullptr, L"ssh.exe", nullptr, MAX_PATH, b, nullptr) ? b : L"";
}
wstring randomName() {
    HCRYPTPROV h; u64 v[2] = {}; if (!CryptAcquireContextW(&h, nullptr, nullptr, PROV_RSA_FULL, CRYPT_VERIFYCONTEXT)) return L"";
    BOOL ok = CryptGenRandom(h, sizeof v, (BYTE*)v); CryptReleaseContext(h, 0); if (!ok) return L"";
    wchar_t b[64]; swprintf_s(b, L"%016llx%016llx", v[0], v[1]); return b;
}
// Un tuyau dont le côté ssh est asynchrone, comme en crée sftp.exe.
bool asyncPipe(Handle& mine, Handle& his, const wstring& name, bool write) {
    wstring n = L"\\\\.\\pipe\\Filo-ssh-" + name; mine.h = CreateNamedPipeW(n.c_str(), (write ? PIPE_ACCESS_OUTBOUND : PIPE_ACCESS_INBOUND) | FILE_FLAG_FIRST_PIPE_INSTANCE, PIPE_TYPE_BYTE | PIPE_REJECT_REMOTE_CLIENTS, 1, 1 << 20, 1 << 20, 0, nullptr); if (!mine) return false;
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE}; his.h = CreateFileW(n.c_str(), write ? GENERIC_READ : GENERIC_WRITE, 0, &sa, OPEN_EXISTING, FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_ANONYMOUS, nullptr); return !!his;
}
wstring quoted(const wstring& s) { wstring o = L"\""; for (wchar_t c : s) if (c != L'"') o += c; for (size_t k = o.size(); k > 1 && o[k - 1] == L'\\'; k--) o += L'\\'; return o + L"\""; }

struct Sftp : Conn {
    Login l; std::mutex m, em; Handle proc, job, in, out, err, stop{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    std::thread errT, askT; string errText, outBuf; std::atomic<bool> canceled{false}; u32 id = 0; bool posix = false;
    explicit Sftp(const Login& x) : l(x) {}
    ~Sftp() override { abort(); SetEvent(stop.h); in.close(); if (errT.joinable()) errT.join(); if (askT.joinable()) askT.join(); }
    void abort() override { aborted = true; std::lock_guard g(m); if (job) TerminateJobObject(job.h, 1); if (proc) TerminateProcess(proc.h, 1); }

    // ---- questions de ssh : il lance Filo avec FILO_ASK, qui nous les transmet par un canal nommé
    string reply(const wstring& q) {
        wstring f = foldWide(q);
        if (f.find(L"(yes/no") != wstring::npos) {
            wstring print; if (size_t a = q.find(L"SHA256:"); a != wstring::npos) { size_t e = a; while (e < q.size() && q[e] > 32) e++; print = q.substr(a, e - a); while (!print.empty() && print.back() == L'.') print.pop_back(); }
            if (l.ask.trust && l.ask.trust(trf(L"Première connexion à {}", {l.at.host}), tr(L"Filo ne connaît pas encore ce serveur. Vérifiez que cette empreinte est bien la sienne."), print)) return "1yes";
            canceled = true; return "0";
        }
        bool phrase = f.find(L"passphrase") != wstring::npos, pw = phrase || f.find(L"password") != wstring::npos || f.find(L"mot de passe") != wstring::npos; wstring a;
        if (l.ask.secret && l.ask.secret(phrase ? L"Phrase secrète de la clé" : pw ? L"Mot de passe" : q, pw, a)) { string s = "1" + toUtf8(a); SecureZeroMemory(a.data(), a.size() * 2); return s; }
        canceled = true; return "0";
    }
    void serveAsk(wstring name) {
        PSECURITY_DESCRIPTOR sd = nullptr; ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;GA;;;OW)", SDDL_REVISION_1, &sd, nullptr); SECURITY_ATTRIBUTES sa{sizeof sa, sd, FALSE}; Handle ev(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        for (bool first = true; !aborted; first = false) {
            Handle p(CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0), PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_REJECT_REMOTE_CLIENTS, 2, 65536, 65536, 0, &sa)); if (!p) break;
            auto io = [&](auto start, DWORD ms) -> DWORD {  // 0 = échec, délai passé ou connexion fermée
                OVERLAPPED o{}; o.hEvent = ev.h; ResetEvent(ev.h); DWORD n = 0;
                if (!start(o)) { DWORD e = GetLastError(); if (e == ERROR_PIPE_CONNECTED) return 1; if (e != ERROR_IO_PENDING) return 0; }
                HANDLE h[2] = {ev.h, stop.h}; if (WaitForMultipleObjects(2, h, FALSE, ms) != WAIT_OBJECT_0) { CancelIoEx(p.h, &o); GetOverlappedResult(p.h, &o, &n, TRUE); return 0; }
                return GetOverlappedResult(p.h, &o, &n, FALSE) ? std::max<DWORD>(n, 1) : 0;
            };
            if (!io([&](OVERLAPPED& o) { return ConnectNamedPipe(p.h, &o); }, INFINITE)) { if (WaitForSingleObject(stop.h, 0) == WAIT_OBJECT_0) break; continue; }
            string q(32768, 0); DWORD n = io([&](OVERLAPPED& o) { return ReadFile(p.h, q.data(), (DWORD)q.size(), nullptr, &o); }, 5000); if (!n) continue;
            q.resize(n); string a = reply(toWide(q)); io([&](OVERLAPPED& o) { return WriteFile(p.h, a.data(), (DWORD)a.size(), nullptr, &o); }, 5000); SecureZeroMemory(a.data(), a.size());
            if (canceled) { abort(); break; }
            char c; io([&](OVERLAPPED& o) { return ReadFile(p.h, &c, 1, nullptr, &o); }, 5000);  // laisse à l'autre le temps de lire
        }
        LocalFree(sd);
    }
    // Explique la fin de ssh à partir de ce qu'il a écrit.
    [[noreturn]] void dead() {
        if (canceled) throw RemoteError{L"Connexion annulée", true, true};
        if (aborted) throw RemoteError{L"Interrompu", true, true};
        if (proc) WaitForSingleObject(proc.h, 2000);
        Sleep(50); string e; { std::lock_guard g(em); e = errText; } auto has = [&](const char* s) { return e.find(s) != string::npos; }; const wstring h = l.at.host, port = std::to_wstring(portOf(l.at)); wstring t;
        if (has("IDENTIFICATION HAS CHANGED")) t = trf(L"La clé de {} a changé : serveur réinstallé, ou usurpé. Vérifiez auprès de son administrateur, puis lancez {}", {h, q(L"ssh-keygen -R " + (port == L"22" ? h : L"[" + h + L"]:" + port))});
        else if (has("Host key verification failed")) t = L"Le serveur n'a pas été reconnu";
        else if (has("invalid format") || has("error in libcrypto")) t = L"Clé privée illisible. Une clé PuTTY (.ppk) doit être convertie au format OpenSSH avec PuTTYgen";
        else if (has("UNPROTECTED PRIVATE KEY")) t = L"Clé privée refusée : d'autres utilisateurs de ce PC peuvent la lire";
        else if (has("Permission denied") || has("Too many authentication")) t = trf(L"Identifiant, mot de passe ou clé refusé par {}", {h});
        else if (has("Could not resolve")) t = trf(L"Serveur introuvable : {}", {h});
        else if (has("Connection refused")) t = trf(L"{} refuse la connexion sur le port {}", {h, port});
        else if (has("timed out") || has("not responding")) t = trf(L"{} ne répond pas", {h});
        else if (has("subsystem request failed")) t = L"Ce serveur n'accepte pas le SFTP";
        else { while (!e.empty() && (u8)e.back() <= 32) e.pop_back(); size_t k = e.find_last_of("\r\n"); t = L"Connexion perdue" + (e.empty() ? wstring() : L" : " + toWide(k == string::npos ? e : e.substr(k + 1))); }
        throw RemoteError{t, true, false, has("Permission denied") || has("Too many authentication")};
    }
    void open() override {
        wstring ssh = sshPath(); if (ssh.empty()) throw RemoteError{L"Le client SSH de Windows n'est pas installé : Paramètres > Système > Fonctionnalités facultatives > Client OpenSSH", true};
        wstring rnd = randomName(), ask = L"\\\\.\\pipe\\Filo-ask-" + rnd; if (rnd.empty()) throw RemoteError{L"Générateur aléatoire de Windows indisponible", true};
        wstring cmd = quoted(ssh) + L" -T -x -a -e none -o StrictHostKeyChecking=ask -o ConnectTimeout=15 -o ServerAliveInterval=15 -o ServerAliveCountMax=3 -o ClearAllForwardings=yes -o PermitLocalCommand=no -o RemoteCommand=none -o LogLevel=ERROR";
        if (!l.knownHosts.empty()) { wstring k = l.knownHosts; for (auto& c : k) if (c == L'\\') c = L'/'; cmd += L" -o \"UserKnownHostsFile=\\\"" + k + L"\\\"\""; }
        if (!l.key.empty()) cmd += L" -o IdentitiesOnly=yes -i " + quoted(l.key);
        if (l.at.port) cmd += L" -p " + std::to_wstring(l.at.port);
        if (!l.at.user.empty()) cmd += L" -l " + quoted(l.at.user);
        wstring h = l.at.host; if (h.size() > 2 && h[0] == L'[') h = h.substr(1, h.size() - 2); cmd += L" -s -- " + quoted(h) + L" sftp";
        wchar_t me[MAX_PATH * 2]; GetModuleFileNameW(nullptr, me, MAX_PATH * 2);
        const string u8 = toUtf8(me); wstring self(u8.size(), 0); self.resize(MultiByteToWideChar(CP_ACP, 0, u8.data(), (int)u8.size(), self.data(), (int)self.size()));  // ssh lit cette variable en ANSI puis la prend pour de l'UTF-8
        const vector<std::pair<wstring, wstring>> add = {{L"DISPLAY", L"filo"}, {L"FILO_ASK", ask}, {L"SSH_ASKPASS", self}, {L"SSH_ASKPASS_REQUIRE", L"force"},
            {L"c28fc6f98a2c44abbbd89d6a3037d0d9_POSIX_FD_STATE", L"AAAAAAICAwA="}};  // ce que sftp.exe dit à ssh.exe de ses canaux ; sans cela ssh lit son entrée par blocs de 2 Ko
        wstring env;
        wchar_t* cur = GetEnvironmentStringsW(); for (wchar_t* p = cur; *p; p += wcslen(p) + 1) { bool ours = false; for (auto& [k, x] : add) ours |= !_wcsnicmp(p, (k + L"=").c_str(), k.size() + 1); if (!ours) env.append(p, wcslen(p) + 1); } FreeEnvironmentStringsW(cur);
        for (auto& [k, v] : add) env += k + L"=" + v + L'\0'; env += L'\0';
        SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE}; Handle ci, co, ce; if (!asyncPipe(in, ci, rnd + L"i", true) || !asyncPipe(out, co, rnd + L"o", false) || !CreatePipe(&err.h, &ce.h, &sa, 65536)) throw RemoteError{lastErrorText(GetLastError()), true};
        SetHandleInformation(err.h, HANDLE_FLAG_INHERIT, 0);
        HANDLE pass[] = {ci.h, co.h, ce.h}; SIZE_T n = 0; InitializeProcThreadAttributeList(nullptr, 1, 0, &n); vector<char> al(n); STARTUPINFOEXW si{}; auto& s = si.StartupInfo; s.cb = sizeof si; s.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW; s.wShowWindow = SW_HIDE; s.hStdInput = ci.h; s.hStdOutput = co.h; s.hStdError = ce.h;
        si.lpAttributeList = (LPPROC_THREAD_ATTRIBUTE_LIST)al.data(); InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &n); UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, pass, sizeof pass, nullptr, nullptr);  // ssh ne reçoit rien d'autre
        PROCESS_INFORMATION pi{}; BOOL ok = CreateProcessW(ssh.c_str(), cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT, env.data(), nullptr, &s, &pi); DWORD e = GetLastError(); DeleteProcThreadAttributeList(si.lpAttributeList);
        if (!ok) throw RemoteError{trf(L"ssh ne démarre pas : {}", {lastErrorText(e)}), true};
        { std::lock_guard g(m); proc.h = pi.hProcess; job.h = CreateJobObjectW(nullptr, nullptr); JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{}; li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE; SetInformationJobObject(job.h, JobObjectExtendedLimitInformation, &li, sizeof li); AssignProcessToJobObject(job.h, pi.hProcess); }
        askT = std::thread([this, ask] { serveAsk(ask); }); errT = std::thread([this] { char b[2048]; DWORD k; while (ReadFile(err.h, b, sizeof b, &k, nullptr) && k) { std::lock_guard g(em); if (errText.size() < 65536) errText.append(b, k); } });
        ResumeThread(pi.hThread); CloseHandle(pi.hThread); ci.close(); co.close(); ce.close(); if (aborted) abort();
        raw(Buf().b(INIT).n(3).s); string b; if (recv(b) != VERSION) throw RemoteError{L"Ce serveur ne parle pas SFTP", true};
        Rd r{b}; r.n(); while (r.i < b.size()) { string k = r.str(); r.str(); if (k == "posix-rename@openssh.com") posix = true; }
    }

    // ---- messages
    void raw(const string& p) { outBuf += Buf().n((u32)p.size()).s + p; if (outBuf.size() > 1 << 18) flush(); }  // groupés : ssh lit son entrée par à-coups
    void flush() { for (size_t i = 0; i < outBuf.size();) { DWORD n; if (aborted || !WriteFile(in.h, outBuf.data() + i, (DWORD)(outBuf.size() - i), &n, nullptr)) dead(); i += n; } outBuf.clear(); }
    void fill(char* p, size_t n) { if (!outBuf.empty()) flush(); while (n) { DWORD k; if (aborted || !ReadFile(out.h, p, (DWORD)n, &k, nullptr) || !k) dead(); p += k; n -= k; } }
    u8 recv(string& b) { char h[4]; fill(h, 4); u32 n = (u32)(u8)h[0] << 24 | (u8)h[1] << 16 | (u8)h[2] << 8 | (u8)h[3]; if (n < 1 || n > 4 << 20) garbled(); b.resize(n); fill(b.data(), n); u8 t = (u8)b[0]; b.erase(0, 1); return t; }
    u32 send(u8 type, const string& body) { u32 k = ++id; raw(Buf().b(type).n(k).s + body); return k; }
    u8 call(u8 type, const string& body, string& ans) { u32 k = send(type, body); u8 t = recv(ans); if (Rd{ans}.n() != k) garbled(); ans.erase(0, 4); return t; }
    static u32 status(const string& b, wstring* text = nullptr) { Rd r{b}; u32 c = r.n(); if (text) { string s; if (r.i < b.size()) s = r.str(); *text = codeText(c, s); } return c; }
    void ok(u8 type, const string& body) { string a; if (call(type, body, a) != STATUS) garbled(); wstring t; if (status(a, &t)) throw RemoteError{t}; }
    string handle(u8 type, const string& body) { string a; u8 t = call(type, body, a); if (t == HANDLE_) return Rd{a}.str(); if (t != STATUS) garbled(); wstring w; status(a, &w); throw RemoteError{w}; }
    void close(const string& h) { ok(CLOSE, Buf().str(h).s); }

    string home() override { string a; if (call(REALPATH, Buf().str(".").s, a) != NAME) return "/"; Rd r{a}; return r.n() ? r.str() : "/"; }
    bool stat(const string& p, RItem& o, bool follow) override {
        string a; u8 t = call(follow ? STAT : LSTAT, Buf().str(p).s, a); o = {};
        if (t == ATTRS) { Rd r{a}; attrs(r, o); o.name = p.substr(p.rfind('/') + 1); return true; }
        if (t != STATUS) garbled(); wstring w; if (status(a, &w) == 2) return false; throw RemoteError{w};
    }
    vector<RItem> list(const string& dir) override {
        string h = handle(OPENDIR, Buf().str(dir).s); vector<RItem> v;
        for (;;) {
            string a; u8 t = call(READDIR, Buf().str(h).s, a); if (t == STATUS) { wstring w; u32 c = status(a, &w); close(h); if (c == 1) break; throw RemoteError{w}; } if (t != NAME) garbled();
            Rd r{a}; for (u32 k = r.n(); k; k--) { RItem i; i.name = r.str(); r.str(); attrs(r, i); if (i.name.empty() || i.name == "." || i.name == ".." || i.name.find('/') != string::npos) continue; v.push_back(std::move(i)); }
        }
        vector<RItem*> ln; for (auto& i : v) if (i.link) ln.push_back(&i);
        for (size_t b = 0; b < ln.size(); b += WINDOW) {  // un lien se présente comme ce qu'il désigne
            std::unordered_map<u32, RItem*> wait; for (size_t k = b; k < std::min(ln.size(), b + WINDOW); k++) wait[send(STAT, Buf().str(joinServer(dir, ln[k]->name)).s)] = ln[k];
            while (!wait.empty()) { string a; u8 t = recv(a); Rd r{a}; auto it = wait.find(r.n()); if (it == wait.end()) garbled(); if (t == ATTRS) { RItem x; attrs(r, x); it->second->dir = x.dir; it->second->size = x.size; it->second->mtime = x.mtime; } wait.erase(it); }
        }
        return v;
    }
    // Le serveur de Windows présente une jonction comme un dossier ordinaire ; READLINK y répond 5, contre 4 pour un vrai dossier. Ailleurs 5 est la réponse normale, et les liens s'annoncent.
    bool junction(const string& p) override { if (p.size() < 3 || p[0] != '/' || !isalpha((u8)p[1]) || p[2] != ':') return false; string a; u8 t = call(READLINK, Buf().str(p).s, a); return t == NAME || (t == STATUS && status(a) == 5); }
    void mkdir(const string& p) override { ok(MKDIR, Buf().str(p).n(0).s); }
    void rmdir(const string& p) override { ok(RMDIR, Buf().str(p).s); }
    void unlink(const string& p) override { ok(REMOVE, Buf().str(p).s); }
    void rename(const string& a, const string& b) override { ok(RENAME, Buf().str(a).str(b).s); }
    void chmod(const string& p, u32 mode) override { ok(SETSTAT, Buf().str(p).n(4).n(mode).s); }
    void touch(const string& p, u32 t) override { ok(SETSTAT, Buf().str(p).n(8).n(t).n(t).s); }

    // ---- contenu : jusqu'à WINDOW demandes en vol, sinon le débit serait limité par l'aller-retour
    void get(const string& p, const Sink& to, u64 at) override {
        string h = handle(OPEN, Buf().str(p).n(1).n(0).s); u64 size = 0; { string a; if (call(FSTAT, Buf().str(h).s, a) == ATTRS) { Rd r{a}; RItem i; attrs(r, i); size = i.size; } }
        struct Part { u64 off; u32 len; }; std::unordered_map<u32, Part> fly; std::map<u64, string> ready; u64 next = at, done = at; bool end = false, enough = false; wstring bad;
        auto ask = [&](u64 off, u32 len) { fly[send(READ, Buf().str(h).q(off).n(len).s)] = {off, len}; };
        for (;;) {
            while (!end && !enough && bad.empty() && fly.size() + ready.size() < WINDOW && (next < size || fly.empty())) ask(next, CHUNK), next += CHUNK;  // au-delà de la taille annoncée : une demande à la fois
            if (fly.empty()) break;
            string a; u8 t = recv(a); Rd r{a}; auto it = fly.find(r.n()); if (it == fly.end()) garbled(); Part q = it->second; fly.erase(it);
            if (t == DATA) { string d = r.str(); u32 k = (u32)d.size(); if (k > q.len) garbled(); if (k && k < q.len && !enough) ask(q.off + k, q.len - k); if (k) ready[q.off] = std::move(d); else end = true; }
            else if (t == STATUS) { a.erase(0, 4); wstring w; if (status(a, &w) == 1) end = true; else if (bad.empty()) bad = w; } else garbled();
            while (!enough && bad.empty() && !ready.empty() && ready.begin()->first == done) { auto& d = ready.begin()->second; done += d.size(); if (!to(d.data(), d.size())) enough = true; ready.erase(ready.begin()); }
        }
        close(h); if (!bad.empty()) throw RemoteError{bad}; if (!enough && !ready.empty()) throw RemoteError{L"fichier modifié pendant la lecture"};
    }
    void write(const string& h, const Source& from, u64 off = 0) {
        std::unordered_set<u32> fly; string c(CHUNK, 0); bool end = false; wstring bad; std::exception_ptr halt;
        for (;;) {
            while (!end && fly.size() < WINDOW) { size_t n = 0; try { while (n < CHUNK && !end) { size_t k = from(c.data() + n, CHUNK - n); if (!k) end = true; n += k; } } catch (RemoteError&) { halt = std::current_exception(); end = true; break; } if (n) fly.insert(send(WRITE, Buf().str(h).q(off).str({c.data(), n}).s)), off += n; }
            if (fly.empty()) break;
            string a; u8 t = recv(a); Rd r{a}; if (!fly.erase(r.n()) || t != STATUS) garbled(); a.erase(0, 4); wstring w; if (status(a, &w)) { if (bad.empty()) bad = w; end = true; }
        }
        if (halt) std::rethrow_exception(halt);  // annulé par l'utilisateur, une fois les réponses en attente reçues
        if (!bad.empty()) throw RemoteError{bad};
    }
    // Un fichier arrive sous un nom provisoire : on n'en laisse jamais un à moitié écrit. Celui qu'on remplace garde ses droits et son propriétaire ;
    // quand c'est impossible autrement (lien, autre propriétaire, dossier protégé), on écrit directement dedans.
    void put(const string& p, const Source& from, const RItem* old, const Resume& resume) override {
        const string tmp = p + ".filopart"; string h; bool direct = old && old->link; u64 at = 0;
        if (!direct && resume) { RItem i; if (stat(tmp, i, false) && !i.dir && !i.link && i.size && resume(i.size)) try { h = handle(OPEN, Buf().str(tmp).n(2).n(0).s); at = i.size; } catch (RemoteError& e) { if (e.lost) throw; resume(0); } }  // la suite s'ajoute au fichier provisoire laissé par la connexion perdue
        if (!direct && h.empty()) {
            auto make = [&] { Buf b; b.str(tmp).n(2 | 8 | 32).n(old ? 4 : 0); if (old) b.n(old->mode); return handle(OPEN, b.s); };  // écrire, créer, refuser un fichier déjà là
            try { h = make(); } catch (RemoteError& e) { if (e.lost) throw; try { unlink(tmp); h = make(); } catch (RemoteError& e2) { if (e2.lost) throw; if (!old) throw RemoteError{e.text}; direct = true; } }
            if (!direct && old && old->uid != ~0u) { string s; RItem i; if (call(FSTAT, Buf().str(h).s, s) == ATTRS) { Rd r{s}; attrs(r, i); } if (i.uid != old->uid || i.gid != old->gid) { close(h); unlink(tmp); direct = true; } }
        }
        if (direct) { h = handle(OPEN, Buf().str(p).n(2 | 8 | 16).n(0).s); try { write(h, from); } catch (RemoteError& e) { if (!e.lost) close(h); throw; } close(h); return; }
        bool opened = true, kept = false;
        try {
            write(h, from, at); opened = false; close(h); if (old) chmod(tmp, old->mode);
            if (!old) rename(tmp, p); else if (posix) ok(EXTENDED, Buf().str("posix-rename@openssh.com").str(tmp).str(p).s);
            else { unlink(p); kept = true; rename(tmp, p); }
        } catch (RemoteError& e) {
            if (e.lost) throw;
            if (kept) throw RemoteError{trf(L"le nouveau contenu est resté dans {} : {}", {q(nameFromServer(tmp.substr(tmp.rfind('/') + 1))), tr(e.text.c_str())})};
            try { if (opened) close(h); unlink(tmp); } catch (RemoteError&) {}
            throw;
        }
    }
};
}
std::unique_ptr<Conn> sftpConn(const Login& l) { return std::make_unique<Sftp>(l); }

int askpassMain(const wstring& pipe, const wstring& prompt) {
    if (pipe.rfind(L"\\\\.\\pipe\\Filo-ask-", 0) || !WaitNamedPipeW(pipe.c_str(), 5000)) return 1;
    Handle p(CreateFileW(pipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr)); if (!p) return 1;
    DWORD mode = PIPE_READMODE_MESSAGE, n; SetNamedPipeHandleState(p.h, &mode, nullptr, nullptr); string q = toUtf8(prompt); if (q.empty()) q = " "; if (!WriteFile(p.h, q.data(), (DWORD)q.size(), &n, nullptr)) return 1;
    string a(8192, 0); if (!ReadFile(p.h, a.data(), (DWORD)a.size(), &n, nullptr) || !n || a[0] != '1') return 1;
    a.resize(n); a += "\n"; BOOL ok = WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), a.data() + 1, (DWORD)a.size() - 1, &n, nullptr); SecureZeroMemory(a.data(), a.size()); return ok ? 0 : 1;
}
