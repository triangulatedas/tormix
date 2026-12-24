#pragma once
// Reading and writing nlohmann JSON without exceptions, for files that are cut short, edited by
// hand or hold another program's text. Works with json and ordered_json; includes neither, so
// libplatform doesn't depend on the library.

#include <filesystem>
#include <format>
#include <string>
#include <string_view>

#include "tormix/platform/files.hpp"

namespace tormix::platform {

// The field `key` of `j`, or `def` when `j` is no object, the field isn't there or it has
// another type: a wrong field costs that field, not the whole file.
template <class Json, class T>
[[nodiscard]] T jsonValue(const Json& j, std::string_view key, T def) {
  if (!j.is_object()) return def;
  const auto it = j.find(key);
  if (it == j.end()) return def;
  try {
    return it->template get<T>();
  } catch (const typename Json::exception&) {
    return def;
  }
}
template <class Json>
[[nodiscard]] std::string jsonValue(const Json& j, std::string_view key, const char* def) {
  return jsonValue(j, key, std::string(def));
}

// `j` as text. Bytes that aren't UTF-8 (a file name, a plug-in's own message) become U+FFFD;
// dump() alone throws on them. `indent` -1: on one line.
template <class Json>
[[nodiscard]] std::string jsonText(const Json& j, int indent = 2) {
  return j.dump(indent, ' ', false, Json::error_handler_t::replace);
}

// The object in a file Tormix keeps for itself; an empty one when there is no file yet. A file
// that holds something else is moved aside (keepAside), so the next save doesn't overwrite it, and
// `problem` says so for the log.
template <class Json>
[[nodiscard]] Json readJsonObject(const std::filesystem::path& file, std::string& problem) {
  const auto text = file.empty() ? std::unexpected(std::string{}) : readFile(file);
  if (!text) return Json::object();
  auto root = Json::parse(*text, nullptr, false);
  if (root.is_object()) return root;
  const auto kept = keepAside(file);
  problem = kept.empty() ? std::format("{} can't be read", file.string())
                         : std::format("{} can't be read: kept as {}", file.string(), kept.filename().string());
  return Json::object();
}

}  // namespace tormix::platform
