#include "ofd/schema/xml_reader.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ofd/numbers.hpp"

namespace ofd::schema {
namespace {

std::string quoted(std::string_view text) {
  std::string out;
  out.reserve(text.size() + 2);
  out.push_back('"');
  out.append(text);
  out.push_back('"');
  return out;
}

// "Page/Content/Layer/TextObject@Font": the element path a diagnostic points at.
std::string attribute_path(const Ctx& ctx, std::string_view name) {
  std::string path = ctx.path;
  path.push_back('@');
  path.append(name);
  return path;
}

void record(const Ctx& ctx, Diagnostic::Severity severity, std::string path,
            std::string message) {
  if (ctx.diagnostics != nullptr) {
    ctx.diagnostics->add(severity, std::move(path), std::move(message));
  }
}

// Records `text is not ...` at the attribute's path. `expected` says what the reader wanted.
void record_unreadable(const Ctx& ctx, std::string_view name, std::string_view text,
                       std::string_view expected) {
  record(ctx, Diagnostic::Severity::Warning, attribute_path(ctx, name),
         quoted(text) + " is not " + std::string(expected));
}

// One token at a time, with ',' as an alternative separator. `used_comma` is set when one was
// seen, which the caller reports as a Legacy spelling rather than a broken value.
bool split_components(std::string_view text, std::vector<std::string_view>& tokens,
                      bool& used_comma) {
  tokens.clear();
  used_comma = false;
  std::size_t index = 0;
  while (index < text.size()) {
    while (index < text.size() && (numbers::is_space(text[index]) || text[index] == ',')) {
      if (text[index] == ',') {
        used_comma = true;
      }
      ++index;
    }
    if (index >= text.size()) {
      break;
    }
    std::size_t end = index;
    while (end < text.size() && !numbers::is_space(text[end]) && text[end] != ',') {
      ++end;
    }
    tokens.push_back(text.substr(index, end - index));
    index = end;
  }
  return !tokens.empty();
}

int hex_digit(char c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  return -1;
}

// `#ee` and `#e`: both an 8-bit channel, the one-digit form repeated, which is how a generator
// writes a whole palette.
bool parse_hex_component(std::string_view token, float& out) {
  if (token.size() < 2 || token.size() > 3 || token.front() != '#') {
    return false;
  }
  int value = 0;
  for (std::size_t index = 1; index < token.size(); ++index) {
    const int digit = hex_digit(token[index]);
    if (digit < 0) {
      return false;
    }
    value = value * 16 + digit;
  }
  out = static_cast<float>(token.size() == 2 ? value * 17 : value);
  return true;
}

// `#RRGGBB` and `#RGB`: the whole colour in one token, expanded into its three 8-bit components.
bool parse_whole_hex(std::string_view token, std::vector<float>& out) {
  if (token.size() != 7 && token.size() != 4) {
    return false;
  }
  const bool doubled = token.size() == 7;
  std::size_t index = 1;
  for (int channel = 0; channel < 3; ++channel) {
    int value = 0;
    for (int digit = 0; digit < (doubled ? 2 : 1); ++digit) {
      const int nibble = hex_digit(token[index++]);
      if (nibble < 0) {
        return false;
      }
      value = value * 16 + nibble;
    }
    out.push_back(static_cast<float>(doubled ? value : value * 17));
  }
  return true;
}

std::optional<std::vector<float>> parse_components(const Ctx& ctx, std::string_view path,
                                                   std::string_view text) {
  std::vector<std::string_view> tokens;
  bool used_comma = false;
  if (!split_components(text, tokens, used_comma)) {
    // An empty list is a value the document did not write: not an error, just no list.
    return std::nullopt;
  }
  if (used_comma) {
    record(ctx, Diagnostic::Severity::Legacy, std::string(path),
           "the standard separates an array with spaces, not commas");
  }
  std::vector<float> values;
  values.reserve(tokens.size());
  for (const std::string_view token : tokens) {
    float value = 0.0f;
    if (!parse_real(token, value)) {
      record(ctx, Diagnostic::Severity::Warning, std::string(path),
             quoted(text) + " is not a list of numbers");
      return std::nullopt;
    }
    values.push_back(value);
  }
  return values;
}

// The list a BBox/Matrix/Pos reader needs, each with its own length. A value of the wrong length
// is all-or-nothing: half a box is worse than none.
std::optional<std::vector<float>> parse_fixed_list_path(const Ctx& ctx, std::string_view path,
                                                       std::string_view text,
                                                       std::size_t expected,
                                                       std::string_view description) {
  std::vector<std::string_view> tokens;
  bool used_comma = false;
  if (!split_components(text, tokens, used_comma) || tokens.size() != expected) {
    record(ctx, Diagnostic::Severity::Warning, std::string(path),
           quoted(text) + " is not " + std::string(description));
    return std::nullopt;
  }
  std::vector<float> values;
  values.reserve(expected);
  for (const std::string_view token : tokens) {
    float value = 0.0f;
    if (!parse_real(token, value)) {
      record(ctx, Diagnostic::Severity::Warning, std::string(path),
             quoted(text) + " is not " + std::string(description));
      return std::nullopt;
    }
    values.push_back(value);
  }
  return values;
}

std::optional<std::vector<float>> parse_fixed_list(const Ctx& ctx, std::string_view name,
                                                   std::string_view text, std::size_t expected,
                                                   std::string_view description) {
  return parse_fixed_list_path(ctx, attribute_path(ctx, name), text, expected, description);
}

bool is_true(std::string_view text) { return ascii_iequals(text, "true") || text == "1"; }

bool is_false(std::string_view text) { return ascii_iequals(text, "false") || text == "0"; }

std::optional<std::string_view> required_raw(const Ctx& ctx, pugi::xml_node node,
                                             std::string_view name) {
  std::optional<std::string_view> text = raw_attr(ctx, node, name);
  if (!text) {
    record(ctx, Diagnostic::Severity::Error, attribute_path(ctx, name),
           "required attribute is absent");
  }
  return text;
}

}  // namespace

void split_component_tokens(std::string_view text, std::vector<std::string_view>& out) {
  out.clear();
  std::size_t index = 0;
  while (index < text.size()) {
    while (index < text.size() && (numbers::is_space(text[index]) || text[index] == ',')) {
      ++index;
    }
    if (index >= text.size()) {
      break;
    }
    std::size_t end = index;
    while (end < text.size() && !numbers::is_space(text[end]) && text[end] != ',') {
      ++end;
    }
    out.push_back(text.substr(index, end - index));
    index = end;
  }
}

Components parse_components_text(const Ctx& ctx, std::string_view path, std::string_view text) {
  Components result;
  std::vector<std::string_view> tokens;
  split_component_tokens(text, tokens);
  if (tokens.empty()) {
    return result;
  }
  if (tokens.size() == 1) {
    std::vector<float> whole;
    if (parse_whole_hex(tokens[0], whole)) {
      result.value = std::move(whole);
      result.whole_hex = true;
      return result;
    }
  }
  std::vector<float> values;
  bool hexed = false;
  for (const std::string_view token : tokens) {
    float value = 0.0f;
    bool usable = false;
    if (token.front() == '#') {
      usable = parse_hex_component(token, value);
      hexed = usable;
    } else {
      usable = parse_real(token, value);
    }
    if (!usable) {
      record(ctx, Diagnostic::Severity::Warning, std::string(path),
             quoted(text) + " is not a colour");
      result.unreadable = true;
      return result;
    }
    values.push_back(value);
  }
  result.value = std::move(values);
  result.hexed = hexed;
  return result;
}

void Diagnostics::add(Diagnostic::Severity severity, std::string path, std::string message) {
  if (entries_.size() < kLimit) {
    entries_.push_back(Diagnostic{severity, std::move(path), std::move(message)});
    return;
  }
  ++dropped_;
  if (entries_.size() == kLimit) {
    // The truncation entry. Its severity follows the diagnostic that overflowed, so a caller
    // filtering on Error still sees that more were raised.
    entries_.push_back(Diagnostic{severity, {}, {}});
  }
  entries_.back().severity = severity;
  entries_.back().message = "and " + std::to_string(dropped_) + " more";
}

std::size_t Diagnostics::count(Diagnostic::Severity severity) const noexcept {
  const std::size_t kept = std::min(entries_.size(), kLimit);
  return static_cast<std::size_t>(
      std::count_if(entries_.begin(), entries_.begin() + static_cast<std::ptrdiff_t>(kept),
                    [severity](const Diagnostic& entry) { return entry.severity == severity; }));
}

bool ascii_iequals(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) {
    return false;
  }
  for (std::size_t index = 0; index < a.size(); ++index) {
    char left = a[index];
    char right = b[index];
    if (left >= 'A' && left <= 'Z') {
      left = static_cast<char>(left - 'A' + 'a');
    }
    if (right >= 'A' && right <= 'Z') {
      right = static_cast<char>(right - 'A' + 'a');
    }
    if (left != right) {
      return false;
    }
  }
  return true;
}

Ctx child_ctx(const Ctx& parent, std::string_view element, std::size_t index) {
  Ctx ctx{parent.ns, parent.diagnostics, parent.path};
  ctx.path.push_back('/');
  ctx.path.append(element);
  if (index != 0) {
    ctx.path.push_back('[');
    ctx.path.append(std::to_string(index));
    ctx.path.push_back(']');
  }
  return ctx;
}

std::optional<std::string_view> raw_attr(const Ctx&, pugi::xml_node node,
                                         std::string_view name) {
  return xml::attr(node, name);
}

std::optional<std::string> attr_string(const Ctx&, pugi::xml_node node, std::string_view name) {
  const std::optional<std::string_view> text = xml::attr(node, name);
  if (!text) {
    return std::nullopt;
  }
  return std::string(*text);
}

std::optional<float> attr_real(const Ctx& ctx, pugi::xml_node node, std::string_view name) {
  const std::optional<std::string_view> text = raw_attr(ctx, node, name);
  if (!text) {
    return std::nullopt;
  }
  float value = 0.0f;
  if (!parse_real(*text, value)) {
    record_unreadable(ctx, name, *text, "a number");
    return std::nullopt;
  }
  return value;
}

std::optional<int> attr_int(const Ctx& ctx, pugi::xml_node node, std::string_view name) {
  const std::optional<std::string_view> text = raw_attr(ctx, node, name);
  if (!text) {
    return std::nullopt;
  }
  int value = 0;
  if (!parse_int(*text, value)) {
    record_unreadable(ctx, name, *text, "an integer");
    return std::nullopt;
  }
  return value;
}

std::optional<bool> attr_bool(const Ctx& ctx, pugi::xml_node node, std::string_view name) {
  const std::optional<std::string_view> text = raw_attr(ctx, node, name);
  if (!text) {
    return std::nullopt;
  }
  if (is_true(*text)) {
    return true;
  }
  if (is_false(*text)) {
    return false;
  }
  record_unreadable(ctx, name, *text, "a boolean");
  return std::nullopt;
}

std::optional<BBox> attr_box(const Ctx& ctx, pugi::xml_node node, std::string_view name) {
  const std::optional<std::string_view> text = raw_attr(ctx, node, name);
  if (!text) {
    return std::nullopt;
  }
  const std::optional<std::vector<float>> values =
      parse_fixed_list(ctx, name, *text, 4, "\"x y w h\"");
  if (!values) {
    return std::nullopt;
  }
  return BBox{(*values)[0], (*values)[1], (*values)[2], (*values)[3]};
}

std::optional<Matrix> attr_matrix(const Ctx& ctx, pugi::xml_node node, std::string_view name) {
  const std::optional<std::string_view> text = raw_attr(ctx, node, name);
  if (!text) {
    return std::nullopt;
  }
  const std::optional<std::vector<float>> values =
      parse_fixed_list(ctx, name, *text, 6, "six matrix numbers");
  if (!values) {
    return std::nullopt;
  }
  return Matrix{(*values)[0], (*values)[1], (*values)[2], (*values)[3], (*values)[4],
                (*values)[5]};
}

std::optional<Pos> attr_pos(const Ctx& ctx, pugi::xml_node node, std::string_view name) {
  const std::optional<std::string_view> text = raw_attr(ctx, node, name);
  if (!text) {
    return std::nullopt;
  }
  const std::optional<std::vector<float>> values =
      parse_fixed_list(ctx, name, *text, 2, "\"x y\"");
  if (!values) {
    return std::nullopt;
  }
  return Pos{(*values)[0], (*values)[1]};
}

std::optional<std::vector<float>> attr_array(const Ctx& ctx, pugi::xml_node node,
                                             std::string_view name) {
  const std::optional<std::string_view> text = raw_attr(ctx, node, name);
  if (!text) {
    return std::nullopt;
  }
  return parse_components(ctx, attribute_path(ctx, name), *text);
}

std::optional<std::vector<float>> parse_array_text(const Ctx& ctx, std::string_view path,
                                                   std::string_view text) {
  return parse_components(ctx, path, text);
}

std::optional<BBox> parse_box_text(const Ctx& ctx, std::string_view path,
                                   std::string_view text) {
  const std::optional<std::vector<float>> values =
      parse_fixed_list_path(ctx, path, text, 4, "\"x y w h\"");
  if (!values) {
    return std::nullopt;
  }
  return BBox{(*values)[0], (*values)[1], (*values)[2], (*values)[3]};
}

std::optional<std::string> require_string(const Ctx& ctx, pugi::xml_node node,
                                          std::string_view name) {
  if (const std::optional<std::string_view> text = required_raw(ctx, node, name)) {
    return std::string(*text);
  }
  return std::nullopt;
}

std::optional<float> require_real(const Ctx& ctx, pugi::xml_node node, std::string_view name) {
  if (!required_raw(ctx, node, name)) {
    return std::nullopt;
  }
  return attr_real(ctx, node, name);
}

std::optional<int> require_int(const Ctx& ctx, pugi::xml_node node, std::string_view name) {
  if (!required_raw(ctx, node, name)) {
    return std::nullopt;
  }
  return attr_int(ctx, node, name);
}

std::optional<BBox> require_box(const Ctx& ctx, pugi::xml_node node, std::string_view name) {
  if (!required_raw(ctx, node, name)) {
    return std::nullopt;
  }
  return attr_box(ctx, node, name);
}

std::string element_text(const Ctx&, pugi::xml_node node) { return xml::text(node); }

std::string element_text_exact(const Ctx&, pugi::xml_node node) { return xml::text_exact(node); }

pugi::xml_node child(const Ctx& ctx, pugi::xml_node node, std::string_view local) {
  return xml::child(node, ctx.ns, local);
}

std::vector<pugi::xml_node> children(const Ctx& ctx, pugi::xml_node node,
                                     std::string_view local) {
  return xml::children(node, ctx.ns, local);
}

bool is_ofd_element(pugi::xml_node element, std::string_view local) {
  return element.type() == pugi::node_element && xml::is_ofd_namespace(xml::ns_uri(element)) &&
         xml::local_name(element) == local;
}

}  // namespace ofd::schema
