#pragma once
// A small XML reader for the files Tormix imports (Cubase's Port Setup.xml, MIDNAM and
// other patch-name files): elements, attributes and text; comments, <?...?> and <!...>
// skipped. Not validating. Internal to libmidi.

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tormix::midi::xml {

struct Node {
  std::string name;
  std::map<std::string, std::string> attr;
  std::vector<Node> kids;
  std::string text;
  [[nodiscard]] const Node* child(std::string_view n) const {
    for (const auto& k : kids)
      if (k.name == n) return &k;
    return nullptr;
  }
  [[nodiscard]] std::string get(const std::string& a) const {
    const auto it = attr.find(a);
    return it == attr.end() ? std::string{} : it->second;
  }
};

// The document as a tree under a nameless root; nullopt when a tag never closes its '>', or they
// nest hundreds deep.
std::optional<Node> parse(std::string_view text);
// Text with its entities (&amp; &lt; &#233; ...) decoded, as UTF-8.
std::string decode(std::string_view s);

}  // namespace tormix::midi::xml
