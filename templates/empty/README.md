# {{PROJECT_NAME}}

Projet Renderbud créé depuis le template **vide**.

## Contenu

- `main.cpp` : la boucle, la fenêtre, un cube qui tourne et un texte.
  Échap quitte le programme.
- `scene.apex` : scène vide au format `.apex` v2, prête pour `ApexEditor`.
- `apex.project` : nom du projet, template et scène par défaut.
- `CMakeLists.txt` : configuration de build du projet.

## Commandes

```sh
apex build .
apex run .
apex check .
apex shot capture.png
```

## Build manuel

```sh
cmake -S . -B build -DAPEX_ROOT=/chemin/vers/Renderbud -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/{{PROJECT_NAME}}
```

Sous Windows, remplacez `./build/{{PROJECT_NAME}}` par
`build\\{{PROJECT_NAME}}.exe` et utilisez MSYS2 UCRT64 ou Git Bash avec le
compilateur et CMake dans le `PATH`.
