// Filo - pont avec Windows : lecture des dossiers, icônes, opérations sur les fichiers, presse-papiers, glisser-déposer.
#pragma once
#include "render.h"

constexpr UINT WM_APP_WAKE = WM_APP + 1;   // du nouveau à afficher
constexpr UINT WM_APP_FS = WM_APP + 2;     // dossier modifié (wparam = numéro d'onglet)
constexpr UINT WM_APP_INDEX = WM_APP + 3;  // index modifié
extern HWND wakeWnd;                       // fenêtre de messages de l'application

struct Item {
    wstring name, key, ext;   // key : nom replié (tri, filtre)
    wstring target;           // chemin complet si différent de dossier + nom
    u64 size = 0, hid = 0; u32 mtime = 0, id = 0, files = 0, parent = ~0u; u8 depth = 0; u16 mode = 0;  // hid : identité dans la liste ; parent, depth : dossier déplié sur place ; mode : droits Unix
    bool link = false, dir = false, hidden = false, system = false, sized = false, recent = false;
};
struct Listing { wstring path, errText; vector<Item> items; bool offline = false; DWORD err = 0; u32 dirId = 0; wchar_t letter = 0; };
void listDir(const wstring& path, Listing& out);
struct ListJob { Listing l; HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr); ~ListJob() { CloseHandle(ev); } bool done() { return WaitForSingleObject(ev, 0) == WAIT_OBJECT_0; } };
std::shared_ptr<ListJob> listAsync(const wstring& path);

struct Preview { wstring path; vector<wstring> lines; bool text = false, truncated = false; vector<Item> items; std::atomic<bool> done{false}; };
std::shared_ptr<Preview> previewAsync(const wstring& path, bool dir);

// Images chargées en tâche de fond ; nullptr tant qu'elles ne sont pas prêtes.
void imagesInit();
void imagesPump();   // thread d'interface : envoie au GPU ce qui est arrivé
const Image* iconFor(const wstring& path, const wstring& ext, bool dir);
const Image* thumbFor(const wstring& path, u32 mtime, int px, bool* failed = nullptr);

struct Drive { wstring path, label, full; u64 total = 0, free = 0; UINT type = 0; };
vector<Drive> listDrives(bool quick = false);
struct Place { wstring name, path; };
void iconPlaces(const vector<Place>& v);       // dossiers qui ont leur propre icône Windows (Bureau, Images...)
vector<Place> knownPlaces();

enum class Op { Copy, Move, Recycle, Erase };
void fileOp(HWND owner, Op op, vector<wstring> src, wstring dst = L"");
void openPath(HWND owner, const wstring& path, const wchar_t* verb = nullptr);
void openTerminal(const wstring& dir);
void showProperties(HWND owner, const wstring& path);
void nativeMenu(HWND owner, POINT screen, const vector<wstring>& paths, const wstring& folder);
bool nativeMenuMsg(UINT m, WPARAM w, LPARAM l, LRESULT& r);

void clipSetFiles(HWND h, const vector<wstring>& files, bool cut);
bool clipGetFiles(HWND h, vector<wstring>& files, bool& cut);
bool clipHasFiles();
void clipSetText(HWND h, const wstring& s);

struct DragLook { COLORREF bg, text, line; };  // étiquette qui suit la souris hors de Filo
void dragFiles(HWND owner, const vector<wstring>& files, const wstring& title, DragLook look);
// cb(position client, touches, fichiers, phase) -> effet ; phase : 0 survol, 1 dépôt, 2 sortie
using DropFn = std::function<DWORD(POINT, DWORD, const vector<wstring>&, int)>;
void registerDrop(HWND h, DropFn fn);
