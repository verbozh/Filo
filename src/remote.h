// Filo - serveurs SFTP, FTPS et FTP : chemins, connexions, transferts.
#pragma once
#include "shell.h"

enum class Proto : u8 { Sftp, Ftps, Ftp };
struct Address { Proto proto = Proto::Sftp; wstring user, host; int port = 0; };  // port 0 : celui du protocole
struct Site { wstring name; Address at; wstring dir, key, cert; bool keep = false; };  // key : clé privée ; cert : empreinte acceptée ; keep : mot de passe enregistré
wstring rootOf(const Address& a);
bool addressOf(const wstring& path, Address& a);             // faux si l'adresse est invalide
int portOf(const Address& a);
bool fromUrl(const wstring& url, wstring& path, wstring& password);  // « sftp://moi@hote/var » -> chemin interne
wstring toUrl(const wstring& path);                           // l'inverse ; un chemin local est rendu tel quel
string serverPath(const wstring& path);                       // « /var/www »
wstring nameFromServer(const string& s); string nameToServer(const wstring& s);  // réversible même si le nom n'est pas de l'UTF-8
wstring prettyName(const wstring& s);                         // pour l'affichage
wstring safeLocalName(const wstring& s);                      // nom autorisé par Windows, sans risque de sortir du dossier

struct RemoteError { wstring text; bool lost = false, canceled = false, auth = false; };  // lost : la connexion est à refaire ; auth : identifiants refusés
struct RItem { string name; bool dir = false, link = false; u64 size = 0; u32 mtime = 0, mode = 0, uid = ~0u, gid = ~0u; };

// Ce que la connexion demande à l'utilisateur ; appelé depuis un thread de travail.
struct Prompt {
    std::function<bool(const wstring& label, bool password, wstring& answer)> secret;  // faux = annulé
    std::function<bool(const wstring& title, const wstring& text, const wstring& print)> trust;
};
struct Login { Address at; wstring key, cert, knownHosts; Prompt ask; std::function<void(const wstring&)> certAccepted; };

struct Conn {  // une connexion ne sert qu'à un thread à la fois ; seul abort() est appelable d'ailleurs
    std::atomic<bool> aborted{false}; bool strict = false;            // strict : repérer les liens à coup sûr, avant d'effacer
    virtual ~Conn() {}
    virtual void open() = 0;
    virtual void abort() = 0;
    virtual string home() = 0;
    virtual vector<RItem> list(const string& dir) = 0;
    virtual bool stat(const string& p, RItem& o, bool follow = true) = 0;  // faux si l'élément n'existe pas
    virtual bool junction(const string&) { return false; }            // dossier qui renvoie ailleurs sans s'annoncer comme un lien
    virtual bool exactTimes() { return true; }                        // dates lues à la seconde et conservées à l'envoi
    virtual void mkdir(const string& p) = 0;
    virtual void rmdir(const string& p) = 0;
    virtual void unlink(const string& p) = 0;
    virtual void rename(const string& a, const string& b) = 0;       // la destination ne doit pas exister
    virtual void chmod(const string& p, u32 mode) = 0;
    virtual void touch(const string& p, u32 mtime) = 0;
    using Sink = std::function<bool(const char*, size_t)>;            // faux = assez lu
    using Source = std::function<size_t(char*, size_t)>;              // 0 = fin
    using Resume = std::function<bool(u64)>;                          // un envoi coupé a laissé n octets : vrai si la source a pu s'y placer (0 : tout reprendre)
    virtual void get(const string& p, const Sink& to, u64 at = 0) = 0;  // at : reprendre à cet octet
    virtual void put(const string& p, const Source& from, const RItem* old, const Resume& resume = {}) = 0;  // old : fichier remplacé ; resume : reprendre un envoi coupé
};
std::unique_ptr<Conn> sftpConn(const Login& l);
std::unique_ptr<Conn> ftpConn(const Login& l);
std::unique_ptr<Conn> zipConn(const wstring& archive);                    // lecture seule
u32 crc32(u32 crc, const void* p, size_t n);                              // crc32(0, ...) pour commencer

// Écrit une archive .zip, entrée par entrée, dans un fichier ouvert en écriture. Les gros fichiers sont compressés par morceaux sur tous les cœurs.
struct ZipWriter {
    explicit ZipWriter(HANDLE out) : h(out) {}
    void dir(const string& name, u32 mtime);                              // « a/b/ »
    void file(const string& name, u32 mtime, HANDLE src, const std::atomic<bool>& stop, const std::function<void(u64)>& step);  // en cas d'échec, l'entrée est retirée
    void finish();                                                        // table des matières
private:
    struct Cd { string name; u64 off = 0, csize = 0, usize = 0; u32 crc = 0, mtime = 0; u16 method = 0; bool dir = false; };
    HANDLE h; u64 at = 0; vector<Cd> cd;
    void write(const void* p, size_t n); void seek(u64 p);
};
bool parseListLine(const string& line, RItem& o, int year, int month);   // réponses LIST, formats Unix et Windows
bool parseMlsdLine(const string& line, RItem& o);
string joinServer(const string& dir, const string& name);
string parentServer(const string& p);
int askpassMain(const wstring& pipe, const wstring& prompt);              // Filo lancé par ssh pour poser une question

// --- servers.cpp, appelés par la couche Windows depuis un thread de travail
void remoteList(const wstring& path, Listing& o);
void remoteHead(const wstring& path, size_t max, string& out);  // début d'un fichier, pour l'aperçu
