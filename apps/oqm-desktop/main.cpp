// oqm-desktop: Dear ImGui mixer UI.
//
//   oqm-desktop [--backend mock|quantum] [--host H] [--port P] [--layout file.json]
//               [--screenshot out.png [--frames N]]
//
// Defaults to the mock backend. Layout is stored in the user's app-data folder.

#include <cstdio>
#include <filesystem>
#include <optional>
#include <print>
#include <span>
#include <string>

#include <SDL3/SDL.h>
#include <SDL3/SDL_opengl.h>
#include <imgui.h>
#include <imgui_impl_opengl3.h>
#include <imgui_impl_sdl3.h>

#include "app.hpp"
#include "oqm/backends/registry.hpp"
#include "screenshot.hpp"

namespace {

struct Options {
  std::string backend = "mock";
  oqm::BackendOptions backendOptions;
  std::filesystem::path layoutFile;
  std::filesystem::path screenshot;
  int frames = 30;
};

std::optional<Options> parseArgs(std::span<char*> argv) {
  Options o;
  for (std::size_t i = 1; i < argv.size(); ++i) {
    const std::string a = argv[i];
    const bool hasValue = i + 1 < argv.size();
    if (a == "--backend" && hasValue) o.backend = argv[++i];
    else if (a == "--host" && hasValue) o.backendOptions.host = argv[++i];
    else if (a == "--port" && hasValue) o.backendOptions.port = static_cast<std::uint16_t>(std::stoi(argv[++i]));
    else if (a == "--layout" && hasValue) o.layoutFile = argv[++i];
    else if (a == "--screenshot" && hasValue) o.screenshot = argv[++i];
    else if (a == "--frames" && hasValue) o.frames = std::stoi(argv[++i]);
    else return std::nullopt;
  }
  return o;
}

std::filesystem::path prefDir() {
  char* p = SDL_GetPrefPath("OpenQuantumMixer", "oqm");
  if (!p) return std::filesystem::current_path();
  std::filesystem::path dir(p);
  SDL_free(p);
  return dir;
}

void applyStyle(float scale) {
  ImGui::StyleColorsDark();
  auto& s = ImGui::GetStyle();
  s.WindowRounding = 0;
  s.ChildRounding = 4;
  s.FrameRounding = 3;
  s.GrabRounding = 3;
  s.ItemSpacing = ImVec2(6, 5);
  s.Colors[ImGuiCol_WindowBg] = ImVec4(0.10f, 0.10f, 0.12f, 1.0f);
  s.Colors[ImGuiCol_ChildBg] = ImVec4(0.14f, 0.14f, 0.16f, 1.0f);
  s.ScaleAllSizes(scale);
}

}  // namespace

int main(int argc, char** argv) {
  auto opts = parseArgs(std::span(argv, static_cast<std::size_t>(argc)));
  if (!opts) {
    std::println(stderr,
                 "usage: oqm-desktop [--backend mock|quantum] [--host H] [--port P] [--layout file.json] "
                 "[--screenshot out.png [--frames N]]");
    return 2;
  }
  const auto* desc = oqm::backends::findBackend(opts->backend);
  if (!desc || !desc->create) {
    std::println(stderr, "backend '{}' is not available", opts->backend);
    return 2;
  }

  if (!SDL_Init(SDL_INIT_VIDEO)) {
    std::println(stderr, "SDL_Init failed: {}", SDL_GetError());
    return 1;
  }
#if defined(__APPLE__)
  const char* glsl = "#version 150";
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 2);
#else
  const char* glsl = "#version 130";
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
#endif
  SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);

  SDL_Window* window = SDL_CreateWindow("Open Quantum Mixer", 1280, 760,
                                        SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
  if (!window) {
    std::println(stderr, "SDL_CreateWindow failed: {}", SDL_GetError());
    return 1;
  }
  SDL_GLContext gl = SDL_GL_CreateContext(window);
  if (!gl) {
    std::println(stderr, "SDL_GL_CreateContext failed: {}", SDL_GetError());
    return 1;
  }
  SDL_GL_MakeCurrent(window, gl);
  SDL_GL_SetSwapInterval(1);

  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  auto& io = ImGui::GetIO();
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
  const auto dir = prefDir();
  static const std::string iniPath = (dir / "imgui.ini").string();
  io.IniFilename = iniPath.c_str();

  // Crisp text on HiDPI: rasterize the font at pixel density, draw at logical size.
  const float density = SDL_GetWindowPixelDensity(window) > 0 ? SDL_GetWindowPixelDensity(window) : 1.0f;
  const float displayScale = SDL_GetWindowDisplayScale(window) > 0 ? SDL_GetWindowDisplayScale(window) : 1.0f;
  const float uiScale = displayScale / density;  // extra scaling some platforms want (e.g. Windows 150%)
  ImFontConfig font;
  font.SizePixels = 14.0f * density * uiScale;
  io.Fonts->AddFontDefault(&font);
  io.FontGlobalScale = 1.0f / density;
  applyStyle(uiScale);

  ImGui_ImplSDL3_InitForOpenGL(window, gl);
  ImGui_ImplOpenGL3_Init(glsl);

  {
    const auto layoutFile = opts->layoutFile.empty() ? dir / "layout.json" : opts->layoutFile;
    oqm::desktop::App app(desc->create(opts->backendOptions), layoutFile);
    std::string title;
    bool running = true;
    int frame = 0;
    while (running) {
      SDL_Event e;
      while (SDL_PollEvent(&e)) {
        ImGui_ImplSDL3_ProcessEvent(&e);
        if (e.type == SDL_EVENT_QUIT) running = false;
        if (e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && e.window.windowID == SDL_GetWindowID(window)) running = false;
      }
      if (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) {
        SDL_Delay(20);
        continue;
      }
      app.update();
      if (auto t = app.windowTitle(); t != title) {
        title = t;
        SDL_SetWindowTitle(window, title.c_str());
      }

      ImGui_ImplOpenGL3_NewFrame();
      ImGui_ImplSDL3_NewFrame();
      ImGui::NewFrame();
      app.draw();
      ImGui::Render();

      int fbW = 0, fbH = 0;
      SDL_GetWindowSizeInPixels(window, &fbW, &fbH);
      glViewport(0, 0, fbW, fbH);
      glClearColor(0.08f, 0.08f, 0.09f, 1.0f);
      glClear(GL_COLOR_BUFFER_BIT);
      ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());

      if (!opts->screenshot.empty() && ++frame >= opts->frames) {
        if (auto r = oqm::desktop::writeFramebufferPng(opts->screenshot, fbW, fbH); !r)
          std::println(stderr, "screenshot failed: {}", r.error());
        else
          std::println("wrote {} ({}x{})", opts->screenshot.string(), fbW, fbH);
        running = false;
      }
      SDL_GL_SwapWindow(window);
    }
  }

  ImGui_ImplOpenGL3_Shutdown();
  ImGui_ImplSDL3_Shutdown();
  ImGui::DestroyContext();
  SDL_GL_DestroyContext(gl);
  SDL_DestroyWindow(window);
  SDL_Quit();
  return 0;
}
