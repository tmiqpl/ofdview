# TODO 第一批：四条可立即收口的欠账（设计）

日期：2026-12-09
状态：已实施（2026-12-09）
范围：`TODO.md` 的十一条开放项中，四条小、自足、不牵动像素与 ABI 的：

1. 没有任何断言证明镜像头的子系统版本是 5.01
2. `begin_frame` 不按新尺寸重建 surface
3. `ofd::Frame` 没有生产者
4. 导出 PNG 的密度（`pHYs`）没有测试

不做：两处性能债（矩形 clip 的层、半透明组的 surface）、XP 上的 GDI+ PNG 写出、回退字体
按 run 尺寸绘制、两条未复现的 flake。它们各自要有独立的决定，另开一轮。

## 为什么是这四条

其余七条里，两条在等一个不复现的失败，四条要改写出路径或显示列表的形状，一条要往 segment 上
加缩放——各自都能吃掉一整轮。这四条反过来都只碰自己那一小块，能用一条测试把结论钉住，且彼此
不共享代码。`TODO.md` 自己的开篇也说，这些都不是今天用户可见的缺陷：本批做完，清单少四条，
测试面多三道护栏，产品行为只变一处——一个本来就该重建而没有重建的 surface。

## 1. XP 子系统版本断言

`tests/test_no_d3d_imports.cpp` 已经在手解 PE 的导入目录，证明三个二进制不导入 XP 没有的东西。
它不证明镜像头写的是 5.01：那个数来自 `Directory.Build.props` 的
`WindowsTargetPlatformMinVersion` 经 YY-Thunks 写入，属性被改、thunks 包升级后猜法变了，导入测试
全绿而 DLL 在 XP 上加载不了。条目的最小修法就是这个测试顺手读 COFF 可选头的
`MajorSubsystemVersion` / `MinorSubsystemVersion`，断言 `(5, 1)`。

已实测：`ofdview_tests.exe`、`ofdview_demo.exe`、`ofdview.dll` 三个都是 PE32、`(5, 1)`。

它是回归护栏，写下来即是绿的，没有 RED 可看。要证明它有力量，做一次变异：构建时加一个全局
MSBuild 属性 `-- -p:WindowsTargetPlatformMinVersion=6.2`，不必改任何文件；重建后镜像头读出来的
是 **6.00**（6.2 的请求链成 6.00，不是 6.02），断言应红；再去掉这个开关重建，恢复 5.01。这次
变异只在本机做，不进提交。

## 2. `begin_frame` 按需重建 surface

`D2dBackend::begin_frame` 只在 `!target_` 时建面，`GdiPlusBackend::begin_frame` 只在
`surface_ == nullptr` 时建面；尺寸变了就沿用旧面——Direct2D 把新画面裁在旧尺寸里，GDI+ 把旧面拉伸
到新客户区，而 `end_frame` 把这两种都当成一次成功的呈现。今天不可达，因为控件在 `WM_SIZE` 上重建、
导出自己建 target，但 seam 的契约比签名承诺的窄。

修法：`begin_frame` 记下尺寸后，如果已有面而它的像素尺寸与请求不符，就重建——Direct2D 调
`make_target()`（它自己先 `release_target()`），GDI+ 调已有的 `rebuild_surface()`；建不出来时
走今天一样的失败路径（`frame_failure_` 与 `nullptr`，由 `end_frame` 报出）。`src/render/backend.hpp`
的契约注释补一句：一次 `begin_frame` 对应一个该尺寸的面。

观测方式：不读窗口像素（DWM 下会抖）。Direct2D 已有 `target_for_testing()`（拿得到
`GetPixelSize()`），GDI+ 已有 `surface_bitmap_for_testing()`（拿得到回读位图的宽高），两个后端各用自己的，
不加新钩子。
测试：`attach(320, 240)`、画一帧、断言匹配 320x240；然后直接 `begin_frame(400, 300)`（不调
`resize()`）、断言匹配 400x300——这一句在修之前是红的。

## 3. 删掉 `ofd::Frame`

`src/ofd/paint_page.hpp` 声明 `Frame`（`span<const PagePlacement>` 加背景色），注释自己说没有生产
代码构造它，留着的理由是"给将来的打印/导出循环与测试一个形状"。grep 确认：生产代码不构造，只有
`tests/test_backend.cpp` 用它给自己的 `paint_frame` 帮手包一层参数；`paint_page` 实际收的是
`DisplayList`、`Device` 和 `PagePlacement`。一个没有生产者的容器就是一份没人执行的契约。

修法：删掉结构体，测试的帮手直接把参数换成 `std::span<const PagePlacement>` 与背景色；用例的
断言逐条不变。同名的 `ofd::Frame` 与 `layout_internal.hpp` 里 `using Frame = Matrix` 的另一个
`Frame` 无关，后者不动。

## 4. PNG 的密度

`detail::write_png`（`include/ofdview/ofdview.hpp`）走 WIC 的 PNG 编码器，`SetResolution(bitmap.dpi)`
把它写成 `pHYs`；`export_bitmap_reports_the_dpi_it_was_rasterised_at` 只断言了位图结构体里的字段，
`tests/` 里没有一个用例读回文件里的块。

修法：在 `tests/test_export.cpp` 加一例——造一个 `ofd_bitmap`（宽高、stride、`dpi = 150`、像素），
`detail::write_png` 写到临时文件，按 PNG 的块表逐块走，找 `pHYs`，断言两个方向都是
`150 / 0.0254 = 5905.5` 像素每米被编码器截断后的 `5905`、单位字节为 1（米）。它测的是写出的文件，
不是编码器的实现；但 5905、第二个用例的 3779 和那个单位字节一起钉住的是 WIC 的截断，所以将来把写出
换成会四舍五入的写出器（GDI+ 就是那样），这个用例的期望数字要跟着改。

不测：GDI+ 的写出路径（那是 XP 那一条的活）。

## 约束与验收

- `/W4 /WX /permissive-`、C++20、两套 CTest 入口（direct2d / gdiplus）全绿
- 除第 2 条修的就是那个 bug，其余行为、像素、错误串逐字不变
- 第 1、4 条只动测试；第 2 条动两个后端与 `src/render/backend.hpp`；第 3 条动一个头文件与一个测试文件
- 每一条一个提交，做完整支复审

## 留给实施者的

- 第 1 条的变异证据怎么记录（做一次、写进报告即可）
- 第 2 条的测试用既有的 `target_for_testing()` 与 `surface_bitmap_for_testing()`，两个后端各取其一
- 第 4 条临时文件的清理方式，与该文件既有的 RAII 习惯一致
