# Dear ImGui 1.91.8 places a tooltip 16 x 10 px from the mouse and keeps clear of the pointer
# only, so it covers what lies below and right of the pointer: mostly the very control it is
# about (seen on macOS, Windows and Linux). Two changes, for every tooltip at once:
#  - when the last item (the one SetItemTooltip / IsItemHovered + SetTooltip are about) is a
#    small one under the mouse (up to four lines tall: a button, a field), the tooltip keeps
#    clear of all of it, not only of the pointer; a large canvas (the recorder's lanes) is
#    left out, there the pointer box does;
#  - tooltips go below first, then above, then right, then left (ImGui: right first, which
#    puts a tooltip beside a wide control instead of under it).
# And one for windows (Settings and the other windows inside the main one): ImGui lets a
# window be dragged until only a 19 px corner shows, so its title bar can end up above the
# top edge or far to a side, out of reach. A window with a title bar now keeps all of the
# bar's height inside, and at least 8 font sizes of its width (or all of a narrower window).
# Run in the downloaded source folder (FetchContent's PATCH_COMMAND); a second run changes nothing.
set(file imgui.cpp)
file(READ ${file} src)
set(note "Tormix (cmake/patch_imgui.cmake)")

set(avoid_from "        //GetForegroundDrawList()->AddRect(r_avoid.Min, r_avoid.Max, IM_COL32(255, 0, 255, 255));\n\n        return FindBestWindowPosForPopupEx(tooltip_pos, window->Size, &window->AutoPosLastDirection, r_outer, r_avoid, ImGuiPopupPositionPolicy_Tooltip);")
set(avoid_to "        //GetForegroundDrawList()->AddRect(r_avoid.Min, r_avoid.Max, IM_COL32(255, 0, 255, 255));\n        // ${note}: clear of the small control under the mouse the tooltip is about, too.\n        if (g.LastItemData.Rect.Contains(ref_pos) && g.LastItemData.Rect.GetHeight() <= g.FontSize * 4.0f)\n            r_avoid.Add(ImRect(g.LastItemData.Rect.Min - ImVec2(0.0f, 2.0f), g.LastItemData.Rect.Max + ImVec2(0.0f, 2.0f)));\n\n        return FindBestWindowPosForPopupEx(tooltip_pos, window->Size, &window->AutoPosLastDirection, r_outer, r_avoid, ImGuiPopupPositionPolicy_Tooltip);")

set(order_from "    if (policy == ImGuiPopupPositionPolicy_Tooltip || policy == ImGuiPopupPositionPolicy_Default)\n    {\n        const ImGuiDir dir_prefered_order[ImGuiDir_COUNT] = { ImGuiDir_Right, ImGuiDir_Down, ImGuiDir_Up, ImGuiDir_Left };\n")
set(order_to "    if (policy == ImGuiPopupPositionPolicy_Tooltip || policy == ImGuiPopupPositionPolicy_Default)\n    {\n        // ${note}: tooltips below first, then above.\n        const ImGuiDir dir_prefered_order[ImGuiDir_COUNT] = { policy == ImGuiPopupPositionPolicy_Tooltip ? ImGuiDir_Down : ImGuiDir_Right, policy == ImGuiPopupPositionPolicy_Tooltip ? ImGuiDir_Up : ImGuiDir_Down, policy == ImGuiPopupPositionPolicy_Tooltip ? ImGuiDir_Right : ImGuiDir_Up, ImGuiDir_Left };\n")

set(clamp_from "    window->Pos = ImClamp(window->Pos, visibility_rect.Min - size_for_clamping, visibility_rect.Max);\n}")
set(clamp_to "    window->Pos = ImClamp(window->Pos, visibility_rect.Min - size_for_clamping, visibility_rect.Max);\n    // ${note}: the title bar stays within reach: all its height, a good part of its width.\n    if (!(window->Flags & ImGuiWindowFlags_NoTitleBar))\n    {\n        const ImVec2 pad = ImMax(g.Style.DisplayWindowPadding, g.Style.DisplaySafeAreaPadding);\n        const float keep = ImMin(window->Size.x, g.FontSize * 8.0f);\n        window->Pos.x = ImClamp(window->Pos.x, visibility_rect.Min.x - pad.x - window->Size.x + keep, visibility_rect.Max.x + pad.x - keep);\n        window->Pos.y = ImClamp(window->Pos.y, visibility_rect.Min.y - pad.y, ImMax(visibility_rect.Min.y - pad.y, visibility_rect.Max.y + pad.y - window->TitleBarHeight));\n    }\n}")

foreach(part avoid order clamp)
  string(FIND "${src}" "${${part}_from}" at)
  if(at EQUAL -1)
    string(FIND "${src}" "${${part}_to}" done)
    if(done EQUAL -1)
      message(FATAL_ERROR "patch_imgui.cmake: imgui.cpp's ${part} code isn't as expected; check the patch")
    endif()
  else()
    string(REPLACE "${${part}_from}" "${${part}_to}" src "${src}")
  endif()
endforeach()
file(WRITE ${file} "${src}")
