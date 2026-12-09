#include "render/font_style.hpp"

#include <algorithm>
#include <string>

namespace ofd::render {
namespace {

// A marker in a family name, in the UTF-8 the document writes. A name is matched on substrings:
// "方正小标宋简体" carries 宋, "HiraginoSansGB-W6" carries Sans (which is not Song: the checks
// below run in order and 宋 is tested before the Latin markers).
bool has(std::string_view name, std::string_view marker) {
  return name.find(marker) != std::string_view::npos;
}

}  // namespace

std::string style_stand_in(std::string_view requested) {
  if (requested.empty()) {
    return {};
  }
  // 仿宋 before 宋: a FangSong is its own style, and its name also carries the Song character.
  if (has(requested, "\xE4\xBB\xBF\xE5\xAE\x8B") ||  // 仿宋
      has(requested, "FangSong") || has(requested, "Fangsong")) {
    return "FangSong";
  }
  if (has(requested, "\xE6\xA5\xB7") ||  // 楷
      has(requested, "KaiTi") || has(requested, "Kaiti") || has(requested, "Kai")) {
    return "KaiTi";
  }
  if (has(requested, "\xE5\xAE\x8B") ||  // 宋
      has(requested, "\xE6\x98\x8E") ||  // 明
      has(requested, "Song") || has(requested, "song") || has(requested, "Ming") ||
      has(requested, "Serif")) {
    return "SimSun";
  }
  if (has(requested, "\xE9\xBB\x91") ||  // 黑
      has(requested, "Hei") || has(requested, "Gothic")) {
    return "Microsoft YaHei";
  }
  return {};
}

std::vector<std::string> style_substitutes(bool fixed_width, bool serif) {
  // Fixed width first: a monospaced face is also a sans one, and the width is the property the
  // document's own layout depends on. Every family named here ships with Windows.
  if (fixed_width) {
    return {"Consolas", "Courier New", "Lucida Console"};
  }
  if (serif) {
    return {"Times New Roman", "Georgia", "Cambria"};
  }
  return {};
}

std::vector<std::string> style_candidates(std::string_view requested, bool fixed_width,
                                          bool serif) {
  std::vector<std::string> candidates;
  const auto append = [&candidates](const std::string& name) {
    if (name.empty() ||
        std::any_of(candidates.begin(), candidates.end(),
                    [&name](const std::string& candidate) {
                      return std::string_view(candidate) == name;
                    })) {
      return;
    }
    candidates.push_back(name);
  };
  append(std::string(requested));
  append(style_stand_in(requested));
  for (const std::string& substitute : style_substitutes(fixed_width, serif)) {
    append(substitute);
  }
  return candidates;
}

}  // namespace ofd::render
