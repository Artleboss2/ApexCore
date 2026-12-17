# {{PROJECT_NAME}}

Projet Renderbud créé depuis le template **2D**.

## Contenu

- `main.cpp` : boucle de jeu, sprite joueur, contrôleur AABB simple, caméra
  orthographique, HUD et pièce à collecter.
- `scene.apex` : scène 2D au format `.apex` v2 (sol, plateformes, décor),
  éditable avec `ApexEditor` et vérifiable avec `ApexSceneCheck`.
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

- A / D ou flèches : se déplacer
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
compilateur et CMake dans le `PATH`. Le moteur se trouve avec `APEX_ROOT`
(argument CMake, variable d'environnement ou `APEX_ROOT` dans le cache).
