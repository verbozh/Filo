// Filo - index de noms de fichiers en mémoire, un Volume par disque.
#pragma once
#include "util.h"

enum : u8 {
    A_DIR = 1, A_HIDDEN = 2, A_SYSTEM = 4, A_DEAD = 8, A_REPARSE = 16,
    A_NOISY = 32,    // dossiers « bruyants » (Windows, AppData, node_modules...) : classés après le reste
    A_TRASH = 64,    // corbeille : exclue des résultats
    A_LOCKED = 128,  // dossier dont la lecture est refusée : sa taille est inconnue, pas nulle
};
constexpr u32 NONE = 0xFFFFFFFF, ROOT_ID = 5;

// Rec et Batch circulent tels quels dans le tube entre le processus élevé et l'application.
struct Rec { u64 size; u32 id, parent, mtime; u16 nameLen; u8 attr, pad; };
struct Batch { vector<Rec> recs; string names; vector<u32> locked; };
struct Delta {
    u32 id = 0, parent = 0; u64 size = 0; u32 mtime = 0; u8 attr = 0;
    bool removed = false, metaOnly = false, created = false;
    string name;
};

u8 attrFromWin(DWORD a);

// Entrées en « structure de tableaux ». Un fichier renommé est marqué mort puis rajouté à la fin :
// foldOff reste strictement croissant, ce qui permet de retrouver l'entrée depuis une position du texte.
struct Volume {
    wchar_t letter = 'C'; DWORD serial = 0; bool ntfs = true;
    u64 journalId = 0; i64 nextUsn = 0;

    vector<u32> nameOff, foldOff;  // foldOff a une sentinelle finale
    vector<u16> nameLen;
    vector<u32> id, parent, mtime, rank;
    vector<u64> size;              // pour un dossier : somme récursive
    vector<u32> files;             // pour un dossier : nombre de fichiers (récursif)
    vector<u8> attr;
    string names, folds;           // noms d'origine / noms repliés séparés par \0
    vector<u32> idToEntry, order;  // order : entrées triées par nom replié
    u32 dead = 0;
    // Volumes sans journal NTFS (réseau, exFAT) : leurs numéros sont attribués par Filo et les changements
    // arrivent par chemin. Cette table (parent, nom replié) -> entrée permet de retrouver un chemin.
    vector<u32> kids; u32 kidsUsed = 0, nextId = 16;

    u32 count() const { return (u32)id.size(); }
    u32 live() const { return count() - dead; }
    string_view name(u32 e) const { return {names.data() + nameOff[e], nameLen[e]}; }
    string_view fold(u32 e) const { return {folds.data() + foldOff[e], (size_t)foldOff[e + 1] - foldOff[e] - 1}; }
    u32 find(u32 recId) const { return recId < idToEntry.size() ? idToEntry[recId] : NONE; }
    // Remonte jusqu'à la racine. 0 = orphelin, corbeille ou hors périmètre ; 1 = ok ; 2 = ok mais sous un dossier bruyant.
    int reach(u32 e, u32 scopeId = ROOT_ID) const;
    wstring path(u32 e) const;        // chemin complet
    wstring dirPath(u32 e) const;     // chemin du dossier parent
    string foldPath(u32 e) const;

    void indexKids();                 // (re)construit la table des enfants
    u32 child(u32 parentId, string_view nm) const;   // casse ignorée, accents respectés
    u32 findPath(wstring_view rel) const;            // chemin relatif à la racine du volume
    u32 prune();                      // marque morts les contenus dont le dossier a disparu

    void build(vector<Batch>& b);     // remplace tout le contenu
    void buildRanks();
    void apply(const Delta& d);
    void compact();
    bool save(const wstring& file) const;
    bool load(const wstring& file);
private:
    u32 append(const Delta& d, u64 sz, u32 nf);
    void kill(u32 e);
    void addKid(u32 e);
    void bubble(u32 parentId, i64 dsize, i32 dfiles);
    u8 noisy(u32 parentId, string_view fold, u8 a) const;
};
using VolPtr = std::shared_ptr<Volume>;

enum class Sort : u8 { Relevance, Name, Path, Size, Date, Type };

struct SearchReq {
    wstring text; Sort sort = Sort::Relevance; bool desc = false;
    bool scoped = false; wchar_t scopeVol = 0; u32 scopeId = ROOT_ID;
    bool flat = false, noHidden = false, noSystem = false;  // flat : tous les fichiers du périmètre, les termes cherchent aussi dans le chemin relatif
    vector<string> kinds;          // extensions gardées ; "/" = dossiers, "" = sans extension ; vide = tout
    bool tally = false;            // compter les résultats par extension
};
struct SearchRes {
    vector<u32> refs;              // (volume << 28) | entrée
    vector<VolPtr> vols;
    vector<wstring> terms;         // termes repliés, pour le surlignage
    double ms = 0; u64 version = 0; bool ok = false;
    u32 total = 0;                 // à plat : fichiers du périmètre ; sinon résultats avant le filtre par type
    vector<std::pair<wstring, u32>> exts; bool tallied = false;  // avant le filtre par type
    const Volume& vol(u32 r) const { return *vols[r >> 28]; }
    static u32 ent(u32 r) { return r & 0x0FFFFFFF; }
};

enum class VolState : u8 { Empty, Scanning, Ready };
struct VolStatus { wchar_t letter; VolState state; u32 count; bool live; double buildMs; bool fromCache, net, offline, scanning; u32 progress; };

// Moteur : possède les volumes, les charge, les rafraîchit et les suit en direct.
struct Engine {
    RWLock lock;                        // protège le contenu de tous les volumes
    vector<VolPtr> vols;
    std::atomic<u64> version{1};        // incrémenté à chaque modification visible
    std::atomic<int> scanning{0};
    std::atomic<bool> network{true};    // indexer aussi les lecteurs réseau
    wchar_t pretendNet = 0, only = 0;   // tests : traiter ce disque comme un partage / ignorer les autres
    std::function<void()> onChange;     // appelé depuis un thread de fond

    void start();                       // détecte les disques et lance les threads
    void rescanDrives();
    void saveAll();
    bool turbo(HWND owner, wstring& err);  // réindexation par la MFT (demande l'élévation)
    bool search(const SearchReq& q, SearchRes& out, const std::atomic<u64>* cancel = nullptr, u64 gen = 0);
    const Volume* volume(wchar_t letter);  // l'appelant tient `lock`
    vector<VolStatus> status();
    u32 scanned();                      // progression des scans en cours
    u64 total();
private:
    struct Slot {
        wchar_t letter; std::atomic<DWORD> serial; bool ntfs, net = false; VolPtr vol;
        std::atomic<bool> live{false}, dirty{false}, offline{false}, busy{false}; std::atomic<u32> progress{0};
        VolState state = VolState::Empty; double buildMs = 0; bool fromCache = false;
    };
    using SlotPtr = std::shared_ptr<Slot>;
    std::mutex slotsM; vector<SlotPtr> slots;
    void thread(SlotPtr s);
    void install(Slot& s, VolPtr v, double ms, bool cached);
    VolPtr current(Slot& s);
    bool follow(Slot& s);
    void netThread(SlotPtr s);           // watch.cpp : lecteurs réseau
    static wstring cacheFile(const Slot& s);
};

// Sources de données (scan.cpp / mft.cpp)
bool openJournal(wchar_t letter, Handle& h, u64& journalId, i64& firstUsn, i64& nextUsn);
bool walkVolume(wchar_t letter, bool ntfs, int threads, vector<Batch>& out, std::atomic<u32>* progress);
// Partage réseau, ou dossier d'un partage. Échoue (sans résultat partiel) si la connexion tombe ou si `alive` passe à 0.
bool walkShare(const wstring& dir, u32 rootId, u32 firstId, int threads, vector<Batch>& out, std::atomic<u32>* progress, const std::atomic<DWORD>* alive);
bool isNetError(DWORD win32);
bool readMft(wchar_t letter, const std::function<bool(Batch&)>& sink, wstring& err);
int mftHelperMain(wchar_t letter, const wchar_t* pipe);          // processus élevé
bool mftFromHelper(HWND owner, wchar_t letter, vector<Batch>& out, wstring& err);
