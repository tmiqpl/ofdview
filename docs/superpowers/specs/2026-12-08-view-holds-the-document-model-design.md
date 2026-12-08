# The control holds the document model -- design

## Intent

Issue #5. After #4 the outline is one piece of code, but the document model is still written twice:
`DocCore` (package, resources, seals, page cache, page sizes, outline) and `ViewCore` (the same five
things again, plus the scroll position, the zoom and the window). The control is supposed to be the
platform layer: the window, the messages, the device and the placement of pages on it. This round
gives it the document model from the document API and deletes its copy.

The shape was decided in the #5 discussion: **a document model does not own a rasteriser.** A
`render::Backend` owns a window surface, device recovery, a font collection and decoded images --
all device state, all the window's lifetime. Laying a page out needs none of it. So the model
produces display lists, and whoever draws brings its own backend: the `ofd_doc` handle on one side,
the control on the other. (`ofd::doc::render_surface` keeps taking a `DocCore&` for what is the
model's business -- which document a page belongs to, its index range, its layout -- and gains a
`render::Backend&` for the drawing itself. The borrow-a-backend alternative was rejected: it keeps
the misplacement and adds an "owned or borrowed" mode to paper over it.)

## Goals

- `DocCore` owns no rasteriser and no `BackendRequest`; opening a document parses it. The
  `ofd_doc` handle owns the backend and hands it to every render, in the order and with the
  failure classes the API already documents.
- `ViewCore` holds a `std::unique_ptr<ofd::doc::DocCore>` and loses `package`, `resources`,
  `seals`, `page_cache`, `page_list`, `lay_out_page`, `cached_page`, `page_width_dip`,
  `page_height_dip`, `page_count` and the outline member #4 added.
- The control keeps what is platform and presentation: `hwnd`, options, DPI, client size, current
  page, zoom, fit mode, `scroll_y_dip`, `page_tops_dip`, the last error, the event callback, the
  held reports, the paint-retry seams, and the painting itself.
- `ofd_doc_*` and `ofd_view_*` do not change: same signatures, same statuses, same pixels, same
  event order. The suite is the proof.

## Non-goals

- `Dest` landing (`Left`/`Top`/`Zoom` on activation) -- separate issue, as #4 says.
- Any change to `ofd_init`, `OFDVIEW_BACKEND`, backend selection or `ofd_view_backend`.
- Sharing the page cache differently from today: both sides keep the three most recently laid-out
  pages (`kPageCacheLimit` was 3 on both sides).

## Constraints

- One thread per document, as today: the backend the `ofd_doc` handle makes belongs to the thread
  that opened it, and `ofd_init` still settles that thread's backend kind.
- A page handle must be closed before its document; the backend pointer a page handle holds is
  owned by the document handle, whose `unique_ptr` is never re-seated, so it cannot dangle while
  the page is valid.
- `tests/test_no_d3d_imports.cpp` and the export-mode demo must keep loading no Direct2D when GDI+
  is the backend: nothing here changes what is imported or when.
- The report a page carries reaches the host once per layout through `OFD_EVENT_ERROR`, in the
  order the pages were laid out -- before `OFD_EVENT_DOC_OPENED` while an open is in progress.

## The shape

```cpp
// src/doc/doc_core.hpp -- the model
static std::unique_ptr<DocCore> open_path(const std::wstring& path);
static std::unique_ptr<DocCore> open_memory(std::vector<std::byte> bytes);
const Package& package() const noexcept;                 // for a test that reads the entry cache
int page_count() const noexcept;
void page_size_pt(int index0, double* w, double* h);      // lays the page out, as today
// A page's box without laying anything out: the laid-out box when the page is cached, the
// `PageArea` Document.xml declares otherwise. Throws out_of_range for an index the document
// does not have.
void page_box_dip(int index0, float* width_dip, float* height_dip) const;
// `laid_out_now`, when not null, says whether this call laid the page out (true) or answered
// from the cache (false). The control raises the page's report only for a fresh layout.
const DisplayList& page_list(int index0, std::string* report = nullptr,
                             bool* laid_out_now = nullptr);
int layout_count() const noexcept;
bool holds_layout(int index0) const noexcept;             // the cache policy, observable
void drop_cached_layouts() noexcept;                      // a test's fresh layout
// The drawing takes the rasteriser it draws with.
RenderResult render_surface(render::Backend& backend, DocCore& document, const PageCore& page, ...);
```

`ofd_doc_api.cpp`:

```cpp
struct DocHandle {
  DocCore* document{nullptr};
  std::shared_ptr<Liveness> liveness;
  std::unique_ptr<ofd::render::Backend> backend;   // the rasteriser every page of it draws with
};
struct PageHandle {
  std::shared_ptr<Liveness> liveness;
  PageCore page;
  ofd::render::Backend* backend{nullptr};          // the document handle's, borrowed
};
```

- `open_document(open, out)`: call `open()` (parsing failures first), then `render::create(...)`,
  then build the handle; a rasteriser that cannot be made is `OFD_E_BACKEND_UNAVAILABLE` with
  `create`'s text. `doc::BackendUnavailable` and `doc::BackendRequest` go away.
- `ofd_doc_backend` answers `handle->backend->kind()`; `ofd_doc_close` deletes the document, then
  releases the backend.
- `ofd_page_open` stores `handle->backend.get()`; `ofd_page_render` passes it to
  `render_surface`.

`ViewCore` (`src/view/view_internal.hpp`): `std::unique_ptr<ofd::doc::DocCore> document;` replaces
the package/resources/seals/page cache/outline members; `page_list(int)`, `page_count()` and
`page_width_dip/page_height_dip` stay as one-line wrappers over the model, so the tests that read
them keep reading the same behaviour. `open()` becomes: read the bytes, `backend->reset_document()`,
`document = DocCore::open_memory(...)`, reset the view state, `relayout()`; `close()` resets the
document and the view state. A fresh page's report is raised only when `laid_out_now` is true.

## What is left to the builder

The wording of the new comments; whether `drop_cached_layouts` and `holds_layout` are named that
way in the end (they exist so the tests that used to clear the control's cache can still say what
they mean); the order of the members in the two handle structs.
