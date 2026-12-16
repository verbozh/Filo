# Filo

Explorateur de fichiers pour Windows 10/11, écrit en C++ et Direct2D. Interface en français ou en anglais, selon la langue de Windows.

![Un dossier local et un serveur côte à côte](docs/capture.png)

- fenêtres, panneaux et onglets, à diviser en glissant un onglet ou avec `Ctrl+D`
- index de tous les disques, y compris les lecteurs réseau, mis à jour en direct
- liste de tous les fichiers d'un dossier et de ses sous-dossiers, filtrable au clavier et par type
- serveurs SFTP, FTPS et FTP dans les mêmes panneaux que les dossiers locaux
- archives `.zip` ouvertes comme des dossiers, créées et extraites sans autre logiciel
- comparaison de deux dossiers, locaux ou sur un serveur, et copie des différences
- un seul `.exe`, pas d'installation, pas de droits administrateur

## Télécharger

`Filo.exe` est dans les [versions publiées](https://github.com/verbozh/Filo/releases). Il n'est pas signé : Windows peut afficher un avertissement au premier lancement.

## Compiler

Il faut les Build Tools Visual Studio 2022 avec la charge de travail C++.

```powershell
.\build.ps1 -Run
```

L'exécutable est dans `bin\Filo.exe`. Autres options : `-Test` lance les tests du moteur, `-Debug` compile avec les symboles, `-BenchOnly` ne compile que le banc d'essai.

## Recherche

`Ctrl+F` cherche dans le dossier et ses sous-dossiers, `Ctrl+Maj+F` sur tous les disques. Majuscules et accents sont ignorés.

| Saisie | Trouve |
|---|---|
| `rapport final` | les noms contenant les deux mots, dans n'importe quel ordre |
| `"rapport final"` | l'expression exacte |
| `rapport !brouillon` | sans le mot « brouillon » |
| `*.pdf`, `ext:jpg;png` | par extension |
| `img??.jpg` | `?` un caractère, `*` n'importe quoi |
| `projets\2026` | dans le chemin complet |
| `taille:>100mo`, `taille:1mo..5mo` | par taille |
| `date:hier`, `date:semaine`, `date:2026-03` | par date de modification (`aujourdhui`, `mois`, `annee` aussi) |
| `type:image` | `video`, `audio`, `doc`, `code`, `archive`, `exe`, `dossier`, `fichier` |
| `dossier:photos` | seulement les dossiers |

Les mots-clés anglais marchent aussi : `size:>10mb`, `date:yesterday`, `week`, `month`, `year`, `folder:`, `file:`.

Sur l'accueil, un chemin tapé dans la recherche s'ouvre avec `Entrée` : `C:\Projets`, `\\serveur\partage`, `%APPDATA%`, `sftp://moi@exemple.fr`. Un fichier s'ouvre dans son dossier, sélectionné. `\\serveur` seul liste ses partages, comme « Réseau » dans l'Explorateur.

`Ctrl+Maj+E` affiche tous les fichiers des sous-dossiers dans une seule liste. `Ctrl+K` filtre par type. `Échap` annule, une étape à la fois.

« Voir ce qui prend de la place » (clic droit sur un disque, ou `Ctrl+Maj+P`) trie le dossier par taille décroissante, dossiers compris. Une barre montre la taille de chaque ligne par rapport à la plus grande.

## Serveurs

« Ajouter un serveur » dans la barre latérale, ou une adresse tapée dans `Ctrl+L` ou `Ctrl+P` : `sftp://moi@exemple.fr/var/www`.

- Copier, déplacer, renommer, supprimer et changer les droits se font comme en local. Glisser d'un panneau à l'autre envoie ou télécharge.
- Ouvrir un fichier en télécharge une copie. Chaque enregistrement la renvoie, avec une question si le fichier a changé sur le serveur entre-temps.
- Si la connexion tombe, Filo se reconnecte, trois fois au plus, et reprend le fichier en cours là où il s'était arrêté. Un serveur FTP sans `REST` ni `APPE` le reprend depuis le début.
- Supprimer sur un serveur est définitif, après confirmation.
- SFTP utilise le client OpenSSH de Windows : vos clés, `~/.ssh/config` et `known_hosts` servent tels quels. Les clés `.ppk` de PuTTY doivent d'abord être converties au format OpenSSH.
- Les serveurs enregistrés dans WinSCP peuvent être importés, sans leurs mots de passe.

## Archives .zip

Un `.zip` s'ouvre comme un dossier. Copier ou glisser son contenu ailleurs l'extrait, avec les dates d'origine. Une archive ouverte n'est jamais modifiée.

« Extraire ici » crée à côté de l'archive un dossier qui porte son nom. « Compresser en .zip » met les éléments sélectionnés dans une nouvelle archive .zip standard.

Pris en charge : Deflate, Deflate64, fichiers non compressés, zip64, archives auto-extractibles. Pas de fichiers protégés par mot de passe ni d'archives en plusieurs morceaux.

## Comparer deux dossiers

Ouvrir les deux dossiers côte à côte (`Ctrl+D`), puis « Comparer avec le panneau voisin » au clic droit sur le fond d'un dossier ou dans `Ctrl+Maj+P`. Filo parcourt les sous-dossiers et liste les fichiers présents d'un seul côté, et ceux dont la taille ou la date diffère.

Chaque ligne porte une flèche : le plus récent remplace l'autre, un élément présent d'un seul côté est copié de l'autre. Un clic sur la flèche change le sens, ou ne copie rien pour cette ligne. Un fichier qui a la même date mais pas la même taille des deux côtés attend un choix. « Copier » lance les copies dans la liste des transferts. Rien n'est supprimé.

Les fichiers cachés et système ne sont comparés que si les options les affichent. Sur un serveur FTP sans `MLSD`, dont les dates sont imprécises, les fichiers sont comparés par la taille.

## Lecteurs réseau

« Connecter un lecteur réseau », dans la barre latérale ou au clic droit sur un disque, ouvre la fenêtre de Windows. Un lecteur réseau se déconnecte par son clic droit. Un partage sans lettre s'ouvre en tapant `\\serveur\partage` dans `Ctrl+L`, et se garde en signet avec `Ctrl+B`.

## Performances

Mesures sur le PC de développement, disque C: de 890 000 éléments :

| | |
|---|---|
| Premier scan | 13 à 26 s |
| Relecture de l'index au lancement | 80 ms |
| Recherche d'un nom | 1 ms |
| `*.dll` (67 000 résultats) | 4 à 6 ms |
| Une seule lettre (600 000 résultats) | 26 à 40 ms |
| Recherche par chemin | 77 à 119 ms |
| Mémoire | 160 à 220 Mo |

Un partage réseau de 156 000 éléments est indexé en 10 s.

## Raccourcis

| | |
|---|---|
| `Ctrl+P` / `Ctrl+Maj+P` | aller à un fichier ou dossier / palette de commandes |
| `Ctrl+,` | options |
| `Ctrl+T`, `Ctrl+W`, `Ctrl+Tab` | onglets : ouvrir, fermer, suivant |
| `Ctrl+Maj+PgPréc` / `Ctrl+Maj+PgSuiv` | décaler l'onglet à gauche / à droite |
| `Ctrl+Maj+W` | fermer tous les onglets du panneau |
| `Ctrl+Entrée` | ouvrir les dossiers sélectionnés dans de nouveaux onglets |
| `Ctrl+E` | déplier ou replier un dossier sur place |
| `Ctrl+Maj+E` | tous les fichiers des sous-dossiers dans une seule liste |
| `Ctrl+K` | filtrer par type |
| `Ctrl+D` / `Ctrl+Maj+D` | diviser à droite / en bas |
| `F6` | panneau suivant |
| `Ctrl+N` | nouvelle fenêtre |
| `Ctrl+L` | modifier l'adresse |
| `Alt+←` `Alt+→` `Alt+↑` | précédent, suivant, dossier parent |
| `Espace` | inspecteur (aperçu et détails) |
| `Ctrl+1` à `Ctrl+4` | vues détails, icônes, liste, colonnes (`Ctrl+molette` passe de l'une à l'autre) |
| `F2` | renommer ; par lot si plusieurs éléments sont sélectionnés |
| `Ctrl+Maj+N` | nouveau dossier |
| `Ctrl+Maj+C` | copier le chemin |
| `Ctrl+B` | ajouter ou retirer le signet |
| `Ctrl+H` | fichiers cachés |
| `Ctrl+Maj+B` | barre latérale |
| `F12` | temps de dessin |

## Renommage par lot

`F2` avec plusieurs éléments sélectionnés. `{nom}` reprend le nom d'origine, `{n}` numérote, `{n:3}` numérote sur trois chiffres.

## Données

- `%LOCALAPPDATA%\Filo` : l'index. Supprimable, il est reconstruit au lancement.
- `%APPDATA%\Filo` : session, signets, options et adresses des serveurs. `options.txt` se modifie à la main quand Filo est fermé.
- Mots de passe : jamais dans un fichier. Ils sont gardés par le Gestionnaire d'identification de Windows si vous le demandez, sinon oubliés à la fermeture.

Filo ne se connecte qu'aux serveurs que vous ouvrez, et à GitHub une fois par jour au plus pour savoir si une nouvelle version existe. L'option « Signaler les nouvelles versions » l'arrête.

## Limites

- Les dossiers que vous n'avez pas le droit de lire ne sont pas indexés, et leur taille n'est pas comptée.
- Les disques locaux non NTFS sont scannés au lancement, sans suivi en direct.
- Les chemins `\\serveur\partage` sans lettre de lecteur ne sont pas indexés.
- Serveurs : pas de recherche dans les sous-dossiers, pas de synchronisation de dossiers.

Fonctionnement interne : [docs/architecture.md](docs/architecture.md)

## Licence

[MIT](LICENSE)
