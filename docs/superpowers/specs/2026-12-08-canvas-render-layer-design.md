# 渲染层重构：Canvas 抽象与业务下沉（设计）

日期：2026-12-08
状态：待批准
上一份设计：`docs/superpowers/specs/2026-12-04-render-backends-design.md`（窗口表面、运行时选后端、
`Backend` 的八件事都不变；本文件只改"一页怎么画出来"）

## 1. 意图与原因

**用户要求**：重写渲染后端引擎，让渲染层不再参与业务代码，只负责"画出东西"，形状像 Skia 的
Canvas；并且要为将来接入 Skia、Cairo，以及 PDF 输出和打印留出位置。

**为什么现在**：今天业务与渲染之间只有 `DisplayList` 一个数据结构，但它装的是 OFD 语义
（`GlyphRunItem::hscale`/`turn`/`sideways`/`embedded_font`/`glyph_ids`，`GradientItem::extend`，
`ImageItem::mask_index`，`ImageRequest::white_is_transparent`，`ClipItem::texts`）。两个后端各自
解释一遍这些语义：

| 业务逻辑 | Direct2D 一处 | GDI+ 一处 |
| --- | --- | --- |
| 字体回退链与取形 | `render/font_provider.cpp`（1102 行，DirectWrite） | `render/gdiplus/gdiplus_fonts.cpp`（515 行，GDI/GDI+） |
| 逐 item 绘制与 OFD 语义 | `render/d2d_renderer.cpp`（931 行） | `render/gdiplus/gdiplus_renderer.cpp`（1048 行） |
| 图像解码与缓存 | `render/image_cache.cpp`（WIC + `ID2D1Bitmap`） | `render/gdiplus/gdiplus_images.cpp`（`Gdiplus::Image`） |
| 字形轮廓当剪切区 | `d2d_renderer.cpp:append_text_outline` | `gdiplus_renderer.cpp:append_text_outline` |
| HScale 挤压、逐字旋转、dash 换算成线宽倍数、二值图掩码、径向渐变软件回退 | 各一份 | 各一份 |

按这个结构加第三个后端（Skia / Cairo / PDF / 打印）等于把这 2000+ 行再写一遍。所以本设计的
目的不是"换一个更好的光栅器"，而是**把解释 OFD 的那部分从渲染层搬出去，让渲染层只剩原语**。

## 2. 目标 / 非目标 / 反目标

### 目标

- 一条平台无关的绘制原语接口 `Canvas`（`src/render/canvas.hpp`）：状态栈、变换、剪切、画路径
  （填充/描边）、画图像、画字形、透明图层。Skia `SkCanvas` 的形状，不是 OFD 的形状。
- 一份 `DisplayList → Canvas` 的翻译层，**在业务侧**（`src/ofd/paint_page.{hpp,cpp}`）。OFD 语义
  只在这里解释一次，两个现有后端和将来的 PDF/打印/Skia/Cairo 共享它。
- 现有两个后端改写为 `Device`/`Canvas` 实现，外观与今天一致（像素容差内）。
- 窗口表面、DPI、设备丢失、离屏导出、C ABI 与控件行为全部不变。
- 现有测试全部通过；像素基准若需重建，逐条记录原因。
- 新 sink 只实现一套 `Device`（`Canvas` + `FontLibrary` + `Images`）即可：PDF、打印。第二位实现
  （Skia/Cairo）同理。

### 非目标

- 跨后端像素一致（沿用 2026-12-04 的判定：不承诺）。
- 把 `DisplayList` 改成"Canvas 录制流"（方案 B，见 §4）。
- 现在就把 Skia/Cairo 变成默认构建依赖。
- 打印/PDF 的排版完美保真。先做到：矢量、尺寸正确、文字可选/可搜索（PDF 文字保留为文字）。

### 反目标（技术能跑也算失败）

- `src/render/**` 里还能找到 OFD 语义：HScale、`CGTransform`、OFD 的 `Extend` 数字、毫米/DIP 换算、
  印章的近白透明、`DisplayList` 的任一字段名。
- 加新后端需要改动 `src/ofd/**`、`src/view/**`、`src/doc/**` 或 C ABI。
- PDF/打印走位图（那还不如直接导出 PNG）。
- 抽象泄漏：`canvas.hpp` 出现 Windows 头、`DisplayList`、OFD 术语。
- 为了通用而牺牲现有后端：D2D/GDI+ 的行为、性能、失败语义（坏 item 跳过、设备丢失可恢复）不回退。

## 3. 约束

| 约束 | 值 |
| --- | --- |
| 语言/编译 | C++20，`/W4 /WX /permissive- /utf-8`，MSVC v145 |
| 平台（主构建） | x86，子系统 5.01（XP），YY-Thunks；`/MT`，无运行时依赖，单 DLL |
| 分层 | `src/ofd/**` 不含 Windows 头；`src/render/**` 不含 OFD 语义（本设计新增的约束） |
| 线程 | 全部在窗口线程；Canvas 与 Typeface 不跨线程 |
| ABI | C ABI 只增不改；现有导出不变 |
| 依赖 | 主构建只第三方 zlib + pugixml；Skia/Cairo 只能是默认关闭的可选构建变体 |
| 测试 | 同一份测试二进制；像素容差按后端配置 |
| 失效语义 | 坏 item 不得让整页消失；设备丢失靠 `Backend::lost/recover` |

**平台冲突要明说**：Skia 需要 GN/Ninja，MSVC 支持停在 2017/2019 系，32 位只认它自家的打包工具链，
并且早已不支持 XP；Cairo 可以用 `Makefile.win32`/现成 VS 工程编成 x86 静态库（含 `/MT`），
官方口径是"Windows 2000 起，主要在 XP 上测过"。所以两者都只能作为**可选构建变体**，默认关，
明确标注"仅现代 Windows"，主构建（XP + `/MT`）一个都不依赖。

## 4. 方案与取舍

**A. 抽出 Canvas + 一份业务翻译层（选中）**

```
src/ofd:  schema → layout → DisplayList ──┐
                                          ├→ paint_page()  ← 唯一解释 OFD 的地方
src/render: canvas.hpp ←──────────────────┘
              ↑ 实现
      d2d/   gdiplus/   pdf/   print/   (skia/)  (cairo/)
```

- 取舍：约 1200–1500 行从 `d2d_renderer.cpp`/`gdiplus_renderer.cpp` 搬进 `paint_page.cpp` 与共享
  服务；换来的是一份业务逻辑 + 任意多个 sink。接口本身（尤其文本与字体）是主要风险，见 §8。
- 这是用户已确认的方向。

**B. `DisplayList` 直接变成 Canvas 录制流（layout 直接录制）**

最像 Skia 的 `SkPicture`，PDF/打印 sink 天然免费。但布局与绘制融合，`DisplayList` 今天的语义字段
必须在录制时解掉，40+ 个测试的基准全废，调试时无法"看一个数据结构"定位问题。风险最高。**排除**，
等 A 稳定后作为后续演进（A 的 `paint_page` 就是那条录制器的雏形）。

**C. 不动抽象，只给 PDF/打印写一个独立的 `DisplayList` sink**

改动最小、最快出 PDF。但业务逻辑从两份变三份，与本次目的相反。**排除**。

**D. 直接换 Skia 当唯一后端**

XP / 32 位 / 体积 / 构建链四条全违，而且会丢掉现有两个后端。**排除**。

## 5. 分层与三条规则

1. **`src/ofd/**` 平台无关**（今天如此，保持）。
2. **`src/render/**` 只实现原语**：它的编译单元只允许包含 `ofd/paint_page.hpp`（一个入口函数），
   不允许包含 `ofd/display_list.hpp`，不允许出现 OFD 术语。用一条 CMake 配置期检查兜住
   （`file(GLOB)` 扫 `src/render/**` 的 `#include` 与禁用词，命中即配置失败），像
   `tests/test_no_d3d_imports.cpp` 那样把规矩钉在构建上。
3. **调用方向单向**：业务 → Canvas。`Backend` 交出一个 `Device` 并管表面生命周期。

一个绘制目标是一个 `Device`，不是裸 `Canvas`：`paint_page` 要取形、要解码，所以"怎么画"、
"字体在哪"、"图像在哪"必须一起交给它。

```cpp
// src/render/device.hpp
class Device {
 public:
  virtual ~Device() = default;
  virtual Canvas& canvas() = 0;        // 当前目标的绘制入口
  virtual FontLibrary& fonts() = 0;    // 生命周期 = Device（跨帧、跨设备丢失）
  virtual Images& images() = 0;
  // 本目标上 1 页面 DIP 等于多少设备像素：窗口是 dpi/96，离屏导出是调用方给的导出比例，
  // PDF 是 DIP→pt 的比例。DPI 只在这里出现一次，后端不再自己乘第二遍。
  virtual float pixels_per_dip() const = 0;
};
```

`Backend` 的窗口侧接口保持今天的样子（`attach/detach/resize/lost/recover`），只把"画哪些页"换成
"给一个 Device"：

```cpp
// 一帧的开始与结束；中间怎么画由调用方决定（控件、导出、打印共用同一套循环）。
// 返回 nullptr = 没有可画的目标（没有窗口、客户区为空），这不是失败：end_frame() 仍返回 0。
virtual Device* begin_frame(int width_px, int height_px, unsigned dpi,
                            std::uint32_t background) = 0;
// 每次成功的 begin_frame() 之后必须且只能调一次，即使 paint_page 抛过异常
// （Direct2D 的 BeginDraw/EndDraw 必须配对）。返回码与今天 paint() 同义，交给 lost() 判定。
virtual std::int32_t end_frame() = 0;
```

`Frame`/`PagePlacement` 从 `render/backend.hpp` 挪到业务侧（`src/ofd/paint_page.hpp`），控件、导出、
打印共用同一对类型：

```cpp
struct PagePlacement { const DisplayList* list; float x_dip, y_dip, scale; };
// 一页画进 device：按 placement 设矩阵，再逐 item 翻译。返回被跳过的 item 数（坏 item 不抛）。
std::size_t paint_page(const DisplayList& list, render::Device& device,
                       const PagePlacement& placement);
```

矩阵只由 `paint_page` 设一次：
`page_to_device = translate(x_dip, y_dip) · scale(placement.scale · device.pixels_per_dip())`。
离屏导出把导出比例当 `pixels_per_dip`、`placement.scale` 留 1，于是 DPI 不会被折两次。

`Backend::render_page(list, scale, dpi, Bitmap*, error)` 保留为导出便捷函数（`begin_offscreen →
paint_page → read_back`），是唯一允许携带 `DisplayList` 的后端签名——第 2 条的检查为四个表面文件
（`backend.hpp`、`backend.cpp`、`d2d_backend.cpp`、`gdiplus_backend.cpp`）开一个白名单，别处一律不许。
控件与 `doc` 的改动就是把 `backend_->paint(frame)` 换成三段式；`paint_page` 的异常由调用方捕获，
`end_frame()` 照常调用（保证配对），第一份错误报告给宿主，与今天"paint 永不抛"的对外约定一致。

## 6. Canvas 接口

`src/render/canvas.hpp`，平台无关，不含 Windows 头，不含 `DisplayList`：

```cpp
namespace ofd::render {

// SVG 顺序 (a b c d e f)，与 DisplayList 里已有的矩阵同序，减少一次翻译。
struct Matrix { float a{1}, b{0}, c{0}, d{1}, e{0}, f{0}; };
struct Rect   { float x{0}, y{0}, w{0}, h{0}; };
enum class FillRule { NonZero, EvenOdd };
enum class Spread   { Pad, Repeat, Reflect };

// 0xAARRGGBB。颜色模型是 Canvas 的，不解释 OFD 的 ColorSpace。
struct Shader {                 // 值语义；坐标在调用时的用户空间（页面 DIP）
  enum class Kind { Solid, Axial, Radial } kind{Kind::Solid};
  std::uint32_t color{0xFF000000};          // Solid
  std::vector<GradientStop> stops;          // 其余两种：>= 2 个，已排序
  float x0{0}, y0{0}, x1{0}, y1{0}, r0{0}, r1{0};
  Spread spread{Spread::Pad};
};

struct Paint {
  Shader shader;                // 纯色是一个只有 Solid 的 Shader
  float opacity{1.0f};
  // 描边参数。宽度、dash 长度都已是**页面 DIP**（业务侧乘过 CTM 的尺度）。
  float stroke_width{0};
  std::vector<float> dash;
  float dash_offset{0};
  CapStyle cap{CapStyle::Butt};
  JoinStyle join{JoinStyle::Miter};
  float miter_limit{4.234f};
};

class Path {                    // 值语义构建器：一个 item 一个，画完即弃
 public:
  void move_to(float x, float y);
  void line_to(float x, float y);
  void cubic_to(float x1, float y1, float x2, float y2, float x, float y);
  void close();
  void set_fill_rule(FillRule rule);
};

// 一个字形 → 页面 DIP 的 2×3 矩阵（SVG 顺序）。位置、turn 逐字旋转、sideways 的绕框顶转、
// HScale 的水平挤压，全都是同一个东西的不同取值，所以一个矩阵全表达。
struct GlyphPlacement { float a{1}, b{0}, c{0}, d{1}, e{0}, f{0}; };

class Typeface;                 // 后端所有（§8）
class Image;                    // 后端所有，已解码

class Canvas {
 public:
  virtual ~Canvas() = default;

  virtual void save() = 0;
  virtual void restore() = 0;
  // 页面 DIP → 设备像素：含 DPI 与缩放。一帧开头设一次，不叠加。
  virtual void set_matrix(const Matrix& page_to_device) = 0;
  // 在当前矩阵上再接一段，随 save/restore 回滚：一个 item 的残差（图像的镜像/旋转、run 的 shear）
  // 走这里，这样路径与渐变的坐标不必被二次变换。
  virtual void concat(const Matrix& local_to_current) = 0;

  virtual void clip_path(const Path& region) = 0;      // 与当前剪切求交
  virtual void draw_path(const Path& path, const Paint& fill, const Paint* stroke) = 0;
  // 在当前矩阵下画，`dest` 是图像自己的矩形；镜像/旋转由调用方 concat 完成。
  virtual void draw_image(const Image& image, const Rect& dest, float opacity) = 0;
  // 逐字矩阵已由业务侧算好（位置、HScale、turn、sideways、DeltaY 全解掉了）。
  virtual void draw_glyphs(const Typeface& face, float em_dip,
                           std::span<const std::uint16_t> glyphs,
                           std::span<const GlyphPlacement> placements,
                           const Paint& paint) = 0;
  // 透明组合（OFD 的 CompositeObject::Alpha）：把随后画进来的内容整组按 alpha 混一次。
  virtual void save_layer(float alpha) = 0;
  virtual void restore_layer() = 0;
};
```

设计取舍（都记在这里，免得构建者再猜）：

- **接口是虚函数而不是模板/concept**：后端在运行期通过 `ofd_view_options.backend` 选择，一帧几百到
  几千次绘制调用，虚调用开销相对光栅化可忽略；换来的是"加后端 = 加一个子类"。
- **路径与字形的几何都到页面 DIP 再进 Canvas**：今天的 D2D 渲染器已经这么做（`build_geometry` 把 CTM
  折进点），GDI+ 反向做（把矩阵压进 `Graphics`）。统一到前者的做法，好处是填充与渐变的 user space
  恒等于页面（OFD 的渐变本来就定义在页面上，不随对象变换），描边宽度由业务侧乘 `sqrt(|det|)`。
  只有**图像**和**字形**的残差走 `concat`/逐字矩阵，因为它们无法把矩阵烘进几何。这条把"矩阵业务"
  从渲染层彻底搬走。
- **字形接口吃"最终矩阵"**：`turn`（逐字旋转）、`sideways`（侧躺，绕行框顶转）、`HScale`（挤压字形、
  advance 除以比例）都在业务侧算完，Canvas 只知道"每个字形怎么放到页面上"。对应 PDF 的 `Tm`、
  D2D/GDI+ 的 `SetTransform`、Skia 的 `RSXform` + `SkFont::setScaleX`，三个 sink 都能直接消费；
  PDF 也因此能用带缩放的文本矩阵，而不是把挤压过的 run 退化成轮廓。
- **文本保持文本**：`draw_glyphs` 传的是字形索引（不是轮廓），PDF sink 才能输出可选文字；不支持的
  sink 通过 `Typeface::glyph_outline` 自己退化成路径。
- **失效语义**：`Canvas` 只在设备级失败时抛 `RenderError`（分配失败、目标丢失）。坏 item 由业务侧
  在调用前过滤（今天的 `all_finite` 系列、空 segs、不可解码图像），所以 Canvas 不需要"跳过"逻辑。
- **资源归 sink 一方所有**（`Typeface`/`Image` 由 `Device` 创建并释放），`paint_page` 只持有裸指针，
  生命周期由 `Device` 保证（§6.5）。这与今天 `FontProvider`/`ImageCache` 的所有权一致，不引入新概念。

### 6.5 资源、所有权与生命周期

- `Device` 归 sink 所有，生命周期 = 窗口后端 / 一次 PDF 导出 / 一次打印作业。字体与已解码图像挂在
  `Device` 上：`recover()`（设备丢失）只丢目标绑定的图像对象（Direct2D 的 bitmap），字体保留——与今天
  `FontProvider` 跨目标存活、`ImageCache::set_target` 丢位图一致。`reset_document()` 调
  `fonts().reset()` 与 `images().reset()`。
- `Canvas&` 是一次目标绑定的视图：窗口帧里是窗口目标，离屏导出里是那张 WIC 位图，PDF 里是当前页的
  内容流。它不拥有资源，只把资源画出去；`begin_frame` 返回的是 `Device*`（稳定），不是每帧新建的
  Canvas。
- `Images` 的接口（`src/render/images.hpp`）：

```cpp
struct DecodeOptions { bool key_near_white{false}; };   // 印章：近白像素当透明

class Images {
 public:
  // 解码一次并按 (id, options) 记忆；`id` 就是 ImageRequest::resource_id。
  virtual const Image* decode(std::string_view id, std::span<const std::byte> bytes,
                              DecodeOptions options) = 0;
  // 二值图掩码：返回一张（被记忆为）新图，key 是 (base, mask)。
  virtual const Image* masked(const Image& base, const Image& mask) = 0;
  virtual void reset() = 0;
};
```

- 掩码**保留今天的像素级规则**（`image_mask.cpp`：阈值 128、最近邻、硬切）。那是一条业务规则，做成
  平台无关的共享助手 `render::binary_mask(PixelView base, PixelView mask)`，两个光栅 sink 在解码后各调
  一次，于是 `test_render_image.cpp` 的像素断言不改。PDF sink 允许把掩码烘成位图（它拿不到
  `Gdiplus::Bitmap` 的像素也不必拿），这条差异写进 PDF 的文档与验收记录。

## 7. 业务侧翻译规则（`paint_page`）

逐 item，一行一条规则。`DIP` 都指页面 DIP。

| DisplayList item | 翻译 |
| --- | --- |
| `GlyphRunItem` | 取形（§8）→ 逐字 `GlyphPlacement`（位置、HScale 挤压、turn、sideways、`offsets_y_dip`、`transform` 残差全解掉）→ `draw_glyphs`。`stroke_text` 时再对每个字形取 `glyph_outline` 并 `draw_path(stroke)`。 |
| `PathItem` | `transform` 折进点（渐变因此恒在页面 DIP）；描边宽度 ×`sqrt(|det|)`，dash 与 offset 同倍缩放（与今天 D2D 一致）；`fill_gradient`/`stroke_gradient` → `Shader`。 |
| `ImageItem` | `images().decode(id, bytes, {key_near_white})`，有 `mask_index` 再 `images().masked(base, mask)`；然后 `save()` → `concat(transform)` → `draw_image(image, dest, opacity)` → `restore()`。图像是唯一必须用 `concat` 的 item，因为它的像素无法烘进几何。 |
| `ClipItem` | `segs` → `Path`；`texts` 的字形轮廓同法拼进同一路径；`even_odd` → `FillRule`；`clip_path`。 |
| `ClipPopItem` | `restore()`；业务侧维护深度栈，结尾补齐（不平衡的列表不得漏进下一帧）。 |
| `OpacityGroup` | `save_layer(opacity)`，`item_count` 个 item 之后 `restore_layer()`。 |
| `DisplayList::embedded_fonts` | 画任何文字之前交给 `FontLibrary::from_memory`（幂等）。 |
| 非有限坐标、空路径、无 paint | 直接跳过（今天的 `all_finite` 守卫整体搬过来）。 |

**顺带清掉两条 TODO 债务**（`TODO.md`）：矩形剪切改用 `PushAxisAlignedClip`（D2D）与透明组复用一块
scratch bitmap（GDI+）这两件事，都是 Canvas 实现内部的事，各只做一次；`push_clip` 那条"测试容差"问题
在 §13 里一并处理。

## 8. 字体与取形（本设计最大风险）

今天的事实：布局**不**量字（`layout_text.cpp` 把未写的 advance 留成哨兵，由渲染器量），所以取形是
绘制期服务，不是布局依赖。这让我们可以把它拆成"后端的能力"+"业务的策略"：能力在 `FontLibrary`
（`src/render/fonts.hpp`，由 `Device::fonts()` 交给业务侧），策略在 `src/ofd/text_shape.cpp`。

```cpp
// src/render/fonts.hpp：后端的字体能力，形状照 Skia 的 SkFontMgr + SkTypeface
class Typeface {
 public:
  virtual ~Typeface() = default;
  virtual std::string_view family() const noexcept = 0;
  virtual bool has_glyph(std::uint32_t codepoint) const = 0;
  virtual std::uint16_t glyph_id(std::uint32_t codepoint) const = 0;   // 0 = .notdef
  virtual FontMetrics metrics(float em_dip) const = 0;                  // ascent/descent/em
  virtual float advance(float em_dip, std::uint16_t glyph) const = 0;    // 设计单位已按 em 缩放
  virtual void glyph_outline(float em_dip, std::uint16_t glyph, Path& out) const = 0;
};

class FontLibrary {
 public:
  // 嵌字体：一个文件一个 typeface，按文档给的名字登记，幂等（同名同大小不重复解析）。
  virtual Typeface* from_memory(std::span<const std::byte> ttf, std::string_view name,
                                std::size_t index) = 0;
  // 系统 family 精确匹配，找不到给 nullptr（不猜、不回落）。
  virtual Typeface* match(std::string_view family, bool bold, bool italic, int weight,
                          bool serif, bool fixed_width) = 0;
  // 一个码位由哪个系统 face 兜底（DWrite 是 MapCharacters，GDI+ 是字体链接表）。
  virtual Typeface* fallback_for(std::uint32_t codepoint, bool bold, bool italic) = 0;
  virtual void reset() = 0;   // 关文档：丢掉嵌字体与缓存
};
```

**策略留在业务侧**（`src/ofd/text_shape.{hpp,cpp}`，从今天的 `FontProvider::shape` 搬来，去 DWrite 化）：

- 选择顺序：嵌字体（有 `embedded_font` 且字形可画）→ 同名系统 family → `fallback_for` 逐字符 →
  "Segoe UI" 最后兜底；每次降级计入 `degraded_font_count`。
- 一个 run 可能需要多个 face（子集丢了 cmap、某些字没有字形），按 face 切段，段间用
  `ShapedSegment::advance_dip` 推笔位——今天的逻辑照搬，只是把 "DWrite 给了什么" 换成
  "Typeface 回答了什么"。
- `advances_are_absolute`、`advances_dip` 里有哨兵的字符、`glyph_at` 的连字/分解映射、
  `glyph_ids` 直接寻址：规则不变，位置从"渲染器量"变成"业务侧量"。

风险与对策：

- **性能**：逐字虚调用 + 每次 `glyph_id`/`advance` 查询。对策：`Typeface` 实现里缓存 cmap 与 advance；
  业务侧的一次取形结果按（字体请求, 文本, advances 版本）不变量的前提不缓存——先在测试里量，
  若单页耗时退化 >20%，再加一层按 `GlyphRunItem` 内容的 memo（`mutable` LRU，key 用 run 的哈希）。
- **GDI+ 的 Typeface 必须靠 GDI 回答 cmap/advance/outline**（今天 `gdiplus_fonts.cpp` 已经这么做：
  `GetGlyphIndicesW`、`GetGlyphOutline`），所以这层抽象对两套现成实现是可行的；对 cairo 则对应
  FreeType 或 win32 font backend，对 Skia 对应 `SkTypeface`。**cairo 的字形索引不能直接吃 DWrite 的
  结果**，它的 adapter 只能通过自己的 font backend 回答 `glyph_id`——这正是接口要求"字形来自这个
  Typeface"而不是"字形来自文档"的原因。

## 9. 两个现有后端的改写

每个后端改成一个 `Device` 实现 + 四个部件：

- `d2d/`：`D2dDevice : Device`（表面 + 目标 + 工厂 + 渐变/描边样式缓存，`begin_frame/end_frame` 归它）；
  `D2dCanvas : Canvas`（`Device::canvas()` 返回的那张视图）；`D2dFontLibrary : FontLibrary`（今天的
  `FontProvider` 改造：`shape()` 移走，剩 `choose/collection_for` 语义变成
  `match/fallback_for/from_memory`）；`D2dImages : Images`（今天的 `ImageCache`，只保留"解析 → 后端
  图像对象"和预算）。`d2d_renderer.cpp` 缩成 `D2dCanvas` 的方法实现，OFD 字段名一个不留。
- `gdiplus/`：同上，`GdiPlusDevice`、`GdiPlusCanvas`、`GdiPlusFontLibrary`（`gdiplus_fonts.cpp` 去掉
  `shape` 与 `hscale`/`turn` 相关摆放）、`GdiPlusImages`（`gdiplus_images.cpp` 去掉掩码/白键，改用共享
  的 `binary_mask`）。
- 两者都删掉 `append_text_outline`（搬进业务侧，通过 `Typeface::glyph_outline`）、`build_stroke_style`
  里的 `dash` 换算（业务侧已乘好）、`fill_with_software_ramp`/`fill_with_focal_ramp` 里的 OFD 坡度语义
  （业务侧给 `Shader`，后端只管画）。
- `gradient_raster.cpp` 的径向几何计算（PDF type 3 模型）是**业务数学**，搬进业务侧并保留成
  `Shader` 的规范化步骤（GDI+ 仍需要它来出位图，但那属于 GDI+ 内部实现，只处理"规范化后的
  Shader"，不再看 OFD 的 `Extend`）。
- `image_mask.cpp` 的"亮像素显示"规则变成 `Images::masked` 里的共享助手 `binary_mask`（§6.5），不再
  是各后端各自的业务分支。

## 10. PDF 与打印（新 sink）

它们不是 `Backend`（没有窗口、没有设备丢失），但同样是一个 `Device`（再实现一套
`Canvas`/`FontLibrary`/`Images`）：

- **`pdf/PdfDevice`**：写 PDF 内容流。`save/restore` → `q/Q`；`concat` → `cm`；`clip_path` → `W n`；
  `draw_path` → `m/l/c/h` + `f*/S`；`Shader` → shading pattern（轴向 type 2，径向 type 3，与
  `gradient_raster` 的焦点模型一致）；`draw_image` → XObject + `SMask`（掩码图，或烘成一张图）；
  `save_layer` → Form XObject + 透明度组（`/CA`）；`draw_glyphs` → `Tf`+`Tm`+`TJ`（逐字矩阵直接就是
  `Tm`，所以 HScale 不必退化成轮廓），字形来自 `Typeface`。
  - **页面几何**：PDF 的纸张大小、DIP→pt 的换算属于 sink 自己的构造参数（`open_pdf(path, w_dip,
    h_dip)`），不是 `Canvas` 的方法；`Device::pixels_per_dip()` 在这里就是 DIP→pt 的比例。
  - **字体程序**：PDF 要嵌字体文件。嵌字体直接用文档给的字节；系统字体要拿到字体文件（DWrite 有
    `IDWriteFontFile`，GDI 有 `GetFontData`）——这条**必须**在实现期验证。
  - 落地顺序：**先用 Cairo 的 `cairo_pdf_surface` 试水**（体积小、纯 C、只依赖 zlib、有现成 MSVC
    工程），验证"文字保留为文字 + 字体子集嵌入"可行；不达标再自己写。自己写 PDF 的成本主要在字体
    子集与 shading，不在内容流。
- **`print/PrintDevice`**：打印 DC 上的 `GDI+ Graphics`（`Gdiplus::Graphics(graphics, printer_hdc)`）
  或 `Gdiplus::Metafile` 录制为 EMF 再 `PlayEnhMetaFile`。纸张尺寸与打印机 DPI 同样是构造参数。
  已知限制照实写进 README：打印不支持透明（`save_layer` 退化为不透明），因为打印机不做 alpha。

这两条都是**能力增量**，不阻塞 A 的落地；A 完成后它们各自是一个新目录 + 一个 CMake 选项。

## 11. Skia / Cairo（可选构建）

- 都做成 `OFDVIEW_WITH_SKIA` / `OFDVIEW_WITH_CAIRO` 的 CMake 选项，默认 `OFF`；打开时给出
  `skia/`、`cairo/` 两个目录下的 `Device` + `Canvas` + `FontLibrary` + `Images` 实现，并把 `BackendKind`
  增一个枚举值（公开头 `ofdview.h` 的 `OFD_BACKEND_*` **只追加**，不重排）。
- 打开时明确不承诺：XP、`/MT` 单 DLL、体积。构建里若两者同时打开，配置期报错（先只支持一个）。
- 优先级：**Cairo 先于 Skia**。理由：Cairo 顺带把 PDF 与矢量打印两件事一起解决（`cairo_pdf_surface`、
  `cairo_win32_printing_surface`），而 Skia 只多一个软件光栅器（D2D/WARP 已经覆盖），代价却是整个
  GN/Ninja/clang 工具链与几十 MB。

## 12. 迁移步骤（每步可独立合并、测试保持绿）

1. **定形**：写 `src/render/canvas.hpp`、`src/render/device.hpp`、`src/ofd/paint_page.{hpp,cpp}`（先只
   支持路径与剪切），给两个后端加最小 `Device`/`Canvas` 实现，让 `d2d`/`gdiplus` 的路径绘制走新路径。
   `test_render_path.cpp` 与 `test_gdiplus_path.cpp` 是这一步的闸门。CMake 检查规则（§5 第 2 条）同期落地。
2. **搬业务**：图像（解码/掩码/白键）、渐变（含径向规范化）、dash/描边尺度、`all_finite` 守卫从两个
   渲染器搬进 `paint_page`；两个渲染器瘦身。闸门：`test_render_image.cpp`、`test_gradient_raster.cpp`、
   `test_color.cpp`。
3. **字体**：`FontLibrary`/`Typeface` + `src/ofd/text_shape.cpp`；DirectWrite 与 GDI+ 各实现一份；
   删掉两份 `append_text_outline`、`glyph_at` 摆放、`hscale` 挤压。闸门：`test_render_text.cpp`、
   `test_gdiplus_text.cpp`、`test_font_provider.cpp`（改为针对 shaper 的单元测试）、
   `test_font_name.cpp`。
4. **收口**：`Backend::begin_frame/end_frame`（返 `Device*`）、`Frame`/`PagePlacement` 迁侧，控件与
   `doc` 改三段式；`render_page` 变成便捷函数；两个 `*_renderer.cpp` 归零（文件删除）。闸门：全部
   测试 + `test_doc_api.cpp`、`test_export.cpp`、`test_view*.cpp`、`test_backend.cpp`。
5. **PDF**：Cairo 试水（或自写）→ `PdfDevice` + 公开 API（`ofd_view_save_pdf` / `ofd_doc_save_pdf`，
   C ABI 只增）。
6. **打印**：`PrintDevice` + `ofd_view_print`（或宿主自己给 DC），含多页、页面尺寸、DPI。
7. **可选后端**：Cairo 后端（复用 5 的 pdf/printing 表面）；Skia 最后，若还要。

## 13. 测试与验收

- 现有测试全绿；`test_render_*` / `test_gdiplus_*` 的用例**不改断言**，失败时只允许改容差并逐条在
  `tests/` 里注释原因。
- `test_doc_api.cpp` 的 `doc_render_matches_the_control_export`：按 `TODO.md` 的结论，先让两条路径
  统一 scale（`1.0000` vs `1.0001` 的来源写清），再开 `PushAxisAlignedClip`。
- 新增**Canvas 一致性测试**：同一组手写 Canvas 调用（矩形/路径/剪切嵌套/透明组/字形/镜像图像），在
  每个已实现的 sink 上跑，断言"该黑的地方黑、该空的地方空"，不跨 sink 比像素。
- 两条与今天逐像素平行的契约（回归风险最高，单列）：`hscale` 挤压与二值图掩码。前者由逐字矩阵
  保证（`test_render_text.cpp`/`test_gdiplus_text.cpp` 的 `hscale_narrows_the_glyph` 不改），后者由
  共享的 `binary_mask` 保证（`test_render_image.cpp` 不改）。PDF 那边另立粗比对，不承诺像素一致。
- 新增**分层测试**（构建期）：`src/render/**` 不得包含 `ofd/display_list.hpp`，不得出现
  `hscale`/`CGTransform`/`Extend`/`extend`/`mm_to_dip`/`white_is_transparent` 等词。
- 新增**PDF 验收**：生成的 PDF 用 poppler（或 Windows 自带渲染）转图与 D2D 位图做粗比对；文字层
  用 `pdftotext`（或等价）抽查可提取。
- 打印验收：手工，Microsoft Print to PDF 输出，页数与尺寸正确；一张含嵌字体的页面不丢字。

## 14. 留给构建者的决定

- `Canvas` 方法的最终命名与参数是否再合并（例如 `draw_path` 拆成 `fill_path`/`stroke_path`）。
- `Path` 是值语义构建器还是"后端内部路径句柄 + 一个 builder"（前者一次拷贝，后者一次分配）。
- `Device` 是否再拆（把 `fonts()`/`images()` 分给两个参数，而不拧在一个 `Device` 上）。
- 业务侧 memo 缓存是否第一期就上（性能测试说话）。
- 渐变规范化放在 `paint_page` 还是 `Shader` 的构造函数。
- PDF 自写 vs Cairo 的最终裁定（以 §10 的试验结果为准）。
- `BackendKind` 追加枚举与 `OFD_BACKEND_*` 的编号分配。
