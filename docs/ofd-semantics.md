# What the viewer reads

The README says what this viewer does; this file says how it reads the places the OFD standard
leaves open. The decisions that drop content are marked where they are stated; the ones this viewer
does not implement at all are in the README's [Known limitations](../README.md#known-limitations).

## Text, fonts and writing direction

- A `TextCode` is read the way 表 45 and 表 46 write it: an `X` or a `Y` it leaves out is the one the
  code before it carried, `\` plus four hexadecimal digits is the character they name (and a space is
  written that way too), and a `DeltaX` of 0 is a glyph on top of the one before it. The layout gives
  every character an advance of its own -- the written ones as written, the rest 0 -- so the run is
  the document's own placement and nothing is measured from the face.
- `Weight` (100..900) is handed to DirectWrite as written, so a family with a Light or Black face
  answers with it; GDI+ has only regular and bold and takes the 600 threshold. `Italic` is asked for,
  and a family with no italic face is slanted -- DirectWrite as its simulated oblique, GDI+ with its
  own synthesis. A font resource's `Serif` and `FixedWidth` are what a stand-in is matched against
  when the family is not installed: a fixed-width amount column falls back to a monospaced face and a
  serifed title to a serif one.
- Vertical writing is what the document says and no more. `ReadDirection` (表 47's clockwise
  angle) is read and kept as written, and supplies no step of its own: the layout applies the
  `DeltaX` and `DeltaY` lists the document wrote and nothing else, so a 90 or 270 column is its own
  `DeltaY` list, a right-to-left label its own negative `DeltaX`, and a code that writes neither
  leaves every character on the code's own origin -- nothing is stepped in from the size, and `1` is
  not remapped to the 90 the generators that write it mean. `CharDirection` turns each character on
  its row (0/90/180/270, clockwise) about its own drawn point, including when the document left the
  advances to the face. OFD's column labels -- a `TextCode` with `DeltaY` and no `DeltaX` -- are the
  same machinery, as are the run-length `g <count> <value>` forms of `DeltaX` and `DeltaY` that real
  invoices use.
- Text is painted by its two CT_Text switches: `Fill="false" Stroke="true"` is a hollow title, its
  letters drawn as the outline `LineWidth` wide in the `StrokeColor` the object or its draw parameter
  names -- the same pens a path strokes with, dash pattern, caps, joins and miter limit included
  (表 34), and the same glyphs the fill would have drawn, so the outline sits exactly where the solid
  letters would. A `StrokeColor` the object leaves out is 表 45's transparent default, so an object
  that says `Stroke="true"` and names no pen colour anywhere paints nothing. The outline is asked of
  the face the run was shaped with, so the two never disagree glyph for glyph.
- `CGTransform` is read as 11.4 defines it: each entry counts from the first character of the
  `TextCode` the schema groups it before (表 48), `CodeCount` and `GlyphCount` default to 1, and a
  range may name fewer glyphs than characters (a ligature) or more (a decomposed character) -- the
  glyphs carry the advance of the characters they draw. The entries have to start at the code's first
  character and meet without a gap or an overlap; a range that covers only the beginning of a code
  draws those characters and stops there, and a range that starts past the first character names
  nothing for the characters before it, so that whole code goes to the font's character map as it is
  spelled -- as does a run whose face is not the file it names.

## Paths, strokes and paints

- A path's two switches are 表 35's, defaults included. `Fill` defaults to false, so a path is filled
  only when it says `Fill="true"` -- every shape the standard's own samples fill says so -- and its
  fill colour defaults to transparent. `Stroke` defaults to true and its colour to black, which is
  the ink a path with no colour of its own is drawn in: the circled symbol before a capital amount an
  e-invoice carries is one such path, and dropping it leaves a gap in the line. An object that names
  a paint of its own is drawn in that paint instead of an unnamed pen, so a `FillColor` without
  `Fill="true"` is a colour the file wrote and did not ask to show. A `PathObject` that names no
  colour is stroked in the default black ink, which is what readers show and what a real invoice's
  circled amount symbol relies on; `Stroke="false"` still suppresses it.
- The stroke and fill of a graphic unit follow the standard: `Cap` keeps `Square` distinct from
  `Butt`, `Join` keeps `Bevel` distinct from `Miter`, and `LineWidth`, `MiterLimit`, `DashPattern`
  and `DashOffset` come from the unit, then from the draw parameter it names -- and that parameter's
  `Relative` chain -- and only then from the OFD default (表 34, 8.2).
- A graphic unit's `Alpha` (0-255) multiplies into its own paints: text, path fills and strokes,
  gradients and pictures alike, so a watermark is as translucent as it says.
- An object's `Clips` are applied: each `ofd:Clip` cuts the object down to its path, several of them
  nest, and a clip path is drawn at its own coordinates, in the object's frame -- the `Area`'s `CTM`
  and then the object's `Boundary` origin place it -- which is what makes a square clipped to a
  circle the circle on a timeline. Both spellings of the area's geometry are read, the standard's
  `PathObject` and the older bare `Path`, and 8.4's rule that a clip is the union of its areas is
  honoured: every `Area` of a `Clip` adds its contours to one region, and an `Area` written as a
  `Text` contributes the outline of its glyphs. Several `Clip` elements still nest, which is 8.4's
  intersection.
- A `Boundary` is a hard cut: a unit draws inside its box and nowhere else, which is what 表 34
  says. The consequences are real and accepted. A stroke drawn along a path's own bounding rectangle
  has half its width outside that rectangle by construction, so cutting trims the outer half of every
  stroked box; and a figure whose parts straddle its box loses what crosses the edge -- a sample's
  four groups are one figure turned 120 degrees about its own centre, with corner markers across the
  box. A previous reading of this paragraph took the two as reasons not to cut; the cut was asked for
  and is what the code does, recorded in
  `docs/superpowers/specs/2026-12-06-clipping-to-the-page-and-the-unit-boundary-design.md`. The box
  is honoured for the other thing it says clearly too: a box with no width or no height has nowhere
  to show anything, so the unit inside one paints nothing even though its coordinates are sound -- a
  trap a sample sets on purpose, and one a reader placing text by its `TextCode`s alone walks into.
  The attribute is optional, and a unit the file left it off draws to its own edge, which is how a
  synthetic page of one rectangle behaves. A unit's own `Clips` then nest inside the box cut, and the
  page's own box and a page block's boundary cut as well: those are the page's edges.

## Gradients and colour

- Gradient paints are drawn: `AxialShd` and `RadialShd`, on text and on paths, with the ramp's stops
  in the object's own frame (page millimetres from its `Boundary` origin) and `Extend` mapped to each
  rasteriser's own modes. A stop with no `Position` is distributed the way 8.3.4.2 says -- the first
  0, the last 1.0, the ones between spread evenly -- and an absent `Extend` pads, which is what the
  reference reader shows.
- A radial ramp is read as its two circles: the start circle the first stop fills and the end circle
  the last, with the cone through them parameterising the space between -- the model a PDF or SVG
  reader uses, and what an eccentric pair (two circles with different centres) means. A concentric
  ramp is what both rasterisers' own radial brushes draw, with the inner radius as a shift of the
  stops in Direct2D and a focus scale in GDI+. An eccentric one, or a degenerate pair whose start
  circle is not inside the end one, is computed by `src/render/gradient_raster.cpp` into a bitmap the
  shape is filled with: neither native brush draws that cone -- Direct2D pads the last stop on the
  near side where PDF pads the first, and GDI+'s path gradient runs along the spokes from an offset
  centre -- and the two backends then show the same picture. Past the end circle the last stop
  carries on, which is "pad".
- A colour is decoded the way 表 26/27 describe: the `ColorSpace` a colour names supplies
  `BitsPerComponent`, so a channel is an integer in `[0, 2^BPC-1]`, and `Index` selects an entry from
  that space's `Palette`; `Alpha` is the colour's opacity. Which model the channels are -- gray, RGB
  or CMYK -- is decided by how many components the colour writes, not by the space's declared `Type`:
  that string is modelled, but it does not overrule the component count. A colour that names no
  colour space keeps the same rule and falls back to what its components imply -- one is gray, three
  RGB, four CMYK, a value above 1 is on the 8-bit scale, and a component may be written as hex
  (`#ee #20 #25`, `#0`). The document's `DefaultCS` is not threaded into that fallback, and no ICC
  `Profile` is applied.

## Images

- An image is placed by the pair its `CTM` and `Boundary` make, and the two real readings of that
  pair are told apart by the matrix's determinant -- the area it multiplies. A CTM that scales
  (`20 0 0 20 0 0`, what an e-invoice writes for its 20 mm QR code) sizes the unit square the picture
  is drawn into: the scale *is* the picture's size. A CTM that changes no area (`-1 0 0 1 58 0`, what
  a sample writes to mirror a 58 mm picture) cannot be a size -- there is nothing to size with -- so
  it turns the object's own box, translation and all. Documents from generators write the first;
  documents written to test a reader write the second, and reading one as the other leaves either a
  1 mm speck in the corner or a picture 20 times too big.
- An image's `ImageMask` is read: the 二值图 it names is decoded through the same cache and cuts the
  picture out, a light mask pixel showing the picture's and a dark one hiding it (表 43) -- so a
  picture with its right half masked away shows its left half and the page beyond it. A mask of
  another size than its picture is sampled nearest-neighbour, so a cut falls on the mask's own edge
  rather than fading across the pixels around it, and a mask that cannot be read leaves the picture
  whole rather than blank.

## Groups, layers and page order

- A `CompositeObject` is read in both forms the documents use: its content is either the objects
  nested inside it -- what generators emit -- or the `CompositeGraphicUnit` its `ResourceID` names
  (第 13 章, 表 49/50), which is the standard's own shape. Its `Boundary`, `CTM` and `Clips` bracket
  the objects, whose coordinates are the group's own, and a group may hold groups. A group's `Alpha`
  applies once to the flattened group rather than once per child, so two overlapping children darken
  once where they meet and a translucent mask over a picture keeps the picture beneath it;
  `Alpha="0"` paints nothing at all. Direct2D draws the group as a layer pushed with that opacity,
  while GDI+ draws it into a layer bitmap the size of the visible clip, in device pixels, reuses that
  bitmap across groups, and blends it over the page once.
- Layers and templates paint in the order GB/T 33190-2016 gives them (图16): a Background template,
  then the Background layers, a Body template, the Body layers, a Foreground template and finally the
  Foreground layers. `Layer/@Type` decides the slot (`Custom` paints with `Body`), and a
  `Template`'s `ZOrder` decides its own; a page may carry any number of each.
- Every `PublicRes` and `DocumentRes` document the document declares is read, in the order it was
  written; an entry in a later one replaces an earlier one with the same ID.
- Both OFD namespace revisions are accepted -- `http://www.ofdspec.org/2016` (GB/T 33190-2016) and
  `http://www.ofdspec.org` (OFD 1.0, what Foxit and older generators write) -- but a document that
  declares no namespace at all is rejected rather than guessed at.

## Diagnostics

A page the parser had to fall back on -- a value it could not read, or a required attribute the
document left out -- is reported once per page through `OFD_EVENT_ERROR`, naming the first element
that is a problem. A compatibility spelling (a comma in an array, `DrawParamID`, `Data`, an attribute
colour, `ZOrder="Body"`) is not a problem and is not reported that way: it carries a `Legacy`
diagnostic instead, which the page report does not count or name.
