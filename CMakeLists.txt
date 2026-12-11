cmake_minimum_required(VERSION 3.28)
project(ofdview LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# The CRT, chosen once for the whole build: the vendored zlib and pugixml are compiled here, so
# they must agree with ofdview, and a module cannot link one of them against the static runtime and
# another against the DLL one. ON links it statically (/MT, the default): ofdview.dll then carries
# its own runtime and a host ships the DLL with no VC++ redistributable to install. OFF links the
# DLL runtime (/MD) and leaves that dependence to the host. Both work for a DLL here because the
# public boundary passes no CRT-owned memory: a surface's and a bitmap's pixels are the caller's or
# CoTaskMemAlloc's, and the error text stays inside the DLL until the next call.
# CMAKE_MSVC_RUNTIME_LIBRARY seeds every target defined below.
option(OFDVIEW_STATIC_RUNTIME "Link the Visual C++ runtime statically (/MT)" ON)
if(MSVC)
  if(OFDVIEW_STATIC_RUNTIME)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  else()
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
  endif()
endif()

add_library(ofd_zlib STATIC
  third_party/zlib/adler32.c third_party/zlib/compress.c third_party/zlib/crc32.c
  third_party/zlib/deflate.c third_party/zlib/gzclose.c third_party/zlib/gzlib.c
  third_party/zlib/gzread.c third_party/zlib/gzwrite.c third_party/zlib/infback.c
  third_party/zlib/inffast.c third_party/zlib/inflate.c third_party/zlib/inftrees.c
  third_party/zlib/trees.c third_party/zlib/uncompr.c third_party/zlib/zutil.c)
target_include_directories(ofd_zlib SYSTEM PUBLIC third_party/zlib)

add_library(ofd_pugixml STATIC third_party/pugixml/src/pugixml.cpp)
target_include_directories(ofd_pugixml SYSTEM PUBLIC third_party/pugixml/src)

# The library's own code, compiled once and linked twice: into ofdview.dll and into the static
# ofdview_static.lib the test suite links. The tests reach the parser, the layout pass and the two
# backends directly -- they are the project's own units -- and a DLL exports only the C API, so
# keeping a static target beside it is what lets them go on doing that. Both are built from these
# same objects, so what the tests exercise and what the DLL runs cannot drift apart.
add_library(ofdview_objects OBJECT src/ofd/schema/xml_reader.cpp src/ofd/schema/page.cpp
                                    src/ofd/schema/res.cpp src/ofd/schema/document.cpp
                                    src/ofd/schema/ofd.cpp src/ofd/schema/signature.cpp
                                    src/ofd/schema/extended.cpp
                                    src/ofd/inflate.cpp src/ofd/zip.cpp
                                    src/ofd/xml.cpp src/ofd/package.cpp src/ofd/resources.cpp
                                    src/ofd/color.cpp src/ofd/paint.cpp
                                    src/ofd/path_data.cpp
                                    src/ofd/layout.cpp src/ofd/layout_text.cpp
                                    src/ofd/layout_path.cpp src/ofd/layout_paint.cpp
                                    src/ofd/layout_image.cpp src/ofd/layout_composite.cpp
                                    src/ofd/display_list.cpp src/ofd/paint_page.cpp
                                    src/ofd/text_shape.cpp
                                    src/ofd/page_layout.cpp
                                    src/ofd/outline.cpp src/doc/outline_index.cpp
                                    src/ofd/seal_artwork.cpp src/render/backend.cpp
                                    src/render/d2d/d2d_factory.cpp
                                    src/render/font_style.cpp src/render/system_module.cpp
                                    src/render/font_name.cpp
                                    src/render/image_mask.cpp
                                    src/render/gradient_raster.cpp src/render/d2d/d2d_backend.cpp
                                    src/render/canvas.cpp src/render/d2d/d2d_canvas.cpp
                                    src/render/d2d/d2d_device.cpp src/render/d2d/d2d_fonts.cpp
                                    src/render/d2d/dwrite_memory_fonts.cpp src/render/d2d/d2d_images.cpp
                                    src/render/gdiplus/gdiplus_backend.cpp
                                    src/render/gdiplus/gdiplus_canvas.cpp
                                    src/render/gdiplus/gdiplus_device.cpp
                                    src/render/gdiplus/gdiplus_images.cpp
                                    src/render/gdiplus/gdiplus_fonts.cpp
                                    src/doc/doc_core.cpp
                                    src/view/view_core.cpp src/api/ofd_view_api.cpp
                                    src/api/ofd_doc_api.cpp)
target_include_directories(ofdview_objects PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
                                PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
                                        ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(ofdview_objects PRIVATE ofd_pugixml ofd_zlib windowscodecs ole32
                                          user32 gdi32 gdiplus shlwapi)

# The render layer's side of the seam, checked when the build is configured. src/ofd/paint_page.cpp
# is the one place a display list is read; a sink under src/render/ draws canvas primitives and
# knows no OFD vocabulary. Six surface files are the exception -- a backend's own frame and the
# export convenience `render_page` keep their DisplayList parameter -- and they are named here one
# by one, so a file added to src/render/ is inside the rule by default. Two questions are asked:
# does a file outside the whitelist include the display list or the header that carries it
# (`render/backend.hpp`), and does any file -- these six included -- carry a word the layer must
# not speak (`hscale`, `CGTransform` from an OFD text object's glyph transform, `mm_to_dip` from
# the document's millimetres, `white_is_transparent` from its paper rule, `embedded_font` from its
# font reference). A word is matched as an identifier, so `add_embedded_font` is the font library's
# own method and not the display list's field.
#
# It is a configuration check rather than a test because a violation has no runtime behaviour to
# observe: a sink that named a display list would compile, link and draw exactly the same pixels.
file(GLOB_RECURSE ofdview_render_sources CONFIGURE_DEPENDS
     ${CMAKE_CURRENT_SOURCE_DIR}/src/render/*.cpp
     ${CMAKE_CURRENT_SOURCE_DIR}/src/render/*.hpp)
set(ofdview_render_surface_files
    src/render/backend.hpp
    src/render/backend.cpp
    src/render/d2d/d2d_backend.hpp
    src/render/d2d/d2d_backend.cpp
    src/render/gdiplus/gdiplus_backend.hpp
    src/render/gdiplus/gdiplus_backend.cpp)
foreach(ofdview_render_source IN LISTS ofdview_render_sources)
  file(RELATIVE_PATH ofdview_render_source_path ${CMAKE_CURRENT_SOURCE_DIR}
       ${ofdview_render_source})
  file(READ ${ofdview_render_source} ofdview_render_source_text)
  if(NOT ofdview_render_source_path IN_LIST ofdview_render_surface_files)
    foreach(ofdview_display_list_header ofd/display_list.hpp render/backend.hpp)
      string(FIND "${ofdview_render_source_text}" "${ofdview_display_list_header}"
             ofdview_display_list_at)
      if(NOT ofdview_display_list_at EQUAL -1)
        message(FATAL_ERROR
                "${ofdview_render_source_path}: the render layer may not name the display list "
                "(${ofdview_display_list_header}). Only the surface files may: "
                "${ofdview_render_surface_files}. Everything else under src/render/ draws canvas "
                "primitives, and src/ofd/paint_page.cpp is the one place a display list is read.")
      endif()
    endforeach()
  endif()
  foreach(ofdview_render_word hscale CGTransform mm_to_dip white_is_transparent embedded_font)
    string(REGEX MATCH "(^|[^A-Za-z0-9_])${ofdview_render_word}([^A-Za-z0-9_]|$)"
           ofdview_word_hit "${ofdview_render_source_text}")
    if(NOT ofdview_word_hit STREQUAL "")
      message(FATAL_ERROR
              "${ofdview_render_source_path}: the render layer may not use "
              "'${ofdview_render_word}'. It is OFD vocabulary, and resolving it is the "
              "translator's job (src/ofd/paint_page.cpp), not a rasteriser's.")
    endif()
  endforeach()
endforeach()

# The deliverable: ofdview.dll. Only the C API is exported, through a module-definition file, so
# every exported name is the one its header declares -- `ofd_view_open`, never `_ofd_view_open@8`
# on x86 and never a mangled C++ symbol. The list writes those names undecorated and lets the
# linker find the decorated symbol (see the comment in the .def), so one file serves both
# architectures; the linker fails on an entry whose symbol does not exist, and
# tests/test_dll_exports.cpp fails a list that lost one the headers declare.
add_library(ofdview SHARED $<TARGET_OBJECTS:ofdview_objects>
                         ${CMAKE_CURRENT_SOURCE_DIR}/src/api/ofdview.def
                         ${CMAKE_CURRENT_SOURCE_DIR}/src/api/ofdview.rc)
# Everything the DLL links is its own business: a host imports the API and nothing else, so the
# rasterisers, COM and the two vendored libraries stay PRIVATE. A host that also passes these
# libraries to its own link is unaffected; one that does not still gets a working ofdview.dll.
target_link_libraries(ofdview PRIVATE ofd_pugixml ofd_zlib windowscodecs ole32 user32 gdi32
                                    gdiplus shlwapi)
target_include_directories(ofdview PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
# The header-only C++ PNG helper also uses GDI+ when WIC is unavailable.
target_link_libraries(ofdview INTERFACE gdiplus)

# The static form, built from the same objects and carrying the same public interface the library
# had before it became a DLL: the test suite and any caller that wants the internals link this.
add_library(ofdview_static STATIC $<TARGET_OBJECTS:ofdview_objects>)
target_include_directories(ofdview_static PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src
                                                 ${CMAKE_CURRENT_SOURCE_DIR}/include)
# xml.hpp is part of this target's public headers, so pugixml is a public dependency.
# WIC is the imaging system library; ole32 is COM, which WIC and the imaging formats need. user32
# and gdi32 are the window itself, gdi32 the BeginPaint/EndPaint pair around a frame. gdiplus is the
# GDI+ backend's rasteriser and the GDI+ font collection its text will come from. shlwapi is
# SHCreateMemStream, the stream a picture is decoded from when its bytes are already in memory.
# Direct2D and DirectWrite are deliberately *not* here: the two entry points this project calls
# (`D2D1CreateFactory`, `DWriteCreateFactory`) are resolved through LoadLibrary, so a host that only
# ever paints through GDI+ never maps either library (src/render/system_module.hpp, and the import
# tables tests/test_pe_compatibility.cpp reads). No d3d11 or dxgi either: the Direct2D backend is
# written against 1.0 render targets, so nothing this project compiles calls Direct3D.
target_link_libraries(ofdview_static PUBLIC ofd_pugixml windowscodecs ole32
                                     user32 gdi32 gdiplus PRIVATE ofd_zlib shlwapi)
if(MSVC)
  # /utf-8: sources are UTF-8 -- non-ASCII in comments and in the test fixtures' string literals --
  # and the compiler's default code page would turn one into a C4819 diagnostic that /WX rejects.
  target_compile_options(ofdview_objects PRIVATE /W4 /WX /permissive- /utf-8)
  target_compile_options(ofd_zlib PRIVATE /W0)
  target_compile_options(ofd_pugixml PRIVATE /W0)
endif()

# The demo host: a plain Win32 application, WIN32 so it has WinMain and no console. comdlg32 is
# the file open dialog, shell32 the drag-and-drop the frame accepts. Everything else -- the
# control, its renderer and the export -- comes through ofdview.dll, which is what a host ships;
# windowscodecs and ole32 are here because ofdview.hpp writes its PNG with WIC itself.
add_executable(ofdview_demo WIN32 demo/main.cpp demo/demo.rc)
target_link_libraries(ofdview_demo PRIVATE ofdview comctl32 comdlg32 shell32 windowscodecs
                                          ole32)
if(MSVC)
  target_compile_options(ofdview_demo PRIVATE /W4 /WX /permissive- /utf-8)
endif()

add_executable(ofdview_tests tests/main.cpp tests/test_smoke.cpp tests/test_inflate.cpp
                           tests/ofd_fixture.cpp tests/test_zip.cpp tests/test_xml.cpp
                           tests/test_package.cpp tests/test_resources.cpp
                           tests/test_color.cpp
                           tests/test_schema_xml_reader.cpp tests/test_schema_page.cpp
                           tests/test_schema_res.cpp tests/test_schema_document.cpp tests/test_schema_signature.cpp tests/test_schema_extended.cpp
                           tests/test_layout_text.cpp tests/test_layout_resolution.cpp
                           tests/test_path_data.cpp
                           tests/test_layout_geometry.cpp tests/pixel.cpp
                           tests/test_render_path.cpp tests/test_d2d_fonts.cpp
                           tests/test_render_text.cpp tests/test_d2d_images.cpp tests/test_gradient_raster.cpp
                           tests/test_render_image.cpp tests/test_view.cpp
                           tests/test_view_input.cpp tests/test_seal_artwork.cpp tests/test_page_export.cpp
                           tests/test_demo_smoke.cpp tests/test_backend.cpp
                           tests/test_gdiplus_path.cpp tests/test_gdiplus_image.cpp
                           tests/test_gdiplus_text.cpp tests/test_font_name.cpp
                           tests/test_pe_compatibility.cpp tests/test_doc_api.cpp
                           tests/test_canvas_path.cpp tests/test_paint_page.cpp
                           tests/test_d2d_canvas.cpp tests/test_gdiplus_canvas.cpp
                           tests/test_text_shape.cpp
                           tests/test_outline.cpp tests/test_view_outline.cpp
                           tests/test_dll_exports.cpp
                           tests/doc_header_is_c.c)
# Catch a new test translation unit that was created but never linked into the harness.
file(GLOB ofdview_test_translation_units CONFIGURE_DEPENDS RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}"
     "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_*.cpp")
get_target_property(ofdview_registered_test_sources ofdview_tests SOURCES)
foreach(ofdview_test_source IN LISTS ofdview_test_translation_units)
  if(NOT ofdview_test_source IN_LIST ofdview_registered_test_sources)
    message(FATAL_ERROR "${ofdview_test_source} is not registered in ofdview_tests")
  endif()
endforeach()
# The suite is the project's own units under test, not the DLL's clients: it links the static
# form so it reaches the parser, the layout pass and both backends directly. What the DLL is,
# and what it exports, is checked separately -- tests/test_pe_compatibility.cpp reads the import
# table of ofdview.dll, and tests/test_dll_exports.cpp compares its .def with the public headers.
target_link_libraries(ofdview_tests PRIVATE ofdview_static ofd_zlib ofd_pugixml windowscodecs ole32)
# Where the sources are, so a case can read the headers and the .def this build linked, which
# are not files beside the executable.
target_compile_definitions(ofdview_tests PRIVATE OFDVIEW_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
                                                OFDVIEW_EXPECT_STATIC_RUNTIME=$<BOOL:${OFDVIEW_STATIC_RUNTIME}>)
# One of the test cases runs the demo executable, so building the tests has to build it too; the
# import-table cases read ofdview.dll, so a suite built without it is a suite that cannot check
# what the README ships.
add_dependencies(ofdview_tests ofdview_demo ofdview)
if(MSVC)
  target_compile_options(ofdview_tests PRIVATE /W4 /WX /permissive- /utf-8)
endif()

enable_testing()
# The same cases under both backends, over one executable: the control's semantics -- pages, paging,
# zoom, export, events -- have to hold whichever rasteriser is behind them. OFDVIEW_BACKEND is what a
# control created with OFD_BACKEND_AUTO resolves to, so every test that does not name a backend
# itself paints through the backend of the entry it is in. The cases that assert on Direct2D's own
# objects carry a Direct2D marker and are skipped in the GDI+ entry, which prints how many.
add_test(NAME ofdview_tests_direct2d COMMAND ofdview_tests)
set_tests_properties(ofdview_tests_direct2d PROPERTIES ENVIRONMENT "OFDVIEW_BACKEND=direct2d")
add_test(NAME ofdview_tests_gdiplus COMMAND ofdview_tests --skip-backend direct2d)
set_tests_properties(ofdview_tests_gdiplus PROPERTIES ENVIRONMENT "OFDVIEW_BACKEND=gdiplus")
