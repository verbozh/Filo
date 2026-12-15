// Filo - partagé entre servers.cpp (connexions, boîtes de dialogue) et transfers.cpp (opérations sur les fichiers).
#pragma once
#include "app.h"

void onUi(std::function<void()> f);            // exécute f dans le thread d'interface
Win* frontWin();                               // fenêtre active, sinon la première
int askWait(std::shared_ptr<Ask> a, wstring* text = nullptr, bool* checked = nullptr);  // depuis un thread de travail ; -1 = annulé

// Connexion empruntée à la réserve du serveur, ouverte au besoin, rendue à la fin.
struct Lease {
    wstring root; std::unique_ptr<Conn> c; bool bad = false;
    explicit Lease(const wstring& root, const std::function<void(Conn*)>& opening = nullptr);
    ~Lease();
};
template <class F> auto withConn(const wstring& path, F f) { Lease l(remoteRoot(path)); try { return f(*l.c); } catch (RemoteError& e) { l.bad = e.lost; throw; } }

wstring siteName(const wstring& path);                       // nom donné au serveur, sinon son adresse
wstring resolveHome(Conn& c, const wstring& path);           // « ~ » -> dossier de connexion
wstring fromServer(const wstring& root, const string& p);    // « /var/www » -> chemin interne
void showIn(const wstring& dir, const vector<wstring>& names, bool rename = false);  // actualise ce dossier partout et sélectionne ces éléments
std::shared_ptr<Ask> makeAsk(const wstring& title, const wstring& text, vector<wstring> buttons, bool danger = false);
