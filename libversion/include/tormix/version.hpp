#pragma once
// Tormix's version: x.y.z from the latest git tag vX.Y.Z, and a build number that counts
// commits. Regenerated on every build (cmake/Version.cmake).

#include <string_view>

namespace tormix {

[[nodiscard]] std::string_view version();      // "0.1.0"
[[nodiscard]] int build();                     // 143
[[nodiscard]] std::string_view versionText();  // "0.1.0 (build 143)"

}  // namespace tormix
