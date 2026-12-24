#include "xml.hpp"
#include "tormix/platform/text.hpp"

#include <charconv>

namespace tormix::midi::xml {

namespace {

// Files nest a handful of levels; one made to go far deeper would run the readers out of stack.
constexpr std::size_t kMaxDepth = 500;

// Where the tag at `lt` ends: its '>' outside the quotes of its attributes (else, with a quote
// that never closes, the first one).
std::size_t tagEnd(std::string_view s, std::size_t lt) {
  char quote = 0;
  for (std::size_t i = lt; i < s.size(); ++i) {
    const char c = s[i];
    if (quote) {
      if (c == quote) quote = 0;
    } else if (c == '"' || c == '\'') {
      quote = c;
    } else if (c == '>') {
      return i;
    }
  }
  return s.find('>', lt);
}

}  // namespace

std::string decode(std::string_view s) {
  std::string out;
  for (std::size_t i = 0; i < s.size(); ++i) {
    if (s[i] != '&') {
      out += s[i];
      continue;
    }
    const auto semi = s.find(';', i);
    if (semi == std::string_view::npos) {
      out += s[i];
      continue;
    }
    const auto e = s.substr(i + 1, semi - i - 1);
    if (e == "amp") out += '&';
    else if (e == "lt") out += '<';
    else if (e == "gt") out += '>';
    else if (e == "quot") out += '"';
    else if (e == "apos") out += '\'';
    else if (e.starts_with('#')) {
      unsigned cp = 0;
      const bool hex = e.size() > 1 && (e[1] == 'x' || e[1] == 'X');
      const auto digits = e.substr(hex ? 2 : 1);
      std::from_chars(digits.data(), digits.data() + digits.size(), cp, hex ? 16 : 10);
      if (!platform::appendUtf8(out, cp)) out.append(s.substr(i, semi - i + 1));  // no character: left as it is
    } else out.append(s.substr(i, semi - i + 1));
    i = semi;
  }
  return out;
}

std::optional<Node> parse(std::string_view s) {
  Node root;
  std::vector<Node*> stack{&root};
  std::size_t i = 0;
  while (i < s.size()) {
    const auto lt = s.find('<', i);
    if (lt == std::string_view::npos) break;
    stack.back()->text += decode(s.substr(i, lt - i));
    if (s.substr(lt, 4) == "<!--") {
      const auto end = s.find("-->", lt);
      i = end == std::string_view::npos ? s.size() : end + 3;
      continue;
    }
    if (s.substr(lt, 2) == "<?" || s.substr(lt, 2) == "<!") {
      const auto end = s.find('>', lt);
      i = end == std::string_view::npos ? s.size() : end + 1;
      continue;
    }
    const auto gt = tagEnd(s, lt);
    if (gt == std::string_view::npos) return std::nullopt;
    auto tag = s.substr(lt + 1, gt - lt - 1);
    i = gt + 1;
    if (tag.starts_with('/')) {  // closing tag
      if (stack.size() > 1) stack.pop_back();
      continue;
    }
    const bool selfClosing = tag.ends_with('/');
    if (selfClosing) tag.remove_suffix(1);
    Node node;
    const auto sp = tag.find_first_of(" \t\r\n");
    node.name = std::string(tag.substr(0, sp));
    // Attributes: name="value" or name='value'.
    std::size_t a = sp == std::string_view::npos ? tag.size() : sp;
    while (a < tag.size()) {
      const auto eq = tag.find('=', a);
      if (eq == std::string_view::npos) break;
      const auto key = std::string(platform::trim(tag.substr(a, eq - a)));
      const auto q = tag.find_first_of("\"'", eq);
      if (q == std::string_view::npos) break;
      const auto qe = tag.find(tag[q], q + 1);
      if (qe == std::string_view::npos) break;
      node.attr[key] = decode(tag.substr(q + 1, qe - q - 1));
      a = qe + 1;
    }
    stack.back()->kids.push_back(std::move(node));
    if (!selfClosing && stack.size() > kMaxDepth) return std::nullopt;
    if (!selfClosing) stack.push_back(&stack.back()->kids.back());
  }
  return root;
}

}  // namespace tormix::midi::xml
