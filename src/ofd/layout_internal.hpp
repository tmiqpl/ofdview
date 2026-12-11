#pragma once

// The state one page's layout pass carries, and the painters that read it. Every object a page
// draws needs the same two stores -- each embedded font resolved once per package entry and each
// image file read once per page -- and the same display list to append to. Held on one object,
// an object painter can move into a file of its own and still reach them; layout.hpp describes
// what the pass as a whole reads and produces. The helpers the layout files call -- the frame
// arithmetic, the paint word an object fills or strokes with, the pen it strokes with -- are here
// for the same reason: one spelling of each, whichever file reaches for it.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ofd/display_list.hpp"
#include "ofd/layout.hpp"
#include "ofd/resources.hpp"
#include "ofd/schema/page.hpp"

namespace ofd {

// Where a container's own space sits on the page, in millimetres: page = linear . p + translation.
// A page's content is drawn in the page's own space, so the frame starts as the identity; a
// composite hands its children the frame its own Boundary and CTM make, and a nested composite
// composes again -- three nested turns of 120 degrees come back to the identity, which is exactly
// what a sample checks.
using Frame = Matrix;

inline float transform_x(const Matrix& m, float x, float y) { return m.a * x + m.c * y + m.e; }

inline float transform_y(const Matrix& m, float x, float y) { return m.b * x + m.d * y + m.f; }

// The uniform scale a CTM applies to text: the square root of its determinant, which
// halves for a 0.5 scale and stays 1 for a rotation. A degenerate matrix scales the run
// to nothing, which is what such a matrix means.
inline float ctm_scale(const Matrix& m) { return std::sqrt(std::abs(m.a * m.d - m.b * m.c)); }

// `outer` applied to what `inner` produces, both in millimetres.
inline Frame compose(const Frame& outer, const Frame& inner) {
  Frame out;
  out.a = outer.a * inner.a + outer.c * inner.b;
  out.b = outer.b * inner.a + outer.d * inner.b;
  out.c = outer.a * inner.c + outer.c * inner.d;
  out.d = outer.b * inner.c + outer.d * inner.d;
  out.e = outer.a * inner.e + outer.c * inner.f + outer.e;
  out.f = outer.b * inner.e + outer.d * inner.f + outer.f;
  return out;
}

// One object's own placement in its container: page = Boundary origin + CTM(local), which is the
// composition a path, a text code and a picture all use.
inline Frame object_frame(const BBox& boundary, const std::optional<Matrix>& ctm) {
  Frame frame = ctm.value_or(Matrix{});
  frame.e += boundary.x;
  frame.f += boundary.y;
  return frame;
}

// What a text object's Font reference resolved to: the family the renderer may find
// system-wide, and the index of the loaded embedded file (-1 when there is none).
struct ResolvedFont {
  std::string family;
  int embedded_font{-1};
  // 表 44's shape hints, which a system stand-in for a missing family is matched against.
  bool serif{false};
  bool fixed_width{false};
  // The face the resource names is itself bold or slanted: `Bold`/`Italic` on CT_Font.
  bool bold{false};
  bool italic{false};
};

// Resolves the fonts one page's text objects reference. Each embedded file is read once
// per package entry however many objects ask for it, and a failed read is remembered so
// the archive is not reopened for every run that shares it.
class FontStore {
 public:
  FontStore(const LayoutInput& in, DisplayList& list) : in_(in), list_(list) {}

  ResolvedFont resolve(const schema::CT_Text& text) {
    ResolvedFont resolved;
    const FontRes* font =
        in_.res == nullptr || !text.font ? nullptr : in_.res->font(*text.font);
    if (font == nullptr) {
      ++list_.degraded_font_count;
      return resolved;
    }
    // A family name is what a system font is chosen by; FontName is the full name of the
    // face and only stands in when the document leaves FamilyName out.
    resolved.family = font->family_name.empty() ? font->font_name : font->family_name;
    resolved.bold = font->bold;
    resolved.italic = font->italic;
    resolved.serif = font->serif;
    resolved.fixed_width = font->fixed_width;
    if (font->base_loc.empty()) {
      return resolved;
    }
    resolved.embedded_font = embedded_index(font->base_loc, resolved.family);
    if (resolved.embedded_font < 0) {
      ++list_.degraded_font_count;
    }
    return resolved;
  }

 private:
  // Index of `entry`'s file in DisplayList::embedded_fonts, or -1 when it cannot be read.
  int embedded_index(const std::string& entry, const std::string& family) {
    const auto cached = embedded_by_entry_.find(entry);
    if (cached != embedded_by_entry_.end()) {
      return cached->second;
    }
    int index = -1;
    if (in_.fetch_entry) {
      std::vector<std::byte> bytes;
      try {
        bytes = in_.fetch_entry(entry);
      } catch (...) {
        // A font the package names but does not ship is a degraded page, not a failed
        // one: the run falls back to the system font of the same family. Everything is
        // caught, not just std::exception, so layout_page() can promise never to throw.
      }
      if (!bytes.empty()) {
        index = static_cast<int>(list_.embedded_fonts.size());
        list_.embedded_fonts.push_back(EmbeddedFont{family, std::move(bytes)});
      }
    }
    embedded_by_entry_.emplace(entry, index);
    return index;
  }

  const LayoutInput& in_;
  DisplayList& list_;
  std::map<std::string, int> embedded_by_entry_;
};

// One ImageRequest per distinct MultiMedia resource: several ImageObjects may place the
// same image, and the renderer should decode it once. Each request carries the file itself,
// read here so that painting a page never reopens the package.
class ImageStore {
 public:
  ImageStore(const LayoutInput& in, DisplayList& list) : in_(in), list_(list) {}

  int index_for(const std::string& resource_id) {
    const auto cached = index_by_id_.find(resource_id);
    if (cached != index_by_id_.end()) {
      return cached->second;
    }
    const int index = static_cast<int>(list_.images.size());
    ImageRequest request;
    request.resource_id = resource_id;
    if (const auto* media = in_.res != nullptr ? in_.res->multimedia(resource_id) : nullptr;
        media != nullptr && !media->media_file.empty()) {
      request.cache_key = std::string(1, '\0') + "entry:" + media->media_file;
    }
    request.bytes = read_resource(resource_id);
    list_.images.push_back(std::move(request));
    index_by_id_.emplace(resource_id, index);
    return index;
  }

 private:
  // The encoded bytes of `resource_id`'s file, or empty when the tables do not hold the
  // resource, when the package does not ship the entry, or when reading it fails. Nothing
  // here may throw: a page whose image is missing still lays out, and the renderer leaves
  // that one picture out.
  std::vector<std::byte> read_resource(const std::string& resource_id) {
    const MultimediaRes* const media =
        in_.res == nullptr ? nullptr : in_.res->multimedia(resource_id);
    if (media == nullptr || media->media_file.empty() || !in_.fetch_entry) {
      return {};
    }
    try {
      return in_.fetch_entry(media->media_file);
    } catch (...) {
      // Everything is caught, not just std::exception, so layout_page() can promise never
      // to throw.
      return {};
    }
  }

  const LayoutInput& in_;
  DisplayList& list_;
  std::map<std::string, int> index_by_id_;
};

// How deep a container may nest: a page block inside a layer, a composite inside a composite, and
// the objects a composite reaches through its resource. pugixml's parser has no depth limit of its
// own, and a unit that names itself would nest without end, so the one walk bounds itself. 64 is
// far past any page a generator writes.
inline constexpr int kMaxContainerDepth = 64;

// Whether a container at `depth` may still be walked.
inline bool before_limit(int depth) { return depth < kMaxContainerDepth; }

// One unit's pen: 表 34's width, cap, join, miter limit, dash pattern and where it starts, each
// from the object's own attribute, then from the draw parameter it names (along that parameter's
// `Relative` chain), then from the OFD default -- which is what a default-constructed ResolvedPen
// holds.
//
// `stroke` and `fill` are the colours only: the object's own, else the draw parameter's, and
// unset when neither names one. Whether an object paints with them at all is its own switch
// (`CT_Text::fill`/`stroke`, `CT_Path::fill`/`stroke`), and the default ink of a unit that names
// no colour is the painter's rule, because it differs between a text object and a path.
struct ResolvedPen {
  std::optional<Paint> stroke;
  std::optional<Paint> fill;
  float line_width_mm{0.353f};
  CapStyle cap{CapStyle::Butt};
  JoinStyle join{JoinStyle::Miter};
  float miter_limit{4.234f};
  float dash_offset_mm{0};
  std::vector<float> dash_mm;
};

// The draw parameter a unit takes its style from: its own `DrawParam` when it names one, and
// otherwise the one its container declares. A reference the tables cannot resolve answers nothing
// rather than the inherited one: the document named a parameter, and standing in another one for
// it would paint a colour its author did not write. `resources` may be null, and then only
// `inherited` can answer.
const DrawParamRes* object_draw_param(const std::optional<std::string>& id,
                                      const ResourceSet* resources,
                                      const DrawParamRes* inherited);

// The pen one graphic unit strokes with, resolved as ResolvedPen describes. The unit's own two
// colours are passed alongside it because CT_GraphicUnit carries the pen but not the colours: they
// sit on CT_Text and CT_Path, which are the units that paint with them. `resources` may be null,
// and then neither the parameter chain nor a colour space can be followed.
ResolvedPen resolved_pen(const schema::CT_GraphicUnit& unit,
                         const std::optional<schema::CT_Color>& stroke_color,
                         const std::optional<schema::CT_Color>& fill_color,
                         const DrawParamRes* inherited, const ResourceSet* resources);

// A unit's `Alpha` attribute (表 34) multiplied into a paint's own opacity, in BGRA: what a path
// fills or strokes with, what an image's opacity reads, and what a text object's outline is
// coloured with.
std::uint32_t paint_word(const Paint& paint, int alpha);
// The same `Alpha` as the 0..1 opacity an item carries.
float object_opacity(int alpha);

// A pen's dash lengths in DIP: a text object's outline is dashed with the same pen a path is, so
// both read it here.
std::vector<float> dash_lengths(const std::vector<float>& dash_mm);

// The region a Boundary clips to, as segments in DIP: a rectangle in the container's own space,
// placed on the page by `frame`; the identity is what a page block's box asks for.
ClipItem clip_item(const BBox& box, const Frame& frame = Frame{});

// The ramp one paint carries, appended to the list as a GradientItem; -1 when the paint is only a
// colour.
int append_paint(DisplayList& list, const Paint& paint, const BBox& boundary, float alpha,
                 const Frame& frame);

// The size and the pen of a text object as the layout draws it, which a clip area's text does not
// share: `size` is the OFD default when the document wrote none, `hscale` the clamped form, and
// the two directions the normalised ones. A clip area's text is drawn with its own raw values --
// see clip_area_item.
struct TextNorm {
  float size;
  float hscale;
  int char_direction;
};

// Appends one glyph run per TextCode of `text`, drawn at `norm`'s size and turned by its
// `CharDirection`, and painted with `pen`. It takes the list it writes to because a clip area's text is laid out into a list of
// its own, so its glyph outlines never reach the page's.
void add_text_runs(const schema::CT_Text& text, const TextNorm& norm, const ResolvedPen& pen,
                   FontStore& fonts, DisplayList& list, const Frame& frame);

// One page's layout pass. What every object on the page shares -- the fonts resolved so far, the
// images collected so far, the display list being written -- it keeps on itself, so that object
// painters are methods that read that state instead of parameters every call has to carry.
class PagePainter {
 public:
  PagePainter(const LayoutInput& in, DisplayList& list);

  // Paints every layer of one slot. `slot` unset paints all layers in document order: what a
  // template page's own content asks for.
  void paint_page(const schema::Page& page, std::optional<PaintOrder> slot);

 private:
  // The objects one container holds, in document order, drawn in the frame that places that
  // container's own space on the page. `inherited` is the draw parameter the container declares.
  void paint_objects(const std::vector<schema::PageObject>& objects, const Frame& frame,
                     const DrawParamRes* inherited, int depth);
  void paint_object(const schema::PageObject& object, const Frame& frame,
                    const DrawParamRes* inherited, int depth);
  void paint_text(const schema::TextObject& text, const Frame& frame,
                  const DrawParamRes* inherited);
  void paint_path(const schema::PathObject& path, const Frame& frame,
                  const DrawParamRes* inherited);
  void paint_image(const schema::ImageObject& image, const Frame& frame);
  void paint_composite(const schema::CompositeObject& composite, const Frame& frame,
                       const DrawParamRes* inherited, int depth);

  // One area of one `ofd:Clip` (8.4), in page DIP: the region it adds, or nothing when it has no
  // geometry. `paint_clip` merges the areas of one clip into the one item it pushes.
  std::optional<ClipItem> clip_area_item(const schema::ClipArea& area, const Frame& frame);

  // The region one `ofd:Clip` is (8.4), pushed as one item around the object it cuts: every area of
  // the clip is part of the same region, so their contours are filled by one winding rule -- the
  // union, unless the areas agreed on `Rule="Even-Odd"`. `container` is the frame the object is
  // painted in, `boundary` the box that puts it in that frame: together they place the region, and
  // each area's own CTM -- or the object's CTM when the area wrote none -- turns the numbers it
  // holds (8.1.4, 表 33).
  void paint_clip(const schema::CT_Clip& clip, const Frame& container, const BBox& boundary,
                  const std::optional<Matrix>& object_ctm);

  std::size_t visited_objects_{0};
  FontStore fonts_;
  ImageStore images_;
  DisplayList& list_;
  const LayoutInput& in_;
};

}  // namespace ofd
