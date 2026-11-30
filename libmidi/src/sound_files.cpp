#include "tormix/midi/sound_files.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <format>
#include <fstream>
#include <map>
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

std::expected<InstrumentProfile, std::string> readFile(const std::filesystem::path& file) {
  const auto text = readText(file);
  if (text.empty()) return std::unexpected(std::format("can't read {}", file.filename().string()));
  if (lower(trim(text.substr(0, 64))).starts_with("[cubase parse file]")) return readCubaseScript(text);
  return readCsv(text, file.stem().string());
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
