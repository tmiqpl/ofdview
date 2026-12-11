#pragma once

// The display list: one laid-out page in DIPs, in paint order, and nothing else. No
// millimetre, no Direct2D and no Windows type appears here, so the layout pass can be
// tested on its own and the renderer has a fixed, platform-independent input.

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ofd/types.hpp"

namespace ofd {

// One path segment, already in DIP. MoveTo and LineTo use x[0], x[1]; CubicTo uses two
// control points and the end point (x[0..5]); Close uses none.
struct PathSeg {
  enum class Kind { MoveTo, LineTo, CubicTo, Close };
  Kind kind{Kind::MoveTo};
  float x[6]{};
};

// One text run: a single OFD TextCode, the characters it draws and where they start.
// The renderer maps `utf8` to glyphs with whatever font it can find for `font_family`.
struct GlyphRunItem {
  // The font request. `embedded_font` indexes DisplayList::embedded_fonts and is -1
  // when the run has no embedded file to load. `bold` is set by a `Weight` of 600 or more
  // on the text object, or by a `Bold` font resource; `italic` by either `Italic`.
  std::string font_family;
  bool bold{false};
  bool italic{false};
  // `Weight` (表 45's 100..900, 400 by default): the face the family should supply. DirectWrite
  // has the whole range, so a 300 title gets the family's Light face rather than its Regular one;
  // `bold` above is what a rasteriser with only two faces has to make do with.
  int weight{400};
  // 表 44's `Serif` and `FixedWidth`: the shape of the face the document was written with, which is
  // what a system stand-in has to match when the family itself is not installed.
  bool serif{false};
  bool fixed_width{false};
  int embedded_font{-1};
  float size_dip{0};
  // `HScale`: the glyphs are drawn this many times as wide, about each glyph's own origin, while
  // the advances stay what the document wrote. The renderers divide the advances they hand the
  // rasteriser by it and scale the run's own transform, which squeezes the glyphs and leaves the
  // layout alone.
  float hscale{1.0f};

  std::string utf8;
  // One glyph index per UTF-8 character, from the object's `CGTransform` (11.4), or empty when
  // the document left the characters to the font's `cmap`. A glyph index addresses the file the
  // run names directly, so a subset that lost its `cmap` can still be drawn as the document
  // wrote it. The indices are only meaningful for `embedded_font`; a renderer that has to
  // substitute must ignore them and map the characters instead.
  std::vector<std::uint16_t> glyph_ids;
  // One per glyph id: the character it draws, by index into `utf8`. Empty when the two are one to
  // one, which is what a character-map run is; a ligature names one glyph for two characters and a
  // decomposed mark two glyphs for one, and only this says which. A glyph that starts a character
  // carries that character's advance, and one that continues it carries none -- the advance of the
  // characters it spans belongs to the first glyph of the group.
  std::vector<std::size_t> glyph_at;
  // One advance per UTF-8 character -- never per byte. 表 46 gives `DeltaX` no default: a character
  // with no advance of its own takes the last one the document wrote, and a code that wrote none at
  // all advances nowhere. The list is empty only for a run that was cut into single characters,
  // whose `origin_x` already places them.
  std::vector<float> advances_dip;
  // The list is the document's own per-character placement, so a renderer must not measure a
  // character in its stead: an advance of 0 is where the next glyph starts, not an invitation to
  // ask the face. A run built outside the layout pass may leave it false.
  bool advances_are_absolute{false};
  // One downward offset per UTF-8 character, in DIP, from the OFD `DeltaY` advances: the
  // n-th character is drawn this far below the run's origin, so one code can set the rows
  // of a block. Empty means every character sits on the baseline. The shaper folds these
  // into the per-glyph offsets it places, so a sink draws each glyph at its own row without
  // moving the run as a whole.
  std::vector<float> offsets_y_dip;

  // Baseline origin of the first character, in page DIP.
  float origin_x{0};
  float origin_y{0};
  // The characters are turned a quarter on their side (`CharDirection` 90 or 270), which is how a
  // vertical label's glyphs lie. Such a glyph is placed by its box, not by its baseline: the row it
  // sits in is one em tall, and the glyph is lifted by one em so the box starts at the row's top
  // instead of the body hanging below the row's baseline. Half a turn needs no such move, because
  // the box straddles the baseline either way.
  bool sideways{false};
  // `CharDirection` for a run the layout could not split into one run per character, because where
  // each character starts is the face's own measurement: the renderer turns every glyph this many
  // degrees clockwise about its own pen position. 0 when the layout placed the characters itself.
  int turn{0};

  // 0xAARRGGBB, with the text object's Alpha already multiplied in. This is the fallback when
  // `gradient` is -1, and the first stop's colour when it is not.
  std::uint32_t color_bgra{0xFF000000};
  // Index into DisplayList::gradients, or -1 for the solid colour.
  int gradient{-1};

  // How the run is painted: filled unless the document turned the fill off, and stroked when it
  // asked to be -- `Stroke="true" Fill="false"` is a hollow title, its letters drawn as outlines
  // `stroke_width_dip` wide in `stroke_bgra`. The pen's colour, index into DisplayList::gradients
  // and width are the ones a path's stroke carries, so a renderer paints both the same way.
  bool fill_text{true};
  bool stroke_text{false};
  std::uint32_t stroke_bgra{0xFF000000};
  int stroke_gradient{-1};
  float stroke_width_dip{0};
  // 表 34's pen, as a path's: the dash pattern in the run's own page DIP (already scaled with the
  // object, like `stroke_width_dip`), where it starts, how far a mitered corner may reach, and the
  // end-cap and corner styles. Empty `dash` is a solid outline.
  std::vector<float> dash;
  float dash_offset_dip{0};
  CapStyle cap{CapStyle::Butt};
  JoinStyle join{JoinStyle::Miter};
  float miter_limit{4.234f};

  // The residual linear part of the object's CTM (a b c d e f): the identity when the CTM
  // only translates and scales, because origin_x/origin_y and size_dip already carry
  // both. A rotation or a shear is left here for the renderer to apply about the run
  // origin, so the run turns with the page instead of standing upright.
  float transform[6]{1, 0, 0, 1, 0, 0};
};

// One path, filled and/or stroked. `fill` and `stroke` are 0xAARRGGBB and unset when the
// object paints nothing with them; `dash` holds dash and gap lengths in DIP and is empty
// for a solid stroke.
//
// Unlike a text run, whose origin and size already carry the object's CTM, a path's
// points stay in the object's own space: `segs` are converted to DIP but not transformed,
// and the renderer applies `transform` -- that same CTM, with its translation converted to
// DIP -- to the points, the stroke width and the dash lengths alike, so the whole path
// scales and turns with the page.
// One stop of a gradient settled into the display list: where it sits along the ramp and the
// colour it paints there, already packed to 0xAARRGGBB with the object's alpha applied.
struct GradientStopItem {
  float position{0};
  std::uint32_t bgra{0};
};

// A gradient paint, in page DIP. `stops` is sorted by position and holds at least two entries;
// `x0/y0` and `x1/y1` are the ramp's axis and `r0/r1` its inner and outer radius for a radial
// one. Everything is page DIP -- the object that carries the paint does not transform it, which
// is what OFD's object frame means: the ramp sweeps across the page while the objects it paints
// stay where their Boundary puts them.
struct GradientItem {
  enum class Kind { Axial, Radial };
  Kind kind{Kind::Axial};
  std::vector<GradientStopItem> stops;
  float x0{0};
  float y0{0};
  float x1{0};
  float y1{0};
  float r0{0};
  float r1{0};
  // OFD's `Extend`: 0 none, 1 pad, 2 repeat, 3 reflect. A renderer that has no mode for one of
  // them pads, which is what every reader shows for the common case.
  int extend{1};
};

struct PathItem {
  std::vector<PathSeg> segs;
  bool even_odd{false};
  std::optional<std::uint32_t> fill;
  std::optional<std::uint32_t> stroke;
  // Index into DisplayList::gradients when the fill or the stroke is a ramp; -1 when it is the
  // solid colour above. A gradient a document asked for and this build could not read leaves
  // the colour in place, so the item still paints.
  int fill_gradient{-1};
  int stroke_gradient{-1};
  float stroke_width_dip{0};
  std::vector<float> dash;
  // Where the dash pattern starts, in the same object DIP as `dash`. A renderer converts it to
  // its own unit -- both GDI+ and Direct2D measure the offset in stroke widths.
  float dash_offset_dip{0};
  CapStyle cap{CapStyle::Butt};
  JoinStyle join{JoinStyle::Miter};
  float miter_limit{4.234f};
  float transform[6]{1, 0, 0, 1, 0, 0};
};

// One image placed on the page: `image_index` indexes DisplayList::images and `dest_*` is
// the destination rectangle in page DIP. `transform` is the object CTM, with its
// translation converted to DIP, and the renderer applies it to the destination rectangle
// and to the decoded image.
//
// The object's Boundary means two different things, and which one it is is decided by
// whether the CTM's linear part is the identity:
//  * Identity CTM -- "the image fills its Boundary": `dest_*` is the Boundary as written,
//    converted to DIP, and the Boundary supplies the size. This is the placement a
//    document whose image object carries no CTM (or only a translation) asks for.
//  * Any other linear part: OFD draws the picture into the unit square and transforms
//    that square by the CTM, so `dest_*` is the unit square converted as a length
//    (mm_to_dip(1) wide and high) and `transform` composes the CTM with the Boundary
//    origin -- the square turns and scales with the CTM, and the Boundary moves it onto
//    the page. A 20x CTM therefore draws a 20 mm picture, not a Boundary-sized one.
// Either way the renderer only has to draw `dest_*` under `transform`.
struct ImageItem {
  int image_index{-1};
  // Index into DisplayList::images of the 二值图 that cuts the picture out, or -1 when it has
  // none. The mask is a picture file of its own, decoded through the same cache.
  int mask_index{-1};
  float dest_x{0};
  float dest_y{0};
  float dest_w{0};
  float dest_h{0};
  float transform[6]{1, 0, 0, 1, 0, 0};
  // The object's `Alpha`, 0..1: how opaque the whole picture is laid down. 1 is the common case.
  float opacity{1.0f};
};

// Pushes a clip region bounded by `segs`; the matching ClipPopItem, after the items it
// clips, pops it. The two always come in pairs.
struct ClipItem {
  // One clip region (8.4): every area of one `Clip`, a unit's own `Boundary`, a page block's
  // Boundary, or the page's `Area`. The layout pushes one ClipItem per region, so separate clips
  // intersect as nested clips, and this item's contours are filled by its own winding rule --
  // their union, unless the areas agreed on `Rule="Even-Odd"`.
  std::vector<PathSeg> segs;
  bool even_odd{false};
  // The areas the document wrote as a text object: the region is the outline of their glyphs, which
  // the translator builds. Their contours join the paths above the same way.
  std::vector<GlyphRunItem> texts;
};

struct ClipPopItem {};

// CompositeObject::Alpha applies once to the flattened children, not once per child.
struct OpacityGroup {
  float opacity;
  std::size_t item_count;  // number of following items belonging to this group
};

// Immutable encoded resource data. Copying a display list or placing an artwork shares its
// payload instead of copying every encoded picture and font. The data stays alive until the
// last list that references it is gone.
class EncodedBytes {
 public:
  EncodedBytes() = default;
  EncodedBytes(std::vector<std::byte> bytes) {
    if (!bytes.empty()) {
      bytes_ = std::make_shared<const std::vector<std::byte>>(std::move(bytes));
    }
  }
  EncodedBytes(std::initializer_list<std::byte> bytes)
      : EncodedBytes(std::vector<std::byte>(bytes)) {}
  explicit EncodedBytes(std::shared_ptr<const std::vector<std::byte>> bytes)
      : bytes_(std::move(bytes)) {}

  std::size_t size() const noexcept { return bytes_ ? bytes_->size() : 0; }
  bool empty() const noexcept { return size() == 0; }
  const std::byte* data() const noexcept { return bytes_ ? bytes_->data() : nullptr; }
  const std::byte& operator[](std::size_t index) const noexcept { return (*bytes_)[index]; }
  operator std::span<const std::byte>() const noexcept { return {data(), size()}; }

 private:
  std::shared_ptr<const std::vector<std::byte>> bytes_;
};

// One image the renderer has to decode, named by the OFD MultiMedia resource the page
// references; ImageItem::image_index indexes these. `bytes` is the encoded file (PNG,
// JPEG, ...) as the layout pass read it out of the package, so the renderer never touches
// the archive or the disk; it is empty when the document names no resource the tables
// know, or one the package does not ship, and the image is then simply not painted.
struct ImageRequest {
  std::string resource_id;
  EncodedBytes bytes;
  // A seal impression is a picture of a stamp on its paper, and the paper is not part of the
  // stamp: a renderer keys the near-white pixels out instead of laying a white box over whatever
  // the stamp was put on. Everything else -- a page's own artwork -- paints as it is stored.
  bool white_is_transparent{false};
  // Resolved file identity, including its package scope. Empty for manually constructed lists.
  std::string cache_key{};
};

// One embedded font file the renderer can register, indexed by
// GlyphRunItem::embedded_font. `family_name` is the name to register it under.
struct EmbeddedFont {
  std::string family_name;
  EncodedBytes bytes;
};

// One page ready to draw: the page box and the items in paint order.
struct DisplayList {
  float width_dip{0};
  float height_dip{0};

  std::vector<std::variant<GlyphRunItem, PathItem, ImageItem, ClipItem, ClipPopItem, OpacityGroup>> items;

  std::vector<ImageRequest> images;
  std::vector<EmbeddedFont> embedded_fonts;
  // Every ramp the page's items refer to, by index. Shared: two objects that draw the same
  // gradient refer to the same entry.
  std::vector<GradientItem> gradients;

  // Text that fell back to a system font even though the document asked for an embedded
  // one, plus text whose font resource could not be resolved at all. 0 means every font
  // the page asked for was found.
  int degraded_font_count{0};
  bool resource_limit_reached{false};
};

// Appends `source`'s items to `target`, scaled by `scale` about the origin and then moved by
// `(dx_dip, dy_dip)` -- how a page's seal, drawn as its own small OFD, is placed at the
// stamp's Boundary on top of the page. Glyph runs have their origin, size, advances and
// vertical offsets scaled; paths, clips and images get the scale folded into their own
// matrix (a path's points stay in its local space, so only its matrix changes).
void append_transformed(DisplayList& target, const DisplayList& source, float scale, float dx_dip,
                        float dy_dip);

}  // namespace ofd
