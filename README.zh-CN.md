# ofdview

[English](README.md) | 中文

> 本文是 [README.md](README.md) 的中文译本，内容以英文版为准。

一个可嵌入的 Windows OFD 文档阅读控件（C++20）。一个 `ofdview.dll` 里装着：与平台无关的解析／
排版库，一个可选的渲染后端（Direct2D 配 DirectWrite，或 GDI+），以及之上的两套 C API ——
Win32 子窗口控件（附 header-only 的 C++ 包装 `ofdview.h`／`ofdview.hpp`），和形制仿照 pdfium 的
无窗口文档 API（`ofd_doc.h`）。宿主把控件创建为自己窗口的子窗口，交给它一个 OFD 包，就得到
一个可滚动、可缩放、DPI 感知的页面视图；把某一页导出成位图或 PNG 只需再调一次。没有窗口的
宿主 —— 转换器、服务、测试台 —— 把页面画进自己持有的缓冲区。

**你能拿到什么：** 一个无需安装运行时的 DLL（`/MT`，经 YY-Thunks 在 Windows XP 上加载）；
一个带滚动、缩放（10–800%）、适应宽度／适应页面、翻页、大纲、每显示器 DPI 感知的页面视图；
会记录自身密度的 BGRA 与 PNG 离屏导出；两套 API 背后同一个解析器和同一次排版；以及一个
让第三种光栅化器无需触碰文档模型即可接入的渲染层。

**它不是什么：** 不是编辑器、不是签名工具、不是打印驱动；不是文字提取器；两个后端也不是
逐像素一致的。见[已知限制](#已知限制)。

## 环境要求

- Windows XP 或更新版本，x86（Win32）。二进制按 XP 链接 —— 子系统 5.01 —— XP 没有的入口点由
  YY-Thunks 转发。GDI+ 后端不依赖 WIC 解码图片；PNG 导出优先用 WIC，不可用时改用 GDI+。
  构建会检查 XP 所需的 PE 头和导入表，但这些检查不能替代真实 XP 环境验证。
- 无需安装运行时：C 运行时被静态链接（`/MT`）。
- Visual Studio 2026（MSVC 工具集 v145）及 Windows SDK，CMake 3.28 或更新版本。

## 依赖

以 git submodule 形式内置，锁定到发布 tag，并作为本工程自己的 static 目标编译，这样它们各自的
CMake 选项、安装规则和 CRT 选择都不会泄漏进这次构建：

| 路径 | 版本 | CMake 目标 |
| --- | --- | --- |
| `third_party/zlib` | 1.3.1 | `ofd_zlib`（STATIC） |
| `third_party/pugixml` | 1.14 | `ofd_pugixml`（STATIC） |

全新检出后执行一次 `git submodule update --init --recursive` 即可，两者都不需要包管理器或网络。

唯一未内置的依赖是 [YY-Thunks](https://github.com/Chuyu-Team/YY-Thunks) 1.2.3，它负责应答用
Windows 10 SDK 构建出的导入表里、XP 从来没有过的入口点。它来自 NuGet，声明在与 `CMakeLists.txt`
并排的 `Directory.Build.props` 中（那里同时设置 `WindowsTargetPlatformMinVersion` 5.1.2600），
因此覆盖到 CMake 生成的每一个项目。这是本项目唯一从网络上取的东西，而且只在一个构建目录全新时
发生。

## 构建与测试

```bash
cmake --preset vs2026-x86
cmake --build build-x86 --config Debug --parallel
ctest --test-dir build-x86 -C Debug --output-on-failure
```

预设配置的是面向 32 位 Windows 的多配置 Visual Studio 构建，落在 `./build-x86`，产物出现在
`build-x86/Debug`：`ofdview.dll`、导入库 `ofdview.lib`、`ofdview_tests.exe`、`ofdview_demo.exe`，
以及 `ofdview_static.lib`（同一份代码的静态库，测试套件链接它，因为测试要直接触及解析器、排版
过程和两个后端）。不做任何安装：DLL、导入库、头文件，以及每个二进制一个 PDB，就是全部交付物。

首次构建之前有三件事值得知道：

- **新的构建目录需要一次 NuGet 还原**，而且目录必须位于源码树内 —— MSBuild 是顺着目录向上找到
  `Directory.Build.props` 的。末尾的 `-- -r` 是 MSBuild 的还原经 CMake 透传：
  `cmake --build build-x86 --config Debug --target ofdview ofdview_demo ofdview_tests -- -r`。
  跳过它照样能编译，但产出的 DLL 导入的是今天的入口点而不是 thunks 的 —— 那是 XP 加载不起来的
  DLL，`tests/test_pe_compatibility.cpp` 会把它变成失败的测试。
- **CRT 对每个目标只选一次**，内置依赖也照此处理。默认是静态运行时（`/MT`）：DLL 自带 C 运行时，
  导入表里不出现可再发行组件的 DLL；这里成立，因为没有由 CRT 管理的内存跨越公开边界。
  `-DOFDVIEW_STATIC_RUNTIME=OFF` 改为 `/MD`，把可再发行组件留给宿主。
- **`ctest` 会把套件跑两遍**，每个后端一遍：`ofdview_tests_direct2d` 与 `ofdview_tests_gdiplus`
  是同一个可执行文件，由 `OFDVIEW_BACKEND` 指明后端，两者都必须通过。对 Direct2D 自身对象做断言
  的用例被标记为需要它，在 GDI+ 那一轮跳过并计入。

直接运行可执行文件能看单个用例，`--filter <子串>` 按名字筛选，`--skip-backend <direct2d|gdiplus>`
按某一个入口的方式运行：

```bash
./build-x86/Debug/ofdview_tests.exe --filter export_
```

运行以 `N tests, M failures` 结束，`--skip-backend` 运行时其后还会跟一行说明跳过了多少个用例；只要有
检查失败，退出码就非零（命令行本身无效时为 2）。

## 集成控件

链接 `ofdview` 目标并包含 `ofdview/ofdview.h`；宿主把自己的可执行文件和 `ofdview.dll` 放在一起。
整个集成就是三次调用 —— create、open、destroy：

```cmake
add_subdirectory(ofdview)
target_link_libraries(my_app PRIVATE ofdview)
```

```cpp
ofd_view* view = nullptr;
ofd_view_create(hwnd, nullptr, &view);          // 作为你窗口的子窗口
ofd_view_open(view, L"C:\\docs\\sample.ofd");   // 状态码说明失败原因
MoveWindow(ofd_view_hwnd(view), 0, 0, width, height, TRUE);
...
ofd_view_destroy(view);                         // 在你的框架窗口被销毁之前
```

控件自己绘制，只读取发给自己的消息（`WM_PAINT`、`WM_SIZE`、`WM_MOUSEWHEEL`、`WM_KEYDOWN`、
`WM_DPICHANGED_AFTERPARENT`）：宿主像对待其他子窗口一样给它尺寸和位置，希望滚轮翻页就自己把
滚轮消息转发过来。它从不泵消息、从不创建线程，也从不销毁自己。每次调用都属于拥有其窗口的线程，
什么都不抛异常：失败以 `ofd_status` 返回（`OFD_OK` 为 0，所有失败都是正数），文本在
`ofd_view_last_error()` 里，UTF-8 编码。

### 选项，以及由哪个后端绘制

```c
ofd_view_options options = {0};
options.struct_size = sizeof options;
options.backend = OFD_BACKEND_AUTO;            // 默认值，全零结构体请求的就是它
ofd_view_create(hwnd, &options, &view);
ofd_backend selected = ofd_view_backend(view); // OFD_BACKEND_DIRECT2D 或 OFD_BACKEND_GDIPLUS
```

`OFD_BACKEND_AUTO` 能建 Direct2D 就用它，否则用 GDI+。指名某个后端就只会得到那一个 ——
`OFD_E_BACKEND_UNAVAILABLE` 而不是悄悄换掉 —— 唯一的例外是机器上根本没有 Direct2D（缺它自己的
DLL）：即使指名了它，文档照样通过 GDI+ 显示，`ofd_view_backend()` 与 `OFD_EVENT_BACKEND_SELECTED`
消息会说明这一点。
`background_argb` 是纸张颜色（0 表示默认的不透明白色，不透明表面用不上 alpha 0），`page_gap_dip`
是页间留白（0 是页面相接，不是默认的 12）。这个选择在创建控件时定下，之后不再改变：字体、解码后
的图像和表面都属于创建它们的后端；后端彻底失败会以 `OFD_EVENT_ERROR` 报告 —— 正确做法是销毁
控件，再创建一个指名另一个后端的新控件。

`OFDVIEW_BACKEND`（`direct2d` 或 `gdiplus`）只为 AUTO 替换这一选择，用于测试运行或现场诊断。
Direct2D 是在某次运行真的要建立它时才第一次通过 `LoadLibrary` 解析的，所以用 GDI+ 的宿主根本
不会映射 `d2d1.dll`；本项目也不导入 `d3d11.dll` 或 `dxgi.dll`，因为 Direct2D 一侧是针对 1.0 的
渲染目标写的。两个后端在几何和排版上一致，不保证像素相同。缺字时，GDI+ 用自己的候选列表，
Direct2D 用 DirectWrite 的系统回退（优先 `IDWriteFontFallback`，不可用时用基础文本布局取得替代字体）。
两者都保留文档写出的步进和字形索引。细节见 [`docs/ofd-semantics.zh-CN.md`](docs/ofd-semantics.zh-CN.md)。

Direct2D 的兼容基线是 **Windows 7 SP1（无需 KB2670838）**。初始化和内嵌字体只要求基础的 `IDWriteFactory`。
在新版 Windows 上屏蔽高版本接口能测试窗口绘制和 PNG 导出，但不能代替 Win7 实机验证。现场验收时，
先用 `--backend direct2d` 打开文档检查窗口绘制，再运行下列命令，确认日志报告 `backend direct2d` 且生成有效 PNG。
只看到导出成功并不够，因为也可能实际使用了 GDI+。

```cmd
ofdview_demo.exe --backend direct2d --report-modules --export-png fapiao.ofd win7.png
```

### API 一览

| 函数 | 作用 |
| --- | --- |
| `ofd_view_create` / `ofd_view_destroy` | 把控件创建为调用者窗口的子窗口（选项可选，由 `struct_size` 版本化），并销毁它 |
| `ofd_view_hwnd` / `ofd_view_backend` | 控件的窗口，以及自创建起固定的绘制后端 |
| `ofd_view_open` / `ofd_view_close` | 从 UTF-16 路径打开一个 OFD 包，或关闭已打开的那个 |
| `ofd_view_page_count` / `ofd_view_current_page` / `ofd_view_go_to_page` | 页数（从 0 计）、当前页、翻到某一页 |
| `ofd_view_outline_count` / `ofd_view_outline_first` / `ofd_view_outline_at` | 文档大纲，以链表节点交出：标题、目标页、目标区域、父/子/兄弟指针 |
| `ofd_view_set_zoom` / `ofd_view_zoom` / `ofd_view_fit` | 缩放（1.0 为 100%，限制在 0.1–8.0），以及适应宽度／适应页面／实际大小 |
| `ofd_view_last_error` | 最近一次失败的文本，UTF-8 编码 |
| `ofd_view_set_event_callback` | 后端已选定、文档已打开、页面改变、缩放改变、错误 —— 同步，在触发它的线程上 |
| `ofd_view_render_to_bitmap` / `ofd_view_free_bitmap` | 把一页离屏渲染到白底上的预乘 32bpp BGRA 并报告 DPI；缓冲区底层用 `CoTaskMemFree` 释放 |
| `ofd::View` / `ofd::Error` | `ofdview.hpp` 中的 RAII 包装及其异常；`render_to_png` 通过 WIC 或 GDI+ 将该导出编码为 PNG |

头文件完整记录了每个调用的约定，包括每个 `ofd_status` 的失败类别以及导出的像素是什么。

### C++ 包装

`include/ofdview/ofdview.hpp` 是同一个控件作为只能移动的 C++ 值，随其生命周期销毁窗口并抛出
`ofd::Error`（携带 `ofd_status` 的 `std::runtime_error`）：

```cpp
ofd::View view(hwnd);
view.open(L"C:\\docs\\sample.ofd");
view.fit(OFD_FIT_WIDTH);
view.render_to_png(L"C:\\docs\\page-1.png");    // 当前显示的页面，按控件的 DPI 与缩放
```

导出把密度写进 PNG 的 `pHYs` 块，所以 `width / dpi * 25.4` 就是页面宽度（毫米），在 150% 显示器上
导出的页面会按 A4 打印而不是它的 150%。宿主自己打印那个 C 位图时，也应当以同样方式把 `dpi` 交给
打印 API。

### DLL 导出什么

每个函数在头文件里都以 `OFD_API` 声明 —— x86 上是 `__stdcall`，x64 上什么也不加 —— 但导出名字在
两种架构上都不带修饰：`src/api/ofdview.def` 按头文件声明的名字列出它们，因此 32 位构建上
`GetProcAddress(GetModuleHandleW(L"ofdview.dll"), "ofd_view_open")` 同样能取到 —— `GetProcAddress`
要的是模块句柄和 ANSI 名字。除此之外不导出任何东西：解析器、排版过程和两个后端的 C++ 符号都不会
离开 DLL。

## 文档 API（无窗口）

`include/ofdview/ofd_doc.h` 是同样的页面，但完全没有窗口，形制是 pdfium 的 —— 初始化、加载、
查询页面、渲染到你自己的缓冲区、关闭：

```c
ofd_init_options options = {0};
options.struct_size = sizeof options;
options.backend = OFD_BACKEND_AUTO;
ofd_init(&options);                              // 每个将要打开文档的线程调用一次

ofd_doc* document = NULL;
ofd_doc_open(L"C:\\docs\\sample.ofd", &document);

double width_pt = 0.0, height_pt = 0.0;
ofd_doc_page_size(document, 0, &width_pt, &height_pt);   // 点：1/72 英寸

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

每个调用都返回 `ofd_status`，什么都不抛异常；调用线程最近一次失败在 `ofd_last_error()`，其文本在
`ofd_last_error_message()`，一次成功的调用会清除两者。`ofd_page_render` 把页面等比缩放进你的框、
按 0/90/180/270 旋转，写出白底上的预乘 32bpp BGRA，纸张没有覆盖到的地方原样保留，因此可以把多页
拼接进一张位图。

绘制出的页面就是控件显示的页面 —— 同一个解析器、同一次排版，在同一个后端下就是同样的像素（测试
套件逐字节断言）。大纲（`ofd_doc_outline_first` 等）是文档自己的链表节点，有效期到文档关闭为止；
控件为它显示的文档交出同一批节点。

| 函数组 | 作用 |
| --- | --- |
| `ofd_init` / `ofd_shutdown` / `ofd_init_backend` | 初始化调用线程并定下其后端，由 `ofd_init_backend` 返回；引用计数按线程计 |
| `ofd_doc_open` / `ofd_doc_open_memory` / `ofd_doc_close` | 从 UTF-16 路径或从字节打开一个包，并关闭它 |
| `ofd_doc_page_count` / `ofd_doc_page_size` / `ofd_doc_backend` | 页数、某页以点计的尺寸，以及绘制它们的光栅化器 |
| `ofd_doc_outline_first` / `ofd_doc_outline_count` / `ofd_doc_outline_at` | 文档大纲，以链表节点交出，或按文档顺序编号访问 |
| `ofd_page_open` / `ofd_page_close` / `ofd_page_size` | 单个页面，句柄保留共享的不可变排版结果 |
| `ofd_page_report` | 页面中存在、但未按标准所写的方式读到的内容 |
| `ofd_page_render` | 把页面画进调用者的表面，落入一个框内，可旋转、可裁剪 |
| `ofd_surface_init` / `ofd_surface_alloc` / `ofd_surface_free` | 调用者自己的缓冲区，或由库分配的一个 |
| `ofd_last_error` / `ofd_last_error_message` | 调用线程最近一次失败的状态与文本 |

## 演示程序

`ofdview_demo.exe` 是一个朴素的 Win32 宿主：工具栏（Open、Prev、Next、含适应宽度与适应页面的
缩放下拉框）、页面列表，以及一个说明文档有多少页、由哪个后端在绘制的指示器，控件占据窗口其余部分；
文档有大纲时左侧出现树形窗格，激活条目即跳到对应页。它可以从文件对话框、命令行或拖放打开一个包，
并且是每显示器 DPI 感知的。

`--backend auto|direct2d|gdiplus` 为这次运行选定光栅化器（选择只做一次，比较两者就是跑两遍）；
`--export-png <in.ofd> <out.png>` 渲染第一页后退出，不显示窗口也不弹消息框 —— 冒烟测试驱动的正是
它；`--report-modules` 列出这次运行在第一页前后真正映射了哪些系统 DLL。

## 已知限制

这里没有一条是待发现的缺陷；每一条都是本版本的取舍。

- 没有文字选择、复制、搜索、表单域、签名验证、多媒体或 3D，也没有印章以外的注释。印章按其
  `StampAnnot` 的位置绘制、按该印章声明的 `Clip` 切片裁剪 —— 这正是骑缝章在一叠文件的每一页上
  显示同一印记的一条窄带的方式 —— 本身不带 alpha 通道的印章图片会抠掉近白像素。印记按文档携带的
  方式读取：签名值里内嵌的小 OFD 包，或者 DER 包裹的图片 —— PNG、JPEG，或 `SES_Seal` 指名的 BMP
  （iOFD 和电子发票签章软件所写的）。签名本身从不验证，所以屏幕上的印章说明不了文档的任何事。
- 任何地方都没有文字 API：显示列表只绘制字形，不保留字符。需要字符的宿主自己读取页面的
  `Content.xml`。
- 不做编辑、不做保存、没有打印对话框：打印是宿主的事，从 `ofd_view_render_to_bitmap` 及其报告的
  DPI 出发。
- 除文档自己指名的（`CGTransform`）之外没有复杂 OpenType 特性，也没有彩色字体。裸 CFF 子集
  （没有 sfnt 包装）两个后端都无法加载，总会被替换。
- `GouraudShd`、`LaGourandShd` 和 `Pattern` 不画：退回元素自身携带的纯色。图像的 `Border` 与
  `Substitution` 只建模，不绘制、不选用。注释、附件、扩展、书签和动作只从 schema 建模、不绘制；
  阅读器把哪些大纲条目展开不写回文档。
- 竖排只做到文档所说的那么多：`CharDirection` 会被遵守，`ReadDirection` 按写出值读取并保留，但自己
  不提供任何步进；像排版工人那样排的页面（标点挪进字格、注音、混合分栏）不是。
- 仅限 Windows，且控件是单线程的：每次调用都属于拥有其窗口的线程。后端在创建时固定，两者绘制的
  也并非完全相同的像素 —— GDI+ 逐字形绘制文字，精确但调用次数比 DirectWrite 多。
- 除页面之外没有 UI：没有工具栏、菜单或滚动条；滚轮、翻页键和宿主自己的控件就是导航手段。

## 代码

```
include/ofdview/    公开的 C API（ofdview.h、ofd_doc.h、ofd_outline.h）和 C++ 包装
src/ofd/schema/     标准的对象模型：每个 schema 文档一个头文件，以及它的解析器
src/ofd/            与平台无关的模型、ZIP/DEFLATE、XML、排版，以及 paint_page.cpp ——
                    读取显示列表并发出 canvas 调用的翻译层
src/doc/            文档模型（包、资源、印章、页面、大纲）与文档 API 的实现 ——
                    自身不带光栅化器
src/render/         光栅化接缝（canvas.hpp、fonts.hpp、images.hpp、device.hpp）和两个 sink：
                    d2d/ 与 gdiplus/
src/view/           控件：窗口、输入、滚动与绘制，建立在一个文档模型之上
src/api/            C API 的实现：不抛异常的边界
demo/               Win32 演示宿主
tests/              测试框架、测试用例和合成的 OFD 测试数据
third_party/        内置依赖（submodule）
```

一页由 `src/ofd/paint_page.cpp` 走一遍，把每一处 OFD 词汇（单元的 CTM、`HScale`、转向的字形、
写成文字的裁剪区、二值掩码、扫过整页的渐变）解析掉，然后发出 `Canvas` 调用；后端只实现
`Canvas`、`FontLibrary` 和 `Images`，从不读取显示列表。`CMakeLists.txt` 在配置期强制这条规则，
规则本身写在 `src/render/canvas.hpp` 顶部。因此另一个光栅化器就只是一个 sink —— PDF 输出、打印、
Skia 和 Cairo 是预留而非实现。

测试用例是按名字注册的普通函数：

```cpp
#include "test_framework.hpp"

TEST(my_case) {
  CHECK(condition);
  REQUIRE(must_hold_or_skip_the_rest);
  CHECK_EQ(actual, expected);
}
```

对 Direct2D 自己的 render target 或字体库做断言的用例 —— 那些是 `Backend` 接口刻意不暴露的 ——
改用 `TEST_REQUIRES_BACKEND(Direct2D, name)` 声明：它在 Direct2D 入口运行，在 GDI+ 那一轮跳过并计入。

## 约定

- C++20，MSVC `/std:c++20 /permissive- /W4 /WX`。
- 内部文本编码为 UTF-8；Win32 边界为 UTF-16。
- `src/ofd` 之下的任何东西都不得包含 Windows 头文件；`src/render` 之下除 `CMakeLists.txt` 列出的
  表面文件外，都不得点名显示列表。
- schema 类型位于 `namespace ofd::schema`，保留 XSD 的名字（`CT_Text`、`Page`、`TextObject`），
  且绝不包含渲染头文件：它们说明文档写了什么，而 `layout*.cpp`、`resources.cpp`、`package.cpp`
  和 `signature.cpp` 说明阅读器画什么。
- 源文件为 UTF-8，并以 `/utf-8` 编译；其中的非 ASCII 字符出现在注释和测试数据的字符串字面量里。

## 细节在哪里

- **[`docs/ofd-semantics.zh-CN.md`](docs/ofd-semantics.zh-CN.md)** —— 标准留下的每一处空间这个
  阅读器是怎么读的：文字、字体与书写方向；路径、描边与绘制方式；渐变与颜色；图像；组、图层与页面
  顺序；诊断。
- **[`docs/superpowers/specs/`](docs/superpowers/specs)** —— 每项功能一份设计文档。
- **[`TODO.md`](TODO.md)** —— 代码里已知的、有意保留的技术债。
