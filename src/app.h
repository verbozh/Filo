// Filo - état de l'application : fenêtres > panneaux > onglets.
#pragma once
#include "index.h"
#include "remote.h"
#include "ui.h"

enum class View : u8 { Details, Grid, List, Columns };

// Options de l'utilisateur (options.cpp) : un membre ici + une ligne dans la table = une ligne dans le panneau.
struct Scheme { wstring name; u32 panel, text; };
struct Settings {
    wstring font = L"Segoe UI", mono = L"Cascadia Mono", startPath; int zoom = 100, monoSize = 12, row = 28;
    bool anim = true, round = true, system = false; int scheme = 3, light = 0, dark = 3, accent = 0x2E8BC9;
    bool zebra = false; int inactive = 75; bool showExt = true, shortPaths = true, showHidden = false, showSystem = false, recentFirst = false, nearDates = true, updates = true, driveBars = true;
    int folderSize = 0;             // 0 toujours, 1 disques locaux, 2 jamais
    bool onPress = false, oneClick = false, reverse = false;
    int charKey = 0;                // 0 aller au nom, 1 filtrer, 2 rien
    int inspector = 0;              // 0 auto, 1 à droite, 2 en bas
    int startup = 0;                // 0 dernière session, 1 accueil, 2 dossier, 3 disposition enregistrée
    int newTab = 0;                 // 0 accueil, 1 dossier actuel
    vector<Scheme> custom;          // thèmes personnels, numérotés après les thèmes fournis
};
extern Settings cfg;

struct Row {  // une ligne visible, matérialisée à la demande
    wstring name, ext, dir, path, alias; u64 size = 0, key = 0; u32 mtime = 0, files = 0; bool isDir = false, hidden = false, sized = false, recent = false; int depth = 0; bool open = false, link = false; u16 mode = 0;
};
struct Sub { wstring path; std::shared_ptr<ListJob> job; vector<Item> items; bool loaded = false; };  // contenu d'un dossier déplié sur place

struct Tab {
    int id; wstring path;                       // chemin vide = page d'accueil
    vector<wstring> back, fwd;
    std::shared_ptr<ListJob> job; bool refreshing = false; double jobAt = 0;
    Listing list; bool loaded = false; vector<u32> order;
    std::unordered_map<wstring, Sub> subs; size_t base = 0; bool aliased = false; float nameNeed = 0; u64 nameTag = 0;  // noms Windows dans ce dossier ; largeur utile de la colonne Nom
    // dossiers dépliés ; list.items[base..] = leur contenu
    TextEdit query; bool everywhere = false;    // recherche : ce dossier ou tous les disques
    bool flat = false;                          // tous les fichiers des sous-dossiers, dans une seule liste
    std::unordered_set<wstring> kinds;          // types affichés (noms de typeName, « Dossier ») ; vide = tous
    std::shared_ptr<SearchRes> res; u64 resVersion = 0; double resAt = 0;
    Sort sort = Sort::Name; bool desc = false;  // tri du dossier
    Sort rsort = Sort::Relevance; bool rdesc = false;  // tri des résultats
    View view = View::Details; float icon = 96;
    float scroll = 0, target = 0;
    std::unordered_set<u64> sel; u64 cursorKey = 0, selVersion = 1; int cursor = -1, anchor = -1;
    vector<wstring> wantSelect; bool wantRename = false;
    u64 renaming = 0; TextEdit rename;
    bool editPath = false; TextEdit pathEdit;
    HANDLE watch = nullptr, wait = nullptr; double refreshAt = 0;
    bool band = false; float bandX = 0, bandY = 0; std::unordered_set<u64> bandBase;
    int pressRow = -1; bool pressSel = false; u64 pressKey = 0; bool wantReveal = false;
    wstring typed; double typedAt = 0;
    u64 sizeVersion = 0; double sizeAt = 0;
    u64 selBytes = 0, selBytesVer = 0;
    int cols = 1; float rowH = 26, viewH = 0;   // dernière mise en page, pour le clavier
    bool searching() const { return !query.s.empty(); }
    bool viaIndex() const { return searching() || flat; }       // la liste vient de l'index, pas du dossier
    bool indexed() const { return res != nullptr; }
    ~Tab();
};
struct Panel { vector<std::unique_ptr<Tab>> tabs; int cur = 0, first = 0, shown = -1; Rect rect; Tab& tab() { return *tabs[std::clamp(cur, 0, (int)tabs.size() - 1)]; } };
struct Node { std::unique_ptr<Panel> panel; bool horiz = true; float ratio = .5f; std::unique_ptr<Node> a, b; };

struct MenuItem { const wchar_t* icon = nullptr; wstring label, keys; std::function<void()> fn; bool sep = false, enabled = true, danger = false, on = false; };
struct PalItem { const wchar_t* icon = nullptr; wstring title, sub, path, keys; bool dir = false; std::function<void()> fn; int sec = -1; bool dim = false; };  // sec >= 0 : titre de rubrique
struct PalState { wstring text, sel; };
enum class Overlay : u8 { None, Palette, Menu, BatchRename, Options, Zoom, Kinds, Server, Ask, Compare };

// Comparaison de deux dossiers : 0 à gauche, 1 à droite
struct CmpRow { wstring rel, path[2]; u64 size[2]{}; u32 mtime[2]{}; bool has[2]{}, dir[2]{}; int way = 0, can = 0; };  // path : chemin relatif de chaque côté ; way : 1 vers la droite, -1 vers la gauche, 0 rien ; can : 1 vers la droite possible, 2 vers la gauche
struct Compare {
    wstring root[2], real[2]; bool hidden = false, system = false, rough = false;  // rough : un serveur aux dates imprécises, les fichiers sont comparés par la taille  // real : racines résolues (« ~ ») ; hidden, system : options au lancement
    std::atomic<bool> stop{false}, done{false}; std::atomic<u64> dirs{0};
    vector<CmpRow> rows; vector<wstring> errs;  // remplis par le thread de comparaison, lus après done
    float scroll = 0, target = 0;
};

struct Win {
    HWND h = nullptr; Surface surf; UI ui; float scale = 1;
    std::unique_ptr<Node> root; Panel* focus = nullptr;
    bool sidebar = true, inspector = false; float sideW = 208, inspW = 300, inspH = 260, sideScroll = 0, sideTarget = 0;
    Overlay overlay = Overlay::None, lastOverlay = Overlay::None; double overlayAt = 0;
    TextEdit pal; vector<PalItem> palItems; int palSel = 0; float palScroll = 0, palTarget = 0; u64 palVersion = 0;
    vector<PalState> palBack, palFwd; vector<wstring> palTerms; std::shared_ptr<ListJob> palJob; wstring palDir; bool palReveal = false, palWait = false;
    TextEdit opt, optPopQ, optHex[3]; int optSel = 0, optPop = -1, optPopSel = 0; float optScroll = 0, optTarget = 0, optPopScroll = 0, optPopTarget = 0; bool optDirty = false, optReveal = false; Rect optPopAt;
    Tab* zoomTab = nullptr;   // onglet visé par le réglage de la vue ou le filtre par type
    TextEdit kindQ; int kindSel = 0; float kindScroll = 0, kindTarget = 0;
    vector<MenuItem> menu; TextEdit menuFilter; int menuSel = -1; float menuX = 0, menuY = 0;
    TextEdit brFind, brRepl, brTpl; vector<wstring> brPaths; vector<std::pair<bool, u32>> brInfo;  // dossier, date
    float brScroll = 0, brTarget = 0;
    std::shared_ptr<struct Ask> ask; std::shared_ptr<struct ServerForm> srv; std::shared_ptr<Compare> cmp;
    std::shared_ptr<Preview> preview; wstring previewKey; float prevScroll = 0, prevTarget = 0;
    wstring toast; double toastAt = 0; bool toastErr = false;
    vector<std::function<void()>> deferred;     // actions modales, exécutées hors du dessin
    bool hud = false, closing = false; double frameMs = 0;
    Tab& tab() { return focus->tab(); }
};

struct App {
    Engine engine; vector<std::unique_ptr<Win>> wins;
    float colName = 0, colDate = 128, colType = 104, colSize = 84;  // colName 0 : ajustée au contenu
    vector<wstring> bookmarks, recents, recentFiles, cut;
    vector<Drive> drives; vector<Place> places; int secClosed = 0, palClosed = 0;
    int nextTab = 1; u64 indexTotal = 0; std::atomic<bool> indexPing{false};
    wstring newVersion;  // version plus récente publiée sur GitHub, vide sinon
    // glisser d'onglet
    struct { Panel* from = nullptr; int idx = 0; bool on = false; Panel* over = nullptr; int zone = 0, at = 0; Win* win = nullptr; } drag;
    // fichiers et dossiers glissés depuis Filo : dessinés par nous dans la fenêtre, confiés à Windows (ole) dès qu'on en sort
    struct { bool on = false, ole = false, dirs = false; Win* win = nullptr; Panel *from = nullptr, *over = nullptr; int zone = -1; vector<wstring> files; } carry;
    HINSTANCE inst = nullptr; bool restoring = false;  // restoring : session en cours de lecture, on ne se connecte à aucun serveur
};
extern App app;
inline bool isProfile(const Place& p) { return &p == app.places.data(); }  // le dossier personnel sert de repère, pas de raccourci

struct Cmd { const wchar_t *icon, *label, *keys; int vk, mods; void (*fn)(Win&); bool listOnly; };
extern const vector<Cmd> commands;

inline wstring keyOf(const wstring& p) { return isRemote(p) ? p : foldWide(p); }  // clé d'un chemin : sur un serveur, la casse compte

// --- actions (app.cpp)
std::unique_ptr<Tab> newTab(const wstring& path);
void navigate(Tab& t, wstring path, bool push = true);
void goBack(Tab& t); void goFwd(Tab& t); void goUp(Tab& t);
void refresh(Tab& t);
void poll(Win& w, Tab& t);                  // récupère listes, résultats et tailles prêts
void rebuild(Tab& t);                       // filtre + trie la liste affichée
void watchUpdates();                        // regarde sur GitHub, au plus une fois par jour, s'il existe une version plus récente
void openNewVersion();                      // ouvre la page de la nouvelle version et n'en reparle plus
void spaceView(Tab& t);                     // vue détails triée par taille décroissante
void runSearch(Tab& t, bool typed);
void setFlat(Win& w, Tab& t, bool on);      // affichage à plat des sous-dossiers
void kindsChanged(Tab& t);                  // après une modification de t.kinds
bool clearStep(Tab& t);                     // retire la recherche, sinon le filtre par type, sinon l'affichage à plat
struct Hub { vector<Row> fresh; std::unordered_map<wstring, wstring> sizes; u64 version = 0; double at = -1e9; };  // accueil : derniers fichiers modifiés, contenu des dossiers
const Hub& hubInfo(); bool hubStale();
void openKinds(Win& w, Tab& t, float x, float y);
bool isHidden(const Item& i);               // masqué par les options
int fuzzy(const wstring& q, const wstring& s);  // sous-séquence ; plus petit = meilleur, -1 = non
int rowCount(const Tab& t); Row rowAt(const Tab& t, int i); u64 rowKey(const Tab& t, int i);
void selectOnly(Tab& t, int i); void setCursor(Tab& t, int i, bool extend, bool keep = false); void reveal(Tab& t, int i);
vector<wstring> selectedPaths(const Tab& t);
void activate(Win& w, Tab& t, const Row& r);
void openTab(Win& w, Panel& p, const wstring& path, bool front = true);
void closeTab(Win& w, Panel& p, int i);
Panel* split(Win& w, Panel* p, int side, std::unique_ptr<Tab> t);  // 0 gauche, 1 droite, 2 haut, 3 bas
void moveTab(Win& src, Panel* from, int idx, Win& dst, Panel* to, int zone, int at, bool copy = false);
void eachPanel(Node* n, const std::function<void(Panel&)>& f);
Win* createWindow(const wstring* path = nullptr, std::unique_ptr<Tab> t = nullptr, bool show = true);
void invalidate(Win& w); void invalidateAll();
void toast(Win& w, const wstring& s, bool err = false);
void openMenu(Win& w, vector<MenuItem> m, float x, float y);
void fileMenu(Win& w, Tab& t, float x, float y, bool background);
void openPalette(Win& w, const wstring& start); void fillPalette(Win& w, const wstring& sel = L"");
void startRename(Win& w, Tab& t); void commitRename(Win& w, Tab& t);
void openBatchRename(Win& w); vector<wstring> batchNames(Win& w, bool& ok); void applyBatchRename(Win& w);
void paste(Win& w, Tab& t); void remove(Win& w, Tab& t, bool forever);
bool same(const wstring& a, const wstring& b);  // même chemin, sans tenir compte de la casse
void openDropped(Win& w, Panel* to, int zone, const vector<wstring>& dirs);  // 0-3 : diviser de ce côté, 4 et 5 : en onglets
void dropFiles(Win& w, const vector<wstring>& files, const wstring& dir, DWORD keys);
DWORD dropEffect(const vector<wstring>& files, const wstring& dir, DWORD keys);
void toggleBookmark(const wstring& p); bool isBookmark(const wstring& p);
void openFile(Win& w, const wstring& p);    // ouvre et retient le fichier dans les récents
void toggleExpand(Win& w, Tab& t, const wstring& path);
float zoomOf(const Tab& t); void setZoom(Tab& t, float z);  // 0 détails, 10 liste, 20 colonnes, 30 à 100 icônes
void tabMenu(Win& w, Panel& p, int i, float x, float y);
void closeTabs(Win& w, Panel& p, int from, int to);  // ferme tout sauf [from, to[
std::unique_ptr<Tab> cloneTab(const Tab& t);
wstring shortPath(const wstring& p, bool self = false);        // C:/Users/x/Desktop/a -> Bureau/a
void rebuildAll();
void palGo(Win& w, const wstring& s, const wstring& sel = L""); void palStep(Win& w, int dir); void palUp(Win& w);
void refreshDrives();
void writeFile(const wstring& path, const string& s); void saveSession(); bool loadSession(); void saveLayout(); bool loadLayout();
void turboIndex(Win& w);
wstring tabTitle(const Tab& t);
const wstring& aliasOf(const wstring& path);                  // nom donné par Windows (Desktop -> Bureau), sinon vide
bool isLink(const Row& r);                                    // raccourci ou lien web : Windows ne montre jamais leur extension
wstring showLeaf(const wstring& path);                        // ce nom, ou le vrai nom du dossier
wstring withoutExt(const wstring& n);

// --- serveurs (servers.cpp) ; tout ceci appartient au thread d'interface
struct Ask {  // question posée par-dessus la fenêtre
    wstring title, text, print, label, check; vector<wstring> buttons; bool checked = false, hasEdit = false, secret = false, danger = false; TextEdit edit;
    std::function<void(int, const wstring&, bool)> done;  // bouton choisi (-1 : annulé), texte saisi, case cochée
};
void ask(std::shared_ptr<Ask> a);
extern vector<Site> sites;
const Site* siteOf(const wstring& path); wstring sitePath(const Site& s); bool online(const wstring& path);
void loadSites(); void saveSites(); void closeOldConns(); bool serversTick();  // vrai si un transfert est en cours
 void forgetWindow(Win* w); bool serversBusy(wstring& why); void serversExit();
void editServer(Win& w, int index);          // -1 : nouveau serveur ; -2 : celui de l'onglet courant
void serverMenu(Win& w, int index, float x, float y);
void driveMenu(Win& w, const wstring& path, float x, float y);
void connectDrive(Win& w);
void compressZip(Win& w, const vector<wstring>& src);   // une archive à côté du premier élément
void extractHere(Win& w, const vector<wstring>& zips);
bool canCompare(Win& w); void compareFolders(Win& w);   // le dossier de ce panneau avec celui du panneau voisin
void copyDifferences(Win& w);                           // copie dans le sens choisi pour chaque différence  // chaque archive dans un dossier à son nom                       // la fenêtre « Connecter un lecteur réseau » de Windows
void setPassword(const wstring& path, const wstring& password);  // pour cette session
void pumpAsks(Win& w);                       // ouvre la question suivante si rien d'autre n'est affiché
void drawAsk(Win& w, float W, float H); void drawServer(Win& w, float W, float H);
float transfersHeight(); void drawTransfers(Win& w, Rect r);
// Opérations : chemins locaux, distants ou les deux
void runOp(Win& w, Op op, vector<wstring> src, const wstring& dst = L"");
void remoteRename(Win& w, const wstring& from, const wstring& name);
void remoteBatch(Win& w, vector<std::pair<wstring, wstring>> names);
void remoteCreate(Win& w, const wstring& dir, const wstring& name, bool folder);
void remoteMode(Win& w, const wstring& path, u16 mode);
void remoteOpen(Win& w, const wstring& path);
bool zipLocked(Win& w, const wstring& path);  // dans une archive : prévient et répond vrai
void remoteTerminal(Win& w, const wstring& path);
void copyPaths(Win& w, const vector<wstring>& v, bool cut); bool pasteReady(); bool pasteFrom(Win& w, vector<wstring>& v, bool& cut);
wstring modeText(u16 mode);

// --- options (options.cpp)
void loadSettings(); void saveSettings(); void applySettings();
float winScale(HWND h);
vector<Scheme> schemes();
void openOptions(Win& w, const wstring& find = L""); void drawOptions(Win& w, float W, float H);

// --- vues (views.cpp)
void closeOverlay(Win& w);
void drawWindow(Win& w, float W, float H);
