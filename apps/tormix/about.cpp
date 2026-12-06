#include "about.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <format>
#include <string>

#include <SDL3/SDL_opengl.h>
#include <imgui.h>
#include <zlib.h>

#include "logo.hpp"
#include "theme.hpp"
#include "tormix/version.hpp"

// Embedded files (apps/tormix/CMakeLists.txt, cmake/EmbedFile.cmake).
#define TORMIX_EMBEDDED(sym)              \
  extern const unsigned char sym[];       \
  extern const std::size_t sym##_size;
TORMIX_EMBEDDED(tormix_triangulated_logo)
TORMIX_EMBEDDED(tormix_license_imgui)
TORMIX_EMBEDDED(tormix_license_sdl)
TORMIX_EMBEDDED(tormix_license_libremidi)
TORMIX_EMBEDDED(tormix_license_json)
TORMIX_EMBEDDED(tormix_license_rtaudio)
TORMIX_EMBEDDED(tormix_license_vst3)
TORMIX_EMBEDDED(tormix_license_roboto)
TORMIX_EMBEDDED(tormix_license_zlib)
TORMIX_EMBEDDED(tormix_license_ogg)
TORMIX_EMBEDDED(tormix_license_vorbis)
TORMIX_EMBEDDED(tormix_license_flac)
TORMIX_EMBEDDED(tormix_license_lame)
#ifdef _WIN32
TORMIX_EMBEDDED(tormix_license_asio)
#endif
#undef TORMIX_EMBEDDED

namespace tormix::desktop {

namespace {

std::string_view text(const unsigned char* data, std::size_t size) {
  return {reinterpret_cast<const char*>(data), size};
}

std::uint32_t be32(const std::uint8_t* p) {
  return (std::uint32_t{p[0]} << 24) | (std::uint32_t{p[1]} << 16) | (std::uint32_t{p[2]} << 8) | p[3];
}

int paeth(int a, int b, int c) {
  const int p = a + b - c, pa = std::abs(p - a), pb = std::abs(p - b), pc = std::abs(p - c);
  return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

// The Triangulated logo as a texture, white where the logo is (tinted when drawn).
struct Texture {
  ImTextureID id{};
  float w = 0, h = 0;
};
const Texture& triangulatedLogo() {
  static Texture tex = [] {
    auto img = decodePng({tormix_triangulated_logo, tormix_triangulated_logo_size});
    Texture t;
    if (img.width == 0) return t;
    for (std::size_t i = 0; i < img.rgba.size(); i += 4) img.rgba[i] = img.rgba[i + 1] = img.rgba[i + 2] = 255;
    t.id = static_cast<ImTextureID>(uploadTexture(img));
    t.w = static_cast<float>(img.width);
    t.h = static_cast<float>(img.height);
    return t;
  }();
  return tex;
}

}  // namespace

unsigned uploadTexture(const Image& img) {
  if (img.width == 0 || img.height == 0) return 0;
  GLuint gl = 0;
  glGenTextures(1, &gl);
  glBindTexture(GL_TEXTURE_2D, gl);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, img.width, img.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, img.rgba.data());
  return gl;
}

Image decodePng(std::span<const std::uint8_t> png) {
  constexpr std::array<std::uint8_t, 8> kSig{0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
  if (png.size() < 33 || !std::equal(kSig.begin(), kSig.end(), png.begin())) return {};
  std::uint32_t w = 0, h = 0;
  int type = -1;
  std::vector<std::uint8_t> idat;
  for (std::size_t pos = 8; pos + 12 <= png.size();) {
    const auto len = be32(&png[pos]);
    const auto* kind = &png[pos + 4];
    const auto* data = &png[pos + 8];
    if (pos + 12 + len > png.size()) return {};
    const std::string_view k(reinterpret_cast<const char*>(kind), 4);
    if (k == "IHDR") {
      w = be32(data);
      h = be32(data + 4);
      if (data[8] != 8 || data[12] != 0) return {};  // 8-bit, not interlaced only
      type = data[9];
    } else if (k == "IDAT") {
      idat.insert(idat.end(), data, data + len);
    } else if (k == "IEND") {
      break;
    }
    pos += 12 + len;
  }
  const int channels = type == 0 ? 1 : type == 2 ? 3 : type == 4 ? 2 : type == 6 ? 4 : 0;
  if (!channels || w == 0 || h == 0 || w > 8192 || h > 8192) return {};
  const std::size_t stride = w * static_cast<std::size_t>(channels);
  std::vector<std::uint8_t> raw(h * (stride + 1));
  uLongf rawLen = static_cast<uLongf>(raw.size());
  if (uncompress(raw.data(), &rawLen, idat.data(), static_cast<uLong>(idat.size())) != Z_OK || rawLen != raw.size()) return {};

  // Undo the per-row filters in place, then widen to RGBA.
  std::vector<std::uint8_t> pix(h * stride);
  for (std::size_t y = 0; y < h; ++y) {
    const std::uint8_t filter = raw[y * (stride + 1)];
    const auto* in = &raw[y * (stride + 1) + 1];
    auto* out = &pix[y * stride];
    const auto* up = y ? &pix[(y - 1) * stride] : nullptr;
    for (std::size_t x = 0; x < stride; ++x) {
      const int a = x >= static_cast<std::size_t>(channels) ? out[x - static_cast<std::size_t>(channels)] : 0;
      const int b = up ? up[x] : 0;
      const int c = up && x >= static_cast<std::size_t>(channels) ? up[x - static_cast<std::size_t>(channels)] : 0;
      int v = in[x];
      switch (filter) {
        case 0: break;
        case 1: v += a; break;
        case 2: v += b; break;
        case 3: v += (a + b) / 2; break;
        case 4: v += paeth(a, b, c); break;
        default: return {};
      }
      out[x] = static_cast<std::uint8_t>(v & 0xFF);
    }
  }
  Image img{static_cast<int>(w), static_cast<int>(h), std::vector<std::uint8_t>(static_cast<std::size_t>(w) * h * 4)};
  for (std::size_t i = 0; i < static_cast<std::size_t>(w) * h; ++i) {
    const auto* s = &pix[i * static_cast<std::size_t>(channels)];
    auto* d = &img.rgba[i * 4];
    switch (channels) {
      case 1: d[0] = d[1] = d[2] = s[0]; d[3] = 255; break;
      case 2: d[0] = d[1] = d[2] = s[0]; d[3] = s[1]; break;
      case 3: d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = 255; break;
      default: d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = s[3]; break;
    }
  }
  return img;
}

std::span<const License> licenses() {
  static const std::array kList{
      License{"Dear ImGui", "the user interface", "MIT", text(tormix_license_imgui, tormix_license_imgui_size)},
      License{"SDL3", "window, input and graphics", "zlib", text(tormix_license_sdl, tormix_license_sdl_size)},
      License{"libremidi", "MIDI in and out", "MIT, BSD-2-Clause",
              text(tormix_license_libremidi, tormix_license_libremidi_size)},
      License{"nlohmann/json", "settings files", "MIT", text(tormix_license_json, tormix_license_json_size)},
      License{"RtAudio", "audio out for software instruments", "MIT", text(tormix_license_rtaudio, tormix_license_rtaudio_size)},
      License{"VST 3 SDK", "hosting VST 3 instruments. VST is a registered trademark of Steinberg Media Technologies GmbH",
              "MIT", text(tormix_license_vst3, tormix_license_vst3_size)},
      License{"Roboto", "the interface font", "Apache 2.0", text(tormix_license_roboto, tormix_license_roboto_size)},
      License{"zlib", "compression (mixer data, PNG files)", "zlib", text(tormix_license_zlib, tormix_license_zlib_size)},
      License{"libFLAC", "exporting FLAC", "BSD-3-Clause", text(tormix_license_flac, tormix_license_flac_size)},
      License{"libvorbis", "exporting OGG Vorbis", "BSD-3-Clause", text(tormix_license_vorbis, tormix_license_vorbis_size)},
      License{"libogg", "exporting OGG Vorbis", "BSD-3-Clause", text(tormix_license_ogg, tormix_license_ogg_size)},
      License{"LAME", "exporting MP3", "LGPL 2", text(tormix_license_lame, tormix_license_lame_size)},
#ifdef _WIN32
      License{"ASIO SDK", "audio through ASIO drivers (inside RtAudio). ASIO is a trademark of Steinberg Media Technologies GmbH",
              "GPLv3", text(tormix_license_asio, tormix_license_asio_size)},
#endif
  };
  return kList;
}

void drawAboutWindow(bool* open) {
  ImGui::SetNextWindowSize(ImVec2(520, 600), ImGuiCond_FirstUseEver);
  if (!ImGui::Begin("About Tormix", open, ImGuiWindowFlags_NoCollapse)) {
    ImGui::End();
    return;
  }
  auto* dl = ImGui::GetWindowDrawList();
  const float w = ImGui::GetContentRegionAvail().x;

  // Tormix: logo, name, what it is, version.
  {
    const float logo = 84.0f;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    drawLogo(dl, p, logo);
    const float x = p.x + logo + 18.0f;
    const float big = ImGui::GetFontSize() * 2.0f;
    dl->AddText(ImGui::GetFont(), big, ImVec2(x, p.y + 6.0f), theme::kText, "Tormix");
    dl->AddText(ImVec2(x, p.y + 6.0f + big + 2.0f), theme::kTextMuted, "The Open Rig Mixer");
    const auto version = std::format("Version {} (build {})", tormix::version(), tormix::build());
    dl->AddText(ImVec2(x, p.y + 6.0f + big + 4.0f + ImGui::GetTextLineHeightWithSpacing()), theme::kTextCaption,
                version.c_str());
    ImGui::Dummy(ImVec2(w, logo));
  }
  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Spacing();

  // Who makes it.
  ImGui::TextDisabled("Made by");
  if (const auto& t = triangulatedLogo(); t.id) {
    const float lw = 210.0f, lh = lw * t.h / t.w;
    ImGui::Image(t.id, ImVec2(lw, lh), ImVec2(0, 0), ImVec2(1, 1), ImGui::ColorConvertU32ToFloat4(theme::kText));
  } else {
    ImGui::TextUnformatted("Triangulated AS");
  }
  ImGui::TextDisabled("\xC2\xA9 2026 Triangulated AS.");
  ImGui::TextDisabled("Tormix is free software under the GNU General Public License v3.0 or later:");
  ImGui::TextDisabled("use, study, share and change it; a changed version you share keeps that license.");
  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Spacing();

  // Open-source parts, each with its license text.
  ImGui::TextUnformatted("Open-source software");
  ImGui::TextDisabled("Tormix is built with these. Open one to read its license.");
  ImGui::BeginChild("##licenses", ImVec2(0, -ImGui::GetFrameHeightWithSpacing() - 4.0f), ImGuiChildFlags_Borders);
  for (const auto& l : licenses()) {
    const auto title = std::format("{}  ##{}", l.name, l.name);
    if (ImGui::CollapsingHeader(title.c_str())) {
      ImGui::TextDisabled("%.*s  \xC2\xB7  %.*s", static_cast<int>(l.what.size()), l.what.data(),
                          static_cast<int>(l.license.size()), l.license.data());
      ImGui::PushTextWrapPos(0.0f);
      ImGui::TextUnformatted(l.text.data(), l.text.data() + l.text.size());
      ImGui::PopTextWrapPos();
      ImGui::Spacing();
    } else {
      ImGui::SameLine(ImGui::GetContentRegionAvail().x * 0.55f);
      ImGui::TextDisabled("%.*s", static_cast<int>(l.license.size()), l.license.data());
    }
  }
  ImGui::EndChild();
  if (ImGui::Button("Close", ImVec2(90, 0))) *open = false;
  ImGui::End();
}

}  // namespace tormix::desktop
