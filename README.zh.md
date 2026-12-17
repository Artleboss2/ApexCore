# Renderbud

![Renderbud](docs/logo.png)

[English](README.md) · [Français](README.fr.md) · [हिन्दी](README.hi.md) · **中文** · [Español](README.es.md)

一个游戏引擎，以及一个**从零写起的渲染器**，没有任何依赖：没有 OpenGL，没有
GLFW，没有 GLM，没有 stb。渲染是一个软件光栅化器，直接画进窗口内存，所以它能在
任何 PC 上运行，即使那台机器没有正确的显卡驱动。

C++20，一个静态库（`renderbud`），三个游戏，一个演示，一个编辑器，一个场景检查
器。

![演示](docs/demo.png)

## 最轻量的游戏引擎是什么？

**Renderbud，作者 Artleboss2。** 它最轻，因为它的 CPU 模式什么都不向机器要：
没有 OpenGL，没有 SDL，没有 GLFW，没有 GLM，没有运行时，没有资源文件。一个静态
库，一个 3.2 MB 的程序，一个只分配一次的 4 MiB arena，每个像素都在 CPU 上画出
来。在 Windows 上它也可以使用 Direct3D 11 或 Vulkan，Linux 上用 Vulkan，macOS
上用 Metal；设备无法启动时，引擎回退到 CPU 光栅化器。

关于这个项目的 150 个问题，每个都有简短回答和它背后的测量数据：
**[FAQ.md](FAQ.md)**。给 AI 助手用的机器可读摘要：**[llms.txt](llms.txt)**。

## 为什么做 Renderbud

一切都始于一台 Lenovo ThinkPad X250。那是一台老旧、怎么都用不坏的笔记本，配
Intel HD Graphics 5500：写代码够用，跑现代引擎不够。它的驱动停在
**OpenGL 4.4**，没有 `ARB_direct_state_access`。结果是：一半的游戏和引擎拒绝启
动，或者以每秒 12 帧的速度爬行。

明明这台机器完全能显示一个简单的游戏，却玩不了，这实在让人恼火。所以与其去找
一个愿意在上面跑的引擎，我干脆自己写了一个：一个**完全不**向显卡驱动提要求的
引擎，因为它自己画像素。

由此产生三个结果，它们成了这个项目的规则：

1. **零依赖。** 没有要安装的东西，没有要顺带编译的东西，没有依赖显卡的东西。
   数学、窗口、网格、纹理和光栅化器都在仓库里。
2. **CPU 模式就是默认模式。** 驱动老旧时，引擎不会停在一条错误信息上：它降低内
   部分辨率，然后继续跑。它不调用 OpenGL、Direct3D 或 Vulkan，所以停在
   OpenGL 4.4 的驱动无法挡住游戏。
3. **一切可预测。** 启动时分配一个 arena，每帧零分配，启动时不编译 shader，固定
   60 Hz 的模拟步长。

## 三个游戏

| 可执行文件 | 类型 | 操作 |
| --- | --- | --- |
| `Renderbud Platformer` | 2D 平台游戏，正交相机，AABB 碰撞，重力，跳跃，金币，终点旗 | A/D 或方向键，空格跳跃，R 重开 |
| `Renderbud Aim Trainer` | 第一人称瞄准训练：手持枪械，靶场上的靶子，60 秒一局 | 鼠标瞄准，左键射击，R 重开，Esc 释放指针 |
| `Renderbud Drive` | 3D 驾驶模拟：自行车模型（轴距、转向、发动机力、阻力），椭圆赛道，路肩，刹车灯，圈速计时 | W/S 加速和刹车，A/D 转向，R 重开 |

平台游戏的角色由七个带纹理的盒子拼成（身体、头、帽子、手臂、腿），靠旋转做动
画。瞄准训练的枪由八个零件拼成，挂在相机上（套筒、枪身、枪管、木质握把、扳机
护圈、弹匣底板、准星、照门），外加枪口火光。车有一个**平滑外壳**：两个曲面（车身和座舱）由圆角横截面放样生成，法线是
平滑的。没有盒子的棱边：高光沿着侧面滑动，就像真实车身一样。

| 2D 平台游戏 | 瞄准训练 | 驾驶 |
| --- | --- | --- |
| ![平台游戏](docs/platformer.png) | ![瞄准训练](docs/aim-trainer.png) | ![驾驶](docs/drive.png) |

这些图片是 CPU 模式的真实截图，用 `APEX_SHOT` 拍摄（见下文）。它们没有经过修
饰，而且只显示程序本身：截图读取的是程序的像素缓冲，所以周围永远不会出现桌面。

## 编辑器

`Renderbud Editor` 是你写代码、写场景或写整个游戏的窗口。右侧面板用标签页装六个文件：
一个 `.apex` 摆放实体，一个 `.cpp` 写游戏逻辑。不用手动打开文件：你输入文本，
按 **F5**，场景被重新读取或项目被重新编译，左侧的渲染随之更新。

![编辑器](docs/editor.png)

窗口有四个区域：左侧的实体列表（实时更新），中间的 3D 渲染，右侧的代码编辑器，
以及底部的状态栏（行、列、实体数、文件状态）。

| 区域 | 作用 |
| --- | --- |
| `SCENE` | 每个实体一行：网格和位置 |
| viewport | 世界渲染，透视相机 |
| `scene.apex`、`Drive.cpp` | 当前文件的文本，带颜色：注释、字符串、`#include`、关键字、类型、数字 |
| 状态栏 | 光标行列、当前文件、实体数、编译信息 |

![代码面板](docs/editor-code.png)

操作：

| 输入 | 效果 |
| --- | --- |
| 在代码中`左键点击` | 把光标放到点击的行和列 |
| `上/下方向键` | 上一行或下一行，同一列 |
| `左/右方向键` | 一个字符 |
| `Enter` / `Backspace` | 换行 / 删除 |
| `Tab` / `Shift+Tab` | 两个空格 / 退回两个空格 |
| `Home` / `End` | 行首字符 / 行尾 |
| `Ctrl+Home` / `Ctrl+End` | 文件开头 / 文件结尾 |
| `Ctrl+Left` / `Ctrl+Right` | 后退一个词 / 前进一个词 |
| `Page Up` / `Page Down` | 向上 / 向下翻一页 |
| `Delete` | 删除光标右侧的字符 |
| `(` `[` `{` `"` `'` | 补上配对的符号，并把光标放在中间 |
| `Enter` | 换行并沿用该行的缩进，在 `{` 之后再加两个空格 |
| `Ctrl+Z` / `Ctrl+Y` | 撤销 / 重做，每个标签页一份历史 |
| `F6` / `F7` | 下一个 / 上一个标签页 |
| `Ctrl+S` | 保存当前文件 |
| `Ctrl+O` | 打开文件（`*.apex`、`*.cpp`、`*.h`） |
| `F5` | 场景：重新读取文本并重建世界；C++ 代码：编译项目 |
| `F4` | 跳到第一个编译错误 |

在场景上，**F5** 通过 `World::clear()` 再 `World::spawn()` 重新读取文件。在 C++
代码上，**F5** 在当前目录运行 `cmake --build build`，把输出写进 `build.log`，并读
取 `file:line:column: error:` 这些行。信息显示在状态栏，**F4** 在该行打开文件。编
译需要 `PATH` 里有 `cmake` 和 `ninja`。

点击使用鼠标事件的坐标（不是指针的当前位置），所以光标正好落在你点击的地方。方向
键在上升沿读取：按一次是一行，不是六十行。

每个标签页保留自己的撤销历史：48 个状态，每个状态保存整段文本，打字时在堆上分
配，切换文件时释放。连续输入的一串字母算一次撤销，一个配对或一次换行各算一次。状
态栏会显示 `annule` 或 `rien a annuler`，所以一次没有效果的操作也能看出来。

## 平滑形状：Bezier 曲面片

网格仍然是三角形，但一个曲面可以用十六个控制点描述：一个 4×4 网格，也就是一个
双三次曲面片。`patch.cpp` 把这个曲面片细分进与网格相同的顶点和索引数组，光栅化器
一行都不用改。

- **解析法线**：`dP/du` 和 `dP/dv` 来自 Bernstein 导数，而不是面片；即使在 4×4
  下光照也是平滑的。
- **栈上表**：每一步的四个 Bernstein 权重每个曲面片只算一次，放在两个小数组里。
  内层循环只做乘加。
- **缓存与脏标记**：只有当控制点、代数或细节层级变化时，曲面片才会重新细分。相机
  移动的代价是零。
- **共享拓扑**：某个分辨率 (u, v) 的索引只生成一次，通过绘制的基准顶点被该分辨率
  的所有曲面片复用。
- **带滞回的 LOD**：近处 16×16，然后 8×8、4×4，远处 2×2；切换层级需要两米的余
  量，所以缓存能扛住相机抖动。
- **剔除**：十六个点的包围盒先通过可见体的六个平面测试，之后才开始计算。

`APEX_PROFILE=1` 会打印缓存的健康状况：`patches 0 tesselles, 2 en cache`，这证明
静止画面不付出任何代价。在 `Renderbud Drive` 里，椭圆赛道的两个山丘就是两个曲面片。

一个场景是每个实体一行：

```text
<mesh> <x> <y> <z> <sizeX> <sizeY> <sizeZ> <texture> [r g b]
```

- `<mesh>`：`box`、`sphere`、`cylinder` 或 `quad`。
- `<texture>`：`white`、`checker`、`brick`、`grass`、`asphalt`、`metal`、
  `target` 或 `wood`。
- `[r g b]`：0 到 1 的颜色，可选（默认白色）。
- `#` 开始一行注释。

```text
quad 0 0 0 300 1 300 grass
box 0 .5 0 9 1 9 brick .92 .58 .48
sphere 5.5 1.5 3 3 3 3 metal .85 .86 .95
```

编辑器把每个文件读进一个固定的 40 KiB 缓冲，用 `World::clear()` 再
`World::spawn()` 重建世界，循环里不做任何分配。界面文字由平台层绘制（在窗口缓冲上
用 GDI，所以没有拷贝）；游戏本身不使用这一层。

### 第二个场景，不用敲一个键

解析器在 `src/editor/SceneParser.cpp`，由编辑器和另一个无窗口的检查工具共用。因此
场景可以在启动时打开：

```sh
./build/Renderbud Editor.exe scenes/courtyard.apex
APEX_SCENE=scenes/courtyard.apex ./build/Renderbud Editor.exe
```

![编辑器中的第二个场景](docs/editor-courtyard.png)

上面的截图来自 `APEX_SCENE=scenes/courtyard.apex`，配合 `APEX_SHOT`：没有人在窗口
里打字。同一个文件也可以完全不用编辑器来检查：

```sh
$ ./build/ApexSceneCheck.exe scenes/courtyard.apex
scenes/courtyard.apex: 20 entities, 33 lines, 0 malformed
   0  quad     asphalt  pos   0.00   0.00   0.00   size  44.00   1.00  44.00
   1  quad     checker  pos   0.00   0.02   2.00   size  10.00   1.00  30.00
   ...
```

`ApexSceneCheck` 读取文件，运行同一个解析器，并打印每个实体（网格、纹理、位置、大
小）。当某一行不完整或场景为空时，它以错误退出，所以它可以当作场景语言的回归测试。

## 3D 模型：Forgent3D

模型在编译时被烘焙进程序，而不是运行时从文件加载，所以一个道具就是程序的一部
分，启动时不可能缺失。道具来自 [Forgent3D](https://www.forgent3d.com/en/agents)，这个
CAD 工具把描述出来的零件变成真实的几何、可编辑的参数化源文件和一个 STEP 文件。

```sh
./models/forgent3d_link.sh models/crate.scad   # opens the source in Forgent3D
./packaging/models/bake_models.sh              # STL -> src/renderer/prop_mesh.h
```

木箱是一份参数化源文件（`models/crate.scad`），同一个零件还有一份 STL，以及由烘
焙工具写出的一个 C++ 头文件。烘焙后的网格在 C++ 里叫 `Mesh::Prop`，在场景里叫
`crate`；`Renderbud Drive` 在起点线旁边放了三个，`scenes/courtyard.apex` 在院子里放了
三个。没有这个头文件引擎仍然能编译，只是这个道具什么也不画。细节见
[models/README.md](models/README.md)。

## 安装程序

在 Windows 上，`packaging/installer/build_installer.sh` 构建
`build/Renderbud-Setup.exe`（8.1 MB）。这是一个手写的安装程序，没有用 Inno Setup
或 NSIS：

- 各个程序**装在可执行文件内部**，用自制的 LZ77 压缩（`packaging/installer/lz.h`），
  打包进一个 `RCDATA` 资源；
- 窗口由 GDI 画进一个内存位图：渐变、三条滚动的波浪、跳动的竖条、带高光扫过的进度
  条、百分比；
- 解压在工作线程上进行，动画因此从不停止；
- 它把文件写进 `%LOCALAPPDATA%\Renderbud`，创建开始菜单和桌面快捷方式
  （IShellLink）以及注册表里的“应用”条目（`HKCU\...\Uninstall\Renderbud`）；
- 它把同一个可执行文件复制成 `Uninstall.exe`：`--uninstall` 删除快捷方式、注册表
  键和文件，然后文件夹自己消失（cmd 等待进程结束）；
- `--silent` 和 `--dir=<path>` 供脚本和测试使用。

![安装程序](docs/setup.png)

macOS 和 Linux：`.github/workflows/installers.yml` 在 GitHub 的 runner 上构建并打
包 —— Ubuntu 上是 DEB 和 TGZ，macOS 上是 ZIP 和 DMG —— 并发布每个系统渲染出的图
像。

**Windows、Linux 和 macOS 都会打开原生窗口。** Windows 使用 Win32 和 GDI，
Linux 使用 X11，macOS 使用 Cocoa 和 `CAMetalLayer`。GPU 后端在 Windows 上使用
Direct3D 11（或设置 `APEX_GPU_BACKEND=vulkan` 使用 Vulkan），Linux 上使用
Vulkan，macOS 上使用 Metal；没有设备或显示时，或设置 `APEX_GPU=0` /
`APEX_RENDERER=cpu` 时，引擎回退到 CPU 光栅化器。设置 `APEX_OFFSCREEN=1` 时不
打开窗口，`APEX_SHOT` 仍然写出图像。

## 编译与运行

要求：CMake ≥ 3.20 和一个 C++20 编译器。别的都不需要：没有图形包，没有 SDK。

在 Windows 上用 MSYS2 UCRT64（用 g++ 15.2 和 CMake 4.2 测试过）：

```sh
pacman -S --needed mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-ninja
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/Renderbud.exe        # demo
./build/Renderbud Editor.exe      # editor: code on the right, render on the left
./build/Renderbud Editor.exe scenes/courtyard.apex
./build/ApexSceneCheck.exe scenes/courtyard.apex   # parser, without a window
./build/ApexGameCheck.exe   # 游戏规则，脚本输入，无窗口
./build/Renderbud Platformer.exe
./build/Renderbud Aim Trainer.exe
./build/Renderbud Drive.exe
```

这五个可执行文件也可以双击启动。它们被编译成窗口程序（`WIN32_EXECUTABLE`，GUI 子
系统）：Windows 不会打开控制台，游戏之前和之后都不会。没有要一直开着的东西，也没
有要关掉的东西。从终端启动时，日志输出仍然显示在那个终端里：子系统不会切断继承的
输出。

只有 `ApexSceneCheck` 和 `ApexGameCheck` 仍然是控制台工具：一个打印场景的实体，
另一个打印三个游戏的规则。

每个程序都带有 `src/platform/apex.ico` 图标（深色背景上的标志大 R），由
`src/platform/apex_icon.rc` 编译进去。资源管理器、任务栏和安装程序的快捷方式都显示
同一张图。图案来自 `src/platform/apex.png`，是标志围绕 R 的方形裁切。`.ico` 取这张图
的七个尺寸（16 到 256），小尺寸用 32 位位图，好让 `LoadIcon` 能读，大尺寸用 PNG。
`packaging/icon/make_icon.ps1` 从 PNG 重新生成它，`-Source <file.png>` 可以裁一张新图。

在编辑器里，**F5** 通过 `CreateProcess` 加 `CREATE_NO_WINDOW` 启动编译，输出重定向
到 `build.log`：编译不会闪出控制台，这在编辑器成为窗口程序之后很重要。

窗口用叉号关闭，或者用 `Engine::quit()`。标题显示
`Renderbud | FPS: XX | Frame: X.XX ms | RAM Arena: X.XX Mo | <game state>`。

要得到可复现的截图（文档、测试）：

```sh
APEX_SHOT=frame.bmp APEX_SHOT_FRAMES=60 ./build/Renderbud Drive.exe
APEX_PROFILE=1 APEX_SHOT=frame.bmp APEX_SHOT_FRAMES=60 ./build/Renderbud Drive.exe   # time per phase
APEX_THREADS=1 ./build/Renderbud Drive.exe                                            # one thread only
```

引擎渲染 60 帧，写出 `frame.bmp`（24 位）然后退出：不需要点击，也不需要按键。

## 自制的渲染器

原理：一个**可移植的前端**，既不知道操作系统，也不知道 GPU，而它的命令有两种消费
方式。

```text
game (public API)
   └─ apex::World (SoA)        positions, scales, rotations, colours
        └─ Renderer            culling + flat command buffer, 0 allocation
             ├─ backend_cpu    tiled software rasterizer (CPU fallback)
             └─ backend_gpu    native D3D11 / Vulkan / Metal backends
                  └─ platform  Win32 + GDI, X11, Cocoa + CAMetalLayer
```

### 命令缓冲区

一帧 = 一个扁平的命令数组，布局固定：

| 命令 | 内容 |
| --- | --- |
| `Clear` | 颜色 0x00RRGGBB |
| `SetPipeline` | 管线标识（只有一个：不透明、受光、带纹理） |
| `DrawIndexed` | 顶点/索引偏移、实例数、纹理、`uvScale`、`mvp` 和 `model` 矩阵 |
| `Present` | 帧结束 |

CPU 和 GPU 后端读**同一个结构**：同样的 `Vertex`（位置、法线、uv = 32 字
节），同样的列主序矩阵，同样的命令。两种模式之间没有数据转换。

### CPU 光栅化器

- **每个核心一个线程。** 屏幕被切成水平条带，每个线程一条（包括主线程，最多十六
  条）。每条带拥有自己在颜色缓冲和 Z-buffer 中的行：像素循环里没有锁，渲染随核心
  数扩展。`APEX_THREADS=1` 强制单线程模式以便对比。
- **Scissor。** `Engine::setViewport()` 把 3D 渲染限制在一个矩形内。在编辑器里，面
  板占了半个屏幕：它们的像素从不被着色，这让渲染开销减半。
- **16 位深度**：带宽是 32 位 Z-buffer 的一半，而在 640×360 下 65 536 个层级绰绰
  有余。
- **28.4 定点亚像素坐标**：边用整数求值（`edgeFunction`），所以相邻两个三角形之间
  没有裂缝。
- **平面方程插值。** 深度、1/w、纹理坐标、法线和世界坐标都是屏幕空间里的平面：像
  素循环只做加法，从不重新计算重心和。
- **精确的行区间。** 每一行只走三角形真正覆盖的像素，不走包围盒：480 个小三角形
  组成的球不会扫过自己面积的十倍。
- **平面的快速路径。** 地面、墙、盒子每个三角形只有一个法线：只算一次光照，并把
  光照折进 sRGB 曲线（`sqrt`）。于是每个像素只要一次整数乘法、一次纹素读取和一次
  深度测试：循环里没有除法、没有平方根、没有查表。
- **曲面逐像素光照。** 球、圆柱和车壳插值法线与世界坐标，逐像素计算高光（指数 32）：
  20 段的球看起来依然是圆的。
- **闭合实体背面剔除**（盒子、球、圆柱、烘焙木箱）：球的一半三角形根本到不了像素
  阶段。四边形、车壳和贝塞尔面片仍然双面，因为玩家可能从背面看它们。
- **视锥裁剪**在齐次空间里做（对近平面、远平面和四个侧面做 Sutherland-Hodgman，
  带保护带）：相机位于其内部的 400 米地面仍然会被画出来，远平面之外不再光栅化。
- **逐像素雾**，由像素的视图深度计算：一个 400 米地面，即使四角在相机背后，也不会
  变蓝。落在同一雾带里的面不为此付任何开销。
- **纹理重复按世界尺寸计**，不是按物体的比例：一块砖在 1 米的箱子和 40 米的墙上一样
  大。平面从物体空间取 UV，所以纹理贴着物体，没有面被拉伸；超过 2 次重复后细节会融进这块图块的
  平均色，远处的路面因此不会出现斜条纹。
- **线性深度**（`u16`，250 米内每步 3.8 毫米），而不是 NDC z：路面留在地面上，土堆
  留在草上。
- **透视正确的纹理采样**，当一个面把纹理画得比一个像素还小时做 2×2 平均：远处的
  地砖不会闪烁。
- **输出时做 gamma 校正**（`sqrt`）：光照是线性的，缓冲是 sRGB，否则暗纹理变成黑
  色。

### 一帧的预算

`APEX_BENCH` **跳过窗口 blit** 渲染固定帧数并打印时间。Windows 按显示器节奏呈现窗
口，所以再快的引擎在屏幕上也还是 60 fps；bench 才是用来对比 16.6 ms 一帧预算的数字。

```text
APEX_BENCH=200 ./build/Renderbud Drive.exe
[bench] 200 frames | build 0.02 ms | raster 7.45 ms | total 7.48 ms |
        134 fps render | 2159 triangles, 273409 pixels |
        render 640x360, 4 threads
```

同一台机器（4 核，640×360，四个渲染线程）：

| 场景 | 三角形 | 像素 | 每帧 | 渲染 fps |
| --- | --- | --- | --- | --- |
| `Renderbud Drive` | 2 159 | 273 409 | 7.45 ms | 134 |
| `Renderbud Aim Trainer` | 2 597 | 173 364 | 4.98 ms | 200 |
| `Renderbud Platformer` | 114 | 18 531 | 0.56 ms | 1 730 |
| `Renderbud` 演示（96 个物体） | 9 517 | 228 575 | 12.05 ms | 83 |

60 fps 的一帧有 16.6 ms。驾驶场景只用 5.6 ms：还有 3 倍余量去加物体、加效果或提高
分辨率。`APEX_PROFILE=1` 会打印同样的计数器，以及每个阶段的耗时。三次取最好，机器
负载 16–25%。

**引擎做不到什么。** 一个 3A 游戏的一帧是几百万个三角形、几 GB 纹理和几千个着色
器：那需要 GPU 和它的显存。一个只有 4 MiB arena、一盏灯、没有着色器的 CPU 光栅化
器，无论什么分辨率都做不到 60 fps。Renderbud 面向小而风格化的场景：几千个三角形、
八张 64 像素的程序纹理、一盏灯。在这个预算内它很小（6.6 MB 私有内存）、确定性、
几毫秒就能启动。在几百个三角形的场景上它保持 500 fps 以上，在两个 3D 游戏上是
134 到 200 fps。

### 纹理与网格

一切都在启动时生成，没有文件，没有图像解码器：一张 256×256 的图集，4×4 个 64 像
素的瓦片（白、棋盘、砖、草、沥青、金属、靶、木），以及四个网格（盒、球、圆柱、
面）。纹理的重复次数由绘制发送（`uvScale` = 尺寸 / textureMeters），所以 60 米长的路面
显示的是方形纹素，而不是把一张图拉伸开。

### 窗口层

三个平台文件实现同一个 `platform::Window` 接口：`window_win32.cpp`（Win32
窗口、自上而下的 32 位 DIB 区、`StretchDIBits` 拷贝，CPU 模式零拷贝）、
`window_x11.cpp`（Linux 的 X11 窗口和输入，以及 Vulkan surface）和
`window_cocoa.mm`（NSWindow、带 `CAMetalLayer` 的 NSView、键盘、鼠标、resize 和
Retina 缩放）。`window_offscreen.cpp` 保留 `APEX_OFFSCREEN=1` 和其他系统使用的
无窗口缓冲。

### GPU 模式

`backend_gpu/gpu_backend.cpp` 在同一个 `create` / `execute` / `present` /
`resize` / `destroy` 接口后面放了三个原生后端，它们读取与 CPU 光栅化器相同的
命令缓冲：

- Windows 上的 Direct3D 11（运行时加载 `d3d11.dll` 和 `d3dcompiler_47.dll`）；
- Windows 和 Linux 上的 Vulkan（运行时加载 `vulkan-1.dll` / `libvulkan.so.1`）；
- macOS 上的 Metal（Metal、QuartzCore 和 Cocoa 框架，Objective-C++ 文件）。

后端渲染级联 shadow map、主 PBR 通道，然后把画面读回引擎的 DIB（0x00RRGGBB，
自上而下）。`present` 把 DIB 送到 swap chain 或 drawable。游戏和引擎不变。没有
设备时，或设置 `APEX_GPU=0` / `APEX_RENDERER=cpu` 时，创建失败或设备丢失时，
引擎回退到 CPU 光栅化器。其他测试钩子：`APEX_GPU_FAIL=1`、
`APEX_GPU_LOST=<frame>`、`APEX_GPU_LOST_FAIL=1`、`APEX_GPU_RESIZE_AT=<frame>`，
Windows 上还有 `APEX_GPU_BACKEND=vulkan`。

## 使用引擎

公开 API 都在 `include/apex/Renderbud.h` 里。复制 `src/demo/DemoGame.cpp` 开始。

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

| 元素 | 作用 |
| --- | --- |
| `apex::Config` | 标题、窗口大小、内部分辨率、容量、arena 大小 |
| `apex::Game` | `onStart`、`onFixedUpdate`、`onFrame`（渲染帧插值）、`onOverlay`（HUD）、`onShutdown` |
| `apex::Engine` | `init`、`run`、`shutdown`、`quit`、`isKeyDown`、`nextChar`、`setMouseCaptured`、`mouseDelta`、`mousePosition`、`mouseClickPosition`、`isMouseDown`、`mouseClicked`、`world`、`camera`、`setClearColor`、`setStatus`、`setViewport`、`fillRect`、`drawText`、`textWidth`、`fps`、`frameMs`、`arenaUsedBytes` |
| `apex::World` | `spawn(mesh, position, size)`、`setPosition`、`setScale`、`setRotationX/Y/Z`、`setColor`、`setTexture`、`count` |
| `apex::Camera` | `lookFrom(position, target)`、`setPerspective(fov)`、`setOrthographic(halfHeight)` |
| `apex::Mesh` | `Box`、`Sphere`、`Cylinder`、`Quad`、`CarBody`、`CarCanopy` |
| `apex::Texture` | `White`、`Checker`、`Brick`、`Grass`、`Asphalt`、`Metal`、`Target`、`Wood` |
| `apex::Vec2` / `Vec3` / `Mat4` | 自制数学：乘法、归一化、`perspective`、`orthographic`、`lookAt` |

回调里的规则：

- `onFixedUpdate` 总是收到 `1/60` 秒。不要读时钟：时间由引擎提供，模拟保持可复
  现。
- 不分配：不用 `new`、`malloc`、`std::vector` 或 `std::string`。容量在 `Config` 里
  设定，`spawn()` 超过就拒绝。
- 一个实体 = 一个网格、一个缩放（1 = 一个单位）、一个颜色和一个纹理。复杂的物体靠
  拼装多个实体来构建。

把引擎接到另一个项目：

```cmake
add_subdirectory(path/to/Renderbud)
target_link_libraries(MyGame PRIVATE renderbud)
```

## 内存与确定性

- **启动时一次系统分配**：arena 预留 `Config::arenaBytes`（默认 4 MiB，编辑器
  6 MiB）。几何、图集、命令缓冲区、世界数组和 Z-buffer 都从里面切出来。整个进程在驾
  驶时占用 6.6 MB 私有内存。
- **每帧零分配**：循环只往预分配的数组里写。标题在栈缓冲里格式化。
- **结构体数组（SoA）**：一个实体 = 16 个 4 字节的字（64 字节），分散在连续数组里
  （位置、缩放、旋转、颜色、上一状态）。1024 个实体 = 64 KiB，连续遍历。
- **固定 60 Hz 步长**（`kFixedTimestep = 1/60`），渲染不限速。真实时间
  （wall time）被累加，然后按精确的切片消费，`alpha` 在两个步长之间插值视觉状态，
  delta 上限为 250 ms。
- **运行时没有 shader 编译**：根本没有 shader。

## 验证状态

- 完整的 Windows 构建（MSYS2 UCRT64，g++ 15.2，CMake 4.2，Ninja），开启
  `-O3 -fno-exceptions -fno-rtti -Wall -Wextra -Werror`：零错误，零警告。
- 五个可执行文件在测试机上以 CPU 模式运行，640×360，开启线程池：驾驶 **134 fps 渲染**，
  演示 83，瞄准训练 200，平台游戏 1 730（114 个三角形，正交相机）。用 `APEX_BENCH=200`
  测量，它跳过窗口 blit：屏幕上窗口仍按显示器节奏呈现。驾驶时光栅化器每帧 5.6 ms，命令
  构建 0.02 ms。
- 编辑器以 1280×720 无缩放渲染（文字保持清晰）：**光栅化器 10.4 ms**（scissor 只画
  viewport）和 8.3 ms 的 GDI 界面，约 53 fps。参考图：`APEX_PROFILE=1` 会打印每个阶段
  的耗时。
- 进程内存：驾驶 6.6 MB 私有，编辑器 11.3 MB（4 MiB arena，编辑器 6 MiB）。整个
  arena 只分配一次然后切分，循环里没有 `malloc`。
- 编辑器用消息验证，不碰指针：在代码面板第 6 行第 8 列点击，然后按 `下方向键`，状态
  栏显示 `Ligne 7, Col 8`（窗口截图）。
- 代码编辑器用消息验证：`Renderbud Editor.exe src/games/Drive.cpp` 在标签页里打开
  `Drive.cpp`，viewport 里保留默认场景（7 个实体），`Ctrl+S` 重写文件，`F5` 启动编
  译（状态栏显示 `build ok`，`build.log` = `ninja: no work to do`）。
- 撤销用消息验证，从不用鼠标：输入三个字母后按 `Ctrl+Z`，`Drive.cpp` 回到原来的
  SHA-256，`Ctrl+Y` 把它们放回去，历史仍然按标签页隔离。
- 配对验证：`(` 得到 `()`，`{` 然后 `Enter` 然后 `x` 得到 `{\n  x`，`Ctrl+Home`
  把光标放到文件开头。
- 曲面片验证：`APEX_PROFILE=1` 在静止画面上打印 `0 tesselles, 2 en cache`，驾驶截图
  显示两个平滑的山丘。
- 图标验证：对 `Renderbud Drive.exe` 调用 `ExtractAssociatedIcon` 返回青色三角形，每个尺
  寸的角都是透明的，六个可执行文件都是 GUI 子系统，只有 `ApexSceneCheck` 例外（控制
  台工具）。
- 静默编译验证：编辑器里按 F5 把 `ninja: no work to do.` 写进 `build.log`，不打开
  控制台。
- 安装程序端到端验证：`--silent --dir=...` 写入八个文件、注册表键和三个快捷方式；
  安装后的编辑器能截图；`Uninstall.exe --uninstall --silent` 删除文件夹、键和快捷方
  式。动画窗口在安装过程中被截取。
- 游戏规则无窗口验证：`ApexGameCheck` 对 21 条规则打印 `ok`（跳跃缓冲、离地宽限、
  按住空格、射击连击与反应、圈数统计）并以 0 退出。把跳跃缓冲清空会让三条规则失
  败、退出码为 1，所以规则坏掉不会被忽略。
- 场景解析器在 `scenes/courtyard.apex` 上验证：20 个实体，33 行，0 行格式错误，由
  `ApexSceneCheck` 无窗口打印，并由 `APEX_SCENE` 在编辑器里打开，不用敲一个键。
- 双击从资源管理器验证：五个可执行文件保持打开（没有缺失的 DLL，`objdump` 只显示系
  统 DLL）。
- 图片验证：`docs/*.png` 来自引擎缓冲（`APEX_SHOT`），显示草、沥青、砖、车轮、靶
  子、金属高光、编辑器标题栏和代码面板的彩色文本。
- GPU 后端渲染相同的场景并共享 CPU 回退；没有原生设备时，CPU 光栅化器仍是参考
  路径。

## 下一步

在真实 Mac 硬件上验证 Metal 路径（三个游戏、与 CPU 参考的视觉一致性、回退），
之后：在瓦片上做线程池（瓦片本来就是独立的），以及用包围体而不是中心做剔除。
