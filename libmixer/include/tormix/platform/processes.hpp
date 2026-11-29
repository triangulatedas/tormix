#pragma once
// Running-process inspection, used to tell the user which vendor apps must be
// running (e.g. ucdaemon) or must be closed (e.g. Focusrite Control 2).

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace tormix::platform {

struct ProcessInfo {
  int pid = 0;
  std::string name;  // executable name
  std::string path;  // full executable path, may be empty if not readable
};

[[nodiscard]] std::vector<ProcessInfo> listProcesses();

enum class RuleKind : std::uint8_t {
  Required,     // backend cannot work unless this runs
  Conflicting,  // backend cannot work while this runs
  Info,         // worth reporting, no effect
};

struct ProcessRule {
  std::string displayName;
  std::vector<std::string> patterns;  // case-insensitive substrings of path or name
  RuleKind kind = RuleKind::Info;
  std::string reason;
};

struct RuleResult {
  const ProcessRule* rule = nullptr;
  std::vector<ProcessInfo> matches;
  bool ok = true;  // Required: found; Conflicting: not found; Info: always
};

[[nodiscard]] bool matches(const ProcessRule& rule, const ProcessInfo& proc);
[[nodiscard]] std::vector<RuleResult> checkRules(std::span<const ProcessRule> rules,
                                                 std::span<const ProcessInfo> processes);

}  // namespace tormix::platform
