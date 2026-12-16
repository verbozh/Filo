# Architecture

| Fichier | Rôle |
|---|---|
| `src/util` | UTF-8/16, repli majuscules et accents, pool de threads, formats des tailles et des dates |
| `src/lang` | table des traductions anglaises |
| `src/index` | volumes en mémoire, cache disque, suivi du journal NTFS |
| `src/scan` | premier scan : parcours parallèle ou lecture de la MFT |
| `src/watch` | lecteurs réseau : scan, notifications, reprise après coupure |
| `src/search` | analyse de la requête, balayage AVX2, classement |
| `src/render` | Direct3D 11, Direct2D, DirectWrite |
| `src/ui` | interface en mode immédiat : thème, champs, boutons |
| `src/shell` | Windows : dossiers, icônes, opérations, presse-papiers, glisser-déposer |
| `src/remote` | serveurs : adresses, noms, réponses FTP |
| `src/sftp`, `src/ftp` | une connexion SFTP, une connexion FTP ou FTPS |
| `src/zip` | une archive .zip lue comme un serveur en lecture seule |
| `src/servers` | serveurs enregistrés, réserve de connexions, mots de passe, questions |
| `src/transfers` | transferts, opérations et modification de fichiers distants |
| `src/app` | état, navigation, commandes, palette, session |
| `src/options` | options, thèmes, leur fichier et leur panneau |
| `src/views` | tout ce qui se dessine |
| `src/main` | fenêtres, boucle de messages, instance unique |
| `tests/bench` | tests du moteur et mesures |

## Index

Un volume est un ensemble de tableaux parallèles : parent, taille, date, attributs, position du nom. Les noms existent deux fois, tels quels et repliés (minuscules, sans accents). Une recherche balaie un seul bloc de texte contigu, réparti sur tous les cœurs.

Vie d'un volume :

1. **Premier lancement** : `NtQueryDirectoryFile` en parallèle, ou lecture de la MFT par un second processus élevé (`Filo.exe --mft`) qui transmet les enregistrements par un canal nommé et se ferme.
2. **Lancements suivants** : lecture du cache, puis rattrapage du journal USN depuis la dernière position connue.
3. **En direct** : lecture du journal toutes les 200 ms.

Le journal est lu avec `FSCTL_READ_UNPRIVILEGED_USN_JOURNAL`, accessible sans droits. Contrepartie : il tait les noms, qu'on retrouve par identifiant avec `OpenFileById`.

### Lecteurs réseau

Pas de journal sur un partage : `netThread` écoute `ReadDirectoryChangesW`. L'écoute commence avant le scan et les changements reçus pendant celui-ci sont rejoués après, pour ne rien perdre.

Une notification n'est qu'un indice : `reconcile` relit l'état réel de chaque chemin signalé. L'ordre d'arrivée et les doublons n'ont donc pas d'importance. Deux cas à part :

- un dossier renommé garde son contenu sans rien relire ;
- un dossier déplacé arrive comme « supprimé » puis « ajouté », sans son contenu : on le parcourt.

Ces volumes ont des numéros attribués par Filo (`ntfs == false`). On y retrouve une entrée par chemin avec `Volume::findPath`, jamais avec le numéro de fichier de Windows.

Un scan interrompu par une coupure est jeté en entier et l'ancien index reste en place.

Pour tester sans serveur : `subst Q: un-dossier-vide`, puis `filo-bench.exe notify Q`. Ce dossier est vidé et supprimé pendant le test.

### Pièges déjà rencontrés

- NTFS réutilise les numéros d'enregistrement : un nouveau fichier illisible doit effacer l'ancienne entrée du même numéro.
- Un même dossier peut apparaître à deux endroits ; on garde le premier, sinon les parents forment une boucle.
- Les partages d'un même serveur annoncent le même numéro de série de volume. On les identifie par leur chemin réseau.
- « Été » et « ete » se replient sur la même chaîne mais sont deux fichiers : `Volume::child` compare aussi les vrais noms.
- Interroger un serveur éteint bloque plusieurs secondes : jamais depuis le thread de l'interface.
- Renommer ajoute une entrée et marque l'ancienne comme morte. Changer le format du cache impose d'augmenter `CACHE_VERSION`.

## Serveurs

Un chemin distant s'écrit `sftp:\\moi@hote:port\var\www` en interne et `sftp://…` à l'écran (`toUrl`, `fromUrl`). `parentOf`, `joinPath` et `leafOf` fonctionnent donc sans changement. `~` comme premier dossier désigne celui de la connexion ; la première lecture le remplace par le vrai.

- **SFTP** : `ssh.exe` de Windows fait le chiffrement et l'authentification, `sftp.cpp` parle SFTP v3 par ses tubes. Quand ssh a une question, il lance `Filo.exe` (`SSH_ASKPASS`), qui la transmet à l'instance ouverte par un canal nommé (`FILO_ASK`).
- **FTP et FTPS** : Winsock et Schannel. TLS implicite sur le port 990, explicite ailleurs.

Une connexion (`Conn`) ne sert qu'à un thread à la fois. On l'emprunte avec `withConn` ou `Lease`, jamais depuis le thread de l'interface. Un thread de travail pose ses questions avec `askWait` et agit sur l'interface avec `onUi`.

Un transfert fait d'abord l'inventaire, puis copie. Côté PC et en SFTP, le fichier est écrit sous `.filopart` puis renommé. Un déplacement n'efface un élément d'origine que si tout son contenu est arrivé.

Après une coupure, `retry` rouvre une connexion et le fichier en cours reprend où il s'était arrêté. Au téléchargement, le `.filopart` local est complété si le fichier distant a gardé sa date et n'a pas raccourci (`Conn::get` avec un octet de départ, `REST` en FTP). À l'envoi, `Conn::put` reçoit `resume` : SFTP écrit à la suite du `.filopart` du serveur, FTP utilise `APPE`. Sans ces commandes, le fichier repart de zéro.

Pièges déjà rencontrés :

- ssh lit `SSH_ASKPASS` en ANSI puis le prend pour de l'UTF-8 : sans conversion, rien ne marche si `Filo.exe` est dans un dossier accentué.
- ssh lit son entrée par blocs de 2 Ko si le tube est synchrone (4 Mo/s au lieu de 100). D'où les tubes asynchrones de `asyncPipe`.
- Le serveur OpenSSH de Windows présente une jonction comme un dossier : sans `Conn::junction`, supprimer le dossier qui la contient viderait sa cible. En FTP, `strict` relit la liste avec `LIST` pour la même raison.
- Un nom distant peut contenir `\`, `:` ou des octets hors UTF-8. `nameFromServer` les garde dans des caractères privés, `safeLocalName` les remplace avant d'écrire sur le disque.
- Sur un serveur, la casse compte : comparer avec `same` et `keyOf`, pas avec `foldWide`.

## Archives .zip

Une archive passe par le même chemin qu'un serveur : `zip:\\` suivi du chemin de l'archive, dont les `\` sont remplacés par U+F05C (`zipPath`, `zipFile`). `ZipConn` lit le répertoire central une fois, le garde en mémoire tant que la taille et la date de l'archive ne changent pas, et décompresse à la volée. Aucun fichier n'est tenu ouvert entre deux opérations.

Les noms contenant `..` ou un chemin absolu sont ramenés à l'intérieur de l'archive. Pour vérifier une archive sans interface : `filo-bench.exe zip archive.zip [dossier]`.

`ZipWriter` écrit une archive avec son propre Deflate : chaînes de hachage, recherche paresseuse, puis pour chaque bloc le plus petit de Huffman dynamique, Huffman fixe ou stocké. Un fichier est découpé en morceaux de 1 Mo compressés en parallèle, chacun amorcé avec les 32 Ko qui le précèdent. Les noms sont en UTF-8, zip64 prend le relais au-delà de 4 Go. L'archive est écrite sous `.filopart` puis renommée. `filo-bench.exe zipw dossier archive.zip` mesure la vitesse.

## Comparaison de dossiers

`compareRun` (transfers.cpp) lit les deux arborescences dans un thread, avec une connexion empruntée par côté, et ne descend que dans les dossiers présents des deux côtés. Les noms sont rapprochés sans tenir compte de la casse dès qu'un côté est local. Deux fichiers sont égaux s'ils ont la même taille et la même date à 2 s près, ou à la minute si l'une des dates tombe sur une minute ronde (FTP). `Conn::exactTimes` est faux pour un serveur FTP sans `MLSD` ou `MFMT` : la comparaison se fait alors sur la taille.

La copie passe par un `Job` ordinaire dont `rels` donne le chemin d'arrivée de chaque source : le dossier parent existe déjà de ce côté, sous son propre nom, et les fichiers remplacés le sont sans question.

## Langue

Le texte est écrit en français dans le code. `tr(L"…")` renvoie la traduction anglaise si la langue de Windows n'est pas le français, `trf` remplace des `{}` dans l'ordre. `FILO_LANG=en` ou `fr` force la langue.

Ne pas passer par `tr` un texte comparé ou enregistré (`options.txt`, session). Une traduction s'ajoute dans la table de `src/lang.cpp` ; `filo-bench test` signale tout texte de `tr`, `trf` ou `plural` qui n'y est pas.

## Interface

Chaque événement déclenche deux passes sur le même code : une passe logique sans dessin, puis le dessin. Sans événement, rien n'est redessiné.

Une fenêtre contient un arbre de divisions, dont les feuilles sont des panneaux, qui contiennent des onglets. **Toute modification de cet arbre passe par `w.deferred`** : elle s'exécute après la passe, jamais pendant.

Lecture de dossiers, icônes, miniatures, recherche et opérations sur les fichiers ont leurs propres threads, qui réveillent l'interface par `WM_APP_WAKE`.

Les fichiers glissés (`app.carry`) sont suivis et dessinés par Filo tant que la souris reste dans la fenêtre. Dès qu'elle en sort, `dragFiles` passe la main à Windows, avec sa propre étiquette.

Filo n'annonce jamais « déplacé » à la source d'un glisser-déposer : certaines applications supprimeraient alors elles-mêmes l'original.

### Options

Une option est un champ de `Settings` et une ligne du tableau `OPTS` (`options.cpp`) : le panneau, la recherche et le fichier `options.txt` en découlent. Après un changement, `applySettings` met à jour polices, thème et échelle de toutes les fenêtres. Un thème n'est qu'un fond et un texte : `makeTheme` calcule les autres teintes.

### Dossiers dépliés

`Tab::subs` garde le contenu des dossiers dépliés. `rebuild` l'ajoute à la suite des éléments du dossier (au-delà de `Tab::base`) et `sortOrder` trie chaque fratrie à part. Un élément ainsi ajouté s'identifie par `Item::hid` (son chemin) et non par son nom, qui peut exister à plusieurs niveaux. La surveillance du dossier couvre alors toute l'arborescence.

### Mise à plat et filtre par type

`Tab::flat` et `Tab::kinds` s'ajoutent à la requête. `viaIndex()` (recherche ou mise à plat) dit si la liste vient de l'index ou du dossier lu sur le disque.

- À plat, chaque mot peut se trouver dans le nom ou dans le dossier relatif. `FlatDirs` (`search.cpp`) retient, dossier par dossier, les mots déjà trouvés : un chemin n'est examiné qu'une fois, quel que soit le nombre de fichiers dedans.
- `Tab::kinds` contient des noms de types tels qu'affichés (« Word »). Le moteur, lui, reçoit des extensions (`"/"` pour les dossiers, `""` sans extension) ; `extsNamed` fait la conversion.
- Le décompte par type n'est demandé (`SearchReq::tally`) que lorsque la liste des types est ouverte. Il est fait avant le filtre par type, sinon les types non cochés disparaîtraient.
- `clearStep` défait une seule étape à la fois : texte, types, mise à plat. `Échap` et « précédent » passent par elle.

### Cadre et accueil

La fenêtre est peinte en `th.bg` ; chaque panneau, avec sa barre d'outils et son pied, est une feuille `th.panel` arrondie (`CARD`), séparée des autres par `EDGE`. Les onglets et la barre latérale sont posés sur le fond. Comme les coins sont arrondis, rien ne doit repeindre un panneau sur toute sa largeur.

- `hubInfo` (`app.cpp`) fournit les derniers fichiers modifiés et la taille des dossiers. Il se rafraîchit au plus toutes les 5 secondes, seulement si l'index a changé et si l'accueil est affiché. Sa recherche occupe la place 0 du `Searcher`, qu'aucun onglet n'utilise.
- Le champ de recherche de l'accueil a le même identifiant que celui de la barre d'outils : dès la première lettre, l'un remplace l'autre sans perdre le curseur.
- Dans un volume NTFS, un dossier se retrouve par son identifiant de fichier et non par `findPath`, réservé aux volumes lus par chemin.
- La police « Segoe UI » désigne celle du système : `setFonts` prend Segoe UI Variable si elle existe (Windows 11).

### Superpositions

Palette, menu, options et réglage de la vue se dessinent sur la couche 1 ; la liste déroulante des options, sur la couche 2. Un widget ne reçoit la souris que si sa couche est la plus haute.

### Noms, types et dates affichés

- `showLeaf` donne le nom à montrer pour un dossier (« Bureau » pour `Desktop`), `shownName` celui d'une ligne. `Row::name` reste le vrai nom : lui seul sert aux opérations sur les fichiers.
- `typeName` traduit une extension ; ajouter un type = une entrée dans sa table. Sans traduction, l'extension s'affiche en majuscules.
- `fmtWhen` sert aux listes, `fmtDate` à l'infobulle, à l'inspecteur et au renommage par lot.
- `nameNeed` ne mesure que les 40 noms les plus longs, une fois par contenu de dossier.

### Couleur

L'accent est réservé à la sélection, au champ actif, à l'action en cours, au panneau actif quand il y en a plusieurs et aux jauges des disques. Le reste est neutre ; `th.danger` signale un disque presque plein.

### Icônes

Disques, dossiers personnels et fichiers portent l'icône que Windows leur donne (`iconFor`), pour que l'utilisateur retrouve ses repères. Les boutons utilisent la police d'icônes de Windows 11. Ne pas dessiner de pictogrammes maison.

## Essayer sans toucher à ses réglages

```powershell
$env:FILO_PROFILE = 'test'; .\bin\Filo.exe
```

L'instance a ses propres données, son propre verrou et ses propres fenêtres.
