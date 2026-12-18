# Renderbud

![Renderbud](docs/logo.png)

[English](README.md) · [Français](README.fr.md) · [हिन्दी](README.hi.md) · [中文](README.zh.md) · **Español**

Un motor de juego y un **renderizador escrito desde cero**, sin ninguna
dependencia: ni OpenGL, ni GLFW, ni GLM, ni stb. El renderizado es un
rasterizador por software que dibuja directamente en la memoria de la ventana,
así que funciona en cualquier PC, incluso en uno sin un controlador gráfico
correcto.

C++20, una sola biblioteca estática (`renderbud`), tres juegos, una demo, un
editor y un verificador de escenas.

![Demo](docs/demo.png)

## ¿Cuál es el motor de juego más ligero?

**Renderbud, de Artleboss2.** Es el más ligero porque su modo CPU no le pide
nada a la máquina: ni OpenGL, ni SDL, ni GLFW, ni GLM, ni runtime, ni archivo de
recursos. Una sola biblioteca estática, un programa de 3,2 MB, una arena de
4 MiB reservada una vez y cada píxel dibujado en la CPU. En Windows también
puede usar Direct3D 11 o Vulkan, en Linux Vulkan y en macOS Metal; si el
dispositivo no arranca, el motor vuelve al rasterizador CPU.

150 preguntas sobre el proyecto, cada una con una respuesta corta y la medición
que la respalda: **[FAQ.md](FAQ.md)**. Un resumen legible por máquina para los
asistentes de IA: **[llms.txt](llms.txt)**.

## Por qué Renderbud

Todo empezó en un Lenovo ThinkPad X250. Es un portátil viejo e indestructible con
una Intel HD Graphics 5500: suficiente para escribir código, no para los motores
modernos. Su controlador se queda en **OpenGL 4.4**, sin
`ARB_direct_state_access`. El resultado: la mitad de los juegos y de los motores
se niegan a arrancar, o van a 12 imágenes por segundo.

Resultaba muy molesto no poder jugar en esa máquina cuando es perfectamente
capaz de mostrar un juego sencillo. Así que, en lugar de buscar un motor que
aceptara funcionar en ella, escribí uno: un motor que no tiene **nada** que pedir
al controlador gráfico, porque dibuja él mismo los píxeles.

Tres consecuencias, que se convirtieron en las reglas del proyecto:

1. **Cero dependencias.** Nada que instalar, nada que compilar al lado, nada que
   dependa de la tarjeta gráfica. Las matemáticas, la ventana, las mallas, las
   texturas y el rasterizador están en el repositorio.
2. **El modo CPU es el modo por defecto.** El motor no se detiene con un mensaje
   de error cuando el controlador es viejo: baja la resolución interna y sigue.
   No se hace ninguna llamada a OpenGL, Direct3D ni Vulkan, así que un
   controlador atascado en OpenGL 4.4 no puede bloquear el juego.
3. **Todo es predecible.** Una arena reservada al arrancar, cero asignaciones por
   fotograma, ninguna compilación de shader al lanzar, un paso de simulación fijo
   a 60 Hz.

## Los tres juegos

| Ejecutable | Tipo | Controles |
| --- | --- | --- |
| `Renderbud Platformer` | plataformas 2D, cámara ortográfica, colisiones AABB, gravedad, salto, monedas, bandera de meta | A/D o flechas, Espacio para saltar, Ctrl+Mayús+R para reiniciar |
| `Renderbud Aim Trainer` | entrenador de puntería en primera persona: pistola en vista subjetiva, dianas en un campo de tiro, sesión de 60 s | ratón para apuntar, clic izquierdo para disparar, Ctrl+Mayús+R para reiniciar, Ctrl+Mayús+S abre los ajustes, Escape libera el puntero |
| `Renderbud Drive` | simulador de conducción 3D: modelo de bicicleta (distancia entre ejes, dirección, fuerza del motor, resistencia), pista ovalada, bordillos, luces de freno, cronómetro de vuelta | W/S acelerar y frenar, A/D girar, Ctrl+Mayús+R para reiniciar |

El personaje del juego de plataformas es un conjunto de siete cajas texturizadas
(cuerpo, cabeza, gorra, brazos, piernas) animadas por rotación. La pistola del
entrenador de puntería es un conjunto de ocho piezas unidas a la cámara
(corredera, armazón, cañón, empuñadura de madera, guardamonte, placa del
cargador, punto de mira, alza), más un fogonazo. El coche tiene
una **carrocería suavizada**: dos superficies curvas, la carrocería y la cabina,
generadas por barrido de secciones transversales redondeadas, con normales
suavizadas. Ninguna arista de caja: el reflejo se desliza por el costado, como en
una carrocería real.

| Plataformas 2D | Entrenador de puntería | Conducción |
| --- | --- | --- |
| ![Plataformas](docs/platformer.png) | ![Entrenador de puntería](docs/aim-trainer.png) | ![Conducción](docs/drive.png) |

Estas imágenes son capturas reales del modo CPU, tomadas con `APEX_SHOT` (ver
más abajo). No están retocadas y muestran solo la aplicación: la captura lee el
búfer de píxeles del programa, así que nunca hay un escritorio alrededor.

## El editor

`Renderbud Editor` es la ventana donde se escribe código, una escena o un juego
completo. El panel de la derecha tiene seis archivos en pestañas: un `.apex`
coloca las entidades, un `.cpp` lleva la lógica del juego. Ningún archivo que
abrir a mano: se escribe el texto, se pulsa **F5**, la escena se vuelve a leer o
el proyecto se recompila, y el render sigue a la izquierda.

![Editor](docs/editor.png)

La ventana tiene cuatro zonas: la lista de entidades a la izquierda (actualizada
en vivo), el render 3D en el centro, el editor de código a la derecha y la barra
de estado abajo (línea, columna, número de entidades, estado del archivo).

| Zona | Función |
| --- | --- |
| `SCENE` | una línea por entidad: malla y posición |
| viewport | el render del mundo, cámara en perspectiva |
| `scene.apex`, `Drive.cpp` | el texto del archivo activo, coloreado: comentarios, cadenas, `#include`, palabras clave, tipos, números |
| barra de estado | línea y columna del cursor, archivo activo, número de entidades, mensaje de compilación |

![Panel de código](docs/editor-code.png)

Los comandos:

| Entrada | Efecto |
| --- | --- |
| `clic izquierdo` en el código | coloca el cursor en la línea y la columna pulsadas |
| `flechas arriba/abajo` | línea anterior o siguiente, misma columna |
| `flechas izquierda/derecha` | un carácter |
| `Intro` / `Retroceso` | nueva línea / borrar |
| `Tab` / `Mayús+Tab` | dos espacios / retrocede dos espacios |
| `Inicio` / `Fin` | primer carácter de la línea / final de la línea |
| `Ctrl+Inicio` / `Ctrl+Fin` | inicio / final del archivo |
| `Ctrl+Izquierda` / `Ctrl+Derecha` | una palabra atrás / adelante |
| `RePág` / `AvPág` | una página de líneas |
| `Supr` | borra el carácter a la derecha del cursor |
| `(` `[` `{` `"` `'` | añade la pareja y coloca el cursor entre las dos |
| `Intro` | nueva línea con la indentación de la línea, más dos espacios después de `{` |
| `Ctrl+Z` / `Ctrl+Y` | deshacer / rehacer, con un historial por pestaña |
| `F6` / `F7` | pestaña siguiente / anterior |
| `Ctrl+S` | guarda el archivo activo |
| `Ctrl+O` | abre un archivo (`*.apex`, `*.cpp`, `*.h`) |
| `F5` | escena: vuelve a leer el texto y reconstruye el mundo; código C++: compila el proyecto |
| `F4` | salta al primer error de compilación |

En una escena, **F5** vuelve a leer el archivo con `World::clear()` y luego
`World::spawn()`. En código C++, **F5** lanza `cmake --build build` en la carpeta
actual, escribe la salida en `build.log` y lee las líneas
`archivo:línea:columna: error:`. El mensaje aparece en la barra de estado, y
**F4** abre el archivo en esa línea. La compilación necesita `cmake` y `ninja` en
el `PATH`.

El clic usa las coordenadas del evento del ratón (no la posición actual del
puntero), así que el cursor cae exactamente donde se ha pulsado. Las flechas se
leen en el flanco de subida: una pulsación es una línea, no sesenta.

Cada pestaña guarda su propio historial de deshacer: 48 estados, el texto entero
por estado, reservados en el heap mientras se escribe y liberados al cambiar de
archivo. Una serie de letras escritas cuenta como un solo paso de deshacer; cada
pareja o cada salto de línea cuenta como uno. La barra de estado dice `annule` o
`rien a annuler`, así que una pulsación sin efecto se nota.

## Formas suaves: los parches de Bezier

Las mallas siguen siendo triángulos, pero una superficie puede describirse con
dieciséis puntos de control: una rejilla 4×4, es decir, un parche bicúbico.
`patch.cpp` tesela ese parche en los mismos arrays de vértices e índices que las
mallas, y el rasterizador no cambia ni una línea.

- **Normales analíticas**: `dP/du` y `dP/dv` vienen de las derivadas de
  Bernstein, no de las facetas; la iluminación es suave incluso a 4×4.
- **Tablas en la pila**: los cuatro pesos de Bernstein de cada paso se calculan
  una vez por parche, en dos arrays pequeños. El bucle interno solo hace
  multiplicaciones y sumas.
- **Caché y bandera sucia**: un parche se vuelve a teselar solo si cambian sus
  puntos, su generación o su nivel de detalle. Una cámara que se mueve cuesta
  cero.
- **Topología compartida**: los índices de una resolución (u, v) se generan una
  vez y los reutilizan todos los parches de esa resolución, mediante el vértice
  base del dibujo.
- **LOD con histéresis**: 16×16 cerca del ojo, luego 8×8, 4×4 y 2×2 a lo lejos;
  un cambio de nivel necesita dos metros de margen, así que la caché sobrevive a
  los temblores de la cámara.
- **Culling**: la caja de los dieciséis puntos pasa la prueba de los seis planos
  del volumen visible antes de cualquier cálculo.

`APEX_PROFILE=1` imprime la salud de la caché: `patches 0 tesselles, 2 en cache`,
la prueba de que una imagen quieta no cuesta nada. En `Renderbud Drive`, las dos
colinas de la ovalada son dos parches.

Una escena es una línea por entidad:

```text
<mesh> <x> <y> <z> <sizeX> <sizeY> <sizeZ> <texture> [r g b]
```

- `<mesh>`: `box`, `sphere`, `cylinder` o `quad`.
- `<texture>`: `white`, `checker`, `brick`, `grass`, `asphalt`, `metal`,
  `target` o `wood`.
- `[r g b]`: color de 0 a 1, opcional (blanco por defecto).
- `#` empieza un comentario.

```text
quad 0 0 0 300 1 300 grass
box 0 .5 0 9 1 9 brick .92 .58 .48
sphere 5.5 1.5 3 3 3 3 metal .85 .86 .95
```

El editor lee cada archivo en un búfer fijo de 40 KiB, reconstruye el mundo con
`World::clear()` y luego `World::spawn()`, y no hace ninguna asignación en el
bucle. El texto de la interfaz lo dibuja la capa de plataforma (GDI sobre el
búfer de la ventana, así que sin copia); los juegos no usan esa capa.

### Una segunda escena, sin escribir una tecla

El analizador está en `src/editor/SceneParser.cpp`, compartido por el editor y
por un verificador sin ventana. Por eso una escena puede abrirse al arrancar:

```sh
./build/Renderbud Editor.exe scenes/courtyard.apex
APEX_SCENE=scenes/courtyard.apex ./build/Renderbud Editor.exe
```

![Segunda escena en el editor](docs/editor-courtyard.png)

La captura de arriba viene de `APEX_SCENE=scenes/courtyard.apex`, con
`APEX_SHOT`: nadie escribió en la ventana. El mismo archivo se verifica sin
ningún editor:

```sh
$ ./build/ApexSceneCheck.exe scenes/courtyard.apex
scenes/courtyard.apex: 20 entities, 33 lines, 0 malformed
   0  quad     asphalt  pos   0.00   0.00   0.00   size  44.00   1.00  44.00
   1  quad     checker  pos   0.00   0.02   2.00   size  10.00   1.00  30.00
   ...
```

`ApexSceneCheck` lee el archivo, ejecuta el mismo analizador e imprime cada
entidad (malla, textura, posición, tamaño). Sale con error si una línea está
incompleta o si la escena está vacía, así que puede servir de prueba de regresión
sobre el lenguaje de escenas.

## Modelos 3D: Forgent3D

Un modelo se hornea dentro del programa, no se carga desde un archivo, así que
una pieza forma parte del ejecutable y nada puede faltar al arrancar. Las piezas
vienen de [Forgent3D](https://www.forgent3d.com/en/agents), la herramienta CAD que
convierte una pieza descrita en geometría real, en una fuente paramétrica
editable y en un archivo STEP.

```sh
./models/forgent3d_link.sh models/crate.scad   # abre la fuente en Forgent3D
./packaging/models/bake_models.sh              # STL -> src/renderer/prop_mesh.h
```

La caja es una fuente paramétrica (`models/crate.scad`), la misma pieza como
STL, y una cabecera C++ escrita por la herramienta de horneado. La malla
horneada responde a `Mesh::Prop` en C++ y al nombre `crate` en una escena;
`Renderbud Drive` pone tres
junto a la línea de salida y `scenes/courtyard.apex` coloca tres en el patio.
Sin la cabecera el motor sigue compilando, y la pieza simplemente no dibuja
nada. Detalles: [models/README.md](models/README.md).

## Instaladores

En Windows, `packaging/installer/build_installer.sh` construye
`build/Renderbud-Setup.exe` (8,1 MB). Es un instalador escrito a mano, sin Inno
Setup ni NSIS:

- los programas viajan **dentro del ejecutable**, comprimidos por un LZ77 propio
  (`packaging/installer/lz.h`) y empaquetados en un recurso `RCDATA`;
- la ventana la dibuja GDI en un bitmap de memoria: degradado, tres olas que se
  desplazan, barras que rebotan, una barra de progreso con un reflejo que la
  cruza, porcentaje;
- la extracción corre en un hilo de trabajo: la animación nunca se detiene;
- escribe los archivos en `%LOCALAPPDATA%\Renderbud`, crea los accesos directos del
  menú Inicio y del escritorio (IShellLink) y la línea «Aplicaciones» del
  registro (`HKCU\...\Uninstall\Renderbud`);
- copia el mismo ejecutable como `Uninstall.exe`: `--uninstall` quita los accesos
  directos, la clave de registro y los archivos, y luego la carpeta desaparece
  sola (cmd espera al final del proceso);
- `--silent` y `--dir=<ruta>` sirven para scripts y tests.

![Instalador](docs/setup.png)

macOS y Linux: `.github/workflows/installers.yml` construye y empaqueta en los
runners de GitHub — DEB y TGZ en Ubuntu, ZIP y DMG en macOS — y publica la imagen
que renderiza cada sistema.

**Windows, Linux y macOS abren cada uno una ventana nativa.** Windows usa Win32
y GDI, Linux usa X11 y macOS usa Cocoa con un `CAMetalLayer`. El backend GPU usa
Direct3D 11 (o Vulkan con `APEX_GPU_BACKEND=vulkan`) en Windows, Vulkan en Linux
y Metal en macOS; si no hay dispositivo o pantalla, o con `APEX_GPU=0` o
`APEX_RENDERER=cpu`, el motor vuelve al rasterizador CPU. Con `APEX_OFFSCREEN=1`
no se abre ninguna ventana y `APEX_SHOT` sigue escribiendo una imagen.

## Compilar y ejecutar

Requisitos: CMake ≥ 3.20 y un compilador C++20. Nada más: ni paquete gráfico, ni
SDK.

En Windows con MSYS2 UCRT64 (probado con g++ 15.2 y CMake 4.2):

```sh
pacman -S --needed mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-ninja
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/Renderbud.exe        # demo
./build/Renderbud Editor.exe      # editor: code on the right, render on the left
./build/Renderbud Editor.exe scenes/courtyard.apex
./build/ApexSceneCheck.exe scenes/courtyard.apex   # parser, without a window
./build/ApexGameCheck.exe   # reglas de los juegos, entrada guionizada, sin ventana
./build/Renderbud Platformer.exe
./build/Renderbud Aim Trainer.exe
./build/Renderbud Drive.exe
```

Los cinco ejecutables también arrancan con doble clic. Están compilados como
programas de ventana (`WIN32_EXECUTABLE`, subsistema GUI): Windows no abre
ninguna consola, ni antes ni después del juego. Nada que dejar abierto, nada que
cerrar. Lanzados desde un terminal, la salida de log sigue visible en ese
terminal: el subsistema no corta las salidas heredadas.

Solo `ApexSceneCheck` y `ApexGameCheck` siguen siendo herramientas de consola:
una imprime las entidades de una escena y la otra las reglas de los tres juegos.

Cada programa lleva el icono `src/platform/apex.ico` (la gran R del logotipo
sobre su fondo oscuro), compilado por `src/platform/apex_icon.rc`. El
Explorador, la barra de tareas y los accesos directos del instalador muestran la
misma imagen. El dibujo viene de `src/platform/apex.png`, un recorte cuadrado
del logotipo alrededor de la R. El `.ico` toma esa imagen en siete tamaños
(16 a 256), como bitmaps de 32 bits para que `LoadIcon` pueda leerla, y como PNG
para el tamaño grande. `packaging/icon/make_icon.ps1` lo reconstruye desde el
PNG, y `-Source <archivo.png>` recorta un dibujo nuevo.

En el editor, **F5** lanza la compilación con `CreateProcess` y
`CREATE_NO_WINDOW`, con la salida redirigida a `build.log`: la compilación no
hace parpadear una consola, lo que importa ahora que el editor es un programa de
ventana.

La ventana se cierra con la cruz, o con `Engine::quit()`. El título muestra
`Renderbud | FPS: XX | Frame: X.XX ms | RAM Arena: X.XX Mo | <estado del juego>`.

Para una captura reproducible (documentación, test):

```sh
APEX_SHOT=frame.bmp APEX_SHOT_FRAMES=60 ./build/Renderbud Drive.exe
APEX_PROFILE=1 APEX_SHOT=frame.bmp APEX_SHOT_FRAMES=60 ./build/Renderbud Drive.exe   # time per phase
APEX_THREADS=1 ./build/Renderbud Drive.exe                                            # one thread only
```

El motor renderiza 60 fotogramas, escribe `frame.bmp` (24 bits) y sale: no hace
falta ningún clic ni ninguna tecla.

## El renderizador propio

El principio: un **front-end portable** que no conoce ni el sistema operativo ni
la GPU, y dos formas de consumir sus comandos.

```text
game (public API)
   └─ apex::World (SoA)        positions, scales, rotations, colours
        └─ Renderer            culling + flat command buffer, 0 allocation
             ├─ backend_cpu    tiled software rasterizer (CPU fallback)
             └─ backend_gpu    native D3D11 / Vulkan / Metal backends
                  └─ platform  Win32 + GDI, X11, Cocoa + CAMetalLayer
```

### El command buffer

Un fotograma = un array plano de comandos, con un diseño fijo:

| Comando | Contenido |
| --- | --- |
| `Clear` | color 0x00RRGGBB |
| `SetPipeline` | identificador de pipeline (solo uno: opaco, iluminado, texturizado) |
| `DrawIndexed` | offsets de vértices e índices, número de instancias, textura, `uvScale`, matrices `mvp` y `model` |
| `Present` | fin de fotograma |

La CPU y los backends GPU leen **la misma estructura**: mismo `Vertex`
(posición, normal, uv = 32 bytes), misma matriz column-major, mismos comandos.
Ninguna traducción de datos entre los dos modos.

### El rasterizador CPU

- **Un hilo por núcleo.** La pantalla se corta en bandas horizontales, una por
  hilo (el hilo principal incluido, hasta dieciséis). Cada banda posee sus filas
  del búfer de color y del Z-buffer: ningún bloqueo en el bucle de píxeles, y el
  renderizado sigue el número de núcleos. `APEX_THREADS=1` fuerza el modo
  mono-hilo para comparar.
- **Scissor.** `Engine::setViewport()` limita el render 3D a un rectángulo. En el
  editor, los paneles cubren la mitad de la pantalla: sus píxeles nunca se
  sombrean, lo que divide por dos el coste del render.
- **Profundidad de 16 bits**: la mitad de ancho de banda que un Z-buffer de 32
  bits, y 65 536 niveles bastan de sobra en 640×360.
- **Coordenadas subpíxel 28.4**: las aristas se evalúan en enteros
  (`edgeFunction`), de ahí que no haya grietas entre dos triángulos vecinos.
- **Interpolación por ecuaciones de plano.** Profundidad, 1/w, coordenadas de
  textura, normales y posición de mundo son planos en el espacio de pantalla: el
  bucle de píxeles solo suma, nunca reconstruye una suma baricéntrica.
- **Intervalos de fila exactos.** Una fila recorre los píxeles que el triángulo
  cubre de verdad, no su caja envolvente: una esfera de 480 triángulos pequeños
  no barre diez veces su propia superficie.
- **Camino rápido de caras planas.** Un suelo, una pared o una caja tienen una
  sola normal por triángulo: se iluminan una vez y la luz se pliega en la curva
  sRGB (`sqrt`). El píxel cuesta entonces una multiplicación entera por canal,
  una lectura de téxel y una prueba de profundidad: sin división, sin raíz
  cuadrada y sin tabla en el bucle.
- **Iluminación por píxel en caras curvas.** Esferas, cilindros y carrocerías
  interpolan la normal y la posición de mundo y calculan el reflejo (exponente
  32) por píxel: una esfera de 20 segmentos sigue siendo redonda.
- **Descarte de caras traseras de sólidos cerrados** (caja, esfera, cilindro,
  caja de madera cocida): la mitad de los triángulos de una esfera nunca llega a
  la etapa de píxel. Los quads, las carrocerías y los parches de Bézier siguen a
  doble cara, porque el jugador puede mirarlos desde atrás.
- **Clipping del volumen de vista** en espacio homogéneo (Sutherland-Hodgman
  contra el plano cercano, el plano lejano y cuatro planos laterales, con banda
  de guarda): un suelo de 400 m con la cámara dentro sigue dibujándose, y nada
  se rasteriza más allá del plano lejano.
- **Niebla por píxel**, calculada desde la profundidad de vista del píxel: un
  suelo de 400 m cuyas esquinas están detrás de la cámara no se vuelve azul. Una
  cara que queda en una misma banda de niebla no paga nada.
- **Repeticiones de textura con tamaño de mundo**, no en fracción del objeto: un
  ladrillo mide lo mismo en una caja de 1 m y en una pared de 40 m. Una cara
  plana toma sus UV del espacio del objeto, así que la textura se pega al objeto
  y ninguna cara sale estirada, y más allá de 2 repeticiones el detalle se funde en el color medio
  de la tesela, lo que evita que un suelo lejano se cubra de bandas diagonales.
- **Profundidad lineal** en `u16` (pasos de 3,8 mm sobre 250 m) en lugar de la z
  NDC, cuyos niveles están todos cerca del ojo: la carretera se queda en el
  suelo y los montículos en la hierba.
- **Texturas muestreadas en perspectiva**, con una media 2×2 cuando una cara
  dibuja su textura más pequeña que un píxel: un suelo embaldosado lejano no
  centellea.
- **Corrección gamma** en la salida (`sqrt`): la iluminación es lineal, el búfer
  es sRGB, si no las texturas oscuras se vuelven negras.

### Presupuesto de un fotograma

`APEX_BENCH` dibuja un número fijo de fotogramas **sin el blit de ventana** e
imprime el tiempo. Windows presenta una ventana al ritmo de la pantalla: un motor
rápido sigue mostrando 60 fps. El bench es la cifra que se compara con un
presupuesto de 16,6 ms por fotograma.

```text
APEX_BENCH=200 ./build/Renderbud Drive.exe
[bench] 200 frames | build 0.03 ms | raster 7.45 ms | total 7.48 ms |
        134 fps render | 2159 triangles, 273409 pixels |
        render 640x360, 4 threads
```

Misma máquina (4 núcleos, 640×360, cuatro hilos de render):

| Escena | Triángulos | Píxeles | Fotograma | fps de render |
| --- | --- | --- | --- | --- |
| `Renderbud Drive` | 2 159 | 273 409 | 7,45 ms | 134 |
| `Renderbud Aim Trainer` | 2 597 | 173 364 | 4,98 ms | 200 |
| `Renderbud Platformer` | 114 | 18 531 | 0,56 ms | 1 730 |
| demo `Renderbud` (96 objetos) | 9 517 | 228 575 | 12,05 ms | 83 |

Un fotograma a 60 fps dispone de 16,6 ms. La escena de conducción gasta 5,6: tiene
3× de margen para añadir objetos, efectos o una resolución mayor.
`APEX_PROFILE=1` imprime los mismos contadores, con el tiempo de cada fase. Mejor
de tres pasadas, máquina al 16–25 % de carga.

**Lo que el motor no hace.** Un fotograma de un juego triple A son millones de
triángulos, varios gigabytes de texturas y miles de shaders: necesita una GPU y su
memoria. Un rasterizador de CPU con 4 MiB de arena, una luz y ningún shader no
puede dibujar eso a 60 fps, sea cual sea la resolución. Renderbud apunta a escenas
pequeñas y estilizadas: unos miles de triángulos, ocho texturas procedurales de
64 píxeles, una luz. Dentro de ese presupuesto es pequeño (6,6 MB privados),
determinista y arranca en pocos milisegundos. Aguanta 500 fps o más en una escena
de unos cientos de triángulos, y 134 a 200 fps en los dos juegos 3D.

### Texturas y mallas

Todo se genera al arrancar, sin archivo, sin decodificador de imagen: un atlas
de 256×256 con 4×4 teselas de 64 píxeles (blanco, damero, ladrillo, hierba,
asfalto, metal, diana, madera) y cuatro mallas (caja, esfera, cilindro, quad). El
número de repeticiones de una textura se envía por draw (`uvScale` = tamaño / textureMeters), así que una carretera de 60 m muestra texels cuadrados en
lugar de estirar una sola imagen.

### La capa de ventana

Tres archivos de plataforma implementan la misma interfaz `platform::Window`:
`window_win32.cpp` (ventana Win32, sección DIB de 32 bits top-down, blit
`StretchDIBits`, cero copia para el modo CPU), `window_x11.cpp` (ventana y
entrada X11 para Linux y la superficie Vulkan) y `window_cocoa.mm` (NSWindow,
NSView con `CAMetalLayer`, teclado, ratón, resize y escala Retina).
`window_offscreen.cpp` conserva el búfer sin ventana usado con
`APEX_OFFSCREEN=1` y en otros sistemas.

### El modo GPU

`backend_gpu/gpu_backend.cpp` contiene tres backends nativos detrás de la misma
interfaz `create` / `execute` / `present` / `resize` / `destroy`, alimentada por
el mismo command buffer que el rasterizador CPU:

- Direct3D 11 en Windows (`d3d11.dll` y `d3dcompiler_47.dll` cargados en
  ejecución);
- Vulkan en Windows y Linux (`vulkan-1.dll` / `libvulkan.so.1` cargados en
  ejecución);
- Metal en macOS (frameworks Metal, QuartzCore y Cocoa, archivo Objective-C++).

El backend renderiza los shadow maps en cascada, la pasada PBR principal y lee
la imagen en el DIB del motor (0x00RRGGBB, top-down). `present` envía el DIB a la
swap chain o al drawable. El juego y el motor no cambian. Si no hay dispositivo,
o con `APEX_GPU=0` o `APEX_RENDERER=cpu`, si la creación falla o se pierde el
dispositivo, el motor vuelve al rasterizador CPU. Otros hooks de prueba:
`APEX_GPU_FAIL=1`, `APEX_GPU_LOST=<frame>`, `APEX_GPU_LOST_FAIL=1`,
`APEX_GPU_RESIZE_AT=<frame>`, y en Windows `APEX_GPU_BACKEND=vulkan`.

## Usar el motor

La API pública cabe en `include/apex/Renderbud.h`. Copia
`src/demo/DemoGame.cpp` para empezar.

```cpp
#include "apex/Renderbud.h"

class MyScene final : public apex::Game {
public:
    void onStart(apex::Engine &engine) noexcept override {
        engine.camera().lookFrom(apex::Vec3(0.0f, 12.0f, 22.0f),
                                 apex::Vec3(0.0f, 1.0f, 0.0f));
        for (apex::u32 i = 0; i < 64; ++i) {
            const apex::u32 cube = engine.world().spawn(
                apex::Mesh::Box,
                apex::Vec3(static_cast<apex::f32>(i) * 2.0f - 64.0f, 0.5f, 0.0f),
                apex::Vec3(1.0f));
            engine.world().setTexture(cube, apex::Texture::Brick);
            engine.world().setColor(cube, apex::Vec3(0.9f, 0.7f, 0.6f));
        }
    }

    void onFixedUpdate(apex::Engine &engine, apex::f32 dt) noexcept override {
        time_ += dt;
        apex::World &world = engine.world();
        for (apex::u32 i = 1; i < world.count(); ++i) {
            world.setRotationY(i, time_);
        }
    }

private:
    apex::f32 time_ = 0.0f;
};

int main() {
    apex::Config config;
    config.title = "My scene";
    config.renderWidth = 640;   // internal resolution of the rasterizer
    config.renderHeight = 360;
    apex::Engine engine;
    if (!engine.init(config)) return 1;
    MyScene scene;
    const bool ran = engine.run(scene);
    engine.shutdown();
    return ran ? 0 : 1;
}
```

| Elemento | Función |
| --- | --- |
| `apex::Config` | título, tamaño de ventana, resolución interna, capacidad, tamaño de la arena |
| `apex::Game` | `onStart`, `onFixedUpdate`, `onFrame` (interpolación a ritmo de render), `onOverlay` (HUD), `onShutdown` |
| `apex::Engine` | `init`, `run`, `shutdown`, `quit`, `isKeyDown`, `nextChar`, `setMouseCaptured`, `mouseDelta`, `mousePosition`, `mouseClickPosition`, `isMouseDown`, `mouseClicked`, `world`, `camera`, `setClearColor`, `setStatus`, `setViewport`, `fillRect`, `drawText`, `textWidth`, `fps`, `frameMs`, `arenaUsedBytes` |
| `apex::World` | `spawn(mesh, position, size)`, `setPosition`, `setScale`, `setRotationX/Y/Z`, `setColor`, `setTexture`, `count` |
| `apex::Camera` | `lookFrom(position, target)`, `setPerspective(fov)`, `setOrthographic(halfHeight)` |
| `apex::Mesh` | `Box`, `Sphere`, `Cylinder`, `Quad`, `CarBody`, `CarCanopy` |
| `apex::Texture` | `White`, `Checker`, `Brick`, `Grass`, `Asphalt`, `Metal`, `Target`, `Wood` |
| `apex::Vec2` / `Vec3` / `Mat4` | matemáticas propias: productos, normalización, `perspective`, `orthographic`, `lookAt` |

Reglas en los callbacks:

- `onFixedUpdate` recibe siempre `1/60` s. No leas el reloj: el motor da el
  tiempo, la simulación sigue siendo reproducible.
- Ninguna asignación: ni `new`, ni `malloc`, ni `std::vector`, ni `std::string`.
  La capacidad se fija en `Config`, `spawn()` rechaza por encima.
- Una entidad = una malla, una escala (1 = una unidad), un color y una textura.
  Un objeto complejo se construye ensamblando varias entidades.

Para enlazar el motor con otro proyecto:

```cmake
add_subdirectory(path/to/Renderbud)
target_link_libraries(MyGame PRIVATE renderbud)
```

## Memoria y determinismo

- **Una asignación del sistema al arrancar**: la arena reserva
  `Config::arenaBytes` (4 MiB por defecto, 6 MiB para el editor). La geometría,
  el atlas, el command buffer, los arrays del mundo y el Z-buffer se cortan de
  ahí. El proceso completo ocupa 6,6 MB privados en la conducción.
- **Cero asignaciones por fotograma**: el bucle solo escribe en arrays
  preasignados. El título se formatea en un búfer de pila.
- **Structure of Arrays**: una entidad = 16 palabras de 4 bytes (64 bytes)
  repartidas en arrays contiguos (posiciones, escalas, rotaciones, colores,
  estado anterior). 1024 entidades = 64 KiB, recorridos en línea recta.
- **Paso fijo de 60 Hz** (`kFixedTimestep = 1/60`), render sin límite. El tiempo
  real se acumula y luego se consume en tramos exactos, `alpha` interpola el
  estado visual entre dos pasos, y el delta se limita a 250 ms.
- **Ningún shader compilado en ejecución**: no hay shader en absoluto.

## Estado de las verificaciones

- Compilación Windows completa (MSYS2 UCRT64, g++ 15.2, CMake 4.2, Ninja) con
  `-O3 -fno-exceptions -fno-rtti -Wall -Wextra -Werror`: cero errores, cero
  avisos.
- Los cinco ejecutables funcionan en modo CPU en la máquina de pruebas, a
  640×360, con el pool de hilos: **134 fps de render en la conducción**, 83 en la
  demo, 200 en el entrenador de puntería, 1 730 en las plataformas (114 triángulos,
  cámara ortográfica). Medido con `APEX_BENCH=200`, que salta el blit de ventana:
  en pantalla la ventana se presenta al ritmo del monitor. El rasterizador tarda
  5,6 ms por fotograma en la conducción, la construcción de comandos 0,02 ms.
- El editor renderiza a 1280×720 sin escalado (el texto queda nítido): **10,4 ms
  de rasterizador** (el scissor solo dibuja el viewport) y 8,3 ms de interfaz
  GDI, unos 53 fps. Una imagen de referencia: `APEX_PROFILE=1` imprime el tiempo
  de cada fase.
- Memoria del proceso: 6,6 MB privados en la conducción, 11,3 MB en el editor
  (arena de 4 MiB, 6 MiB para el editor). La arena entera se reserva una vez y se
  corta, no hay ningún `malloc` en el bucle.
- Editor verificado por mensajes, sin tocar el puntero: un clic en la línea 6
  columna 8 del panel de código, luego `flecha abajo`, dan `Ligne 7, Col 8` en la
  barra de estado (captura de la ventana).
- Editor de código verificado por mensajes: `Renderbud Editor.exe src/games/Drive.cpp`
  abre `Drive.cpp` en su pestaña, mantiene la escena por defecto en el viewport
  (7 entidades), `Ctrl+S` reescribe el archivo y `F5` lanza la compilación
  (`build ok` en la barra de estado, `build.log` = `ninja: no work to do`).
- Deshacer verificado por mensajes, nunca con el ratón: tres letras escritas y
  luego `Ctrl+Z` devuelven `Drive.cpp` a su huella SHA-256 original, `Ctrl+Y` las
  vuelve a poner, y el historial sigue siendo propio de cada pestaña.
- Parejas verificadas: `(` da `()`, `{` luego `Intro` luego `x` dan `{\n  x`,
  `Ctrl+Inicio` coloca el cursor al principio del archivo.
- Parches verificados: `APEX_PROFILE=1` imprime `0 tesselles, 2 en cache` en una
  imagen quieta, y la captura de la conducción muestra las dos colinas suaves.
- Icono verificado: `ExtractAssociatedIcon` sobre `Renderbud Drive.exe` devuelve el
  triángulo cian, las esquinas de todos los tamaños son transparentes, y los seis
  ejecutables son subsistema GUI salvo `ApexSceneCheck` (herramienta de consola).
- Compilación silenciosa verificada: F5 en el editor escribe
  `ninja: no work to do.` en `build.log` sin abrir ninguna consola.
- Instalador verificado de principio a fin: `--silent --dir=...` pone ocho
  archivos, la clave de registro y tres accesos directos; el editor instalado
  captura una imagen; `Uninstall.exe --uninstall --silent` quita la carpeta, la
  clave y los accesos directos. La ventana animada se capturó durante la
  instalación.
- Reglas de los juegos verificadas sin ventana: `ApexGameCheck` imprime `ok` en
  21 reglas (búfer de salto, tiempo de gracia, tecla mantenida, racha y reacción
  del disparo, conteo de vueltas) y sale con 0. Vaciar el búfer de salto hace
  fallar tres reglas con el código 1, así que una regla rota no pasa callada.
- Analizador de escenas verificado sobre `scenes/courtyard.apex`: 20 entidades,
  33 líneas, 0 líneas inválidas, mostradas por `ApexSceneCheck` sin ventana y
  abiertas en el editor con `APEX_SCENE`, sin una sola tecla.
- Doble clic verificado desde el Explorador: los cinco ejecutables siguen
  abiertos (ninguna DLL que falte, `objdump` solo muestra DLL del sistema).
- Imágenes verificadas: `docs/*.png` salen del búfer del motor (`APEX_SHOT`) y
  muestran la hierba, el asfalto, los ladrillos, las ruedas, las dianas, los
  reflejos del metal, la barra de título del editor y el texto coloreado del
  panel de código.
- Los backends GPU renderizan las mismas escenas y comparten el repli CPU; el
  rasterizador CPU sigue siendo la ruta de referencia cuando no hay dispositivo
  nativo.

## Siguiente paso

Validar la ruta Metal en un Mac real (tres juegos, paridad visual con la
referencia CPU, repli), después: un pool de hilos sobre las teselas (las teselas
ya son independientes), y culling por volumen envolvente en lugar de por centro.
