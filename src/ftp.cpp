// Filo - FTP et FTPS. Le chiffrement est celui de Windows (Schannel), en TLS 1.2.
#include "remote.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <wincrypt.h>
#define SECURITY_WIN32
#include <schannel.h>
#include <security.h>
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "secur32.lib")
#pragma comment(lib, "crypt32.lib")

namespace {
[[noreturn]] void lost(const wstring& t) { throw RemoteError{t, true}; }

struct Creds {  // partagés par les connexions de commande et de données : beaucoup de serveurs exigent la reprise de session TLS
    CredHandle h{}; bool ok = false;
    void open() {
        SCHANNEL_CRED c{}; c.dwVersion = SCHANNEL_CRED_VERSION; c.grbitEnabledProtocols = SP_PROT_TLS1_2_CLIENT; c.dwFlags = SCH_CRED_MANUAL_CRED_VALIDATION | SCH_CRED_NO_DEFAULT_CREDS | SCH_USE_STRONG_CRYPTO; TimeStamp t;
        if (AcquireCredentialsHandleW(nullptr, (LPWSTR)UNISP_NAME_W, SECPKG_CRED_OUTBOUND, nullptr, &c, nullptr, nullptr, &h, &t) != SEC_E_OK) lost(L"Chiffrement TLS indisponible");
        ok = true;
    }
    ~Creds() { if (ok) FreeCredentialsHandle(&h); }
};

struct Link {  // une connexion TCP, chiffrée ou non
    SOCKET s = INVALID_SOCKET; CtxtHandle ctx{}; bool tls = false; SecPkgContext_StreamSizes sz{}; string raw, plain; bool eof = false; const std::atomic<bool>* stop = nullptr;
    [[noreturn]] void broken() { if (stop && *stop) throw RemoteError{L"Interrompu", true, true}; lost(WSAGetLastError() == WSAETIMEDOUT ? L"Le serveur ne répond pas" : L"Connexion perdue"); }
    ~Link() { close(); }
    void close() { if (tls) DeleteSecurityContext(&ctx), tls = false; if (s != INVALID_SOCKET) closesocket(s), s = INVALID_SOCKET; }
    size_t recvRaw() { char b[16384]; int n = ::recv(s, b, sizeof b, 0); if (n < 0) broken(); raw.append(b, n); return n; }
    void sendRaw(const char* p, size_t n) { while (n) { int k = ::send(s, p, (int)std::min<size_t>(n, 1 << 20), 0); if (k <= 0) broken(); p += k; n -= k; } }
    void startTls(Creds& c, const wstring& host) {
        const DWORD FL = ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT | ISC_REQ_CONFIDENTIALITY | ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_STREAM | ISC_REQ_MANUAL_CRED_VALIDATION; bool have = false; raw.clear();
        for (bool need = false;;) {
            if (need && !recvRaw()) { if (have) DeleteSecurityContext(&ctx); lost(L"Le serveur a refusé la connexion chiffrée"); }
            SecBuffer ib[2] = {{(ULONG)raw.size(), SECBUFFER_TOKEN, raw.data()}, {0, SECBUFFER_EMPTY, nullptr}}, ob{0, SECBUFFER_TOKEN, nullptr}; SecBufferDesc id{SECBUFFER_VERSION, 2, ib}, od{SECBUFFER_VERSION, 1, &ob}; DWORD at; TimeStamp t;
            SECURITY_STATUS r = InitializeSecurityContextW(&c.h, have ? &ctx : nullptr, (SEC_WCHAR*)host.c_str(), FL, 0, 0, have ? &id : nullptr, 0, have ? nullptr : &ctx, &od, &at, &t); bool first = !have; if (r == SEC_E_INCOMPLETE_MESSAGE) { need = true; continue; }
            if (r == SEC_E_OK || r == SEC_I_CONTINUE_NEEDED || r == SEC_I_INCOMPLETE_CREDENTIALS) have = true;
            if (ob.pvBuffer) { string o((char*)ob.pvBuffer, ob.cbBuffer); FreeContextBuffer(ob.pvBuffer); try { if (!o.empty()) sendRaw(o.data(), o.size()); } catch (RemoteError&) { if (have) DeleteSecurityContext(&ctx); throw; } }
            if (!first) { size_t left = ib[1].BufferType == SECBUFFER_EXTRA ? ib[1].cbBuffer : 0; raw = raw.substr(raw.size() - left); }
            if (r == SEC_E_OK) break;
            if (r != SEC_I_CONTINUE_NEEDED) { if (have) DeleteSecurityContext(&ctx); lost(r == SEC_I_INCOMPLETE_CREDENTIALS ? L"Ce serveur exige un certificat client, ce que Filo ne gère pas" : L"Connexion chiffrée impossible avec ce serveur (TLS 1.2 exigé)"); }
            need = raw.empty();
        }
        tls = true; if (QueryContextAttributesW(&ctx, SECPKG_ATTR_STREAM_SIZES, &sz) != SEC_E_OK) lost(L"Connexion chiffrée impossible");
    }
    size_t read(char* p, size_t n) {  // 0 = fin
        while (plain.empty()) {
            if (!tls) { if (!recvRaw()) return 0; plain.swap(raw); raw.clear(); break; }
            if (eof) return 0;
            if (!raw.empty()) {
                SecBuffer b[4] = {{(ULONG)raw.size(), SECBUFFER_DATA, raw.data()}, {}, {}, {}}; SecBufferDesc d{SECBUFFER_VERSION, 4, b}; SECURITY_STATUS r = DecryptMessage(&ctx, &d, 0, nullptr);
                if (r == SEC_E_OK || r == SEC_I_CONTEXT_EXPIRED) { string rest; for (auto& x : b) if (r == SEC_E_OK && x.BufferType == SECBUFFER_DATA && x.cbBuffer) plain.assign((char*)x.pvBuffer, x.cbBuffer); else if (x.BufferType == SECBUFFER_EXTRA) rest.assign(raw.data() + raw.size() - x.cbBuffer, x.cbBuffer); raw = std::move(rest); if (r != SEC_E_OK) eof = true; continue; }
                if (r != SEC_E_INCOMPLETE_MESSAGE) lost(L"Données chiffrées invalides");
            }
            if (!recvRaw()) { if (stop && *stop) broken(); lost(L"Connexion coupée par le serveur"); }  // sans fin annoncée, les données sont peut-être tronquées
        }
        size_t k = std::min(n, plain.size()); memcpy(p, plain.data(), k); plain.erase(0, k); return k;
    }
    void write(const char* p, size_t n) {
        if (!tls) { sendRaw(p, n); return; }
        string o; while (n) {
            size_t k = std::min<size_t>(n, sz.cbMaximumMessage); o.resize(sz.cbHeader + k + sz.cbTrailer); memcpy(o.data() + sz.cbHeader, p, k); SecBuffer b[4] = {{sz.cbHeader, SECBUFFER_STREAM_HEADER, o.data()}, {(ULONG)k, SECBUFFER_DATA, o.data() + sz.cbHeader}, {sz.cbTrailer, SECBUFFER_STREAM_TRAILER, o.data() + sz.cbHeader + k}, {}};
            SecBufferDesc d{SECBUFFER_VERSION, 4, b}; if (EncryptMessage(&ctx, 0, &d, 0) != SEC_E_OK) lost(L"Chiffrement impossible"); sendRaw(o.data(), b[0].cbBuffer + b[1].cbBuffer + b[2].cbBuffer); p += k; n -= k;
        }
    }
    void finish(Creds& c) {  // annonce la fin des données envoyées
        if (tls) {
            DWORD v = SCHANNEL_SHUTDOWN; SecBuffer b{sizeof v, SECBUFFER_TOKEN, &v}; SecBufferDesc d{SECBUFFER_VERSION, 1, &b}; ApplyControlToken(&ctx, &d); SecBuffer ob{0, SECBUFFER_TOKEN, nullptr}; SecBufferDesc od{SECBUFFER_VERSION, 1, &ob}; DWORD at; TimeStamp t;
            InitializeSecurityContextW(&c.h, &ctx, nullptr, ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_STREAM | ISC_REQ_CONFIDENTIALITY, 0, 0, nullptr, 0, nullptr, &od, &at, &t); if (ob.pvBuffer) { string o((char*)ob.pvBuffer, ob.cbBuffer); FreeContextBuffer(ob.pvBuffer); sendRaw(o.data(), o.size()); }
        }
        shutdown(s, SD_SEND);
    }
    string cert(PCCERT_CONTEXT* keep = nullptr) {
        PCCERT_CONTEXT c = nullptr; if (QueryContextAttributesW(&ctx, SECPKG_ATTR_REMOTE_CERT_CONTEXT, &c) != SEC_E_OK || !c) lost(L"Le serveur n'a pas présenté de certificat");
        BYTE h[32]; DWORD n = 32; BOOL ok = CryptHashCertificate2(L"SHA256", 0, nullptr, c->pbCertEncoded, c->cbCertEncoded, h, &n); string o; char b[4]; for (DWORD i = 0; ok && i < n; i++) sprintf_s(b, i ? ":%02X" : "%02X", h[i]), o += b;
        if (keep) *keep = c; else CertFreeCertificateContext(c);
        if (o.empty()) lost(L"Certificat du serveur illisible");
        return o;
    }
};

struct Ftp : Conn {
    Login l; Creds creds; Link ctl; std::mutex m; std::vector<SOCKET> socks; string buf, print, cwd; bool tls = false, mlsd = false, mfmt = false, epsv = true, utf8 = false, hidden = true; sockaddr_storage peer{}; int peerLen = 0; wstring host;
    explicit Ftp(const Login& x) : l(x) { static const bool up = [] { WSADATA d; return !WSAStartup(MAKEWORD(2, 2), &d); }(); (void)up; host = l.at.host; if (host.size() > 2 && host[0] == L'[') host = host.substr(1, host.size() - 2); }
    void abort() override { aborted = true; std::lock_guard g(m); for (SOCKET s : socks) shutdown(s, SD_BOTH); }
    void reg(SOCKET s) { std::lock_guard g(m); socks.push_back(s); }
    void drop(Link& k) { { std::lock_guard g(m); std::erase(socks, k.s); } k.close(); }
    ~Ftp() override { drop(ctl); }
    void check() { if (aborted) throw RemoteError{L"Interrompu", true, true}; }

    SOCKET dial(const sockaddr* a, int n, DWORD wait) {
        SOCKET s = socket(a->sa_family, SOCK_STREAM, IPPROTO_TCP); if (s == INVALID_SOCKET) return s;
        u_long nb = 1; ioctlsocket(s, FIONBIO, &nb); connect(s, a, n); bool ok = false;
        for (DWORD t = 0; t < wait && !aborted && !ok; t += 100) { fd_set w, e; FD_ZERO(&w); FD_ZERO(&e); FD_SET(s, &w); FD_SET(s, &e); timeval tv{0, 100000}; if (select(0, nullptr, &w, &e, &tv) > 0) { if (FD_ISSET(s, &e)) { int er = 0, k = sizeof er; getsockopt(s, SOL_SOCKET, SO_ERROR, (char*)&er, &k); closesocket(s); WSASetLastError(er); return INVALID_SOCKET; } ok = true; } }
        if (!ok) { closesocket(s); WSASetLastError(WSAETIMEDOUT); return INVALID_SOCKET; }
        nb = 0; ioctlsocket(s, FIONBIO, &nb); DWORD to = 45000; int one = 1; setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (char*)&to, sizeof to); setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (char*)&to, sizeof to); setsockopt(s, SOL_SOCKET, SO_KEEPALIVE, (char*)&one, sizeof one); setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (char*)&one, sizeof one); return s;
    }
    // Certificat reconnu par Windows, ou accepté auparavant, ou montré à l'utilisateur.
    void verify() {
        PCCERT_CONTEXT c = nullptr; print = ctl.cert(&c); bool good = false; CERT_CHAIN_PARA cp{sizeof cp}; LPCSTR use[] = {szOID_PKIX_KP_SERVER_AUTH}; cp.RequestedUsage.dwType = USAGE_MATCH_TYPE_AND; cp.RequestedUsage.Usage = {1, (LPSTR*)use}; PCCERT_CHAIN_CONTEXT ch = nullptr;
        if (CertGetCertificateChain(nullptr, c, nullptr, c->hCertStore, &cp, CERT_CHAIN_REVOCATION_CHECK_CHAIN_EXCLUDE_ROOT | CERT_CHAIN_REVOCATION_ACCUMULATIVE_TIMEOUT, nullptr, &ch)) {
            HTTPSPolicyCallbackData h{}; h.cbStruct = sizeof h; h.dwAuthType = AUTHTYPE_SERVER; h.pwszServerName = host.data(); CERT_CHAIN_POLICY_PARA pp{sizeof pp}; pp.pvExtraPolicyPara = &h; pp.dwFlags = CERT_CHAIN_POLICY_IGNORE_ALL_REV_UNKNOWN_FLAGS; CERT_CHAIN_POLICY_STATUS st{sizeof st};
            good = CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL, ch, &pp, &st) && !st.dwError; CertFreeCertificateChain(ch);
        }
        wchar_t who[256] = L"?", by[256] = L"?"; CertGetNameStringW(c, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, who, 256); CertGetNameStringW(c, CERT_NAME_SIMPLE_DISPLAY_TYPE, CERT_NAME_ISSUER_FLAG, nullptr, by, 256); CertFreeCertificateContext(c);
        wstring p = toWide(print); if (good || (!l.cert.empty() && l.cert == p)) return;
        wstring t = trf(l.cert.empty() ? L"Certificat au nom de {}, émis par {}. Windows ne peut pas confirmer qu'il appartient à {}." : L"Certificat au nom de {}, émis par {}. Windows ne peut pas confirmer qu'il appartient à {}, et il a changé depuis la dernière fois.", {q(who), q(by), host});
        if (!l.ask.trust || !l.ask.trust(tr(l.cert.empty() ? L"Certificat non reconnu" : L"Le certificat du serveur a changé"), t, p)) throw RemoteError{L"Connexion annulée", true, true};
        l.cert = p; if (l.certAccepted) l.certAccepted(p);
    }
    void open() override {
        addrinfoW hint{}, *ai = nullptr; hint.ai_socktype = SOCK_STREAM; if (GetAddrInfoW(host.c_str(), std::to_wstring(portOf(l.at)).c_str(), &hint, &ai) || !ai) lost(trf(L"Serveur introuvable : {}", {host}));
        SOCKET s = INVALID_SOCKET; int e = 0; for (auto* a = ai; a && s == INVALID_SOCKET && !aborted; a = a->ai_next) { s = dial(a->ai_addr, (int)a->ai_addrlen, 15000); if (s == INVALID_SOCKET) e = WSAGetLastError(); else memcpy(&peer, a->ai_addr, a->ai_addrlen), peerLen = (int)a->ai_addrlen; } FreeAddrInfoW(ai); check();
        if (s == INVALID_SOCKET) lost(e == WSAECONNREFUSED ? trf(L"{} refuse la connexion sur le port {}", {host, std::to_wstring(portOf(l.at))}) : trf(L"{} ne répond pas", {host}));
        ctl.s = s; ctl.stop = &aborted; reg(s); check(); const bool implicit = l.at.proto == Proto::Ftps && portOf(l.at) == 990; if (implicit) { creds.open(); ctl.startTls(creds, host); verify(); }
        string t; int c = reply(t); if (c / 100 != 2) lost(trf(L"Le serveur refuse la connexion : {}", {text(t)}));
        if (l.at.proto == Proto::Ftps && !implicit) { c = cmd("AUTH TLS", t); if (c != 234) lost(L"Ce serveur ne propose pas de connexion chiffrée (FTPS)"); if (!buf.empty() || !ctl.plain.empty()) lost(L"Réponse du serveur illisible"); creds.open(); ctl.startTls(creds, host); verify(); }
        tls = l.at.proto == Proto::Ftps; wstring pw; wstring user = l.at.user.empty() ? L"anonymous" : l.at.user; c = cmd("USER " + toUtf8(user), t);
        if (c == 331 || c == 332) { if (l.at.user.empty()) pw = L"anonymous@"; else if (!l.ask.secret || !l.ask.secret(L"Mot de passe", true, pw)) throw RemoteError{L"Connexion annulée", true, true}; string p = "PASS " + toUtf8(pw); c = cmd(p, t); SecureZeroMemory(p.data(), p.size()); SecureZeroMemory(pw.data(), pw.size() * 2); }
        if (c == 530) throw RemoteError{trf(L"Identifiant ou mot de passe refusé par {}", {host}), true, false, true}; if (c / 100 != 2) lost(trf(L"Connexion refusée : {}", {text(t)}));
        if (cmd("FEAT", t) == 211) { for (auto& x : t) x = (char)toupper((u8)x); mlsd = t.find("MLST") != string::npos || t.find("MLSD") != string::npos; mfmt = t.find("MFMT") != string::npos; utf8 = t.find("UTF8") != string::npos; } if (utf8) cmd("OPTS UTF8 ON", t);
        if (tls) { if (cmd("PBSZ 0", t) / 100 != 2 || cmd("PROT P", t) / 100 != 2) lost(L"Ce serveur refuse de chiffrer les données"); }
        must("TYPE I");
    }

    // ---- commandes
    static wstring text(const string& t) { string s = t.size() > 4 ? t.substr(4) : t; if (size_t e = s.find_first_of("\r\n"); e != string::npos) s.resize(e); return prettyName(nameFromServer(s)); }
    int reply(string& all) {  // une réponse peut tenir sur plusieurs lignes : « 211-... » jusqu'à « 211 ... »
        all.clear(); string code;
        for (;;) {
            size_t e; while ((e = buf.find('\n')) == string::npos) { check(); char b[4096]; size_t n = ctl.read(b, sizeof b); check(); if (!n) lost(L"Connexion coupée par le serveur"); buf.append(b, n); if (buf.size() > 1 << 20) lost(L"Réponse du serveur illisible"); }
            string line = buf.substr(0, e); buf.erase(0, e + 1); if (!line.empty() && line.back() == '\r') line.pop_back(); all += line + "\n"; if (all.size() > 1 << 20) lost(L"Réponse du serveur illisible");
            if (code.empty()) { if (line.size() < 3 || !isdigit((u8)line[0]) || !isdigit((u8)line[1]) || !isdigit((u8)line[2])) lost(L"Ce serveur ne parle pas FTP"); code = line.substr(0, 3); if (line.size() < 4 || line[3] != '-') break; } else if (line.size() >= 4 && !line.compare(0, 3, code) && line[3] == ' ') break;
        }
        return atoi(code.c_str());
    }
    void post(const string& c) { check(); if (c.find_first_of(string_view("\r\n\0", 3)) != string::npos) throw RemoteError{L"nom impossible à transmettre en FTP"}; string o = c + "\r\n"; ctl.write(o.data(), o.size()); SecureZeroMemory(o.data(), o.size()); }
    int cmd(const string& c, string& t) { post(c); return reply(t); }
    static wstring why(int c, const string& t) { return c == 550 || c == 553 ? text(t).empty() ? L"accès refusé" : text(t) : c == 552 || c == 452 ? L"plus de place sur le serveur" : text(t); }
    void must(const string& c) { string t; int k = cmd(c, t); if (k / 100 != 2) throw RemoteError{why(k, t), k == 421}; }

    // ---- données : toujours en mode passif, vers l'adresse du serveur déjà connecté
    bool data(Link& d, const string& command, u64 rest = 0) {  // vrai si le serveur a accepté de commencer à l'octet rest
        string t; int port = 0; if (epsv) { int c = cmd("EPSV", t); size_t a = t.find("|||"); if (c == 229 && a != string::npos) port = atoi(t.c_str() + a + 3); else epsv = false; }
        if (!port) { int c = cmd("PASV", t), v[6]; size_t a = t.find_first_of("0123456789", 4); if (c != 227 || a == string::npos || sscanf_s(t.c_str() + a, "%d,%d,%d,%d,%d,%d", v, v + 1, v + 2, v + 3, v + 4, v + 5) != 6) throw RemoteError{L"le serveur refuse le mode passif"}; port = v[4] * 256 + v[5]; }
        if (port < 1 || port > 65535) lost(L"Réponse du serveur illisible"); sockaddr_storage a = peer; (a.ss_family == AF_INET6 ? ((sockaddr_in6*)&a)->sin6_port : ((sockaddr_in*)&a)->sin_port) = htons((u16)port);
        SOCKET s = dial((sockaddr*)&a, peerLen, 15000); check(); if (s == INVALID_SOCKET) lost(trf(L"La connexion de données est bloquée, sans doute par un pare-feu (port {})", {std::to_wstring(port)}));
        d.s = s; d.stop = &aborted; reg(s); check(); bool from = rest && cmd("REST " + std::to_string(rest), t) == 350; int c = cmd(command, t); if (c / 100 != 1) { drop(d); throw RemoteError{why(c, t), c == 421}; }
        if (tls) { d.startTls(creds, host); if (d.cert() != print) lost(L"Le certificat de la connexion de données ne correspond pas"); }
        return from;
    }
    void done(bool cut = false) { string t; int c = reply(t); if (c / 100 != 2 && !(cut && (c == 426 || c == 451 || c == 550))) throw RemoteError{why(c, t), c == 421}; }

    string home() override { string t; if (cmd("PWD", t) != 257) return "/"; size_t a = t.find('"'); if (a == string::npos) return "/"; string o; for (size_t i = a + 1; i < t.size(); i++) { if (t[i] == '"') { if (i + 1 < t.size() && t[i + 1] == '"') i++; else break; } o += t[i]; } return o.empty() || o[0] != '/' ? "/" : o; }
    vector<RItem> list(const string& dir) override {
        must("CWD " + dir); vector<RItem> v;
        for (;;) {
            string all; bool ok = true; try { Link d; data(d, mlsd ? "MLSD" : hidden ? "LIST -a" : "LIST"); struct G { Ftp& f; Link& d; ~G() { f.drop(d); } } g{*this, d}; char b[16384]; while (size_t n = d.read(b, sizeof b)) { check(); all.append(b, n); if (all.size() > 256u << 20) lost(L"Réponse du serveur illisible"); } g.f.drop(d); done(); } catch (RemoteError& e) { if (e.lost) throw; ok = false; if (mlsd) mlsd = false; else if (hidden) hidden = false; else throw; } if (!ok) continue;
            SYSTEMTIME now; GetSystemTime(&now); for (size_t i = 0; i < all.size();) { size_t e = all.find('\n', i); if (e == string::npos) e = all.size(); string ln = all.substr(i, e - i); i = e + 1; while (!ln.empty() && ln.back() == '\r') ln.pop_back(); RItem r; if (mlsd ? parseMlsdLine(ln, r) : parseListLine(ln, r, now.wYear, now.wMonth)) v.push_back(std::move(r)); }
            break;
        }
        if (strict && mlsd) {  // avant d'effacer : certains serveurs présentent un lien vers un dossier comme un dossier, LIST le trahit
            mlsd = false; std::unordered_set<string> ln; try { for (auto& r : list(dir)) if (r.link) ln.insert(r.name); } catch (RemoteError& e) { if (e.lost) throw; } mlsd = true;
            for (auto& r : v) if (ln.count(r.name)) r.link = true;
        }
        for (auto& r : v) if (r.link) { string t; if (cmd("CWD " + joinServer(dir, r.name), t) / 100 == 2) r.dir = true, r.size = 0; }
        return v;
    }
    bool stat(const string& p, RItem& o, bool follow) override { (void)follow; o = {}; if (p == "/") { o.dir = true; return true; } string n = p.substr(p.rfind('/') + 1); for (auto& i : list(parentServer(p))) if (i.name == n) { o = i; return true; } return false; }
    void mkdir(const string& p) override { must("MKD " + p); }
    void rmdir(const string& p) override { must("RMD " + p); }
    void unlink(const string& p) override { must("DELE " + p); }
    void rename(const string& a, const string& b) override { string t; int c = cmd("RNFR " + a, t); if (c / 100 != 3) throw RemoteError{why(c, t)}; must("RNTO " + b); }
    void chmod(const string& p, u32 mode) override { char b[16]; sprintf_s(b, "%03o", mode); string t; int c = cmd(string("SITE CHMOD ") + b + " " + p, t); if (c / 100 != 2) throw RemoteError{L"ce serveur ne permet pas de changer les droits"}; }
    bool exactTimes() override { return mlsd && mfmt; }  // LIST : à la minute, sans l'heure pour les vieux fichiers, à l'heure du serveur
    void touch(const string& p, u32 u) override { if (!mfmt) return; FILETIME f; u64 v = unixToFt(u); f.dwLowDateTime = (DWORD)v; f.dwHighDateTime = (DWORD)(v >> 32); SYSTEMTIME s; FileTimeToSystemTime(&f, &s); char b[32]; sprintf_s(b, "%04d%02d%02d%02d%02d%02d", s.wYear, s.wMonth, s.wDay, s.wHour, s.wMinute, s.wSecond); string t; cmd(string("MFMT ") + b + " " + p, t); }
    void get(const string& p, const Sink& to, u64 at) override {
        Link d; u64 skip = data(d, "RETR " + p, at) ? 0 : at; struct G { Ftp& f; Link& d; ~G() { f.drop(d); } } g{*this, d}; vector<char> b(65536); bool cut = false;  // sans REST : on lit et on jette le début
        while (size_t n = d.read(b.data(), b.size())) { check(); size_t k = (size_t)std::min<u64>(skip, n); skip -= k; if (n > k && !to(b.data() + k, n - k)) { cut = true; break; } } check(); drop(d); done(cut);
    }
    void put(const string& p, const Source& from, const RItem* old, const Resume& resume) override {
        Link d; u64 at = 0; if (resume) { RItem i; if (stat(p, i, true) && !i.dir && i.size && resume(i.size)) at = i.size; }  // reprise : le fichier coupé est complété
        if (!at) data(d, "STOR " + p); else try { data(d, "APPE " + p); } catch (RemoteError& e) { if (e.lost) throw; resume(0); data(d, "STOR " + p); } struct G { Ftp& f; Link& d; ~G() { f.drop(d); } } g{*this, d}; vector<char> b(65536);
        try { while (size_t n = from(b.data(), b.size())) { check(); d.write(b.data(), n); } }
        catch (RemoteError& e) { if (e.lost) throw; drop(d); string t; reply(t); if (!old) cmd("DELE " + p, t); throw; }  // annulé : pas de fichier à moitié écrit
        d.finish(creds); char c[1024]; try { while (d.read(c, sizeof c)) {} } catch (RemoteError&) {} check(); drop(d); done();  // le serveur ferme quand il a tout reçu
    }
};
}
std::unique_ptr<Conn> ftpConn(const Login& l) { return std::make_unique<Ftp>(l); }
