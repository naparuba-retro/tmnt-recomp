# Plan de la vue 3D (branche `3d`)

## But

Jouer à tout le jeu dans une vue en relief, avec la même partie qu'en 2D. La touche V passe de l'une à l'autre à tout moment.

## Règles

1. **Affichage seulement.** La vue lit l'état du jeu et ne l'écrit jamais. Le rejeu du TAS reste identique.
2. **Tout vient de la ROM de l'utilisateur, pendant le jeu.** Aucune image tirée de la ROM n'entre dans le dépôt.
3. **Les personnages restent leurs pixels d'origine**, à plat, debout dans la scène. Pas de modèles 3D des personnages de la licence : le relief concerne le décor, l'ombre et la lumière.
4. **La 2D ne change pas.** Même image au pixel près quand la vue 3D est coupée.

## Où on en est

Fait et commité sur la branche `3d` (non poussé) : le prototype, la phase 1, la phase 2 (les rues par tables) et le début de la phase 3 (les intérieurs en profondeur, avancés après le premier essai en jeu).

Vérifié sur les parties enregistrées (`build/tmnt_input*.txt`) :
- images 2D et trace du jeu identiques avec et sans la 3D ;
- environ 9 ms par image en 768x720 sur ce PC ;
- formatage et `smoke_test.sh` ;
- images regardées : rues des niveaux 1 à 5 (début de chaque rue pour 2, 4 et 5 ; une plus longue portion pour 1 et 3), un bâtiment du niveau 4, vue élargie, repli sans table.

Pas vérifié : la phase 2 jouée à la main, la souris dans la fenêtre du jeu, la nage, la corde, la camionnette, les boss, la fin, la compilation Linux, le Steam Deck.

## Ce que fait la vue

- **Rues** : chaque niveau a sa table `data/view3d_N.txt` (N de 1 à 5 ; le niveau 6 n'a pas de rue). Pour chaque case de 32×32 de la carte, elle dit ce qu'est chacun de ses 16 carrés de 8×8 : sol, eau, trou, toit, façade, arbre ou haie, muret ou barrière, bloc. Un bâtiment est un toit et la façade dessinée sous lui : la façade se dresse au bord sud, le toit couvre l'emprise des deux. Sa hauteur est un pourcentage de la longueur de la façade sur l'image (`scale`, 50) avec un maximum (`max`, 24). Une case sans ligne est plate ; un niveau sans table revient au relief tiré de la carte de collision. La table est relue à chaque passage en 3D.
- **Éditeur** : `python tools/view3d_editor/run.py` (voir son `README.md`).
- **Intérieurs** : mur du fond en retrait et assombri, blocs de classe `4` avancés, personnages à mi-profondeur. La caméra est placée à gauche (le proche est d'où l'on vient, le lointain vers la droite) et suit un peu le joueur.
- **Personnages** : dans les rues, un bâtiment qui commence au sud de leurs pieds les cache ; ce qui est derrière eux ne les coupe jamais. Dans les intérieurs, ils restent par-dessus le décor.
- **Premier plan** : les cascades et les lianes sont dessinées devant les personnages.
- **Ambiance** : le relief prend les couleurs de l'image 2D finie (éclairage, fumée) ; les onomatopées ont leur propre calque.
- **Vue élargie (L)** : la 3D prend toute la largeur de l'image.
- **Filtre CRT** : appliqué par-dessus la 3D, à la taille de la fenêtre (halo, lignes, masque, courbure ; environ 4 ms en 1920×1080).
- **Souris** : glisser sur l'image change l'angle (rues et intérieurs séparément). Le réglage n'est pas enregistré.

## Défauts connus

| Défaut | Cause | Phase |
|---|---|---|
| Le mur du barrage (niveau 2) reste couché | il descend vers l'eau, la table ne sait que monter | 6 |
| Un bâtiment dont la façade est sous le bas de l'écran finit par une tranche sombre | les textures viennent de l'image affichée | 5 |
| Une tortue collée au nord d'un bâtiment n'en dépasse presque que la tête | le bâtiment la cache, comme demandé | à juger en jouant |
| Les échelles restent au mur du fond, un peu décalées du personnage | elles ne sont pas solides | 3 |
| Voir au-delà de l'écran NES | la vue élargie (L) s'arrête aux 256 pixels | 5 |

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

### Phase 3 — Les vues de côté (G) — commencée : bâtiments et égouts
- Seconde caméra : l'image devient un plan vertical, les plateformes et les murs sortent vers le joueur, le fond recule.
- Les entités se placent dans le plan du milieu ; les échelles et les tapis roulants restent lisibles.
- Traiter un par un les cas à part : bâtiments, égouts, nage du barrage, corde, camionnette, boss, fin.

**Terminé quand** chaque type de scène a été regardé, avec une image de référence.

### Phase 4 — Vitesse et moteur de rendu (M)
- Mesurer sur la machine la plus faible visée (Steam Deck).
- D'abord répartir le calcul par bandes avec `parallel.c`.
- Si cela ne suffit pas, passer au GPU (SDL2 + OpenGL sur les deux systèmes). C'est la seule étape qui ajoute une dépendance sous Windows.

**Terminé quand** la 3D tient 60 images par seconde à la taille de la fenêtre.

### Phase 5 — Voir plus loin que l'écran NES (M)
- Dessiner le décor autour de l'écran avec la méthode de `large_view.c` (le dessin du jeu rejoué sur une copie).
- Fondu sur les bords.
- Limite : les ennemis n'existent que dans la zone du jeu, rien n'apparaîtra plus loin.

### Phase 6 — Finitions (M)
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
