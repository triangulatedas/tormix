#include "tormix/midi/sound_files.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <format>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <sstream>

namespace tormix::midi::soundfiles {

namespace {

std::string trim(std::string_view s) {
  const auto a = s.find_first_not_of(" \t\r\n");
  if (a == std::string_view::npos) return {};
  return std::string(s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1));
}

std::string lower(std::string_view s) {
  std::string out(s);
  for (auto& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

std::vector<std::string_view> lines(std::string_view text) {
  std::vector<std::string_view> out;
  std::size_t pos = 0;
  while (pos <= text.size()) {
    auto end = text.find('\n', pos);
    if (end == std::string_view::npos) end = text.size();
    auto line = text.substr(pos, end - pos);
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    out.push_back(line);
    pos = end + 1;
  }
  return out;
}

std::optional<int> number(std::string_view s) {
  const auto t = trim(s);
  int v = 0;
  if (t.empty() || std::from_chars(t.data(), t.data() + t.size(), v).ec != std::errc{}) return std::nullopt;
  return v;
}

// Old scripts are often Latin-1 (Windows-1252): make them UTF-8, leaving UTF-8 alone.
std::string toUtf8(std::string_view s) {
  bool valid = true;
  for (std::size_t i = 0; i < s.size() && valid;) {
    const auto c = static_cast<unsigned char>(s[i]);
    const std::size_t n = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 0;
    if (n == 0 || i + n > s.size()) valid = false;
    for (std::size_t k = 1; k < n && valid; ++k) valid = (static_cast<unsigned char>(s[i + k]) >> 6) == 0x2;
    i += n == 0 ? 1 : n;
  }
  if (valid) return std::string(s.starts_with("\xEF\xBB\xBF") ? s.substr(3) : s);
  std::string out;
  for (char ch : s) {
    const auto c = static_cast<unsigned char>(ch);
    if (c < 0x80) out += ch;
    else {
      out += static_cast<char>(0xC0 | (c >> 6));
      out += static_cast<char>(0x80 | (c & 0x3F));
    }
  }
  return out;
}

bool looksLikeDrums(std::string_view group) {
  const auto g = lower(group);
  return g.contains("drum") || g.contains("rhythm") || g.contains("kit") || g.contains("perc");
}

std::string readText(const std::filesystem::path& file, std::size_t limit = std::string::npos) {
  std::ifstream in(file, std::ios::binary);
  if (!in) return {};
  std::string s;
  if (limit == std::string::npos) {
    std::stringstream ss;
    ss << in.rdbuf();
    s = ss.str();
  } else {
    s.resize(limit);
    in.read(s.data(), static_cast<std::streamsize>(limit));
    s.resize(static_cast<std::size_t>(in.gcount()));
  }
  return toUtf8(s);
}

// "[device name]JV-1080" -> {"device name", "JV-1080"}; nullopt if not a [command] line.
std::optional<std::pair<std::string, std::string>> command(std::string_view line) {
  const auto t = trim(line);
  if (!t.starts_with('[')) return std::nullopt;
  const auto close = t.find(']');
  if (close == std::string::npos) return std::nullopt;
  return std::pair{lower(trim(std::string_view(t).substr(1, close - 1))), trim(std::string_view(t).substr(close + 1))};
}

// Makers as they write themselves ("ROLAND" -> "Roland"; KORG and BOSS stay capitals).
std::string makerName(std::string_view maker) {
  static const std::map<std::string, std::string> kNames{
      {"roland", "Roland"},     {"yamaha", "Yamaha"},   {"alesis", "Alesis"},     {"kurzweil", "Kurzweil"},
      {"clavia", "Clavia"},     {"digitech", "DigiTech"}, {"waldorf", "Waldorf"}, {"novation", "Novation"},
      {"lexicon", "Lexicon"},   {"kawai", "Kawai"},     {"fender", "Fender"},     {"ensoniq", "Ensoniq"},
      {"emu", "E-mu"},          {"e-mu", "E-mu"},       {"korg", "KORG"},         {"boss", "BOSS"},
      {"access", "Access"},     {"studio electronics", "Studio Electronics"}};
  const auto t = trim(maker);
  const auto it = kNames.find(lower(t));
  return it == kNames.end() ? t : it->second;
}

std::string fullName(const std::string& maker, const std::string& device) {
  if (maker.empty()) return device;
  if (lower(device).starts_with(lower(maker))) return maker + device.substr(maker.size());  // "YAMAHA XG" -> "Yamaha XG"
  return maker + " " + device;
}

// "p 2, 0, 80" -> "p2,0,80": scripts put spaces in commands ("[k 36]", "[p 2, 0, 80, 0]").
std::string compact(std::string_view s) {
  std::string out;
  for (char c : s)
    if (c != ' ' && c != '\t') out += c;
  return out;
}

}  // namespace

std::string profileId(std::string_view maker, std::string_view device) {
  std::string id;
  for (char c : lower(fullName(std::string(maker), std::string(device)))) {
    if (std::isalnum(static_cast<unsigned char>(c))) id += c;
    else if (!id.empty() && id.back() != '-') id += '-';
  }
  while (!id.empty() && id.back() == '-') id.pop_back();
  return id.empty() ? "device" : id;
}

std::expected<InstrumentProfile, std::string> readCubaseScript(std::string_view text) {
  const auto all = lines(text);
  std::size_t first = 0;
  while (first < all.size() && trim(all[first]).empty()) ++first;
  if (first == all.size() || lower(trim(all[first])) != "[cubase parse file]")
    return std::unexpected("not a Cubase patch name script (it starts with [cubase parse file])");

  std::string maker, device, script;
  bool swap = false, msbFirst = true, oneByte = false, inNames = false;
  struct Item {
    Patch patch;
    std::string mode;
    std::vector<std::string> groups;
  };
  std::vector<Item> items;
  std::vector<std::string> modes, groups;
  std::string mode;
  std::map<int, std::string> keys;
  for (std::size_t i = first; i < all.size(); ++i) {
    const auto c = command(all[i]);
    if (!c) continue;
    const auto& arg = c->second;
    // Settings keep their spaces ("bank: do swap value bytes"); p, g, k and mode lose them.
    const bool shortCmd = !c->first.empty() && std::string_view("pgkm").contains(c->first[0]) && !c->first.contains(':');
    const std::string cmd = shortCmd ? compact(c->first) : c->first;
    if (cmd == "end") break;
    if (cmd == "device manufacturer") maker = arg;
    else if (cmd == "device name") device = arg;
    else if (cmd == "script name") script = arg;
    else if (cmd == "bank: do swap value bytes") swap = true;
    else if (cmd == "bank: don't swap value bytes") swap = false;
    else if (cmd == "bank: do send msb first") msbFirst = true;
    else if (cmd == "bank: don't send msb first") msbFirst = false;
    else if (cmd == "bank: do send only one byte") oneByte = true;
    else if (cmd == "bank: don't send only one byte") oneByte = false;
    else if (cmd == "define patchnames") inNames = true;
    else if (!inNames) continue;
    else if (cmd.starts_with("mode")) {  // "[mode]Name" or "[mode10]Drums" (a channel's mode)
      mode = arg;
      if (std::ranges::find(modes, mode) == modes.end()) modes.push_back(mode);
      groups.clear();
    } else if (cmd.size() >= 2 && cmd[0] == 'g' && std::isdigit(static_cast<unsigned char>(cmd[1]))) {
      const int level = number(cmd.substr(1)).value_or(1);
      groups.resize(static_cast<std::size_t>(std::clamp(level, 1, 9) - 1));
      groups.push_back(arg);
    } else if (cmd.size() >= 2 && cmd[0] == 'p' && std::isdigit(static_cast<unsigned char>(cmd[1]))) {
      // [p2, 0, 80, 0] = level, program, bank MSB, bank LSB; [p2, 0, 10240] = 14-bit bank.
      std::vector<int> v;
      std::string_view rest = std::string_view(cmd).substr(1);
      while (!rest.empty()) {
        const auto comma = rest.find(',');
        v.push_back(number(rest.substr(0, comma)).value_or(-1));
        if (comma == std::string_view::npos) break;
        rest.remove_prefix(comma + 1);
      }
      if (v.size() < 2 || v[1] < 0 || v[1] > 127) continue;
      Item it;
      it.patch.program = v[1];
      if (v.size() >= 4) {
        it.patch.bankMsb = v[2];
        it.patch.bankLsb = v[3];
      } else if (v.size() == 3 && v[2] >= 0) {
        it.patch.bankMsb = v[2] >> 7;
        it.patch.bankLsb = v[2] & 0x7F;
      }
      if (swap) std::swap(it.patch.bankMsb, it.patch.bankLsb);
      it.patch.name = arg;
      it.mode = mode;
      const auto level = static_cast<std::size_t>(std::clamp(v[0], 1, 9));
      it.groups.assign(groups.begin(), groups.begin() + static_cast<std::ptrdiff_t>(std::min(level - 1, groups.size())));
      items.push_back(std::move(it));
    } else if (cmd.size() >= 2 && cmd[0] == 'k' && std::isdigit(static_cast<unsigned char>(cmd[1]))) {
      // A key name of the program just defined: a drum kit.
      const int key = number(cmd.substr(1)).value_or(-1);
      if (key >= 0 && key <= 127 && !items.empty()) {
        items.back().patch.drums = true;
        keys.try_emplace(key, arg);
      }
    }
  }
  if (items.empty()) return std::unexpected("the script defines no patch names");
  if (device.empty()) device = script.empty() ? "Device" : script;
  maker = makerName(maker);

  InstrumentProfile p;
  p.id = profileId(maker, device);
  p.name = fullName(maker, device);
  p.manufacturer = maker;
  p.volumeCc = true;
  p.panCc = true;
  const bool anyBank = std::ranges::any_of(items, [](const Item& i) { return i.patch.bankMsb >= 0; });
  p.bank = !anyBank ? InstrumentProfile::Bank::None
           : oneByte ? (msbFirst != swap ? InstrumentProfile::Bank::Msb : InstrumentProfile::Bank::Lsb)
                     : InstrumentProfile::Bank::MsbLsb;
  p.drumNotes = std::move(keys);
  for (auto& it : items) {
    std::string group = modes.size() > 1 ? it.mode : std::string{};
    for (const auto& g : it.groups) group += (group.empty() ? "" : " / ") + g;
    it.patch.group = group;
    if (looksLikeDrums(group)) it.patch.drums = true;
    p.patches.push_back(std::move(it.patch));
  }
  return p;
}

std::expected<InstrumentProfile, std::string> readCsv(std::string_view text, std::string_view name) {
  auto rows = lines(text);
  std::erase_if(rows, [](std::string_view l) { return trim(l).empty(); });
  if (rows.empty()) return std::unexpected("the file is empty");
  // The separator: whichever of , ; tab the header line has most of.
  const auto& head = rows.front();
  char sep = ',';
  for (char c : {';', '\t'})
    if (std::ranges::count(head, c) > std::ranges::count(head, sep)) sep = c;
  auto split = [&](std::string_view line) {
    std::vector<std::string> f;
    std::string cur;
    bool quoted = false;
    for (std::size_t i = 0; i < line.size(); ++i) {
      const char c = line[i];
      if (c == '"') {
        if (quoted && i + 1 < line.size() && line[i + 1] == '"') {
          cur += '"';
          ++i;
        } else quoted = !quoted;
      } else if (c == sep && !quoted) {
        f.push_back(trim(cur));
        cur.clear();
      } else cur += c;
    }
    f.push_back(trim(cur));
    return f;
  };
  // Which column is which, from the header's words.
  int msb = -1, lsb = -1, prog = -1, nameCol = -1, group = -1;
  const auto header = split(head);
  for (int i = 0; i < static_cast<int>(header.size()); ++i) {
    const auto h = lower(header[static_cast<std::size_t>(i)]);
    if (h.contains("lsb")) lsb = i;
    else if (h.contains("msb") || h == "bank") msb = i;
    else if (h.contains("group") || h.contains("category") || h.contains("type")) group = i;
    else if (h.contains("name")) nameCol = i;
    else if (h.contains("prog") || h == "pc" || h == "number" || h == "no" || h == "#") prog = i;
  }
  if (prog < 0 || nameCol < 0)
    return std::unexpected("the first line must name the columns: program and name (and bank msb, bank lsb, group)");

  InstrumentProfile p;
  p.name = trim(name).empty() ? "Device" : trim(name);
  p.id = profileId("", p.name);
  auto field = [](const std::vector<std::string>& f, int i) { return i >= 0 && i < static_cast<int>(f.size()) ? f[static_cast<std::size_t>(i)] : std::string{}; };
  for (std::size_t r = 1; r < rows.size(); ++r) {
    const auto f = split(rows[r]);
    const auto pr = number(field(f, prog));
    if (!pr) continue;
    Patch x;
    x.program = *pr;
    x.bankMsb = number(field(f, msb)).value_or(-1);
    x.bankLsb = number(field(f, lsb)).value_or(-1);
    x.name = field(f, nameCol);
    x.group = field(f, group);
    x.drums = looksLikeDrums(x.group);
    if (x.name.empty()) x.name = std::format("Program {}", x.program);
    p.patches.push_back(std::move(x));
  }
  if (p.patches.empty()) return std::unexpected("no sounds found under the header line");
  // Numbered 1-128 (as in most manuals) when no program 0 is listed.
  const bool oneBased = std::ranges::none_of(p.patches, [](const Patch& x) { return x.program == 0; });
  for (auto& x : p.patches) {
    if (oneBased) --x.program;
    if (x.program < 0 || x.program > 127) return std::unexpected(std::format("\"{}\": program out of range", x.name));
  }
  const bool m = std::ranges::any_of(p.patches, [](const Patch& x) { return x.bankMsb >= 0; });
  const bool l = std::ranges::any_of(p.patches, [](const Patch& x) { return x.bankLsb >= 0; });
  p.bank = m && l ? InstrumentProfile::Bank::MsbLsb : m ? InstrumentProfile::Bank::Msb : l ? InstrumentProfile::Bank::Lsb
                                                                                         : InstrumentProfile::Bank::None;
  // Keep groups together, in the order they first appear.
  std::vector<std::string> order;
  for (const auto& x : p.patches)
    if (std::ranges::find(order, x.group) == order.end()) order.push_back(x.group);
  std::ranges::stable_sort(p.patches, {}, [&](const Patch& x) { return std::ranges::find(order, x.group) - order.begin(); });
  return p;
}

// ---- Cakewalk instrument definitions (.ins) ---------------------------------------------
std::expected<std::vector<InstrumentProfile>, std::string> readIns(std::string_view text) {
  // Sections: ".Patch Names", ".Note Names", ".Instrument Definitions" (others skipped), each
  // with [Name] lists of key=value lines.
  using List = std::map<std::string, std::string>;  // key -> value, as written
  std::map<std::string, List> patchLists, noteLists;
  struct Instrument {
    std::string name;
    std::vector<std::pair<std::string, std::string>> lines;  // key, value
  };
  std::vector<Instrument> instruments;
  std::map<std::string, std::string> basedOn;  // patch/note list -> the list it extends
  std::string section, list;
  for (auto line : lines(text)) {
    if (const auto semi = line.find(';'); semi != std::string_view::npos) line = line.substr(0, semi);
    const auto t = trim(line);
    if (t.empty()) continue;
    if (t[0] == '.') {
      section = lower(trim(std::string_view(t).substr(1)));
      list.clear();
      continue;
    }
    if (t[0] == '[') {
      list = trim(std::string_view(t).substr(1, t.find(']') - 1));
      if (section == "instrument definitions") instruments.push_back({list, {}});
      continue;
    }
    const auto eq = t.find('=');
    if (eq == std::string::npos || list.empty()) continue;
    const auto key = trim(std::string_view(t).substr(0, eq)), value = trim(std::string_view(t).substr(eq + 1));
    if (section == "patch names" || section == "note names") {
      if (lower(key) == "basedon") basedOn[section + "/" + list] = value;
      else (section == "patch names" ? patchLists : noteLists)[list][key] = value;
    } else if (section == "instrument definitions" && !instruments.empty()) {
      instruments.back().lines.emplace_back(key, value);
    }
  }
  if (instruments.empty()) return std::unexpected("no instrument definitions in the file");
  // A list with BasedOn= takes the base list's entries first, then its own.
  auto resolved = [&](const std::map<std::string, List>& lists, const std::string& kind, const std::string& name) {
    List out;
    std::vector<std::string> chain;
    for (std::string n = name; !n.empty() && chain.size() < 16; n = basedOn.contains(kind + "/" + n) ? basedOn.at(kind + "/" + n) : "")
      chain.push_back(n);
    for (auto it = chain.rbegin(); it != chain.rend(); ++it)
      if (auto l = lists.find(*it); l != lists.end())
        for (const auto& [k, v] : l->second) out[k] = v;
    return out;
  };
  // "Patch[10368]", "Key[*,0]": the numbers in brackets; -1 for "*".
  auto args = [](const std::string& key) {
    std::vector<int> out;
    const auto open = key.find('['), close = key.find(']');
    if (open == std::string::npos || close == std::string::npos) return out;
    std::string_view rest = std::string_view(key).substr(open + 1, close - open - 1);
    while (true) {
      const auto comma = rest.find(',');
      const auto part = trim(rest.substr(0, comma));
      out.push_back(part == "*" ? -1 : number(part).value_or(-1));
      if (comma == std::string_view::npos) break;
      rest.remove_prefix(comma + 1);
    }
    return out;
  };
  std::vector<InstrumentProfile> out;
  for (const auto& ins : instruments) {
    InstrumentProfile p;
    p.name = ins.name;
    p.id = profileId("", ins.name);
    int method = 0;  // BankSelMethod: 0 MSB+LSB, 1 MSB only, 2 LSB only, 3 patch select (none)
    std::vector<std::pair<int, std::string>> banks;  // 14-bit bank (-1 = any), patch list
    std::vector<std::pair<std::vector<int>, std::string>> keys;  // [bank, program] -> note list
    std::set<std::pair<int, int>> drums;
    for (const auto& [k, v] : ins.lines) {
      const auto lk = lower(k);
      if (lk == "bankselmethod") method = number(v).value_or(0);
      else if (lk.starts_with("patch[")) {
        const auto a = args(k);
        if (!a.empty()) banks.emplace_back(a[0], v);
      } else if (lk.starts_with("key[")) keys.emplace_back(args(k), v);
      else if (lk.starts_with("drum[") && v == "1") {
        const auto a = args(k);
        if (a.size() >= 2) drums.insert({a[0], a[1]});
      }
    }
    p.bank = method == 1 ? InstrumentProfile::Bank::Msb : method == 2 ? InstrumentProfile::Bank::Lsb
           : method == 3 ? InstrumentProfile::Bank::None : InstrumentProfile::Bank::MsbLsb;
    for (const auto& [bank, listName] : banks) {
      // The list's programs in number order (as text, "10" would come before "2").
      std::vector<std::pair<int, std::string>> entries;
      for (const auto& [k, v] : resolved(patchLists, "patch names", listName))
        if (const auto prog = number(k); prog && *prog >= 0 && *prog <= 127) entries.emplace_back(*prog, v);
      std::ranges::sort(entries, {}, &std::pair<int, std::string>::first);
      for (const auto& [prog, v] : entries) {
        Patch x;
        x.program = prog;
        if (bank >= 0 && method != 3) {  // the bank number is MSB * 128 + LSB
          if (method != 2) x.bankMsb = bank >> 7;
          if (method != 1) x.bankLsb = bank & 0x7F;
        }
        x.name = v;
        x.group = listName;
        auto matches = [&](int b, int pr) { return (b < 0 || b == bank) && (pr < 0 || pr == x.program); };
        for (const auto& [a, noteList] : keys)
          if (a.size() >= 2 && matches(a[0], a[1])) {
            x.drums = true;
            if (p.drumNotes.empty())
              for (const auto& [nk, nv] : resolved(noteLists, "note names", noteList))
                if (const auto n = number(nk); n && *n >= 0 && *n <= 127) p.drumNotes[*n] = nv;
          }
        for (const auto& [b, pr] : drums)
          if (matches(b, pr)) x.drums = true;
        p.patches.push_back(std::move(x));
      }
    }
    if (!p.patches.empty()) out.push_back(std::move(p));
  }
  if (out.empty()) return std::unexpected("the instruments in the file name no patches");
  return out;
}

// ---- MIDNAM ----------------------------------------------------------------------------
namespace {

// A tiny XML reader, enough for MIDNAM: elements, attributes, text, entities; comments,
// <?...?> and <!DOCTYPE> skipped.
struct Xml {
  std::string name;
  std::map<std::string, std::string> attr;
  std::vector<Xml> kids;
  std::string text;
  [[nodiscard]] const Xml* child(std::string_view n) const {
    for (const auto& k : kids)
      if (k.name == n) return &k;
    return nullptr;
  }
  [[nodiscard]] std::string get(const std::string& a) const {
    const auto it = attr.find(a);
    return it == attr.end() ? std::string{} : it->second;
  }
};

std::string entities(std::string_view s) {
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
      if (cp < 0x80) out += static_cast<char>(cp);
      else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
      } else {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
      }
    } else out.append(s.substr(i, semi - i + 1));
    i = semi;
  }
  return out;
}

std::optional<Xml> parseXml(std::string_view s) {
  Xml root;
  std::vector<Xml*> stack{&root};
  std::size_t i = 0;
  while (i < s.size()) {
    const auto lt = s.find('<', i);
    if (lt == std::string_view::npos) break;
    stack.back()->text += entities(s.substr(i, lt - i));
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
    const auto gt = s.find('>', lt);
    if (gt == std::string_view::npos) return std::nullopt;
    auto tag = s.substr(lt + 1, gt - lt - 1);
    i = gt + 1;
    if (tag.starts_with('/')) {  // closing tag
      if (stack.size() > 1) stack.pop_back();
      continue;
    }
    const bool selfClosing = tag.ends_with('/');
    if (selfClosing) tag.remove_suffix(1);
    Xml node;
    const auto sp = tag.find_first_of(" \t\r\n");
    node.name = std::string(tag.substr(0, sp));
    // Attributes: name="value" or name='value'.
    std::size_t a = sp == std::string_view::npos ? tag.size() : sp;
    while (a < tag.size()) {
      const auto eq = tag.find('=', a);
      if (eq == std::string_view::npos) break;
      const auto key = trim(tag.substr(a, eq - a));
      const auto q = tag.find_first_of("\"'", eq);
      if (q == std::string_view::npos) break;
      const auto qe = tag.find(tag[q], q + 1);
      if (qe == std::string_view::npos) break;
      node.attr[key] = entities(tag.substr(q + 1, qe - q - 1));
      a = qe + 1;
    }
    stack.back()->kids.push_back(std::move(node));
    if (!selfClosing) stack.push_back(&stack.back()->kids.back());
  }
  return root;
}

void bankCommands(const Xml* cmds, int& msb, int& lsb) {
  if (!cmds) return;
  for (const auto& c : cmds->kids)
    if (c.name == "ControlChange") {
      const int ctl = number(c.get("Control")).value_or(-1), val = number(c.get("Value")).value_or(-1);
      if (ctl == 0) msb = val;
      else if (ctl == 32) lsb = val;
    }
}

}  // namespace

std::expected<std::vector<InstrumentProfile>, std::string> readMidnam(std::string_view text, std::string_view fileName) {
  const auto doc = parseXml(text);
  const Xml* top = doc ? doc->child("MIDINameDocument") : nullptr;
  if (!top) return std::unexpected("not a MIDNAM file (no <MIDINameDocument>)");
  std::vector<InstrumentProfile> out;
  for (const auto& dev : top->kids) {
    const bool extending = dev.name == "ExtendingDeviceNames";
    if (dev.name != "MasterDeviceNames" && !extending) continue;
    const auto* man = dev.child("Manufacturer");
    const auto* model = dev.child("Model");
    const auto maker = makerName(man ? trim(man->text) : std::string{});
    const auto modelName = model ? trim(model->text) : std::string{};
    // Named lists, anywhere in the device (and its name sets).
    std::map<std::string, const Xml*> patchLists, noteLists;
    auto collect = [&](auto&& self, const Xml& n) -> void {
      for (const auto& k : n.kids) {
        if (k.name == "PatchNameList" && !k.get("Name").empty()) patchLists[k.get("Name")] = &k;
        if (k.name == "NoteNameList" && !k.get("Name").empty()) noteLists[k.get("Name")] = &k;
        self(self, k);
      }
    };
    collect(collect, dev);
    InstrumentProfile p;
    p.manufacturer = maker;
    p.name = extending ? (fileName.empty() ? fullName(maker, modelName) + " expansion" : std::string(fileName))
                       : fullName(maker, modelName.empty() ? std::string(fileName) : modelName);
    p.id = profileId("", p.name);
    auto noteNames = [&](const Xml* uses) {
      if (!uses || !p.drumNotes.empty()) return;
      const auto it = noteLists.find(uses->get("Name"));
      if (it == noteLists.end()) return;
      auto add = [&](auto&& self, const Xml& n) -> void {
        for (const auto& k : n.kids) {
          if (k.name == "Note") {
            const int num = number(k.get("Number")).value_or(-1);
            if (num >= 0 && num <= 127) p.drumNotes[num] = k.get("Name");
          }
          self(self, k);  // inside NoteGroup
        }
      };
      add(add, *it->second);
    };
    auto addList = [&](const Xml& list, const std::string& group, int msb, int lsb, bool listDrums) {
      int index = 0;
      for (const auto& pt : list.kids) {
        if (pt.name != "Patch") continue;
        Patch x;
        x.name = pt.get("Name");
        x.group = group;
        x.bankMsb = msb;
        x.bankLsb = lsb;
        auto prog = number(pt.get("ProgramChange"));
        if (const auto* pc = pt.child("PatchMIDICommands")) {
          bankCommands(pc, x.bankMsb, x.bankLsb);
          if (const auto* c = pc->child("ProgramChange")) prog = number(c->get("Number"));
        }
        x.program = prog.value_or(index);
        ++index;
        if (x.program < 0 || x.program > 127) continue;
        if (const auto* u = pt.child("UsesNoteNameList")) {
          x.drums = true;
          noteNames(u);
        }
        x.drums = x.drums || listDrums || looksLikeDrums(group);
        p.patches.push_back(std::move(x));
      }
    };
    std::set<std::string> banksDone;
    for (const auto& set : dev.kids) {
      if (set.name != "ChannelNameSet") continue;
      const bool setDrums = set.child("UsesNoteNameList") != nullptr;
      if (setDrums) noteNames(set.child("UsesNoteNameList"));
      for (const auto& bank : set.kids) {
        if (bank.name != "PatchBank" || !banksDone.insert(bank.get("Name")).second) continue;
        int msb = -1, lsb = -1;
        bankCommands(bank.child("MIDICommands"), msb, lsb);
        const Xml* list = bank.child("PatchNameList");
        if (!list)
          if (const auto* uses = bank.child("UsesPatchNameList"))
            if (auto it = patchLists.find(uses->get("Name")); it != patchLists.end()) list = it->second;
        if (list) addList(*list, bank.get("Name"), msb, lsb, setDrums);
      }
    }
    // Expansion files (and devices with lists only): each list as a group, no bank select.
    if (p.patches.empty())
      for (const auto& [name, list] : patchLists) addList(*list, name, -1, -1, false);
    if (p.patches.empty()) continue;
    const bool m = std::ranges::any_of(p.patches, [](const Patch& x) { return x.bankMsb >= 0; });
    const bool l = std::ranges::any_of(p.patches, [](const Patch& x) { return x.bankLsb >= 0; });
    p.bank = m && l ? InstrumentProfile::Bank::MsbLsb : m ? InstrumentProfile::Bank::Msb : l ? InstrumentProfile::Bank::Lsb
                                                                                           : InstrumentProfile::Bank::None;
    out.push_back(std::move(p));
  }
  if (out.empty()) return std::unexpected("the file names no patches");
  return out;
}

std::expected<std::vector<InstrumentProfile>, std::string> readFile(const std::filesystem::path& file) {
  const auto text = readText(file);
  if (text.empty()) return std::unexpected(std::format("can't read {}", file.filename().string()));
  const auto head = lower(trim(text.substr(0, 512)));
  auto one = [](std::expected<InstrumentProfile, std::string> p) -> std::expected<std::vector<InstrumentProfile>, std::string> {
    if (!p) return std::unexpected(p.error());
    return std::vector<InstrumentProfile>{std::move(*p)};
  };
  if (head.starts_with("[cubase parse file]")) return one(readCubaseScript(text));
  if (head.contains("midinamedocument")) {
    auto name = file.stem().string();  // "Alesis_Q_Cards" -> "Alesis Q Cards"
    std::ranges::replace(name, '_', ' ');
    return readMidnam(text, name);
  }
  if (lower(file.extension().string()) == ".ins" || head.contains(".patch names") || head.contains(".instrument definitions"))
    return readIns(text);
  return one(readCsv(text, file.stem().string()));
}

std::vector<Script> cubaseLibrary() {
  std::vector<std::pair<std::string, std::filesystem::path>> roots;  // label, folder
  std::error_code ec;
  auto versionOf = [](const std::string& s) {
    int v = 0;
    for (char c : s)
      if (std::isdigit(static_cast<unsigned char>(c))) v = v * 10 + (c - '0');
    return v;
  };
#if defined(__APPLE__)
  for (const auto& e : std::filesystem::directory_iterator("/Applications", ec)) {
    const auto n = e.path().stem().string();
    if ((n.starts_with("Cubase ") || n.starts_with("Nuendo ")) && e.path().extension() == ".app")
      roots.push_back({n, e.path() / "Contents" / "Scripts" / "patchnames"});
  }
  if (const char* home = std::getenv("HOME"))
    for (const auto& e : std::filesystem::directory_iterator(std::filesystem::path(home) / "Library" / "Preferences", ec)) {
      const auto n = e.path().filename().string();
      if (n.starts_with("Cubase ") || n.starts_with("Nuendo ")) roots.push_back({n, e.path() / "Scripts" / "Patchnames"});
    }
#elif defined(_WIN32)
  for (const char* base : {"C:\\Program Files\\Steinberg"})
    for (const auto& e : std::filesystem::directory_iterator(base, ec)) {
      const auto n = e.path().filename().string();
      if (n.starts_with("Cubase ") || n.starts_with("Nuendo ")) roots.push_back({n, e.path() / "Scripts" / "Patchnames"});
    }
  if (const char* appData = std::getenv("APPDATA"))
    for (const auto& e : std::filesystem::directory_iterator(std::filesystem::path(appData) / "Steinberg", ec)) {
      auto n = e.path().filename().string();
      if (n.starts_with("Cubase ") || n.starts_with("Nuendo ")) {
        if (n.ends_with("_64")) n.resize(n.size() - 3);
        roots.push_back({n, e.path() / "Scripts" / "Patchnames"});
      }
    }
#endif
  // Newest version first; within one, the user's own folder (Preferences) before the app's.
  std::ranges::stable_sort(roots, [&](const auto& a, const auto& b) { return versionOf(a.first) > versionOf(b.first); });
  std::vector<Script> out;
  std::set<std::string> seen;  // maker/device, lower case
  for (const auto& [label, root] : roots) {
    if (!std::filesystem::is_directory(root, ec)) continue;
    for (auto it = std::filesystem::recursive_directory_iterator(root, ec); it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
      if (ec) break;
      const auto& path = it->path();
      if (lower(path.extension().string()) != ".txt" || lower(path.filename().string()).contains("documentation")) continue;
      Script s;
      s.app = label;
      s.file = path;
      const auto head = readText(path, 2048);
      if (!lower(trim(head.substr(0, 64))).starts_with("[cubase parse file]")) continue;
      for (const auto line : lines(head))
        if (const auto c = command(line)) {
          if (c->first == "device manufacturer") s.maker = makerName(c->second);
          else if (c->first == "device name") s.device = c->second;
          else if (c->first == "define patchnames") break;
        }
      if (s.device.empty()) s.device = path.stem().string();
      if (!seen.insert(lower(s.maker) + "/" + lower(s.device)).second) continue;
      out.push_back(std::move(s));
    }
  }
  std::ranges::sort(out, [](const Script& a, const Script& b) {
    return lower(a.maker) != lower(b.maker) ? lower(a.maker) < lower(b.maker) : lower(a.device) < lower(b.device);
  });
  return out;
}

}  // namespace tormix::midi::soundfiles
