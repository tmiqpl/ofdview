# 渲染层整理：去重、收口与一处像素不一致（设计）

日期：2026-12-09
状态：已实施（2026-12-09）
提交范围：`a2f5e82..d9e32fb`（合并基到评审时的分支头，分支 `refactor/render-tidy`；之后的修复另计）
上一份设计：`docs/superpowers/specs/2026-12-08-canvas-render-layer-design.md`（Canvas 接缝、两个
sink 的形状、以及“渲染层只做原语”的规则不变；本文件只改 `src/render` 内部怎么组织）

## 1. 意图与原因

**用户要求**：把 `src/render` 目录下的代码整理一遍，删掉废代码，不合理的改进；范围按推荐为
**A + B**：无损整理，加上修复一处像素不一致缺陷；`TODO.md` 里那两项性能债不在本轮。

**为什么现在**：这份代码的质量已经很高，正因为如此，重复的部分才值得收掉——它们不是随手写的
草稿，而是“下一份同样的实现”的模板。将来加 PDF/打印/sink 时，被抄一遍的就是这些重复。

**调查结论**（24 个文件逐一读过，并用脚本统计了头文件里每个声明、每个成员的真实使用次数）：

- **没有可以整体删除的类、函数或接口方法。** `Canvas`、`FontLibrary`、`Images`、`Backend` 的
  每个方法都被生产代码或测试用到。
- 真正算“废”的只有三处：
  1. `src/render/image_mask.cpp` 的 `row_step` 有外部链接，头文件里却没有声明；
  2. `gradient_raster.hpp`、`image_mask.hpp` 仍用 `#ifndef` 守卫，其余 22 个头文件都是
     `#pragma once`；
  3. 两个后端用 `static_cast<void>(dpi)` 标记“故意不用”，不如把参数写成 `unsigned /*dpi*/`。
- 主要问题是**同一件事写了两三遍**：

| 重复 | 位置 | 归属层 |
| --- | --- | --- |
| `throw_hresult` / `check` / `color_from_word` | `src/render/d2d/` 的四个 `.cpp`：`d2d_canvas`、`d2d_backend`、`d2d_factory`、`d2d_fonts` | Direct2D 内部 |
| `canvas_pixels` | 两个 `*_backend.cpp` | 后端共有 |
| `status_of` | 两个 `*_backend.cpp` | 各自原生状态，保留 |
| `matrix_of`、`dash_is_usable` | 两个 canvas | 接缝词汇 |
| `render_page` 入参校验 + Bitmap 行拷贝 | 两个 `*_backend.cpp` | 后端共有 |
| LRU 图片缓存（`lru_`/`pinned_key_`/`remember`/`evict_oldest`）≈150 行 | 两个 `*_images` | 两个 store 共有 |
| 候选字体家族顺序 | 两个 `*_fonts.cpp` | 字体策略 |
| `fill_with_software_ramp` 前奏（bounds / `sqrt\|det\|` / 采样） | 两个 canvas | 接缝词汇 |
| `kBaseDpi` | 两个 backend（`view.cpp` 的另算） | 后端共有 |

- **一处不一致**：`D2dCanvas::fill_with_software_ramp` 把 `rasterise_ramp` 输出的**非预乘**
  0xAARRGGBB 上传为 `D2D1_ALPHA_MODE_PREMULTIPLIED` 的位图；GDI+ 那边是显式预乘过的。半透明
  径向渐变在 Direct2D 上会偏亮，两个后端像素不一致。现有测试只用了全不透明 stops，所以没照出来。

## 2. 目标 / 非目标 / 反目标

### 目标

1. 每个“一件事”只有一份定义，放在**它所属的层**：
   - 接缝词汇 → `render/canvas.hpp` / `canvas.cpp`；
   - 两个后端共有 → `render/backend.hpp` / `backend.cpp`；
   - Direct2D 内部 → `render/d2d/d2d_support.hpp`（新，inline）；
   - 两个图片 store 共有 → `render/image_store.hpp`（新，模板）；
   - 字体候选策略 → `render/font_style.hpp` / `font_style.cpp`。
2. 对外行为、像素输出、DLL 导出符号、C ABI 全部不变；**例外只有两处**：§5.6 的预乘修复，以及
   §5.2 的入参守卫——后者只是把交给 `std::lround` 的未定义输入答成 1 像素，对真实页面不可观察。
3. 头文件风格统一（`#pragma once`），内部符号不外泄（`row_step` 进匿名命名空间）。
4. 现有 751 个测试在 `direct2d` 与 `gdiplus` 两种 CTest 跑法下全绿，加上本设计新增的测试。

### 非目标

- `TODO.md` 的两项性能债（D2D 每个 clip 一层、GDI+ 每个组一张全屏 surface）。
- 新后端、新公开 API、新 CMake 选项。
- 改 `src/ofd/**`、`src/view/**`、`src/doc/**`、`include/**`、`src/api/**`。
- 把两个后端合并成一个，或给 `Images`/`FontLibrary` 加运行时策略层。

### 反目标（技术能跑也算失败）

- 为了少重复而抹掉两个后端的原生差异：Direct2D 继续用 DirectWrite 的 fallback 链，GDI+ 继续用
  自己的固定列表；D2D 在“家族已安装但建面失败”时仍停在那个家族，GDI+ 仍继续找下一个。
- 为通用而先把现在做复杂：不新增可配置策略、不新增虚基类、不把 `ImageStore` 做成多态。
- CMake 的边界检查需要例外，或 `src/render` 下出现 OFD 词汇。
- 行为“顺手改了”：除预乘外，任何像素、错误字符串、失败分支都必须逐字保持不变。

## 3. 约束

- `src/render` 下的文件不得出现 `ofd/display_list.hpp`（只有四个 surface 文件例外）、也不得出现
  CMake 列出的 OFD 词汇（`hscale`、`CGTransform`、`mm_to_dip`、`white_is_transparent`、
  `embedded_font`）。
- `canvas.hpp`、`fonts.hpp`、`images.hpp`、`device.hpp` 保持平台无关。
- `/W4 /WX /permissive-`，C++20，`/utf-8`。
- 不新增 `.cpp` 到库源码列表：新文件都是 header-only，CMake 的源列表不动。
- 验证命令：

```
cmake --build build-x86 --config Debug --parallel
ctest --test-dir build-x86 -C Debug --output-on-failure
```

## 4. 方案

### 选中的方案：按层收口的小文件（无损）

- `canvas.hpp/.cpp` 收接缝词汇：`Matrix::length_scale()`、`matrix_of(GlyphPlacement)`、
  `dash_is_usable(span)`、以及把 `rasterise_ramp` 里两个调用点都传单位矩阵的 `to_page` 参数删掉。
- `backend.hpp/.cpp` 收两个后端共有的入口与回读：`kBaseDpi`、`page_pixels()`、
  `prepare_page_export()`、`copy_bitmap_rows()`。
- `d2d/d2d_support.hpp` 收 Direct2D 四个翻译单元（`d2d_canvas`、`d2d_backend`、`d2d_factory`、
  `d2d_fonts`）都要的东西。
- `image_store.hpp` 收两个图片 store 的缓存策略（LRU、pin、预算）。
- `font_style.hpp/.cpp` 增收 `style_candidates()`：候选顺序只有一份，怎么问系统各自保留。

### 被否掉的方案

- **一个 `Renderer` 基类同时收掉两个后端**：改动大、会掩盖两个原生 API 的差异（GDI+ 的组表面、
  D2D 的图层），违背 2026-12-08 的“渲染层只做原语”。
- **只做表面清理**（删死符号、统一 `#pragma once`）：重复还在，下一个 sink 仍要抄 500 行。
- **把 `ImageStore` 做成 `Images` 的策略对象**：为两个实现引入第三层间接，收益小于复杂度。

## 5. 设计细节

### 5.1 接缝词汇（`canvas.hpp`）

```cpp
struct Matrix {
  // 长度在这一矩阵下放大多少：sqrt(|det|)，相似变换下就是那个缩放；剪切下没有唯一答案，
  // 这是唯一合理的近似；镜像的 det 为负，长度仍为正。det 不是有限数时答案是 0——一个没有
  // 长度尺度的矩阵。
  float length_scale() const noexcept;
};

// 一个字形的位置，按每个变换都用的六个数写成矩阵。
Matrix matrix_of(const GlyphPlacement& placement) noexcept;

// 一个栅格器能落下的 dash 模式：每一项有限且为正。空模式是实线，返回 true。
bool dash_is_usable(std::span<const float> dash) noexcept;
```

`Matrix::length_scale()` 的实现是 `std::isfinite(d) ? std::sqrt(std::fabs(d)) : 0.0f`，
`d = determinant()`。两个 canvas 现有的
`std::isfinite(matrix_.determinant()) ? std::sqrt(std::fabs(...)) : 0.0f` 逐字换成它。

### 5.2 后端共有（`backend.hpp`）

```cpp
// 没有可用 DPI 的窗口按什么测量，也是每个渲染目标工作的 DPI：控件自己乘 dpi/96，所以目标上
// 一个 DIP 就是一个像素。
inline constexpr unsigned kBaseDpi = 96;

// 一页 `dip` 在 `scale` 像素每 DIP 下的像素尺寸：两边都不小于 1；无法舍入的度量也答 1 像素。
int page_pixels(float dip, float scale) noexcept;

// render_page() 两个实现共有的入参检查：清空 *error、把 *out 归零，`scale` 不是正的有限数时
// 写回与今天逐字相同的消息并返回 false。
bool prepare_page_export(float scale, Bitmap* out, std::string* error);

// 把一块解码表面的行拷进 *out：`height` 行、每行 `width` 个 4 字节像素、源行间距
// `source_stride`，拷成紧密排列。源不可走或参数不成立时返回 false 并把 *out 归零。
bool copy_bitmap_rows(const std::uint8_t* source, std::ptrdiff_t source_stride, int width,
                      int height, Bitmap* out);
```

“无法舍入”指两种输入：乘积不是有限数（`std::lround` 对它无定义），以及乘积有限但大过 `int`
（`std::lround` 有答案，转 `int` 仍无定义）。两种都答 1 像素，和舍入到 0 的页面同一个答案。

### 5.3 Direct2D 内部（`d2d/d2d_support.hpp`，新）

`throw_hresult`、`check`、`color_from_word` 三个 inline 函数，逐字搬自调查时两份定义中的一份。
只被四个翻译单元包含：`d2d_backend.cpp`、`d2d_canvas.cpp`、`d2d_factory.cpp`、`d2d_fonts.cpp`——
调查漏掉的正是 factory 和 fonts 里那两份。`status_of`、`frame_status`、`to_d2d` 留在原处：
它们本来就只属于一个翻译单元。

### 5.4 图片缓存的共享（`image_store.hpp`，新）

```cpp
// 近白阈值与“一次解码最多多少字节”这两个策略，两个解码器共用。
inline constexpr std::uint8_t kPaperThreshold = 245;
inline constexpr std::size_t kMaxEncodedBytes = 0xFFFFFFFFu;

// 一次解码的缓存键：同一文件“抠白/不抠白”“被哪张掩码剪”是两张图。
std::string image_cache_key(std::string_view resource_id, bool key_near_white,
                            std::string_view mask_key);

template <class Picture>
class ImageStore {
 public:
  explicit ImageStore(std::size_t budget_bytes = 64u * 1024u * 1024u) noexcept;
  std::size_t used_bytes() const noexcept;
  void reset() noexcept;
 protected:
  const Picture* find(const std::string& key);   // 命中：变最新、pin 住、返回
  const Picture* add(std::string key, std::unique_ptr<Picture> picture);  // 记账+淘汰+pin
  template <class Fn> void for_each_picture(Fn&& fn) const;  // 只读遍历，给 D2D 丢 per-target 位图
 private:
  void evict_to_budget();
  void evict_oldest();
  ...
};
```

`D2dImages`、`GdiPlusImages` 各自保留 `decode`、`masked` 与原生解码，只把 `remember`/`evict_oldest`/
`reset`/`used_bytes`/命中路径交给基类模板。`D2dImages` 的 `drop_bitmaps` 改用 `for_each_picture`。

### 5.5 字体候选顺序（`font_style.hpp`）

```cpp
// 一个请求要按顺序试的家族：文档写的名字、名字声明的风格对应的系统替身、表 44 的
// `FixedWidth`/`Serif` 描述的形状。空名字跳过，重复不重复列出。
std::vector<std::string> style_candidates(std::string_view requested, bool fixed_width, bool serif);
```

- `D2dFontLibrary::Provider::named_face`：内嵌文件仍只按**请求的名字**查一次（今天的行为），
  然后对候选列表逐个 `family_in`，第一个已安装的家族返回（建面失败也返回，今天的行为）。
- `GdiPlusFontLibrary::match`：内嵌文件仍先查请求的名字，然后对候选列表逐个
  `installed_face`，第一个能建面的返回。
- `GdiPlusFontLibrary::fallback_for`：候选列表之后接 `kFallbackFamilies`（保留在 GDI+ 文件里）。

### 5.6 软件径向渐变：预乘修复（唯一可观察的行为变化）

`rasterise_ramp` 产出的是**非预乘** 0xAARRGGBB（头文件里写明“由调用方按自己的栅格器预乘”）。
GDI+ 调用点已经预乘；Direct2D 调用点没有，却把位图标成 `PREMULTIPLIED`。修法是在
`D2dCanvas::fill_with_software_ramp` 上传前就地预乘：

```
r = (r * a + 127) / 255,  g = ...,  b = ... ;  a 不变
```

不透明像素（a == 255）跳过。验证：新增一个“两停都是 0x80C86432”的偏心径向渐变像素测试，填一个
覆盖圆心的矩形，读回像素应为 0x80 的 0xC86432 叠在白色上——B≈152、G≈177、R≈227；未预乘时会读成
B≈177、G≈227、R≈255。

### 5.7 小整理

- `image_mask.cpp`：`row_step` 移入匿名命名空间（今天有外部链接却没有声明）。
- `gradient_raster.hpp`、`image_mask.hpp`：`#ifndef` 守卫换成 `#pragma once`。
- `backend.cpp`：`#include` 按字母序（`ofdview/ofd_status.h` 与 `render/render_error.hpp` 互换）。
- 两个后端的 `render_page(..., unsigned dpi, ...)`：参数写 `unsigned /*dpi*/`，删掉
  `static_cast<void>(dpi)`。
- `rasterise_ramp` 的 `to_page` 参数删除：两个调用点都传单位矩阵，采样点本来就是页 DIP。

## 6. 兼容、风险与验证

- **风险 1（缓存模板）**：D2D 的 per-target 位图需要遍历；用 `for_each_picture` 只读遍历解决，
  不暴露容器。`evict_oldest` 采用 GDI+ 版本里“列表尾部是陈旧名字就弹掉”的健壮写法，对 D2D 无影响。
- **风险 2（字体循环）**：两个后端“停在第一个已安装”与“停在第一个能建面”的差异必须原样保留
  （见 §5.5），否则会改变某台机器上的选面结果。
- **风险 3（预乘）**：只影响 Direct2D 上带 alpha 的软件径向渐变；新测试钉住像素，GDI+ 既有测试不变。
- **验证**：每个任务后跑两个 CTest；提交前 `git status` 只应有 `src/render/**`、`tests/**`、
  `docs/**` 的变化。

## 7. 验收

- `ctest --test-dir build-x86 -C Debug` 两个跑法全绿（751 + 新增若干）。
- `grep` 确认 `matrix_of`、`dash_is_usable`、`canvas_pixels`、`throw_hresult`、`color_from_word`、
  `image_cache_key`、`remember`、`evict_oldest`、`kBaseDpi` 在 `src/render` 下各只有一份定义。
- `git log` 每个任务一到数次聚焦提交，消息 `refactor(render): ...` 或 `fix(render): ...`。
