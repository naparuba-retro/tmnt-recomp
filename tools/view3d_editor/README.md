# Éditeur des formes de la vue 3D

Dit à la vue 3D (touche V) ce qu'est le décor des rues : sol, eau, trou, toit, façade, arbre ou haie, muret ou barrière, bloc, paroi qui descend.

```
python tools/view3d_editor/run.py
```

Il faut Python, Pillow et la ROM du jeu (dans `port/rom` ou dans le dossier `rom` au-dessus du port, sinon `--rom-dir`). Le navigateur s'ouvre sur
`http://127.0.0.1:8766/`. Les images tirées de la ROM vont dans `build/`, hors du dépôt.

## Utilisation

- Un onglet par niveau qui a des rues (1 à 5).
- Cliquer sur la carte choisit une case de 32×32. La peindre par carrés de 8×8 la change partout où elle revient dans ce niveau.
- Touches 1 à 9 : la forme. Maj + clic : toute la case. Clic droit : reprend la forme d'un carré. Ctrl+Z annule, Ctrl+S enregistre.
- « Hauteur » : part de la longueur de la façade dessinée qui devient la hauteur du bâtiment, avec un maximum en pixels. Plus haut, les façades se
  lisent mieux et cachent davantage les personnages qui passent derrière.
- Dans le jeu, appuyer deux fois sur V pour relire les tables.

Les niveaux 1 et 3 utilisent les mêmes cases mais ont chacun leur table : un changement dans l'une n'est pas repris dans l'autre.

## Fichiers

`data/view3d_N.txt`, lus par `src/view3d_table.c` :

```
scale 50
max 24
cell 05 RRRR RRRR FFFF FFFF
```

`cell` donne l'identifiant de la case (hexadécimal) puis ses quatre rangées de haut en bas : `.` sol, `W` eau, `H` trou, `R` toit, `F` façade,
`T` arbre, `L` muret, `B` bloc, `C` paroi qui descend. Un bâtiment est une suite de `R` suivie vers le bas d'une suite de `F`. Une suite de `C` est un mur
qui descend : il se dresse sous le terrain qui est au nord, et tout ce qui est au sud de lui dans la colonne est plus bas (barrage du niveau 2).
