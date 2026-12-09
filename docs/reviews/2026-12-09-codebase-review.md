# ofdview 代码审查报告

- 日期：2026-12-09
- 版本：`master` @ `8f135a8`（PR #10 合并后，工作树干净）
- 范围：`src/**`、`include/**`、`tests/**`、`CMakeLists.txt`、`Directory.Build.props`、`docs/ofd-semantics.md`、`README*.md`、`TODO.md`（约 2.2 万行产品代码 + 2.65 万行测试）
- 方式：四路独立只读审查（OFD 解析/排版、渲染后端、API/文档/控件、测试与构建），关键结论由审查者逐条复核；未修改源码

## 1. 基线

| 检查 | 结果 |
| --- | --- |
| `ctest -C Debug`（两后端，串行） | 2/2 通过：Direct2D 772 例 0 失败；GDI+ 652 例 0 失败（120 例 Direct2D 专属按设计跳过） |
| `ctest -C Debug -j2` | 2/2 通过（本次未触发并发问题，见 §5.4） |
| 编译选项 | `/W4 /WX /permissive- /utf-8`，`src`、`tests`、`demo` 全部开启 |
| 静态扫描 | `src`/`include` 内无 `TODO/FIXME/HACK`；无 `strcpy/sprintf/alloca`；`new/delete` 共 25 处 |

结论：**主干可构建、可测试、当前为绿**。以下问题均不是回归，而是既有代码中的真实缺陷与契约漂移。

## 2. 总体结论

架构分层（`ofd` 解析/排版 → `display_list` → `render` 双后端 → `doc` → `api`/`view`）保持得很好，源码里大量"为什么这样做"的注释和测试是同类项目中少见的。**没有发现内存破坏、释放后使用或注入级的 Critical 缺陷**；所有断言边界（ZIP、inflate、XML、数值、递归深度）都检查过，防护是真实存在的，不是姿态。

需要处理的集中在三处：

1. **不可信输入下的拒绝服务**：签名/seal 解析存在二次方级扫描，以及按 `StampAnnot` 数量整体复制 seal 包。OFD viewer 的输入天然不可信（发票/电子公文），这一项应在下一个版本前修掉。
2. **文档与实现互相矛盾**：`Boundary` 是否裁剪、命名后端是否回退、`ofd_init` 是否负责 COM 线程初始化——三处都是"头文件/文档说 A，代码做 B"，且 README 又声明头文件是权威。
3. **测试可信度缺口**：DLL/XP 承诺的 6 个用例在缺 DLL 时静默跳过仍报 `[ OK ]`；`note_skip` 完全不计入统计（本机就有实例：GDI+ 运行里 `gdiplus_text_survives_reset_document` 打印了跳过并报 0 失败）；3 个固定临时文件名与 `ctest -j2` 天然冲突。

## 3. 亮点（已复核）

- **归档解析防御完整**：`zip.cpp:69-81` 所有偏移/长度走 `uint64` 的 `checked_slice`；ZIP64、多盘、加密、未知压缩法在取值前拒绝（`zip.cpp:200-250`）；解压后同时复验尺寸与 CRC32（`zip.cpp:290-310`）。
- **inflate 不信声明长度**：64 KiB 分块、多给 1 字节使越界可观测、拒绝尾随输入、上限在目录解析期也强制（`inflate.cpp:72-118`、`zip.cpp:245`）。
- **数值与递归边界成体系**：`numbers.hpp:34` 拒绝 NaN/inf；`DeltaX/DeltaY` 游程展开上限 10 万且用防溢出减法（`schema/page.cpp:495-528`）；递归深度三处独立设限（`layout_internal.hpp:236`、`schema/document.cpp:113`、`schema/page.cpp:694`）。
- **XML 安全默认**：`parse_default | parse_declaration`，不解析 DOCTYPE、不加载外部实体，声明非 UTF-8 直接拒绝（`xml.cpp:196-222`）。
- **后端资源纪律**：`D2dCanvas`/`GdiPlusCanvas` 析构强制回退图层/状态栈（`d2d_canvas.cpp:169-176`、`gdiplus_canvas.cpp:262-274`）；D2D 导出用 `ClearTarget` 作用域守卫，抛异常也不会把位图留在死 target 上（`d2d_backend.cpp:290-298`）。
- **C 边界无异常外泄**：`guard()` 枚举了下层全部异常类型（`ofd_doc_api.cpp:107`）；句柄用共享 `Liveness` 标志，关闭后的页句柄返回 `OFD_E_INVALID_ARG` 而不是读已释放内存（`ofd_doc_api.cpp:56-75、196-214`）。
- **可重入性是被显式设计的**：`paint_frame` 在回调可能挤掉布局缓存前先复制页面（`view.cpp:735-748`）；`flush_held_reports` 先换出 vector 再回调（`view.cpp:216-221`）。
- **测试用真实输入而非 mock**：fixture 在内存里生成完整 OFD 包（含 TTF 子集、WIC 编码图片），断言打到真实解析器；只有 `paint_page` 转换层用 `RecordingCanvas`，且每条记录的原语背后都有像素测试。

## 4. 重要问题（建议下一版前处理）

### 4.1 不可信输入 / 资源放大

**I-1 `src/ofd/signature.cpp:75-95`、`:182-214` — 二次方级扫描，可被 ~1 MB 文件拖死加载。** [已复核]
`embedded_package` 对签名值每一个字节偏移尝试 local header，命中后 `zip_size_at` 又反向扫描最多 65 557 字节；构造重复 `PK\x03\x04` 的 1 MB `SignedValue` 约 1.6e10 步。`embedded_image` 对每个 PNG/JPEG 签名向前扫到 blob 末尾，同样可放大。两处都在 `page_layout.cpp:128` 的加载路径上，无超时。影响：打开一张伪造发票即卡死 UI（GDI+ 后端无窗口路径则挂住宿主进程）。修复：先 O(1) 校验 local header 的 name 是否为 `OFD.xml` 再回溯；对候选数量与图片结束符搜索窗口设上限。

**I-2 `src/ofd/signature.cpp:283-284` — 每个 `StampAnnot` 复制整份 seal 包。** [已复核]
`stamp.package = seal;`（`stamp.image = image;` 同理）按 stamp 数量整体复制，`page_layout.cpp:69` 还给每份副本各开一个 `Package` 并排版。几千个便宜 `<ofd:StampAnnot>` + 数百 KB seal 即数十 GB 申请；且复制在 `try` 之外，会以 `bad_alloc` 逃出文档声明"Never throws"的 `signature.hpp:50`。修复：seal/blob 用 `std::shared_ptr<const std::vector<std::byte>>` 共享一次，并对 stamp 数量或 `seal字节 × stamp数` 设上限。

**I-3 `src/api/ofd_doc_api.cpp:506` — `ofd_surface_alloc` 缺少兄弟函数同款的 row 宽度守卫。** [已复核]
`surface->stride = width * 4;` 在 `int` 里算，`width > 536 870 911` 时是有符号溢出（UB）；`ofd_surface_init`（`:465-472`）却明确拒绝这种宽度。负 stride 会让 `doc_core.cpp:267` 的同式比较再次溢出并通过，`copy_into`（`doc_core.cpp:119-125`）按负 stride 倒着算地址 → 越界写。可达性低（x64 上还需 2 GB 以上分配成功），但一旦发生是静默内存破坏。修复：照抄 `ofd_surface_init` 的三行守卫。

### 4.2 文档 / 契约与实现不一致

**I-4 `docs/ofd-semantics.md:71-83` 与 `src/ofd/layout_composite.cpp:196-206` — `Boundary` 到底裁不裁。** [已复核]
文档明确说单元自身的 `Boundary` "不裁掉边缘墨迹"，只裁页框与页块边界；代码却为每个写了 `Boundary` 的对象压 `ClipItem`（仅跳过覆盖整页的），注释还写明"这个裁切是刻意的，贴边描边会丢一半"，并有测试钉住（`test_layout_geometry.cpp:1540-1545`、`test_view.cpp:42-46`）。两者必有一错，而错的一侧都会让真实发票上的描边框/旋转样例缺角。修复：先定规则，再改另一侧——要么去掉按对象的 push（保留"零面积不显示"），要么重写文档段落。

**I-5 `include/ofdview/ofd_doc.h:16-18` — "`ofd_init()` 是创建栅格化 COM 单间的线程"不成立。** [已复核]
`ofd_init`（`ofd_doc_api.cpp:229-249`）只记录后端选择，全树仅两处 `CoInitializeEx`，且都是**进程级** once（`d2d_factory.cpp:19-26`、`ofdview.hpp:78-86`）。COM 单间是按线程的，于是进程内第二个未初始化的线程上：`OFD_BACKEND_AUTO` 静默退到 GDI+（`backend.cpp:206`），命名 Direct2D 则返回 `OFD_E_BACKEND_UNAVAILABLE`/抛异常，而头文件恰恰鼓励"多文档、多线程"。修复：在 `ofd_init` 做每线程 `CoInitializeEx`，线程最后一个引用释放时 `CoUninitialize`，保留"已在别的单间不算错误"的规则。

**I-6 三个公开头文件承诺"命名后端绝不换成另一个"（`ofd_status.h:65`、`ofdview.h:117`、`ofd_doc.h:47-48`），代码在缺 `d2d1.dll`/`DWrite.dll` 时强制换 GDI+（`backend.cpp:191-207`）。** [已复核]
README 记录了这条替换（README:126-133），但 README:166-167 又称头文件为权威，头文件因此是错的。修复：改三处注释，写明"库缺失"这一例外，并指向 `ofd_view_backend()`/`ofd_doc_backend()`。

### 4.3 渲染一致性与失败路径

**I-7 `src/render/gdiplus/gdiplus_canvas.cpp:338-350` — GDI+ 轴向渐变忽略 `Spread`，默认平铺而非夹取。** [代码已复核；GDI+ 构造默认值为公开文档行为]
`LinearGradientBrush(start, end, c0, c1)` 之后从未 `SetWrapMode`（全树唯一一处 `SetWrapMode` 在 `:439` 的 `TextureBrush`），GDI+ 该构造默认 `WrapModeTile`；而 `Shader::spread` 在 D2D 走 `extend_mode()`（`d2d_canvas.cpp:91-115、280`）。凡是坡道轴短于对象的文档，GDI+ 出现重复色带、D2D 显示端色——正好与 `docs/ofd-semantics.md:88-91` 的映射相反，且 `test_gdiplus_canvas.cpp` 只覆盖径向分支，没有守卫。修复：构造后 `SetWrapMode(Pad→Clamp, Repeat→Tile, Reflect→TileFlipX)`，并补线性渐变的像素测试。

**I-8 `src/render/gdiplus/gdiplus_canvas.cpp:182-196` + `gradient_raster.cpp:20-62` — `Repeat`/`Reflect` 的径向渐变在 GDI+ 上直接丢墨。** [已复核]
`PathGradientBrush` 只画椭圆内的部分，`pad_colour()` 仅对 `Pad` 补色；软件坡道（`radial_position`）两端都 `clamp` 到 `[0,1]`，等于永远 `Pad`，且只用于填充。结果：非 `Pad` 的径向渐变只有 D2D 的原生画刷守约，GDI+ 上 `r1` 以外透明、描边两侧近似还互不一致。修复：在 `radial_position` 内按 spread 折叠参数，并让非 `Pad` 径向（填充与描边）都走软件坡道。

**I-9 `src/render/gdiplus/gdiplus_canvas.cpp:596-618` — 失败后留下无法恢复的 `Scratch`，下一帧空指针崩溃。** [已复核]
`Gdiplus::Graphics` 构造失败时只 `surface.graphics.reset()`，`bitmap/width/height` 仍保留；该 depth 的下一次复用条件（`:591`）为假，直接 `*surface.graphics`（`:617`）→ 崩溃。修复：与位图失败分支一致地清空 `bitmap/width/height` 再返回。

### 4.4 测试与构建的可信度

**I-10 `tests/test_no_d3d_imports.cpp:290-362` 的 6 个用例在 DLL 缺失时静默 `return`，而 `CMakeLists.txt:215` 的 `add_dependencies` 只带了 `ofdview_demo`，没带 `ofdview`。** [已复核]
README 的头号卖点（XP、subsystem 5.01、无 api-ms-win- 导入、无 CRT 依赖）只由这 6 个用例守着；日常只构建 `--target ofdview_tests` 时目录里没有 DLL，6 个用例全部打印 `[ OK ]`，且 `the_images_ask_windows_xp` 静默退化成"只看测试 exe"仍能通过。修复：`add_dependencies(ofdview_tests ofdview_demo ofdview)`，缺失制品时按 `note_skip` 打印并计入跳过数（或直接失败）。

**I-11 `tests/test_doc_api.cpp:198、396、702` 使用固定临时文件名，其余文件都用 PID+计数器。** [已复核]
`ofdview_doc_open_test.ofd` 等三处固定名，而两个 ctest 条目跑同一个 exe，`ctest -j2` 或两份 worktree 并行时即同路径互相覆盖。本次 `-j2` 未复现，但形状与 `TODO.md` 记录的两次"失败过一次、再没复现"完全一致。修复：改用已有的 `TemporaryPackage`/`TemporaryFile`。

**I-12 `tests/test_framework.hpp:99-133` + 5 份 `note_skip` — 运行时跳过对 harness 不可见。** [已复核]
`run_all` 只统计后端跳过；`note_skip` 只打印一行，用例仍算 `[ OK ]`，汇总仍是 `0 failures`。本机 GDI+ 运行即有实例（`LastTest.log` 中 `gdiplus_text_survives_reset_document` 打印跳过仍计 0 失败），`test_gdiplus_text.cpp:884-889、1031-1035、1065-1068` 更是在断言之前返回；约 20 处 `read_installed_font` 守卫同理（如依赖 SimSun 的 `test_d2d_fonts.cpp:603-615` 在纯英文系统上可以永远不断言）。修复：加 `SKIP("why")` 抛 `SkipTest`，计为 `[ SKIP ]` 并汇总；机器已有后端跳过的机制可直接复用。

**I-13 `tests/test_doc_api.cpp:388-470` — 跨两条独立缩放路径要求逐像素零容差。** [已复核，与 `TODO.md` 已记录项同一根因]
控制端与文档 API 的缩放差在第 4 位小数（1.0000 vs 1.0001），目前靠"蒙版图层的连续抗锯齿"掩盖；`PushAxisAlignedClip` 一上就暴露为 377 像素、最大差 12。等于把"某个渲染实现细节"钉成了契约。修复：比较改用套件其它用例同款容差（`test_view.cpp:594-600` 用 >2），或让两条路径共用一个缩放来源。修 `TODO.md` 的 mask 层优化之前必须先做这一步。

## 5. 次要问题

### 5.1 解析与布局
- `layout_text.cpp:214-227` 的注释、`docs/ofd-semantics.md:9` 与实现（重复最后一个 `DeltaX`）矛盾，`display_list.hpp:129-133` 和测试支持实现——两处文字是旧的。
- `display_list.cpp:34-45` `place_run` 缩放 origin/size/advances/offsets，却漏掉 `stroke_width_dip`、`dash`、`dash_offset_dip`，而 `append_path`（`:58-62`）缩放了；0.3× 放置的印章里空心文字描边会粗 3 倍。
- `package.cpp:265-275`：`PageArea` "存在但读不懂"会拒绝整个包，而"缺失"却被容忍——损坏框比缺失框更糟，违背 `read.hpp:5-11` 的规则。
- `resources.cpp:160`：`to_draw_param` 在 `merge` 之前解析颜色，`DocumentRes` 里引用 `PublicRes` 的 `ColorSpace` 会静默落到按分量数猜的启发式（`paint.cpp:60-76`），可能把调色板索引解成错色。
- `schema/read.cpp:295-310` 的截断条目说明与 `count()`（`read.hpp:88-90`）不符，`page_layout.cpp:100` 因此少报。

### 5.2 渲染
- `d2d_canvas.cpp:242`（PER_PRIMITIVE 抗锯齿）vs `gdiplus_canvas.cpp:316`（二值 `SetClip`）：两后端裁剪边缘差一条抗锯齿边。
- GDI+ 图片缩放用双三次（`:42`）、D2D 用双线性（`:355、419`），印章图这类放大图可测出差异。
- `d2d_canvas.cpp:246、490`：`PushLayer` 成功但 `layers_.push_back` 抛异常时无人记账，之后每帧 `D2DERR_WRONG_STATE`，而 `lost()` 不认为可恢复。
- `d2d_fonts.cpp:44-98`：`PathSink` 里的 `bad_alloc` 会穿过 DirectWrite 栈帧，属未定义行为。
- `gdiplus_fonts.cpp:410-440`：GDI 拒绝的内嵌字体返回 `advance()==0` 和空轮廓，无 advance 的字形索引 run 会全叠在一个笔位上、描边文字什么都不画。

### 5.3 API / 控件
- `ofd_surface_init`（`:469、475`）把负 stride 当"紧凑"处理，与 `ofd_doc.h:250-254`（短于一行应报 `OFD_E_INVALID_ARG`）不符。
- README:222 称"成功调用会清除错误"，但约 9 个不返回状态的导出从不调 `success()`（如 `ofd_doc_api.cpp:251、259、318、331、348、420`，含 `doc_close`、`page_close`、`outline_count`、`doc_backend`、`surface_free`）；宿主在成功的 `ofd_doc_page_count` 之后仍会读到上一次失败。
- `ofdview_api.cpp:331-334` 用未清除的 `core->last_error` 解释本次渲染，会把上一次失败的文案当成本次原因（`TODO.md` 记录了另一处同类）。
- `ofdview.h:109` 的 `ofd_event_cb` 没有调用约定，而所有导出都是 `OFD_API`（x86 `__stdcall`）；宿主按 Win32 惯例写 `CALLBACK` 就会栈失衡。
- `view.cpp:862-950` 无 `WM_GETDLGCODE`：对话框宿主里 `IsDialogMessage` 会先吃掉方向键，`ofdview.h:59-62` 承诺的方向键滚动失效。
- `view.cpp:72-84` 与 `:317-330`：`WHEEL_PAGESCROLL` 的"一屏"按客户端 DIP 量、却加到文档 DIP 上，4× 缩放时一档只动四分之一屏。
- `view.cpp:875-882` 把 `BeginPaint/EndPaint` 放在同一个 `try` 里，`on_paint` 抛 `bad_alloc` 时 `EndPaint` 被跳过，更新区未验证 → 可能 WM_PAINT 风暴。
- `ofd_view_create` 的文档（`ofdview.h:104-121`）只列后端失败，实现还会回 `OFD_E_INVALID_ARG`/`OFD_E_RENDER_FAILED`（`ofdview_api.cpp:112-134`）。

### 5.4 测试与构建
- `tests/test_layout_resolution.cpp:182` 等 7 处近似 `near` 助手、2 处 `close_to`，有的没有容差参数；建议收进 `test_framework.hpp` 成 `CHECK_NEAR`。
- `test_framework.hpp:102` 按静态初始化顺序执行用例（链接顺序相关），建议按名称排序；`:118-119` 未捕获异常报成 `<harness>:0`，丢了用例名；且没有"失败必须计数并退 1"的自检。
- `tests/test_exports.cpp:113-118` 只读 `ofdview.h`/`ofd_doc.h`，新加到 `ofd_outline.h`/`ofd_status.h` 的导出不会被 `.def` 校验；`doc_header_is_c.c` 也只编译了一个头。
- `CMakeLists.txt:215` 附近测试源是手工列表（`src/render` 用了 `CONFIGURE_DEPENDS` glob），新增 `tests/*.cpp` 不加就静默不编译；缺 zlib 子模块时报错不如加一句 `FATAL_ERROR`。
- `CMakeLists.txt:88-110` 的分层检查是"对原始文件文本"匹配，`src/render` 注释里出现 `hscale`/`mm_to_dip` 也会让 configure 失败；XP subsystem 只由 `Directory.Build.props` 设置，源码树外的 build 目录会静默丢失（只有 ctest 能发现）。

## 6. 审查者搁置的项（未计入结论）

- 重复最后一个 `DeltaX` 还是补 0 才符合 GB/T 33190-2016 表 46——无法读中文表格，只报"仓库里两种说法并存"。
- 图片 `CTM` 非均匀缩放（`2 0 0 0.5`）是否算"盒子的旋转"（`layout_image.cpp:50-56`）——罕见写法，规则已有文档。
- `TODO.md` 已记录的 mask 层/每 depth 图层内存项——不重复上报，仅指出 I-13 是它的前置。
- `xml::attr` 前缀盲匹配（`xml.cpp:250-275`）——有文档声明为有意为之，未找到可利用文档形状。
- `GdiPlusCanvas::restore()` 按层数恢复 vs 析构按 surface 比较——找不到文档可达的错配序列。
- 重复 `BeginDraw` 无 `end_frame`、`font_name.cpp:344` 的 `head` 填充、`CoInitializeEx` 返回值未查——均属契约内误用或有界无害。
- 签名验证本身、XP 上 YY-Thunks 的实际覆盖、子模块 tag 是否真钉住——超出只读审查可证范围。

## 7. 建议处理顺序

1. I-1、I-2、I-3：不可信输入路径，先止血（DoS + 内存破坏）。
2. I-10、I-11、I-12：让测试的"绿"重新可信——否则后面所有修复都缺少有效回归信号。
3. I-7、I-8、I-9：GDI+ 与 D2D 的一致性 + 崩溃路径，补像素测试。
4. I-4、I-5、I-6：定契约（`Boundary` 语义、每线程 COM、命名后端例外），文档与头文件同步。
5. I-13 先行，再动 `TODO.md` 的 mask 层优化；其余次要项按模块顺手清理。

## 8. 复核命令

```bash
ctest --test-dir build-x86 -C Debug --output-on-failure      # 772 / 652+120
ctest --test-dir build-x86 -C Debug -j2 --output-on-failure  # 并发跑两个后端条目
ls build-x86/Debug/ofdview.dll                                # I-10 依赖它存在
```
