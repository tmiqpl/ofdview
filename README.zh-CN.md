# ofdview

[English](README.md) | 中文

> 本文是 [README.md](README.md) 的中文译本，内容以英文版为准。

一个可嵌入的 Windows OFD 文档阅读控件（C++20）。一个 `ofdview.dll` 里装着：与平台无关的解析／
排版库，一个可选的渲染后端（Direct2D 配 DirectWrite，或 GDI+），以及之上的两套 C API ——
Win32 子窗口控件（附一个 header-only 的 C++ 包装），和形制仿照 pdfium 的无窗口文档 API。
宿主把控件创建为自己窗口的子窗口，交给它一个 OFD 包，就得到一个可滚动、可缩放、DPI 感知的
页面视图；把某一页导出成位图或 PNG 只需再调一次。没有窗口的宿主 —— 转换器、服务、测试台 ——
用文档 API 打开包，把页面画进自己持有的缓冲区。

## 目录

- [一览](#一览)
- [环境要求](#环境要求)
- [依赖](#依赖)
- [构建与测试](#构建与测试)
- [集成控件](#集成控件)
- [文档 API（无窗口）](#文档-api无窗口)
- [演示程序](#演示程序)
- [阅读器读到了什么](#阅读器读到了什么)
- [已知限制](#已知限制)
- [代码](#代码)
- [约定](#约定)

## 一览

**你能拿到什么**

- 一个 DLL，无需安装运行时：C 运行时被静态链接进来（`/MT`），二进制经由
  [YY-Thunks](#依赖) 在 Windows XP 上加载。
- 同一个二进制里的两套 C API：子窗口控件（`ofdview.h`，外加作为 RAII C++ 值的
  `ofdview.hpp`），以及形制仿照 pdfium 的无窗口文档 API（`ofd_doc.h`）。
- 一个具备滚动、缩放（10–800%）、适应宽度／适应页面、翻页、大纲、每显示器 DPI 感知的页面
  视图 —— 主体就是一个宿主可以像其他子窗口一样摆放的子窗口。
- 离屏导出为预乘 BGRA 并报告光栅化时的 DPI，以及一个把该密度写进文件的 PNG 编码器。
- 两套 API 背后是同一个解析器和同一次排版，所以控件和转换器排版一页用的是同一份代码。
- 一个可以让第三种光栅化器接入而无需触碰文档模型的渲染层：见
  [第三种光栅化器](#第三种光栅化器)。

**它不是什么**

- 不是编辑器、不是签名工具、不是打印驱动：不保存、不验证、不假脱机。见
  [已知限制](#已知限制)。
- 不是文字提取器：没有文字 API，因为显示列表只绘制字形，不保留字符。
- 两个后端不是逐像素一致的：Direct2D 与 GDI+ 在几何和排版上一致，不在每一个像素值上一致。

## 环境要求

- Windows XP 或更新版本，x86（Win32）。二进制按 XP 链接 —— 子系统 5.01 —— XP 没有的入口点
  由 YY-Thunks 提供转发，因此在那里也能加载。图片和 PNG 导出需要 WIC，那是 Vista 及更新版本
  才有的：只有路径和文字的页面在 XP 上能显示，带图像的页面不能。
- 无需安装运行时：默认构建把 C 运行时静态链接进 `ofdview.dll`（`/MT`）。
- Visual Studio 2026（MSVC 工具集 v145）及 Windows SDK。
- CMake 3.28 或更新版本（`cmake` 必须在 `PATH` 上）。

## 依赖

以 git submodule 形式内置，锁定到发布 tag：

| 路径 | 版本 | CMake 目标 |
| --- | --- | --- |
| `third_party/zlib` | 1.3.1 | `ofd_zlib`（STATIC） |
| `third_party/pugixml` | 1.14 | `ofd_pugixml`（STATIC） |

两者都作为本工程自己的 static 目标编译，而不经过 `add_subdirectory`，这样它们各自的 CMake
选项、安装规则和动态库目标就不会泄漏进这次构建，CRT 的选择也仍然握在我们手里。它们的警告被
关掉（`/W0`），include 目录被标为 `SYSTEM`（`/external:I`），因此 `/W4 /WX` 只作用于本工程
的代码。这两个依赖不需要包管理器，也不需要网络访问：全新检出后执行一次
`git submodule update --init --recursive` 即可。

有一个依赖并未内置。[YY-Thunks](https://github.com/Chuyu-Team/YY-Thunks) 1.2.3 负责应答那些
用 Windows 10 SDK 构建出来的导入表里、而 Windows XP 从来没有过的入口点 —— `GetDpiForWindow`、
`InitializeCriticalSectionEx`、静态 CRT 调用的 SRW 锁与条件变量系列、
`GetSystemTimePreciseAsFileTime`、`CreateFile2`，以及这一空档里的其余部分。它来自 NuGet，
这既是上游推荐的方式，也是此处链接的那个产物：与 `CMakeLists.txt` 并排的
`Directory.Build.props` 携带 `PackageReference` 和最老的系统版本
（`WindowsTargetPlatformMinVersion` 5.1.2600）；而由于 CMake 生成的项目本身就是 `.vcxproj`
文件，它会覆盖到所有项目 —— DLL、demo 和测试无一例外。它还让每个生成的项目拥有自己的 NuGet
资产目录，因为 CMake 把它们全部指向同一个 `obj/`，否则它们的还原文件会互相覆盖。

这是本项目唯一从网络上取的东西，而且只在一个构建目录全新时发生：还原之后包留在本地 NuGet
缓存里，下一节给出了执行它的那一条命令。

## 构建与测试

```bash
cmake --preset vs2026-x86
cmake --build build-x86 --config Debug --parallel
ctest --test-dir build-x86 -C Debug --output-on-failure
```

预设配置的是面向 32 位 Windows 的多配置 Visual Studio 构建，落在 `./build-x86`。产物出现在
`build-x86/Debug`（或 `build-x86/Release`）下，包括 `ofdview.dll`、宿主链接用的导入库
`ofdview.lib`、`ofdview_tests.exe` 和 `ofdview_demo.exe`。不做任何安装：DLL、它的导入库、
头文件，以及每个二进制一个 PDB，就是全部交付物。构建还会生成 `ofdview_static.lib`，即同一份
代码的静态库；测试套件链接的是它，因为测试要直接触及解析器、排版过程和两个后端，而 DLL 是
刻意不导出这些的。

### 构建目录的一次性 NuGet 还原

一个构建目录需要执行一次 NuGet 还原，而且这个目录必须位于源码树内：thunks 在
`Directory.Build.props` 里声明，MSBuild 是顺着 CMake 生成的项目文件向上找到它的，目录放在
别处就等于没有它。末尾的 `-- -r` 是 MSBuild 的还原，经 CMake 透传；列出的三个目标正是需要
链接的那些：

```bash
cmake --preset vs2026-x86
cmake --build build-x86 --config Debug --target ofdview ofdview_demo ofdview_tests -- -r
```

此后包就在本地 NuGet 缓存里，普通构建不再需要任何东西。跳过还原的目录 —— 以及放在源码树之外
的目录 —— 照样能编译、照样能链接，但它产出的 DLL 导入的是今天的入口点而不是 thunks 的；那是
一个 Windows XP 加载不起来的 DLL，而把这件事变成失败的测试（而不是在还跑 XP 的机器上才暴露）
的，只有 `tests/test_no_d3d_imports.cpp` 里的
`the_dll_asks_windows_xp_for_nothing_it_never_had`。

### CRT

CRT 对每个目标只选一次，内置的依赖也照此处理。默认是静态运行时（`/MT`，Debug 下 `/MTd`）：
`ofdview.dll` 自带 C 运行时，其导入表中不出现 VC++ 可再发行组件的任何 DLL，因此宿主只需发送
DLL 和头文件，无需安装任何东西。对这里的 DLL 而言这是成立的，因为没有任何由 CRT 管理的内存
跨越公开边界 —— surface 和 bitmap 的像素要么属于调用者，要么属于 `CoTaskMemAlloc`，失败信息
文本则留在 DLL 内部直到下一次调用 —— 而 `tests/test_no_d3d_imports.cpp` 会在导入表中再次出现
运行时 DLL 时让构建的测试失败。

`-DOFDVIEW_STATIC_RUNTIME=OFF` 改为链接动态运行时（`/MD`），DLL 会更小，但把可再发行组件的
责任交给宿主：

```bash
cmake --preset vs2026-x86 -DOFDVIEW_STATIC_RUNTIME=OFF
cmake --build build --config Release --parallel
```

### 运行测试套件

`ctest` 会把测试套件跑两遍，每个渲染后端一遍：`ofdview_tests_direct2d` 和
`ofdview_tests_gdiplus` 是同一个可执行文件，由 `OFDVIEW_BACKEND` 指明后端，两者都必须通过。
那些对 Direct2D 自身对象做断言的用例被标记为需要 Direct2D，在 GDI+ 那一轮里跳过，并在结束时
报告跳过了多少个。

直接运行测试可执行文件可以看到单个用例，`--filter <子串>` 只运行名字中包含该子串的用例，
`--skip-backend <direct2d|gdiplus>` 则按其中某一个入口的方式运行整套测试：

```bash
./build-x86/Debug/ofdview_tests.exe
./build-x86/Debug/ofdview_tests.exe --filter export_
./build-x86/Debug/ofdview_tests.exe --skip-backend direct2d
```

输出的最后一行永远是 `N tests, M failures`；只要有检查失败，进程退出码就非零（如果命令行本身
无效则为 2）。如果这一轮跳过了属于另一个后端的用例，该行之后会追加一行说明跳过了多少。

## 集成控件

### 三次调用

在 CMake 中链接 `ofdview` 目标，并包含 `ofdview/ofdview.h`。该目标构建 `ofdview.dll`，因此
宿主需要把这个 DLL 和自己的可执行文件放在一起（链接时用的是导入库）：

```cmake
add_subdirectory(ofdview)                       # 或指向已构建的 ofdview.lib
target_link_libraries(my_app PRIVATE ofdview)
```

之后整个集成就是三次调用：create、open、destroy。

```cpp
ofd_view* view = nullptr;
ofd_view_create(hwnd, nullptr, &view);          // 作为你窗口的子窗口，位置 0 by 0
ofd_view_open(view, L"C:\\docs\\sample.ofd");   // UTF-16 路径；状态码说明失败原因
MoveWindow(ofd_view_hwnd(view), 0, 0, width, height, TRUE);
...
ofd_view_destroy(view);                         // 在你的框架窗口被销毁之前
```

控件自己绘制，只读取发给自己的消息（`WM_PAINT`、`WM_SIZE`、`WM_MOUSEWHEEL`、`WM_KEYDOWN`，
以及 `WM_DPICHANGED_AFTERPARENT` —— 显示器缩放变化时 Windows 会把它直接发给子窗口）：宿主像
对待其他任何子窗口一样给它尺寸和位置，如果希望滚轮能翻页，就自己把滚轮消息转发过来。它从不
泵消息、从不创建线程，也从不会销毁自己。

控件背后是文档 API 的模型：包、资源、印章、已排版的页面和大纲都在打开文档时读一次，控件只加上
属于窗口的那些 —— 设备、滚动位置、缩放、贴合 —— 并用它自己的光栅器把这些页面画出来。因此两个
门面是同一份代码在排版，而谁都不持有对方的光栅器。

每一次调用都属于拥有控件窗口的那个线程。什么都不抛异常：失败以 `ofd_status` 返回（`OFD_OK`
为 0，所有失败都是正数），最近一次失败的可读文本是 `ofd_view_last_error()`，UTF-8 编码。

### 选项，以及由哪个后端绘制

页面由两种光栅化器之一绘制：Direct2D（文字用 DirectWrite）或 GDI+。选哪一个在创建控件时就
定下，之后不再改变，因为字体、解码后的图像和窗口表面都属于创建它们的那个后端。

```c
ofd_view_options options = {0};
options.struct_size = sizeof options;
options.backend = OFD_BACKEND_AUTO;            // 默认值，也是全零结构体的含义
ofd_view_create(hwnd, &options, &view);
ofd_backend selected = ofd_view_backend(view); // OFD_BACKEND_DIRECT2D 或 OFD_BACKEND_GDIPLUS
```

`background_argb` 是纸张颜色：OFD 的页面本身没有纸张颜色（文档里的 Background 模板会在其上
绘制，无论宿主是否设置都会被画出），因此页面上未绘制的部分和页面周围的空间就是宿主在这里指定
的颜色。那个 `{0}` 让它保持为 0，而 0 并不是控件能绘制的颜色 —— 表面是不透明的，alpha 0 没有
含义 —— 所以 0 表示请求默认的不透明白色；黑色是 `0xFF000000`。`page_gap_dip` 则不是这样：
0 意味着页面彼此相接，因此全零结构体请求的是相接，而不是默认的 12。

`OFD_BACKEND_AUTO` 让控件自己选择：能创建 Direct2D 就用它，否则用 GDI+。把结构体清零、完全
不传选项，或用早于该字段的 `ofd_view_options` 编译的宿主，请求的也是它。`OFD_BACKEND_DIRECT2D`
和 `OFD_BACKEND_GDIPLUS` 指名某一个后端，就只会得到那一个：`ofd_view_create` 会返回
`OFD_E_BACKEND_UNAVAILABLE` 而不是改用另一个后端，因为指名某一后端的宿主可能被要求必须用它。
唯一的例外是机器上根本没有该后端 —— 缺 `d2d1.dll` 或 `DWrite.dll` —— 因为那里没有任何东西可以
拒绝：文档会通过 GDI+ 显示，控件也会这么报告，所以指名 Direct2D 的宿主读回的是
`OFD_BACKEND_GDIPLUS`，而不会打不开。

`ofd_view_backend()` 从不失败：活着的控件返回创建时定下的后端，绝不会是 `OFD_BACKEND_AUTO`；
而空句柄背后没有控件，返回 `OFD_BACKEND_AUTO` —— 这是"没什么可报告"时的查询结果，不是信号 ——
传入已被销毁的句柄则是未定义行为。每次打开时，`ofd_view_open()` 都会在 `OFD_EVENT_DOC_OPENED`
之前抛出 `OFD_EVENT_BACKEND_SELECTED` —— `message` 是 `"direct2d"` 或 `"gdiplus"`，
`page_index` 为 -1 —— 因此在创建控件之后才注册回调的宿主，仍然能听到是哪个后端在绘制它的页面。
环境变量 `OFDVIEW_BACKEND`（`direct2d` 或 `gdiplus`）只为 AUTO 替换这一选择，用于测试运行或
现场诊断；它也不是开关，因为它在创建控件时就被读取了。

彻底失败的后端 —— 表面已消失且无法重建，或无法再次创建 —— 会像其他任何无处返回状态的失败
一样，以 `OFD_EVENT_ERROR` 报告。没有办法把一个控件切到另一个后端，这是有意的：正确做法是
销毁这个控件，再创建一个指名所需后端的新控件。

```c
// 这个控件的后端在持续失败。
ofd_view_destroy(view);
options.backend = OFD_BACKEND_GDIPLUS;
ofd_view_create(hwnd, &options, &view);   // 从这里重新打开
```

#### Direct2D 是怎么被加载的

Direct2D 一侧是针对 1.0 的 render target 写的：窗口是 `ID2D1HwndRenderTarget`，页面通过覆盖在
WIC 位图上的 `ID2D1WicBitmapRenderTarget` 导出，本项目里没有任何地方创建 Direct3D 设备或 DXGI
交换链。因此 `ofdview.dll`、`ofdview_demo.exe` 和 `ofdview_tests.exe` 都不导入 `d3d11.dll` 或
`dxgi.dll` —— 测试套件针对它们各自的导入表做了断言，DLL 的导入表也在内，因为那正是宿主会发送
的映像。`d2d1.dll` 内部做什么是微软的事；这里的要求只是本项目不依赖 Direct3D。

`d2d1.dll` 和 `DWrite.dll` 也不被导入。本库需要的两个入口点 `D2D1CreateFactory` 和
`DWriteCreateFactory`，是在某次运行真的要建立该后端时才第一次通过 `LoadLibrary` 解析的，所以
用 GDI+ 绘制的宿主根本不会映射 `d2d1.dll` —— `tests/test_no_d3d_imports.cpp` 会读取 DLL 和
两个可执行文件的导入表，demo 的 `--report-modules` 则报告一次运行真正加载了什么。GDI+ 在创建
字体族时自己就会拉进 `DWrite.dll`（在 Windows 11 上实测），所以只要页面上有文字，无论哪个后端
绘制，进程里都会有这个 DLL；本项目保证的是它自己不主动去要它。没有 Direct2D 的机器并不等于
文档无法显示：指名 `OFD_BACKEND_DIRECT2D` 的运行照样得到 GDI+，并从 `ofd_view_backend()` 和
`OFD_EVENT_BACKEND_SELECTED` 消息读回那个后端。装了 Direct2D 却建不起来 —— 工厂拒绝启动、
表面无法构建 —— 则保留拒绝结果，仍是 `OFD_E_BACKEND_UNAVAILABLE`，因为那是"有光栅化器但没能
交出来"的机器，不是"没有"的机器。

#### 两个后端的不同之处

两个后端绘制的是同一份文档，但不是同一批像素：GDI+ 逐字形拼装文字，其抗锯齿与 Direct2D 不同，
所以两者在几何和排版上一致，而不在每一个像素值上一致。当文档指名的字体族画不出某个字符时，
它们对一段文字的字体解析也不相同：GDI+ 走自己的链条（内嵌文件、同名的已安装字体族、覆盖检查，
然后是支持中日韩的兜底字体），Direct2D 则询问 `IDWriteFontFallback::MapCharacters`。GDI+ 为每个
字符定下一种字形；Direct2D 把这段文字按字体链指名的字体切成若干段分别成形，于是文档自带字体
缺少的字符会由拥有它的字体来画，而不是变成一个方框。

内嵌的字体以文字段指名的文件来识别，绝不以其族名识别：一份文档可能嵌入同一字体的多个子集，
各持有字母表中不同的片段；无法使用的子集会被系统字体替代，而不是被同名的兄弟子集替代 ——
后者在没有轮廓的地方会画出空白。把字形直接交出来的文档（`CGTransform`，11.4）就按那些字形
索引绘制，直接寻址到它指名的文件，完全不需要字符映射表：丢失了 `cmap` 的子集仍能画出自己的
轮廓、自己的字重和自己的步进，所以 Medium 仍然是 Medium，而一个窄的 `@` 不会长成它后面的那个
字符。无论哪种方式，文档自己写出的步进和偏移仍然被尊重，因此自行定位字符的文档在两个后端下
都能保持原有排版。未安装、且名字里带着风格的字体族会优先得到该风格的系统字体 —— 宋体给 Song、
楷体给 Kai、仿宋给 FangSong、微软雅黑给 Hei —— 因为通用字体链对所有这些名字都只回同一个无衬线
字体，那样会把一个宋体标题排成黑体。

### DLL 导出什么

两个 C 头文件里的每个函数都是 `__stdcall` 调用约定，写作 `OFD_API`，在
`include/ofdview/ofd_status.h` 中定义一次：在 x64 上什么也不加（那里只有一种约定），在 x86 上
是 `__stdcall`（那里调用方和库必须一致）。自己声明这些函数、或从这些头文件生成导入库的宿主，
都能从该头文件得到正确的约定。事件回调 `ofd_event_cb` 是调用者自己的函数，保持默认约定。

另一方面，DLL 导出的名字在两种架构上都不带修饰：`src/api/ofdview.def` 按头文件声明的名字列出
整个 C API，因此在 32 位构建上 `GetProcAddress(L"ofdview.dll", L"ofd_view_open")` 同样能取到，
链接器在普通入口背后找到的是 `_ofd_view_open@8` 这个符号。导入库仍然携带调用者按头文件编译时
链接的那个修饰名，所以宿主既不需要 `dllimport`，也不需要手写声明。除此之外不导出任何东西：
解析器、排版过程和两个后端的任何 C++ 符号都不会离开 DLL。

### C++ 包装

`include/ofdview/ofdview.hpp` 是同一个控件作为 C++ 值的版本：`ofd::View` 只能移动，随其生命
周期销毁窗口，抛出 `ofd::Error`（一个携带 `ofd_status` 的 `std::runtime_error`），并能把页面
写到 PNG 文件：

```cpp
ofd::View view(hwnd);                           // 创建控件
view.open(L"C:\\docs\\sample.ofd");
view.fit(OFD_FIT_WIDTH);
view.render_to_png(L"C:\\docs\\page-1.png");    // 当前显示的页面，按 WIC 编码写出
```

导出的位图是页面在控件的 DPI 以及缩放下的样子，并且会说明是哪一种：`width / dpi * 25.4` 就是
页面宽度（毫米）。`render_to_png` 把该密度写进 PNG 的 `pHYs` 块，因此在 150% 显示的机器上导出
的页面会按 A4 打印，而不是它的 150%。宿主如果自己打印那个 C 位图，也应当以同样的方式把 `dpi`
交给打印 API。

### API 一览

| 函数 | 作用 |
| --- | --- |
| `ofd_view_create` | 把控件创建为调用者窗口的子窗口；选项结构体可选，并由其 `struct_size` 做版本区分 |
| `ofd_view_destroy` | 销毁控件及其窗口；宿主先销毁了窗口时句柄仍然有效，必须在这里释放 |
| `ofd_view_hwnd` | 控件的窗口，用于设置尺寸、放置和显示 |
| `ofd_view_backend` | 控件绘制所用的后端，自创建起固定 |
| `ofd_view_open` / `ofd_view_close` | 从 UTF-16 路径打开一个 OFD 包，或关闭已打开的那个 |
| `ofd_view_page_count` / `ofd_view_current_page` / `ofd_view_go_to_page` | 页数（从 0 计）、当前页、翻到某一页 |
| `ofd_view_outline_count` / `ofd_view_outline_first` / `ofd_view_outline_at` | 文档大纲，与文档 API 同样的链表节点：标题、目标页、目标区域、父/子/兄弟指针 |
| `ofd_view_set_zoom` / `ofd_view_zoom` | 缩放，1.0 表示 100%，限制在 0.1 到 8.0 之间 |
| `ofd_view_fit` | 适应宽度、适应页面，或回到实际大小 |
| `ofd_view_last_error` | 最近一次失败的文本，UTF-8 编码 |
| `ofd_view_set_event_callback` | 后端已选定、文档已打开、页面改变、缩放改变、错误 —— 同步，在抛出它的线程上 |
| `ofd_view_render_to_bitmap` / `ofd_view_free_bitmap` | 把一个页面离屏渲染到白底上的预乘 32bpp BGRA 缓冲区，并报告光栅化的 DPI；该缓冲区底层用 `CoTaskMemFree` 释放 |
| `ofd::View` / `ofd::Error` | `ofdview.hpp` 中的 RAII 包装及其异常；`render_to_png` 是在该导出之上的 WIC PNG 编码器 |

头文件完整记录了每个调用的约定，包括每个 `ofd_status` 覆盖哪些失败类别，以及导出的像素是什么。

## 文档 API（无窗口）

`include/ofdview/ofd_doc.h` 是同样的页面，但完全没有窗口。它的形制是 pdfium 的文档 API ——
初始化、加载、查询页面、渲染到你自己的缓冲区、关闭 —— 因为这正是宿主和它的绑定层已经熟悉的
顺序，也因为这一切都不需要窗口、消息泵，或拥有窗口的那个线程。

```c
ofd_init_options options = {0};
options.struct_size = sizeof options;
options.backend = OFD_BACKEND_AUTO;              // 默认值；全零结构体请求的也是它
ofd_init(&options);                              // 每个将要打开文档的线程调用一次

ofd_doc* document = NULL;
ofd_doc_open(L"C:\\docs\\sample.ofd", &document);

double width_pt = 0.0;
double height_pt = 0.0;
ofd_doc_page_size(document, 0, &width_pt, &height_pt);   // 点：1/72 英寸，与 pdfium 相同

ofd_page* page = NULL;
ofd_page_open(document, 0, &page);

ofd_surface flat = {0};
ofd_surface_alloc(&flat, (int)(width_pt * 2.0), (int)(height_pt * 2.0));
ofd_page_render(page, &flat, 0, 0, (int)flat.width, (int)flat.height, 0);

ofd_page_close(page);                            // 页面先于它的文档
ofd_doc_close(document);
ofd_surface_free(&flat);
ofd_shutdown();
```

每个调用都返回 `ofd_status`，成功是 `OFD_OK` 即 0，失败是正数，什么都不抛异常。最近一次失败
的原因在 `ofd_last_error_message()`（UTF-8），其状态在 `ofd_last_error()`；两者都是每线程的，
一次成功的调用会清除它们。完全无法读取的文档是 `OFD_E_OPEN_FAILED`，读到了字节但不是包的则是
`OFD_E_PARSE_FAILED`，与控件的 `ofd_view_open` 报告这两种情形的方式相同。

`ofd_page_render` 把页面画进你的表面上的一个矩形框 —— `left`、`top`、`width`、`height`，单位
为像素 —— 并等比缩放到该框内，所以由较紧的那个轴决定，形状不合的框会在一侧留下纸色，而不是把
页面拉伸。`rotate` 让它顺时针旋转 0、90、180 或 270 度，之后的框按绘制时的样子容纳页面。像素是
32bpp 预乘 BGRA，使用调用者给的 stride，与 `ofd_bitmap` 的布局相同：页面的纸张以不透明白色
返回、墨迹在其上，而纸张没有覆盖到的一切 —— 包括表面的留白 —— 都原样保留，因此可以把多个页面
拼接进一张位图。

文档的大纲 —— `Document.xml` 里的 `ofd:Outlines` 树 —— 打开文档时读一次，然后把文档自己的节点
交给宿主。每个 `ofd_outline_info` 用 `child`、`next` 和 `parent` 指向树的其余部分，所以画一个
侧边栏就是一次遍历，不需要别记账。

```c
for (const ofd_outline_info* n = ofd_doc_outline_first(doc); n != NULL; n = n->next) {
  puts(n->title);                             /* UTF-8，有效期到文档关闭为止 */
  if (n->page_index >= 0) { show_page(n->page_index); }
  for (const ofd_outline_info* c = n->child; c != NULL; c = c->next) { /* ... */ }
}
```

这些节点指向文档内部，因此活到文档关闭为止，也不需要释放任何东西 —— `ofd_doc_outline_count` 与
`ofd_doc_outline_at` 是同一批节点按文档顺序（先序遍历：一个条目，然后是它下面的全部内容）的编号
视图，给更喜欢走数组的绑定层用。`page_index` 是条目跳转到的页，条目没有指向任何页时为 -1 ——
例如只是一个标题、只打开一个 URI，或者指向本文件没有的页或书签；节点同时说明激活它会做什么：
跳转目标的 `Dest@Type`（`OFD_DEST_XYZ`、`OFD_DEST_FIT`、`OFD_DEST_FITH`、`OFD_DEST_FITV`、
`OFD_DEST_FITR` 之一）、该类型决定含义的框（`left`、`top`、`right`、`bottom`，以点计，文档没写的
为 0，这正是表 54 给的默认值）、`zoom`（1.0 即 100%，0 表示保持阅读器当前的缩放），以及条目打开
的那个 `uri`。

控件为它正在显示的文档交出同一批节点 —— `ofd_view_outline_count`、`ofd_view_outline_first` 和
`ofd_view_outline_at`，同样的有效期、同样的文档顺序、同样用 -1 表示「跳不到任何页」—— 因为大纲
是文档的，不是窗口的。自己绘制页面的宿主和显示控件的宿主因此写同一个侧边栏：demo 的那个就是
一次 `ofd_view_outline_first` 遍历。

绘制出的页面就是控件显示的页面：同一个解析器和排版过程，同样的模板与印章处理，在同一个后端下
就是同样的像素 —— 测试套件会断言它与 `ofd_view_render_to_bitmap` 逐字节一致。两个后端之间仍然
彼此不同，与它们对控件时完全一样。控件的[已知限制](#已知限制)同样适用于这个 API：文字只被绘制，
无法提取；不做编辑，也不保存；印章只被绘制，不做验证。

光栅化器属于线程，由其第一次 `ofd_init` 定下，并可按文档通过 `ofd_doc_backend` 查询；
`OFD_BACKEND_AUTO` 与控件一样读取 `OFDVIEW_BACKEND`。它归文档句柄所有：打开文档时建好，之后
每个页面都通过它绘制。文档模型本身不带光栅器，所以即使一台机器造不出任何光栅化器，包仍然能
解析、页面仍然能排版。一个文档及其页面属于打开它们的线程，可以同时打开多个文档，线程之间除了
包格式之外不共享任何东西。

| 函数组 | 作用 |
| --- | --- |
| `ofd_init` / `ofd_shutdown` / `ofd_init_backend` | 初始化调用线程并定下其后端，由 `ofd_init_backend` 返回；引用计数按线程计 |
| `ofd_doc_open` / `ofd_doc_open_memory` / `ofd_doc_close` | 从 UTF-16 路径或从字节打开一个包，并关闭它 |
| `ofd_doc_page_count` / `ofd_doc_page_size` / `ofd_doc_backend` | 页数、某一页以点计的尺寸，以及绘制它们的光栅化器 |
| `ofd_doc_outline_first` / `ofd_doc_outline_count` / `ofd_doc_outline_at` | 文档大纲，以链表节点交出：标题、目标页、目标区域、父/子/兄弟指针；也可按文档顺序编号访问 |
| `ofd_page_open` / `ofd_page_close` / `ofd_page_size` | 单个页面，通过句柄为每次渲染持有自己的排版 |
| `ofd_page_report` | 页面中存在、但未按标准所写的方式读到的内容，措辞与控件一致 |
| `ofd_page_render` | 把页面画进调用者的表面，落入一个框内，可旋转、可裁剪 |
| `ofd_surface_init` / `ofd_surface_alloc` / `ofd_surface_free` | 调用者自己的缓冲区，或由库分配的一个 |
| `ofd_last_error` / `ofd_last_error_message` | 调用线程最近一次失败的状态与文本 |

## 演示程序

`build-x86/Debug/ofdview_demo.exe` 是一个朴素的 Win32 宿主：工具栏上有 Open、Prev、Next，一个
缩放下拉框（50/75/100/150/200%、适应宽度、适应页面），一个可直接跳到任意页的页面列表，以及一个
指示器，说明文档有多少页、由哪个后端在绘制，控件占据窗口的其余部分。文档声明了大纲时，左侧会
多出一个树形窗格，按文档所写的折叠状态显示；激活一个条目就跳到它的页，没有大纲的文档则把这个
窗格藏起来。它可以从文件对话框、命令行上的路径，或者拖放到窗口上的文件打开一个包，并且是每
显示器 DPI 感知的。

`--backend auto|direct2d|gdiplus` 为这次运行选定光栅化器（`auto` 是默认值，让控件自己选）。
这个选择只在创建控件时做一次 —— 之后无法把一个换成另一个 —— 所以要比较两者就得跑两遍：

```bash
./build-x86/Debug/ofdview_demo.exe --backend direct2d sample.ofd
./build-x86/Debug/ofdview_demo.exe --backend gdiplus  sample.ofd
```

它也能无窗口运行，冒烟测试驱动的正是这个：

```bash
./build-x86/Debug/ofdview_demo.exe --backend gdiplus --export-png sample.ofd page-1.png
```

这会打开包，把第一页渲染成 PNG 并以 0 退出（页面无法打开或写入时为 1，命令行无法解析时为 2），
不显示窗口，也不弹消息框。它会在 stderr 上报告最终使用的后端 —— `ofdview_demo: backend gdiplus`
—— 这样被替换掉或被拒绝的请求就是可见的，而不是静默的。加上 `--report-modules` 会列出这次运行
真正映射了哪些系统 DLL，分别在建立后端之后和绘制完页面之后再列一次
（`ofdview_demo: rendered, d2d1.dll not loaded`），这正是测试套件里那个模块守卫所读取的内容。

## 阅读器读到了什么

标准在很多地方留了解释空间，下面是这个阅读器对每一处的取舍。会**丢东西**的那些在
[已知限制](#已知限制)里；这里列出的都是读到并画出来的。

### 文字、字体与书写方向

- `TextCode` 按表 45 和表 46 所写的方式读取：省略的 `X` 或 `Y` 沿用前一个码携带的值，`\` 加
  四位十六进制数字是它们所指名的字符（空格也是这么写的），`DeltaX` 为 0 表示一个压在前一个
  上面的字形。布局给每个字符一个自己的步进 —— 文档写了的照写，没写的为 0 —— 因此这段文字就是
  文档自己的排布，不从字体度量任何东西。
- `Weight`（100..900）按写出的值交给 DirectWrite，因此有 Light 或 Black 字形的字体族会以它回应；
  GDI+ 只有常规和粗体，采用 600 这个阈值。`Italic` 会被请求，没有斜体字形的字体族会被倾斜 ——
  DirectWrite 用它模拟的 oblique，GDI+ 用它自己的合成方式。当字体族未安装时，字体资源的 `Serif`
  和 `FixedWidth` 就是替代字体匹配的依据：定宽的金额列退回等宽字体，带衬线的标题退回衬线字体。
- 竖排只做到文档所说的那么多。`ReadDirection` 是表 47 的顺时针角度：0 从左到右，90 一行一个字
  向下走，180 从右到左（文档没写 `DeltaX` 时笔向左步进一个字身），270 一行一个字向上走；`1` 按
  生成器写它时想要的 90 来读。`CharDirection` 让行上的每个字符绕自己绘制的点旋转（0/90/180/270，
  顺时针），包括文档把步进交给字体的时候。OFD 的列标签 —— 带 `DeltaY` 而不带 `DeltaX` 的
  `TextCode` —— 用的是同一套机制，真实发票使用的 `DeltaX` 和 `DeltaY` 的游程形式
  `g <count> <value>` 也是。
- 文字按其两个 CT_Text 开关绘制：`Fill="false" Stroke="true"` 是空心标题，字母被画成宽
  `LineWidth` 的轮廓，颜色为对象或其绘制参数指名的 `StrokeColor` —— 与路径描边所用的笔完全相同，
  包括虚线模式、端点、连接和斜接限制（表 34），字形也与填充时会画出的相同，所以轮廓恰好落在
  实心字母所在之处。对象省略的 `StrokeColor` 是表 45 的透明默认值，因此一个写了
  `Stroke="true"` 却哪里都没指名列笔颜色的对象什么也画不出来。轮廓是向该文字段成形时所用的
  字体索取的，所以两者在字形上一一对应。
- `CGTransform` 按 11.4 的定义读取：每个条目从 schema 把它分组于其前的那个 `TextCode` 的首字符
  开始计数（表 48），`CodeCount` 和 `GlyphCount` 默认为 1，一个范围所指名的字形可以少于字符数
  （连字），也可以多于（分解的字符）—— 字形携带它们所绘字符的步进。条目必须恰好一次地覆盖某个
  码的全部字符才会被采用；只被部分覆盖的码改用字符映射表，字体并非它所指名文件的文字段也是如此。

### 路径、描边与画笔

- 路径的两个开关是表 35 的，包括默认值。`Fill` 默认为 false，所以路径只有在写了 `Fill="true"` 时
  才填充 —— 标准自己的样本里每一个被填充的图形都这么写 —— 并且它的填充色默认为透明。`Stroke`
  默认为 true，颜色默认为黑色，也就是没有自己颜色的路径所用的墨色：电子发票在金额大写前面带的
  那个圈形符号就是这样的路径，丢掉它会在行里留下一个缺口。指名了自己绘制方式的对象会被画成那种，
  而不是无名笔；因此没有 `Fill="true"` 的 `FillColor` 是文件写了、但并不要求显示的颜色。没有指名
  任何颜色的 `PathObject` 用默认的黑色墨绘制，这是阅读器显示的样子，也是真实发票中圈形金额符号
  所依赖的；`Stroke="false"` 仍然会抑制它。
- 图形单元的描边和填充遵循标准：`Cap` 区分 `Square` 与 `Butt`，`Join` 区分 `Bevel` 与 `Miter`，
  `LineWidth`、`MiterLimit`、`DashPattern` 和 `DashOffset` 取自单元，其次取自它指名的绘制参数 ——
  以及该参数的 `Relative` 链 —— 最后才取自 OFD 的默认值（表 34，8.2）。
- 图形单元的 `Alpha`（0-255）会乘进它自身的各种绘制中：文字、路径填充与描边、渐变和图片都是，
  所以水印的透明度与它声明的一致。
- 对象的 `Clips` 会生效：每个 `ofd:Clip` 把对象裁到它的路径，多个裁剪可以嵌套；裁剪路径按自己的
  坐标、在对象的坐标系中绘制 —— 先 `Area` 的 `CTM`，再由对象的 `Boundary` 原点定位 —— 这才使得
  一个裁成圆形的方块在时间轴上就是那个圆。区域几何的两种写法都会被读取，即标准的 `PathObject` 和
  更早的裸 `Path`；8.4 关于裁剪是其各区域之并的规则也被遵守：`Clip` 的每个 `Area` 都把它的轮廓
  加进同一个区域，写成 `Text` 的 `Area` 则贡献它字形的轮廓。多个 `Clip` 元素仍然嵌套，也就是 8.4
  所说的交集。
- `Boundary` 用来放置单元并声明它有多大；它不会在边缘处把墨迹切掉，尽管表 34 的措辞——
  "单元绘制到矩形之外的部分被裁剪"——读起来是这个意思。文档写出了两种让字面理解出错的情形。沿
  路径自身的包围矩形描边，其宽度有一半按构造就在矩形之外，这是笔的写法而非错误；把它切掉会让
  每个描边的方框都窄一半。而样本的四个组成元素是同一个图形绕自身中心旋转 120 度得到的，它们的
  角标记横跨这个框：只有当溢出的墨迹得以保留时它们才重合，而裁剪会让一个圆形标记在每次旋转后
  变成不同的圆顶。所以这个框只按它明确说了的部分被遵守：没有宽度或没有高度的框没有地方显示任何
  东西，位于其中的单元即使坐标完全正常也不会画出任何内容 —— 这是样本故意设下的陷阱，也是只靠
  `TextCode` 放置文字的实现会掉进去的地方。该属性是可选的，文件未写它的单元会画到自己的边缘，
  这正是只有一个矩形的合成页面的行为。页面自己的框和页面块的边界仍然会裁剪：那是页面的边缘，
  而不是单元对自身的描述。

### 渐变与颜色

- 渐变绘制会画出：`AxialShd` 和 `RadialShd`，作用于文字和路径，色标位于对象自己的坐标系中
  （页面毫米，自其 `Boundary` 原点起算），`Extend` 映射到各光栅化器自己的模式。没有 `Position`
  的色标按 8.3.4.2 所述分配 —— 第一个为 0，最后一个为 1.0，中间的平均铺开 —— 而缺省的 `Extend`
  为 pad，这正是参考阅读器显示的样子。
- 径向渐变按其两个圆来读：第一个色标填充的起始圆和最后一个色标填充的结束圆，穿过它们的锥面
  参数化两者之间的空间 —— 这是 PDF 或 SVG 阅读器所用的模型，也是一对偏心圆（圆心不同的两个圆）
  的含义。同心渐变则是两个光栅化器各自的径向画刷所画的样子，在 Direct2D 中内半径表现为色标的
  平移，在 GDI+ 中表现为焦点缩放。偏心的，或起始圆不在结束圆内部的退化一对，由
  `src/render/gradient_raster.cpp` 计算成一张位图，再用它填充图形：两个原生画刷都画不出那个锥面
  —— Direct2D 在近侧重复最后一个色标，而 PDF 重复第一个；GDI+ 的路径渐变则沿着从偏移中心出发的
  辐条延伸 —— 这样处理后两个后端显示的是同一幅画面。越过结束圆之后，最后一个色标延续下去，
  也就是"pad"。
- 颜色按表 26/27 描述的方式解码：颜色指名的 `ColorSpace` 提供 `BitsPerComponent`，因此一个通道是
  `[0, 2^BPC-1]` 区间内的整数，`Index` 从该空间的 `Palette` 中选取条目；`Alpha` 是该颜色的不透明度。
  通道属于哪种模型 —— 灰度、RGB 还是 CMYK —— 由颜色写出了多少个分量决定，而不是由空间声明的
  `Type` 决定：那个字符串会被建模，但不会推翻分量个数。没有指名颜色空间的颜色遵循同样的规则，
  退回其分量所暗示的模型 —— 一个分量是灰度，三个是 RGB，四个是 CMYK，大于 1 的值按 8 位刻度，
  分量也可以写成十六进制（`#ee #20 #25`、`#0`）。文档的 `DefaultCS` 不会被带进那个回退逻辑，
  也不应用任何 ICC `Profile`。

### 图像

- 图像按其 `CTM` 与 `Boundary` 这一对来放置，这一对的两种真实读法由矩阵的行列式 —— 它放大的
  面积 —— 来区分。会缩放的 CTM（`20 0 0 20 0 0`，电子发票给它的 20 毫米二维码所写的）决定了图片
  所绘入的单位方框的大小：这个缩放*就是*图片的尺寸。不改变面积的 CTM（`-1 0 0 1 58 0`，样本用来
  镜像一张 58 毫米图片所写的）不可能是尺寸 —— 没有可用来定尺寸的东西 —— 所以它旋转的是对象自己的
  框，连同平移一起。生成器产出的文档写的是第一种；为测试阅读器而写的文档写的是第二种，把一种
  当成另一种来读，结果要么是角落里 1 毫米的小点，要么是大了 20 倍的图片。
- 图像的 `ImageMask` 会被读取：它指名的二值图经过同一个缓存解码，并把图片抠出来，掩码像素为浅色
  处显示图片、深色处隐藏（表 43）—— 所以右半被掩掉的图片显示其左半，以及其后的页面。与图片尺寸
  不同的掩码按最近邻采样，因此切口落在掩码自己的边缘上，而不会在周围像素间淡出；无法读取的掩码
  则让图片保持完整，而不是空白。

### 组、图层与页面顺序

- `CompositeObject` 按文档使用的两种形式读取：其内容要么是嵌套在其中的对象 —— 生成器所产出的
  形式 —— 要么是其 `ResourceID` 指名的 `CompositeGraphicUnit`（第 13 章，表 49/50），即标准自身的
  形式。它的 `Boundary`、`CTM` 和 `Clips` 界定其中的对象，那些对象的坐标是组自己的，组里还可以有
  组。组的 `Alpha` 一次性作用于压平后的整组，而不是分别作用于每个子对象：两个重叠的子对象只在
  交叠处变暗一次，盖在图片上的半透明遮罩也仍能透出下面的图片；`Alpha="0"` 则什么也不画。
  Direct2D 把这一组画成按该不透明度压入的图层，GDI+ 则把它画进一张与可见剪切（设备像素）同大的
  图层位图，在组之间复用这张位图，然后一次性混合到页面上。
- 图层与模板按 GB/T 33190-2016 给出的顺序绘制（图16）：先是 Background 模板，然后是 Background
  图层、Body 模板、Body 图层、Foreground 模板，最后是 Foreground 图层。`Layer/@Type` 决定它进入
  哪个槽位（`Custom` 与 `Body` 一起绘制），`Template` 的 `ZOrder` 决定它自己的；一个页面可以携带
  任意多个各类模板。
- 文档声明的每个 `PublicRes` 和 `DocumentRes` 都会被读取，按其写出的顺序；后一个中与前一个同 ID
  的条目会替换掉前一个。
- 两代 OFD 命名空间都被接受 —— `http://www.ofdspec.org/2016`（GB/T 33190-2016）和
  `http://www.ofdspec.org`（OFD 1.0，福昕和更早的生成器所写）—— 但完全不声明命名空间的文档会被
  拒绝，而不是去猜。

### 诊断

解析器不得不回退的页面 —— 读不懂的值，或文档漏掉的必需属性 —— 每页通过 `OFD_EVENT_ERROR` 报告
一次，指出第一个有问题的元素。兼容性写法（数组里的逗号、`DrawParamID`、`Data`、以属性写颜色、
`ZOrder="Body"`）不算问题，也不会这样报告：它带一条 `Legacy` 诊断，页面报告既不计入也不点名。

## 已知限制

这些是本版本有意为之的选择，而不是以后才被发现的缺口。

**没有实现的部分**

- 没有文字选择、复制、搜索，没有印章以外的注释，没有表单域、签名验证、多媒体或 3D。签名的印章
  按其 `StampAnnot` 所放的位置绘制，并按该印章声明的 `Clip` 切片裁剪，这正是骑缝章在一叠文件的
  每一页上显示同一印记的一条窄带的方式；印记的读取方式与文档携带它的方式一致：藏在签名值中的
  一个小 OFD 包，或 DER 包裹的图片 —— PNG、JPEG，或 `SES_Seal` 指名的 BMP（iOFD 和电子发票签署
  软件写出的就是这种）。本身不带 alpha 通道的图片，其接近白色的像素会被抠掉，因为印章的纸并不
  属于印章，不能在页面上盖出一个白框。签名本身从不验证，所以屏幕上的印章说明不了文档的任何事。
- 任何地方都没有文字提取、搜索或选择 —— 显示列表只绘制字形，不保留可交回的字符 —— 因此文档
  API 也没有文字 API，这里也不打算做：需要字符的宿主自己读取页面的 `Content.xml`。
- 不做文档的编辑，也不做保存，没有打印对话框：打印是宿主的事，从 `ofd_view_render_to_bitmap`
  导出的位图以及它报告的 DPI 出发。
- 除文档自己指名的（`CGTransform`）之外，没有复杂的 OpenType 特性，也没有彩色字体；无法使用的
  内嵌字体子集会退回系统字体，并以 `OFD_EVENT_ERROR` 报告。裸的 CFF 子集（完全没有 sfnt 包装的
  CFF 表）两个后端都无法加载，总会被替换。
- `GouraudShd`、`LaGourandShd` 和 `Pattern` 不画：它们退回元素自身携带的纯色，而没有这种颜色的
  元素什么也不画。
- 图像的 `Border` 连同其宽度、圆角半径、虚线模式和颜色一起被建模，但不绘制；它的 `Substitution`
  被建模，但从不选用。
- 注释、附件、自定义标签、扩展、书签、动作、图案、Gouraud 底纹和版本列表都从 schema 建模，但此
  阅读器不绘制。大纲会被读取并交给宿主，demo 把它画在侧边栏里；阅读器把哪些条目展开不写回文档，
  `VPreferences/PageMode=UseOutlines` 也不生效。
- 像排版工人那样排的页面 —— 标点挪进字格的右上、注音、混合分栏 —— 不是。
- 除页面之外，控件没有自己的 UI：没有工具栏、菜单或滚动条；滚轮、翻页键和宿主自己的控件就是
  导航手段。

**约束**

- 仅限 Windows，且控件是单线程的：每次调用都属于拥有其窗口的那个线程。
- 后端在创建控件时固定：之后无法把一个换成另一个，而且两者绘制的并非完全相同的像素（见
  [两个后端的不同之处](#两个后端的不同之处)）。
- GDI+ 逐字形拼装文字，结果精确，但调用次数比 DirectWrite 多。以下数字是在 canvas 层重写**之前**
  于开发本项目的机器上实测的（Release，`ofdview_demo.exe --backend <kind> --export-png
  fapiao.ofd <out.png>` 跑二十次）：GDI+ 导出每次运行的中位数为 107 毫秒，Direct2D 为 159 毫秒。
  两个数字都包含进程启动、后端创建和 PNG 编码，所以它们更多说明的是启动而非页面本身。Direct2D
  的导出反而更慢，因为它按构造就是软件渲染：页面被光栅化进一张 WIC 位图，这也正是它无需中转
  副本即可读取的原因。而在 Direct2D 能为窗口目标找到设备的地方，绘制到窗口仍然有硬件加速。

## 代码

### 目录布局

```
include/ofdview/    公开的 C API（ofdview.h、ofd_doc.h、ofd_outline.h）和 C++ 包装
src/ofd/schema/     标准的对象模型：每个 schema 文档一个头文件，以及它的解析器
src/ofd/            与平台无关的 OFD 模型、ZIP/DEFLATE、XML、发现、排版，以及显示列表和
                    绘制它的翻译层（paint_page.cpp）
src/doc/            文档模型（包、资源、印章、已排版的页面、大纲）与文档 API 的实现 ——
                    自身不带光栅器
src/render/         光栅化接缝（canvas.hpp、fonts.hpp、images.hpp、device.hpp）和两个 sink：
                    d2d/ 与 gdiplus/
src/view/           控件：窗口、输入、滚动与绘制，建立在一个文档模型之上
src/api/            C API 的实现：不抛异常的边界
demo/               Win32 演示宿主
tests/              测试框架、测试用例和合成的 OFD 测试数据
third_party/        内置依赖（submodule）
```

渲染层是一个接缝加两个实现：一页由 `src/ofd/paint_page.cpp` 走一遍，把每一处 OFD 词汇（单元的
CTM、`HScale`、转向的字形、写成文字的裁剪区、二值掩码、扫过整页的渐变）解析掉，然后发出
`Canvas` 调用；后端只实现 `Canvas`、`FontLibrary` 和 `Images`，从不读取显示列表。`CMakeLists.txt`
在配置期强制这条规则，规则本身写在 `src/render/canvas.hpp` 顶部。

### 第三种光栅化器

另一个光栅化器就只是一个 sink，别无其他 —— 这正是渲染层重写换来的代价：它实现 `src/render/`
里的三个接口 —— `Canvas`、`FontLibrary` 和 `Images` —— 并且，当它有自己的窗口要呈现时，再加一个
`Backend` 和 device。每一处 OFD 词汇都由 `src/ofd/paint_page.cpp` 为它解析，那是唯一读取显示
列表的地方。这里没有这些接口之外的东西，PDF 输出、打印、Skia 和 Cairo 是预留而非实现：每一个
都会是一个 sink，每一个都是一份独立的工作，而不是一个打开就行的开关。

### 测试

测试用例是按名字注册的普通函数：

```cpp
#include "test_framework.hpp"

TEST(my_case) {
  CHECK(condition);
  REQUIRE(must_hold_or_skip_the_rest);
  CHECK_EQ(actual, expected);
}
```

对 Direct2D 自己的 render target 或字体库做断言的用例 —— 这些是 `Backend` 接口刻意不暴露的 ——
改用 `TEST_REQUIRES_BACKEND(Direct2D, name)` 声明：它在 Direct2D 入口中运行，在 GDI+ 那一轮被
跳过并计入。其余一切在两个后端下都会运行，所以新增用例应当通过 `Backend` 接口触及控件，除非它
确实就是在测其后端本身。

## 约定

- C++20，MSVC `/std:c++20 /permissive- /W4 /WX`。
- 内部文本编码为 UTF-8；Win32 边界为 UTF-16。
- `src/ofd` 之下的任何东西都不得包含 Windows 头文件；`src/render` 之下除 `CMakeLists.txt` 列出的
  表面文件外，都不得点名显示列表。
- schema 类型位于 `namespace ofd::schema`，保留 XSD 的名字（`CT_Text`、`Page`、`TextObject`），
  且绝不包含渲染头文件。它们说明文档写了什么；`layout*.cpp`、`resources.cpp`、`package.cpp` 和
  `signature.cpp` 说明阅读器画什么。
- 源文件为 ASCII。
