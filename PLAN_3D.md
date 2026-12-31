# Plan de la vue 3D (branche `3d`)

## But

Jouer à tout le jeu dans une vue en relief, avec la même partie qu'en 2D. La touche V passe de l'une à l'autre à tout moment.

## Règles

1. **Affichage seulement.** La vue lit l'état du jeu et ne l'écrit jamais. Le rejeu du TAS reste identique.
2. **Tout vient de la ROM de l'utilisateur, pendant le jeu.** Aucune image tirée de la ROM n'entre dans le dépôt.
3. **Les personnages restent leurs pixels d'origine**, debout dans la scène : la face est le sprite tel quel, et ses pixels de bord se prolongent vers l'arrière, en voxels. Pas de modèles 3D des personnages de la licence.
4. **La 2D ne change pas.** Même image au pixel près quand la vue 3D est coupée.

## Où on en est

Au 31 décembre 2026 : la branche `3d` est poussée, avec les phases 1 à 6 (la 4 faite après les 5 et 6), puis des retouches d'après essai (voxels, bâtiments plus hauts, mur du barrage à plat, brouillard). Pas de demande de fusion ni d'étiquette : aucune version publiée. Les paquets de la CI embarquent les tables `view3d_*.txt`.

Vérifié sur le film TAS rejoué par le port, qui traverse les six niveaux :
- formatage et `smoke_test.sh`, tests du menu compris ;
- images regardées et vidéo du film entier en 3D (`PIXPIPE=1 TMNT_VIEW3D_PIPE=1` sur l'outil de rejeu) ;
- sur le Steam Deck, en jeu au niveau 1 (3D, atmosphère, CRT, relief et brouillard à 100) : 58,7 images/s en moyenne, 55,9 sur les 10 s les plus lentes (le minimum voulu est 55). Sur le film entier, hors affichage à l'écran, le passage le plus lourd (rues du niveau 3) coûte 14,9 ms par image.

Pas vérifié : la marche sur la corde (le film ne la fait pas), la souris dans la fenêtre du jeu, et le jeu à la main sur le Deck au-delà du niveau 1.

## Ce que fait la vue

- **Rues** : chaque niveau a sa table `data/view3d_N.txt` (N de 1 à 5 ; le niveau 6 n'a pas de rue). Pour chaque case de 32×32 de la carte, elle dit ce qu'est chacun de ses 16 carrés de 8×8 : sol, eau, trou, toit, façade, arbre ou haie, muret ou barrière, bloc, paroi qui descend (tout ce qui est au sud est plus bas ; aucune table ne s'en sert, le mur du barrage rend mieux à plat, tel qu'il est dessiné). Un bâtiment est un toit et la façade dessinée sous lui : la façade se dresse au bord sud, le toit couvre l'emprise des deux. Sa hauteur est un pourcentage de la longueur de la façade sur l'image (`scale`, 100) avec un maximum (`max`, 48). Une case sans ligne est plate ; un niveau sans table revient au relief tiré de la carte de collision. La table est relue à chaque passage en 3D.
- **Éditeur** : `python tools/view3d_editor/run.py` (voir son `README.md`).
- **Intérieurs** : mur du fond en retrait et assombri, personnages à mi-profondeur. La carte de collision dit ce que devient chaque bloc : les murs (`4`), ce qui bloque (`0C`), les tapis roulants (`0C`, `0D`) et l'eau des égouts (`2` quand le bloc est bleu) sortent jusqu'au premier plan ; les échelles et la porte de leur sommet (`9`, `0A`, `0B`), les poteaux (`7`), la corde (`8`), les pointes et les algues (`1`) et les obstacles sous l'eau (`0F`) sont découpés du décor et dressés dans le plan des personnages. La caméra est placée à gauche (le proche est d'où l'on vient, le lointain vers la droite) et suit un peu le joueur.
- **Au-delà de l'écran** : le décor de la carte continue autour de l'image, prend la lumière du bord de l'écran et s'assombrit (`src/surround.c`). Les ennemis n'existent que dans la zone du jeu. Dans l'arène du Technodrome, où la carte n'est pas ce que montre l'écran, on ne dessine que l'écran.
- **Brouillard** : une brume légère monte aux bords de l'écran d'origine et couvre ce qui l'entoure. Elle cache la jointure, et les ennemis en sortent au lieu d'apparaître d'un coup. La tortue du joueur n'est jamais voilée.
- **Relief des personnages** : en voxels, les côtés s'assombrissent vers l'arrière (un seul ton sombre dans les rues, vues de dessus).
- **Ombres** : les plateformes des intérieurs portent une ombre sur le mur du fond.
- **Boîtes de collision (H)** : dessinées dans la scène, à la place de chaque personnage.
- **Réglages** : onglet « 3D VIEW » du menu et `tmnt.ini` (activation, inclinaison, rotation, zoom, relief des personnages, brouillard ; de près, le zoom suit la tortue).
- **Transition** : la scène se déplie depuis l'image 2D en 0,4 s (et se replie), aussi après la pause et les écrans à plat.
- **Écrans à plat** : titre, pause, fin, et toute vue de côté sans barre de vie (messages, télévision de Shredder, dirigeable).
- **Personnages** : dans les rues, un bâtiment qui commence au sud de leurs pieds les cache ; ce qui est derrière eux ne les coupe jamais. Dans les intérieurs, ils restent par-dessus le décor.
- **Premier plan** : les cascades et les lianes sont dessinées devant les personnages.
- **Ambiance** : le relief prend les couleurs de l'image 2D finie (éclairage, fumée) ; les onomatopées ont leur propre calque.
- **Vue élargie (L)** : la 3D prend toute la largeur de l'image.
- **Filtre CRT** : appliqué par-dessus la 3D, à la taille de la fenêtre (halo, lignes, masque, courbure ; environ 4 ms en 1920×1080).
- **Souris** : glisser sur l'image change l'angle (rues et intérieurs séparément). Ce que fait la souris n'est pas enregistré ; les curseurs du menu le sont.

## Défauts connus

| Défaut | Cause | Phase |
|---|---|---|
| Une tortue au nord d'un bâtiment n'en dépasse presque plus (début du niveau 1) | le bâtiment la cache, comme demandé, et les bâtiments sont hauts | à juger en jouant |
| Les algues et les lianes s'arrêtent au bord de l'écran d'origine | elles ne sont calculées que là ; le brouillard couvre en partie la limite | à juger |
| Les arcs électriques de la nage restent au mur du fond | ils ne sont pas dans la carte de collision | à juger en jouant |
| Sur les toits du niveau 4, la ligne de la corde montre des chiffres, déjà en 2D | pas cherché ; à comparer à l'original | hors 3D |
| Sur le Deck avec l'atmosphère et le CRT, la marge sous les 60 images/s est mince | le filtre CRT passe alors en demi-résolution | suffisant (55 au minimum) |

## Phases

Taille relative : P (petite), M (moyenne), G (grande).

### Phase 0 — Retour d'essai (P)
- Noter ce qui gêne en jouant : angle, hauteur, lisibilité, fluidité.
- Choisir la direction : **maquette** (relief marqué, caméra basse) ou **discrète** (proche de la 2D, lisible).
- Commiter le prototype.

### Phase 1 — Des bases solides (M) — faite, à essayer en jouant
- Aligner les blocs sur la carte (caméra du jeu), pas sur l'écran.
- Garder deux images d'historique du terrain, comme le fait `hitbox_view.c`.
- Regrouper les sprites par entité : un crochet en lecture seule dans `draw_metasprite` (`nmi.c`) note à quelle entité va chaque case OAM. La hauteur du sol sous l'entité vient de `EntX` / `EntY` ; le sprite reste posé sur sa ligne la plus basse, pour garder la même place qu'en 2D.
- Laisser à plat la barre de vie et le compteur des rues ; ne pas dessiner les sprites noirs qui masquent le bord droit.
- Un relief situé derrière un sprite ne le cache jamais.

**Terminé quand** un niveau de rue entier se rejoue sans tremblement ni objet mal dressé.

### Phase 2 — Les rues (G) — faite, à essayer en jouant
- Une table par niveau, `data/view3d_*.txt` : pour chaque case de la carte, la forme de ses carrés de 8×8 ; la hauteur se déduit de la façade, réglée par niveau.
- Les façades dessinées de trois quarts se dressent à la verticale au lieu d'être couchées.
- Un petit éditeur local pour remplir la table en cliquant sur les blocs, sur le modèle de `tools/spawn_editor/`.
- Remplacer la détection de l'eau par la couleur par la table.

**Terminé quand** les rues des cinq niveaux qui en ont ont leur table et ont été jouées.

### Phase 3 — Les vues de côté (G) — faite, à essayer en jouant
- Seconde caméra : l'image devient un plan vertical, les plateformes et les murs sortent vers le joueur, le fond recule.
- Les entités se placent dans le plan du milieu ; les échelles et les tapis roulants restent lisibles.
- Traiter un par un les cas à part : bâtiments, égouts, nage du barrage, corde, camionnette, boss, fin.

**Terminé quand** chaque type de scène a été regardé, avec une image de référence.

### Phase 4 — Vitesse et moteur de rendu (M) — faite
- Mesurer sur la machine la plus faible visée (Steam Deck). Fait : 16 ms par image 3D au départ, environ 6 ms maintenant.
- D'abord répartir le calcul par bandes avec `parallel.c`. Fait, sans changer un pixel (aussi le halo du filtre CRT, et les fils prennent la tranche suivante dès qu'ils ont fini).
- Si cela ne suffit pas, passer au GPU (SDL2 + OpenGL sur les deux systèmes). C'est la seule étape qui ajoute une dépendance sous Windows. Pas fait.

**Terminé quand** la 3D tient 60 images par seconde à la taille de la fenêtre.

Sur le Deck (voir `TECHNICAL.md`) : 60 images/s en 3D seule ou avec le CRT, 59,7 avec l'atmosphère, 59,5 avec l'atmosphère et le CRT ensemble. Pour ce dernier
cas, le filtre CRT passe en demi-résolution (image un peu plus floue) quand une image coûte trop cher.

### Phase 5 — Voir plus loin que l'écran NES (M) — faite, à essayer en jouant
- Dessiner le décor autour de l'écran avec la méthode de `large_view.c` (le dessin du jeu rejoué sur une copie).
- Fondu sur les bords.
- Limite : les ennemis n'existent que dans la zone du jeu, rien n'apparaîtra plus loin.

### Phase 6 — Finitions (M) — faite (sauf la version publiée), à essayer en jouant
- Ombres, lumières et effets existants adaptés à la 3D ; filtre CRT par-dessus.
- Boîtes de collision (H) en 3D.
- Réglages dans le menu et dans `tmnt.ini` : activation, angle, zoom.
- Transition douce entre 2D et 3D.
- Compilation Linux, `README.md`, `TECHNICAL.md`, version publiée.

## Contrôles à chaque phase

- Le rejeu donne les mêmes images 2D qu'avant.
- `bash tools/format_c.sh --check` et `bash tools/smoke_test.sh` passent.
- `bash tools/ref_run_check.sh` passe (demande la ROM européenne en `port/rom/tmnt_eu.nes`, absente aujourd'hui).
- Des images 3D des mêmes instants du jeu sont comparées avant et après.
- Tu joues la phase avant qu'on passe à la suivante.

## Risques

| Risque | Parade |
|---|---|
| Le relief cache un ennemi ou un trou, le jeu devient injuste | angle plongeant, hauteurs limitées, objets cachés vus en transparence |
| Les distances se jugent mal en perspective (sauts, coups) | perspective faible dans les vues de côté, réglage de l'angle |
| Remplir les tables de décor prend beaucoup de temps | valeurs par défaut tirées de la collision, correction au cas par cas |
| Le rendu logiciel est trop lent | phase 4 |

## Ordre conseillé

0, 1, 2, 3, puis 4 à 6. La phase 4 passe avant si la fluidité gêne dès l'essai.
