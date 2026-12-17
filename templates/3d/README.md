# {{PROJECT_NAME}}

Projet Renderbud créé depuis le template **3D**.

## Contenu

- `main.cpp` : boucle de jeu, caméra perspective qui suit le joueur, lumière
  directionnelle, joueur avec gravité/saut simple, pièce à collecter et HUD.
- `scene.apex` : scène 3D au format `.apex` v2 (sol, mur, caisse, colonne,
  sphère, plateforme, lumière directionnelle), éditable avec `ApexEditor`.
- `apex.project` : nom du projet, template et scène par défaut.
- `CMakeLists.txt` : configuration de build du projet.

## Commandes

```sh
apex build .
apex run .
apex check .
apex shot capture.png
```

## Contrôles

- ZQSD / WASD ou flèches : se déplacer au sol
- Espace : sauter
- R : recommencer
- Échap : quitter

## Build manuel

```sh
cmake -S . -B build -DAPEX_ROOT=/chemin/vers/Renderbud -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/{{PROJECT_NAME}}
```

Sous Windows, remplacez `./build/{{PROJECT_NAME}}` par
`build\\{{PROJECT_NAME}}.exe` et utilisez MSYS2 UCRT64 ou Git Bash avec le
compilateur et CMake dans le `PATH`.
