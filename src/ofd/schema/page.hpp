#pragma once

// The page document's model, one type per `Page.xsd` complex type. A field keeps the attribute's
// name and the type keeps the schema's, so this file and `docs/OFD-Schema/Page.xsd` can be read
// side by side.
//
// Two kinds of field live here, and the difference matters:
//
//   * A plain value with the schema's default (`alpha`, `visible`, `size`, `read_direction`) --
//     absent means that default, and nothing else can supply it.
//   * An std::optional, where absence is itself an instruction: a pen field a draw parameter may
//     supply (表 34: "如果图元对象有 DrawParam 属性,则用此值覆盖 DrawParam 中对应的值"), a
//     gradient stop whose position the standard distributes, a Boundary the file never wrote
//     (which is not the same as a box of no size).
//
// Nothing in this layer decides how a page is drawn; that is `content.cpp`'s job.

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "ofd/schema/xml_reader.hpp"
#include "ofd/types.hpp"

namespace ofd::schema {

// CT_Layer's `Type` (表 15) and a template's `ZOrder` (表 12). `Body` is not a value `ZOrder`
// accepts; a document that writes it is honoured as Background, with a Legacy diagnostic.
enum class LayerType { Body, Background, Foreground, Custom };
// `ZOrder` accepts Background and Foreground in `Page.xsd`, while 表 12 and 表 13 describe the same
// handling as a layer's `Type`; documents write `Body` for the template that paints with the body,
// so it is kept as its own value with a Legacy diagnostic rather than folded into Background.
enum class TemplateOrder { Background, Body, Foreground };

// CT_Path's `Rule` (表 35), the gradient/pattern enumerations (表 28-31) and CT_Color's colour
// models.
enum class FillRule { NonZero, EvenOdd };
enum class MapType { Direct, Repeat, Reflect };
enum class ReflectMethod { Normal, Row, Column, RowAndColumn };
enum class RelativeTo { Page, Object };
enum class ColorModel { Gray, Rgb, Cmyk };

// A pattern holds a page block and CT_Color holds a pattern, so the pattern is reached through a
// pointer; the definitions are further down, where the page block is complete.
struct CT_Pattern;
struct CT_Clip;
struct CT_Action;
struct PageBlock;
struct CompositeObject;

// The part of CT_Color a gradient stop carries: 8.3.4 says a stop's colour "应是基本颜色", so a
// stop is never itself a gradient.
struct ColorValue {
  // `Value`: one component list, in the colour space's own channel range.
  std::optional<std::vector<float>> value;
  // The component was written as `#ee`, which fixes the 8-bit scale whatever the colour space says.
  bool value_hexed{false};
  // The whole colour was written as `#RRGGBB`/`#RGB`; the components are on the 8-bit scale.
  bool value_whole_hex{false};
  // A `Value` the document wrote and this layer could not read. An unreadable colour paints as
  // black -- the fallback a reader shows for a colour it cannot use -- rather than as no paint.
  bool value_unreadable{false};
  // `Index`: a palette entry, used when `Value` is absent (表 26).
  std::optional<int> index;
  // `ColorSpace`: the resource this colour's channels are read in; the document's DefaultCS when
  // absent.
  std::optional<std::string> color_space;
  // `Alpha`, 0-255, 255 opaque -- the schema's default, not 表 34's for a graphic unit.
  int alpha{255};
};

struct GradientStop {
  // `Position`: absent means the standard distributes it (8.3.4.2) -- the first 0, the last 1.0,
  // the rest evenly inside the intervals their neighbours leave.
  std::optional<float> position;
  ColorValue color;
};

struct CT_AxialShd {
  std::vector<GradientStop> stops;
  MapType map_type{MapType::Direct};
  std::optional<float> map_unit;
  // `Extend` 0..3 (表 29). Absent is not the same as a written 0: the schema's default is 0, while
  // the reader a document is compared against pads (1). Keeping it optional lets the resolver
  // choose, and the difference stays visible.
  std::optional<int> extend;
  Pos start_point;
  Pos end_point;
};

struct CT_RadialShd {
  std::vector<GradientStop> stops;
  MapType map_type{MapType::Direct};
  std::optional<float> map_unit;
  float eccentricity{0};
  float angle{0};
  Pos start_point;
  float start_radius{0};
  Pos end_point;
  float end_radius{0};
  std::optional<int> extend;
};

struct CT_GouraudPoint {
  float x{0};
  float y{0};
  int edge_flag{0};
  ColorValue color;
};

struct CT_GouraudShd {
  std::vector<CT_GouraudPoint> points;
  std::optional<ColorValue> back_color;
  std::optional<int> extend;
};

struct CT_LaGouraudShd {
  std::vector<CT_GouraudPoint> points;
  std::optional<ColorValue> back_color;
  int vertices_per_row{0};
  std::optional<int> extend;
};

// CT_Color: a basic colour, or one complex colour -- a pattern or a gradient -- that replaces it.
struct CT_Color : ColorValue {
  std::optional<std::shared_ptr<CT_Pattern>> pattern;
  std::optional<CT_AxialShd> axial;
  std::optional<CT_RadialShd> radial;
  std::optional<CT_GouraudShd> gouraud;
  std::optional<CT_LaGouraudShd> la_gouraud;

  bool is_solid() const noexcept {
    return !pattern && !axial && !radial && !gouraud && !la_gouraud;
  }
};

// CT_GraphicUnit (表 34). The pen fields stay optional: an object's own value overrides the draw
// parameter it names, and the OFD default is the last answer -- which the resolver applies, not
// this struct. `clips` and `actions` are defined further down; a vector may hold an incomplete
// type until it is used.
struct CT_GraphicUnit {
  BBox boundary;
  std::optional<std::string> name;
  bool visible{true};
  std::optional<Matrix> ctm;
  std::optional<std::string> draw_param;
  std::optional<float> line_width;
  std::optional<CapStyle> cap;
  std::optional<JoinStyle> join;
  std::optional<float> miter_limit;
  std::optional<float> dash_offset;
  std::optional<std::vector<float>> dash_pattern;
  int alpha{255};
  std::vector<CT_Action> actions;
  std::vector<CT_Clip> clips;
};

// CT_Dest (表 54): where a `Goto` goes. `type` is the schema's spelling (XYZ, Fit, FitH, ...).
struct CT_Dest {
  std::optional<std::string> type;
  std::optional<std::string> page_id;
  std::optional<float> left;
  std::optional<float> top;
  std::optional<float> right;
  std::optional<float> bottom;
  std::optional<float> zoom;
};

// CT_Region (8.7): the region an action reacts to, as closed subpaths of straight and curved
// segments. Only actions carry one; nothing here is drawn.
struct RegionSegment {
  enum class Kind { Move, Line, QuadraticBezier, CubicBezier, Arc, Close };
  Kind kind{Kind::Move};
  Pos point1;
  Pos point2;
  Pos point3;
  bool sweep_direction{false};
  bool large_arc{false};
  float rotation_angle{0};
  std::optional<std::vector<float>> ellipse_size;
  std::optional<Pos> end_point;
};

struct CT_Region {
  struct Area {
    Pos start;
    std::vector<RegionSegment> segments;
  };
  std::vector<Area> areas;
};

// CT_Action (表 51-58): the event, the region it reacts to, and what it does. `kind` names which
// of the choice's elements the document wrote; the matching fields carry that element's values.
struct CT_Action {
  enum class Kind { None, GotoDest, GotoBookmark, Uri, GotoA, Sound, Movie };

  std::string event;
  Kind kind{Kind::None};
  std::optional<CT_Region> region;
  std::optional<CT_Dest> dest;
  std::optional<std::string> bookmark;
  std::optional<std::string> uri;
  std::optional<std::string> base;
  std::optional<std::string> target;
  std::optional<std::string> attach_id;
  std::optional<bool> new_window;
  std::optional<std::string> resource_id;
  std::optional<int> volume;
  std::optional<bool> repeat;
  std::optional<bool> synchronous;
  std::optional<std::string> movie_operator;
};

// CT_PageArea (表 4 and 表 12): the page's own box, as "x y w h" per box. `physical_box` is the
// page itself; the other three are the application, content and bleed areas the standard defines
// around it.
struct CT_PageArea {
  BBox physical_box;
  std::optional<BBox> application_box;
  std::optional<BBox> content_box;
  std::optional<BBox> bleed_box;
};

// One `ofd:TextCode` (表 46): the text and where its first glyph sits. `delta_x`/`delta_y` are the
// advances as written -- `delta_x` one per character, `delta_y` the step from one row to the next,
// and a list shorter than the text carries on with its last value. An absent X or Y means "the
// previous code's", which the resolver applies.
struct CT_TextCode {
  std::string text;
  std::optional<float> x;
  std::optional<float> y;
  std::optional<std::vector<float>> delta_x;
  std::optional<std::vector<float>> delta_y;
};

// One `ofd:CGTransform` (表 48): the characters from `code_position` are drawn with `glyphs`.
struct CT_CGTransform {
  int code_position{0};
  int code_count{1};
  int glyph_count{1};
  std::vector<std::uint16_t> glyphs;
  // The TextCode this entry belongs to, counted from 0 in document order. The schema groups each
  // code's transforms immediately before it, so this is decided by the position in the document.
  int code_index{0};
};

// CT_Text (表 45). `stroke` and `fill` stay optional: an object that writes neither takes the
// schema's default, and an object that writes one must not have a draw parameter's switch answer
// for it.
struct CT_Text : CT_GraphicUnit {
  std::optional<std::string> font;
  float size{0};
  std::optional<bool> stroke;
  std::optional<bool> fill;
  float hscale{1.0f};
  int read_direction{0};
  int char_direction{0};
  int weight{400};
  bool italic{false};
  std::optional<CT_Color> fill_color;
  std::optional<CT_Color> stroke_color;
  std::vector<CT_CGTransform> transforms;
  std::vector<CT_TextCode> codes;
};

// CT_Path (表 35): the outline as the schema's AbbreviatedData string, plus 表 35's two switches.
struct CT_Path : CT_GraphicUnit {
  std::optional<bool> stroke;
  std::optional<bool> fill;
  FillRule rule{FillRule::NonZero};
  std::optional<CT_Color> stroke_color;
  std::optional<CT_Color> fill_color;
  std::string abbreviated_data;
};

// CT_Image's Border (表 43).
struct Border {
  float line_width{0.353f};
  float horizonal_corner_radius{0};
  float vertical_corner_radius{0};
  float dash_offset{0};
  std::optional<std::vector<float>> dash_pattern;
  std::optional<CT_Color> color;
};

// CT_Image (表 43).
struct CT_Image : CT_GraphicUnit {
  std::optional<std::string> resource_id;
  std::optional<std::string> substitution;
  std::optional<std::string> image_mask;
  std::optional<Border> border;
};

// The page-block objects, each the schema's element: the complex type's fields plus the required
// `ID` the element extension adds. `has_boundary` tells a written Boundary from an absent one --
// two cases the four zero floats cannot tell apart, and 表 34 lets a unit leave the attribute out
// (only the schema marks it required).
struct TextObject : CT_Text {
  std::optional<std::string> id;
  bool has_boundary{false};
};

struct PathObject : CT_Path {
  std::optional<std::string> id;
  bool has_boundary{false};
};

struct ImageObject : CT_Image {
  std::optional<std::string> id;
  bool has_boundary{false};
};

// The objects a page block holds, in document order. A block and a composite are held by a shared
// pointer because they hold a vector of these in turn -- the indirection is what lets the variant
// hold a type that holds the variant. Parsed content is never modified, so sharing costs nothing.
using PageObject =
    std::variant<TextObject, PathObject, ImageObject, std::shared_ptr<PageBlock>,
                 std::shared_ptr<CompositeObject>>;

// CT_PageBlock: the grouping container 表 16 gives no attributes but `ID`.
struct CT_PageBlock {
  std::vector<PageObject> objects;
};

// The `ofd:PageBlock` element. `boundary` is a compatibility spelling: CT_PageBlock has no such
// attribute (表 16), and some generators clip a group by writing one anyway. A block met inside a
// layer's object list only groups -- its objects are flattened into the layer and the block clips
// nothing -- so this field is carried for the model's sake, not read by the resolver; a block that
// wraps layers is `collect_layers`' case, and its Boundary becomes each layer's
// `Layer::block_boundary` instead.
struct PageBlock : CT_PageBlock {
  std::optional<std::string> id;
  std::optional<BBox> boundary;
};

// CT_Composite (表 49). The standard puts the group's content in the `CompositeGraphicUnit` the
// `ResourceID` names; the documents in the wild write the objects inline, so both are kept.
struct CT_Composite : CT_GraphicUnit {
  std::optional<std::string> resource_id;
  std::vector<PageObject> inline_objects;
};

struct CompositeObject : CT_Composite {
  std::optional<std::string> id;
  bool has_boundary{false};
};

// One area of a `ofd:Clip` (8.4 and 表 33): a path or a text object, whose geometry is the region.
// The schema spells the path `Path` (CT_Path); the `PathObject` spelling documents carry is a
// Legacy alias and both are held here as a PathObject.
struct ClipArea {
  std::optional<std::string> draw_param;
  std::optional<Matrix> ctm;
  std::variant<std::monostate, PathObject, CT_Text> content;
};

// One `ofd:Clip` (8.4): its areas are one region, so the layout hands the whole clip one region and
// one winding rule fills the areas' contours as their union -- unless the areas agreed on
// `Rule="Even-Odd"`, which punches an overlap out instead.
struct CT_Clip {
  std::vector<ClipArea> areas;
};

// CT_Pattern (8.3.3): a cell of page content repeated across the shape. The viewer models it and
// does not draw it yet; `cell_content` is shared because a colour may be copied.
// `CT_CellContent` is the inline complex type `Page.xsd` gives the `CellContent` element: a page
// block that adds `Thumbnail`, which is where the schema puts that attribute -- not on `Pattern`.
struct CT_CellContent : CT_PageBlock {
  std::optional<std::string> thumbnail;
};

struct CT_Pattern {
  float width{0};
  float height{0};
  std::optional<float> x_step;
  std::optional<float> y_step;
  ReflectMethod reflect_method{ReflectMethod::Normal};
  RelativeTo relative_to{RelativeTo::Object};
  std::optional<Matrix> ctm;
  std::shared_ptr<CT_CellContent> cell_content;
};

// CT_Layer (表 14) and the `ofd:Layer` element's required `ID`.
struct CT_Layer : CT_PageBlock {
  LayerType type{LayerType::Body};
  std::optional<std::string> draw_param;
};

struct Layer : CT_Layer {
  std::optional<std::string> id;
  // A compatibility clip: a layer nested in a `PageBlock` that writes a Boundary inherits it. The
  // schema's page-block has no Boundary; documents still write one, and the objects under it are
  // drawn clipped to it.
  std::optional<BBox> block_boundary;
};

// One `ofd:Template` reference on a page (表 12).
struct PageTemplateRef {
  std::string template_id;
  TemplateOrder z_order{TemplateOrder::Background};
};

// The `ofd:Page` root (表 12).
struct Page {
  std::vector<PageTemplateRef> templates;
  std::vector<std::string> page_res;
  std::optional<CT_PageArea> area;
  std::vector<Layer> layers;
  std::vector<CT_Action> actions;
};

// One CT_Color element. `depth` bounds the pattern-in-colour cycle: a colour may carry a pattern,
// whose cell content is page objects, which carry colours again.
CT_Color read_color(const Ctx& ctx, pugi::xml_node element, int depth = 0);

// CT_PageArea (表 4). Page.xsd's `Page/Area` and Document.xsd's `CommonData/PageArea` share the
// type, so both parse it through this one function.
CT_PageArea read_page_area(const Ctx& ctx, pugi::xml_node node);

// An object's `FillColor`/`StrokeColor`/`Color`: the child element when the document writes one,
// else the same-named attribute, which real generators write (`FillColor="156 82 35"`) and which
// is a Legacy spelling. Writes a Legacy diagnostic in the attribute case.
std::optional<CT_Color> read_color_child(const Ctx& ctx, pugi::xml_node parent,
                                         std::string_view local, int depth = 0);

// The attributes of a graphic unit, without its `Clips`/`Actions` children.
CT_GraphicUnit read_graphic_unit(const Ctx& ctx, pugi::xml_node node);

// One `ofd:Action`, and the `Dest` a `Goto` may carry. Document.xml's outline nodes carry the same
// two, which is why they are part of this header rather than private to page.cpp.
CT_Action read_action(const Ctx& ctx, pugi::xml_node node);
CT_Dest read_dest(const Ctx& ctx, pugi::xml_node node);

// The page objects, each from its own element. `depth` is the container depth it sits at, which is
// what bounds the pattern-in-colour cycle and container nesting alike.
TextObject read_text_object(const Ctx& ctx, pugi::xml_node node, int depth = 0);
PathObject read_path_object(const Ctx& ctx, pugi::xml_node node, int depth = 0);
ImageObject read_image_object(const Ctx& ctx, pugi::xml_node node, int depth = 0);
CompositeObject read_composite_object(const Ctx& ctx, pugi::xml_node node, int depth = 0);
PageBlock read_page_block(const Ctx& ctx, pugi::xml_node node, int depth = 0);
// The objects under a page block or a layer, in document order. An element this model does not
// know is one Warning and is skipped.
void read_page_objects(const Ctx& ctx, pugi::xml_node parent, std::vector<PageObject>& objects,
                       int depth);

// The `ofd:Page` root. Throws SchemaError when `root` is not one.
Page parse_page(pugi::xml_node root, Diagnostics* diagnostics = nullptr);
Page parse_page(const Ctx& ctx, pugi::xml_node root);

}  // namespace ofd::schema
