// Settings > Devices, "CABLED TOGETHER": a picture of the devices and other gear, each a box
// with its output groups as jacks on the right edge and its input groups on the left, a cable for
// each link, and its channels by name below. Drag from an output to an input to connect; click a
// cable to change or remove it.

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <format>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>

#include "tormix/backends/registry.hpp"
#include "tormix/platform/text.hpp"
#include "cabling.hpp"
#include "app_parts.hpp"
#include "ui_common.hpp"
#include "widgets.hpp"

namespace tormix::desktop {

// A jack: a group of outputs or inputs a cable plugs into.
struct RigJack {
  std::string key;    // outputs: param prefix ("route.adat."); inputs: first input's label
  std::string label;  // "ADAT out 1-8", "ADAT 1-16"
  int count = 0;
  ImVec2 pos;         // where cables attach
};

// A row of a box's names: a channel (a pair as one) or a mix, with the user's name for it.
struct RigNameRow {
  std::string hw, name;
  std::vector<std::string> nameIds;  // the device's name params ("input.1.name", ...)
  std::vector<int> channels;         // its channel numbers (names kept by Tormix when it can't)
  std::string mixId;                 // or its mix
};

// A device or other gear in the picture.
struct RigBox {
  std::size_t device = 0;
  std::string backend;  // a device's backend id, or "gear:<id>"
  std::string title;
  bool gear = false;
  std::vector<RigJack> outs, ins;
  // Its channels by name, in sections that fold out (inputs, outputs, from the computer).
  struct Section {
    std::string title;
    std::vector<RigNameRow> rows;
  };
  std::vector<Section> sections;
  ImVec2 a, b;
  float jacksBottom = 0.0f;
};

namespace {

constexpr float kGap = 120.0f;  // between the two columns: where cables run
constexpr float kJackRadius = 5.0f;

// "Playback 3" -> "Playback", "Mix A" -> "Mix": a label's family.
std::string family(const std::string& label) {
  const auto sp = label.find_last_of(' ');
  return sp == std::string::npos ? label : label.substr(0, sp);
}

// "ADAT out 1", "ADAT out 8" -> "ADAT out 1-8"; different families -> "a - b".
std::string rangeLabel(const std::string& a, const std::string& b) {
  if (a == b) return a;
  const auto fa = family(a), fb = family(b);
  if (fa == fb && fa != a) return std::format("{} {}-{}", fa, a.substr(fa.size() + 1), b.substr(fb.size() + 1));
  return std::format("{} - {}", a, b);
}

// Outputs: groups of numbered routing outputs ("route.adat.1".."route.adat.8"). Only sockets a
// cable plugs into: not the routes to an internal mixer or to the computer.
std::vector<RigJack> outputJacks(const DeviceModel& m) {
  std::map<std::string, std::vector<std::string>> groups;
  for (const auto& [id, prm] : m.params)
    if (id.starts_with("route.") && !id.starts_with("route.mixer.") && !id.starts_with("route.usb.") && !prm.info.group.empty() &&
        platform::trailingNumber(id) > 0)
      groups[id.substr(0, id.find_last_of('.') + 1)].push_back(id);
  // "Line out 1 (Monitor L)" -> "Line out 1": the jack, not what the user calls it.
  auto plain = [](std::string label) {
    if (const auto paren = label.find(" ("); paren != std::string::npos) label.resize(paren);
    return label;
  };
  std::vector<RigJack> out;
  for (auto& [prefix, ids] : groups) {
    std::ranges::sort(ids, {}, [](const std::string& x) { return platform::trailingNumber(x); });
    const auto* f = m.find(ids.front());
    const auto* l = m.find(ids.back());
    out.push_back({prefix, f && l && !f->info.label.empty() ? rangeLabel(plain(f->info.label), plain(l->info.label)) : prefix,
                   static_cast<int>(ids.size()), {}});
  }
  return out;
}

// Inputs: hardware inputs grouped by name without the number ("ADAT 1".."ADAT 16"), a group
// split where cables land on it (Scarlett into ADAT 1-8, a preamp into 9-16): a jack each.
std::vector<RigJack> inputJacks(const DeviceModel& m, const std::string& backend, const std::vector<surface::DeviceLink>& links) {
  std::vector<std::pair<std::string, std::vector<const Channel*>>> groups;
  for (const auto& ch : m.inputs) {
    if (ch.kind == ChannelKind::Playback) continue;
    auto stem = ch.hardwareLabel;
    while (!stem.empty() && (std::isdigit(static_cast<unsigned char>(stem.back())) || stem.back() == ' ')) stem.pop_back();
    if (groups.empty() || groups.back().first != stem) groups.push_back({stem, {}});
    groups.back().second.push_back(&ch);
  }
  std::vector<RigJack> out;
  for (const auto& [stem, chans] : groups) {
    std::set<std::size_t> cuts{0, chans.size()};
    for (const auto& l : links) {
      if (l.to != backend) continue;
      const auto at = std::ranges::find(chans, l.toFirst, &Channel::hardwareLabel);
      if (at == chans.end()) continue;
      const auto k = static_cast<std::size_t>(at - chans.begin());
      cuts.insert(k);
      cuts.insert(std::min(chans.size(), k + static_cast<std::size_t>(l.count)));
    }
    for (auto it = cuts.begin(); std::next(it) != cuts.end(); ++it) {
      const auto* f = chans[*it];
      const auto* last = chans[*std::next(it) - 1];
      out.push_back({f->hardwareLabel, rangeLabel(f->hardwareLabel, last->hardwareLabel), static_cast<int>(*std::next(it) - *it), {}});
    }
  }
  return out;
}

// Its channels by name: pairs as one row ("In 1/2 · D-05"), the mixes, the computer's.
std::vector<RigBox::Section> nameSections(const DeviceModel& m, const surface::DeviceLayout& layout) {
  auto pairRows = [&](auto keep) {
    std::vector<RigNameRow> rows;
    for (const auto& ch : m.inputs) {
      if (!keep(ch)) continue;
      const Channel* partner = ch.stereoPartner ? m.input(*ch.stereoPartner) : nullptr;
      if (partner && partner->number < ch.number) continue;  // shown with its left side
      // The device's own name, else the one Tormix keeps for it.
      std::string name = ch.userLabel;
      if (name.empty())
        if (auto it = layout.channels.find(ch.number); it != layout.channels.end()) name = it->second.label;
      if (partner && name.size() > 2 && (name.ends_with(" L") || name.ends_with(" l"))) name.resize(name.size() - 2);
      RigNameRow r{stripSource(ch, partner), name, {ch.id + ".name"}, {ch.number}, {}};
      if (partner) {
        r.nameIds.push_back(partner->id + ".name");
        r.channels.push_back(partner->number);
      }
      rows.push_back(std::move(r));
    }
    return rows;
  };
  std::vector<RigBox::Section> out;
  out.push_back({"Inputs", pairRows([](const Channel& c) { return c.kind == ChannelKind::Analog || c.kind == ChannelKind::Digital; })});
  RigBox::Section outs{"Outputs", {}};
  for (const auto& mix : m.mixes) {
    const auto name = layout.mixLabelFor(mix);
    outs.rows.push_back({mix.hardwareLabel.empty() ? mix.label : mix.hardwareLabel, name == mix.hardwareLabel ? std::string{} : name,
                         {"mix." + mix.id + ".name"}, {}, mix.id});
  }
  out.push_back(std::move(outs));
  out.push_back({"From the computer", pairRows([](const Channel& c) { return c.kind == ChannelKind::Playback; })});
  std::erase_if(out, [](const RigBox::Section& sec) { return sec.rows.empty(); });
  return out;
}

float sectionHeight() { return ImGui::GetTextLineHeight() + 8.0f; }
float nameRowHeight() { return ImGui::GetFrameHeight() + 3.0f; }  // a row: a name field

// A cable from p to q, as drawn: a curve leaving and arriving level.
std::array<ImVec2, 4> cableCurve(ImVec2 p, ImVec2 q) {
  const float dx = std::max(40.0f, std::abs(q.x - p.x) * 0.5f);
  return {p, ImVec2(p.x + dx, p.y), ImVec2(q.x - dx, q.y), q};
}

void drawCable(ImDrawList* dl, ImVec2 p, ImVec2 q, ImU32 color, float thick) {
  const auto c = cableCurve(p, q);
  dl->AddBezierCubic(c[0], c[1], c[2], c[3], color, thick, 24);
}

bool nearCable(ImVec2 p, ImVec2 q, ImVec2 m) {
  const auto c = cableCurve(p, q);
  for (int i = 0; i <= 24; ++i) {
    const ImVec2 at = ImBezierCubicCalc(c[0], c[1], c[2], c[3], static_cast<float>(i) / 24.0f);
    if ((at.x - m.x) * (at.x - m.x) + (at.y - m.y) * (at.y - m.y) < 49.0f) return true;
  }
  return false;
}

RigBox* findBox(std::vector<RigBox>& boxes, const std::string& backend) {
  const auto it = std::ranges::find(boxes, backend, &RigBox::backend);
  return it == boxes.end() ? nullptr : &*it;
}

}  // namespace

std::vector<RigBox> Cabling::rigBoxes(const std::vector<std::size_t>& shown) {
  std::vector<RigBox> boxes;
  for (const auto i : shown) {
    const auto& d = devices_[i];
    const auto& m = *d.session->model();
    boxes.push_back({.device = i,
                     .backend = d.backend,
                     .title = DeviceSet::nameOf(d),
                     .outs = outputJacks(m),
                     .ins = inputJacks(m, d.backend, layouts_.links),
                     .sections = nameSections(m, layouts_.forDevice(m.info.id))});
  }
  // Other gear: outputs only.
  for (const auto& g : layouts_.gear) {
    RigBox box{.backend = std::string(surface::kGearPrefix) + g.id, .title = g.name, .gear = true};
    for (const auto& o : g.outputs) box.outs.push_back({o.name, std::format("{} 1-{}", o.name, o.count), o.count, {}});
    boxes.push_back(std::move(box));
  }
  return boxes;
}

float Cabling::layOutRig(std::vector<RigBox>& boxes, ImVec2 origin) {
  // Senders stacked in a left column, the others in a right one: cables run left to right
  // through the gap.
  auto sends = [&](const RigBox& b) { return std::ranges::any_of(layouts_.links, [&](const auto& l) { return l.from == b.backend; }); };
  std::ranges::stable_sort(boxes, [&](const RigBox& x, const RigBox& y) { return sends(x) && !sends(y); });
  const float rowH = ImGui::GetFrameHeight() + 4.0f, headH = ImGui::GetFrameHeight() + 10.0f;
  const float boxW = std::min(360.0f, (ImGui::GetContentRegionAvail().x - kGap) * 0.5f);
  std::array<float, 2> colY{origin.y, origin.y};
  for (auto& b : boxes) {
    const int col = sends(b) ? 0 : 1;
    float h = headH + rowH * static_cast<float>(std::max(b.outs.size(), b.ins.size())) + 8.0f;
    b.jacksBottom = h;
    for (const auto& sec : b.sections)
      h += sectionHeight() + (unfoldRigSections || openRigSections_.contains(b.backend + "/" + sec.title)
                                  ? nameRowHeight() * static_cast<float>(sec.rows.size()) + 4.0f
                                  : 0.0f);
    if (!b.sections.empty()) h += 6.0f;
    auto& y = colY[static_cast<std::size_t>(col)];
    b.a = ImVec2(origin.x + static_cast<float>(col) * (boxW + kGap), y);
    b.b = ImVec2(b.a.x + boxW, b.a.y + h);
    y += h + 10.0f;
    for (std::size_t r = 0; r < b.ins.size(); ++r) b.ins[r].pos = ImVec2(b.a.x, b.a.y + headH + rowH * (static_cast<float>(r) + 0.5f));
    for (std::size_t r = 0; r < b.outs.size(); ++r) b.outs[r].pos = ImVec2(b.b.x, b.a.y + headH + rowH * (static_cast<float>(r) + 0.5f));
  }
  return std::max(colY[0], colY[1]) - origin.y;
}

void Cabling::draw() {
  std::vector<std::size_t> shown;
  for (std::size_t i = 0; i < devices_.size(); ++i)
    if (devices_[i].session->model()) shown.push_back(i);
  if (shown.empty()) return;
  ImGui::Dummy(ImVec2(0, 10));
  caption("CABLED TOGETHER");
  const bool picture = shown.size() + layouts_.gear.size() >= 2;
  ImGui::TextDisabled(picture ? "Is one device cabled into another (e.g. by ADAT)? Drag from its outputs to the other's inputs."
                              : "Gear cabled into your interface that Tormix can't talk to (an ADAT preamp, a converter)?");
  ImGui::Dummy(ImVec2(0, 4));
  drawAddGear();
  if (!picture) return;

  auto boxes = rigBoxes(shown);
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  const float height = layOutRig(boxes, origin);
  for (const auto& b : boxes) drawRigBox(b);
  drawCables(boxes);
  drawGearMenu();
  drawCableMenu();
  ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + height + 6.0f));
  ImGui::Dummy(ImVec2(0, 0));
}

void Cabling::drawRigBox(const RigBox& b) {
  auto* dl = ImGui::GetWindowDrawList();
  const float headH = ImGui::GetFrameHeight() + 10.0f;
  dl->AddRectFilled(b.a, b.b, theme::kSurfaceCard, theme::kRadiusCard);
  dl->AddRect(b.a, b.b, theme::kBorder, theme::kRadiusCard);
  const float is = ImGui::GetFrameHeight() * 0.8f;
  // Other gear: the icon dimmed (Tormix doesn't talk to it); click its name for rename/remove.
  ui::drawIcon(dl, ui::Icon::Interface, ImVec2(b.a.x + 10 + is * 0.5f, b.a.y + headH * 0.5f), is,
               b.gear ? theme::kTextMuted : theme::kBrandElectric, b.gear ? theme::kTextMuted : theme::kBrandSpark);
  dl->AddText(ImVec2(b.a.x + 18 + is, b.a.y + (headH - ImGui::GetTextLineHeight()) * 0.5f), theme::kText, b.title.c_str());
  if (b.gear) {
    ImGui::SetCursorScreenPos(b.a);
    ImGui::InvisibleButton(std::format("##gearhead{}", b.backend).c_str(), ImVec2(b.b.x - b.a.x, headH));
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s: gear Tormix has no connection to\nClick to rename or remove it", b.title.c_str());
    if (ImGui::IsItemClicked()) {
      gearEditing_ = b.backend.substr(surface::kGearPrefix.size());
      copyToBuffer(gearName_, b.title);
      ImGui::OpenPopup("##gearedit");
    }
  }
  const float lineH = ImGui::GetTextLineHeight();
  for (const auto& j : b.ins) {
    dl->AddCircleFilled(j.pos, kJackRadius, theme::kSurfaceWell);
    dl->AddCircle(j.pos, kJackRadius, theme::kTextMuted, 12, 1.5f);
    dl->AddText(ImVec2(j.pos.x + 10, j.pos.y - lineH * 0.5f), theme::kTextCaption, j.label.c_str());
  }
  for (const auto& j : b.outs) {
    dl->AddCircleFilled(j.pos, kJackRadius, theme::kSurfaceWell);
    dl->AddCircle(j.pos, kJackRadius, theme::kBrandSpark, 12, 1.5f);
    const float tw = ImGui::CalcTextSize(j.label.c_str()).x;
    dl->AddText(ImVec2(j.pos.x - 10 - tw, j.pos.y - lineH * 0.5f), theme::kTextCaption, j.label.c_str());
  }
  if (!b.sections.empty()) drawRigNames(b);
}

void Cabling::drawRigNames(const RigBox& b) {
  // Its channels by name, in sections that fold out; click a name to rename it.
  auto* dl = ImGui::GetWindowDrawList();
  float y = b.a.y + b.jacksBottom;
  dl->AddLine(ImVec2(b.a.x + 8, y), ImVec2(b.b.x - 8, y), theme::kBorderDivider);
  y += 4.0f;
  const float secH = sectionHeight(), lineH = ImGui::GetTextLineHeight();
  float portColumn = 0.0f;  // as wide as the box's longest port name: names line up in every section
  for (const auto& sec : b.sections)
    for (const auto& r : sec.rows) portColumn = std::max(portColumn, ImGui::CalcTextSize(r.hw.c_str()).x);
  portColumn += 16.0f;
  for (const auto& sec : b.sections) {
    const std::string key = b.backend + "/" + sec.title;
    if (unfoldRigSections) openRigSections_.insert(key);
    const bool open = openRigSections_.contains(key);
    ImGui::SetCursorScreenPos(ImVec2(b.a.x + 4, y));
    if (ImGui::InvisibleButton(("##sec" + key).c_str(), ImVec2(b.b.x - b.a.x - 8, secH))) {
      if (open) openRigSections_.erase(key);
      else openRigSections_.insert(key);
    }
    if (ImGui::IsItemHovered())
      dl->AddRectFilled(ImVec2(b.a.x + 4, y), ImVec2(b.b.x - 4, y + secH), theme::kSurfaceCardHover, theme::kRadiusFrame);
    const float cy = y + secH * 0.5f, t = 4.0f, cx = b.a.x + 16;
    if (open) dl->AddTriangleFilled(ImVec2(cx - t, cy - t * 0.5f), ImVec2(cx + t, cy - t * 0.5f), ImVec2(cx, cy + t * 0.6f), theme::kTextMuted);
    else dl->AddTriangleFilled(ImVec2(cx - t * 0.5f, cy - t), ImVec2(cx - t * 0.5f, cy + t), ImVec2(cx + t * 0.6f, cy), theme::kTextMuted);
    dl->AddText(ImVec2(b.a.x + 28, cy - lineH * 0.5f), theme::kText, sec.title.c_str());
    const auto count = std::format("{}", sec.rows.size());
    dl->AddText(ImVec2(b.b.x - 12 - ImGui::CalcTextSize(count.c_str()).x, cy - lineH * 0.5f), theme::kTextMuted, count.c_str());
    y += secH;
    if (!open) continue;
    for (const auto& r : sec.rows) {
      // The port (grey), and a field with the user's name for it: click and type, Enter saves.
      const float nx = b.a.x + 28, namesX = nx + portColumn;
      const float fh = ImGui::GetFrameHeight();
      dl->AddText(ImVec2(nx, y + (fh - lineH) * 0.5f), theme::kTextMuted, r.hw.c_str());
      const std::string id = b.backend + "/" + r.hw;
      auto& buf = rigNameBufs_[id];
      ImGui::SetCursorScreenPos(ImVec2(namesX, y));
      ImGui::SetNextItemWidth(b.b.x - namesX - 10);
      ImGui::PushID(id.c_str());
      const bool editing = ImGui::GetActiveID() == ImGui::GetID("##name");
      if (!editing) copyToBuffer(buf, r.name.empty() ? r.hw : r.name);  // the device's name while not typing; else the port's
      ImGui::InputText("##name", buf.data(), buf.size());
      if (ImGui::IsItemDeactivatedAfterEdit() && b.device < devices_.size() && !b.gear) renameInRig(b.device, r, buf.data());
      if (ImGui::IsItemHovered() && !editing) ImGui::SetTooltip("%s: its name in the mixer (stored in the device)", r.hw.c_str());
      ImGui::PopID();
      y += nameRowHeight();
    }
    y += 4.0f;
  }
}

void Cabling::renameInRig(std::size_t device, const RigNameRow& r, const std::string& typed) {
  // Into the device when it stores names (a pair gets "Name L" and "Name R", like the strips
  // write it); else Tormix keeps the name (the Scarlett 2nd gen stores none). The port's own
  // name (or nothing) means no name of its own.
  const std::string name = typed == r.hw ? std::string{} : typed;
  auto& ses = *devices_[device].session;
  const auto* first = r.nameIds.empty() ? nullptr : ses.param(r.nameIds.front());
  const bool onDevice = first && !first->info.readOnly;
  const bool pair = r.nameIds.size() == 2 || r.channels.size() == 2;
  auto named = [&](std::size_t i) { return pair && !name.empty() ? name + (i == 0 ? " L" : " R") : name; };
  if (onDevice) {
    for (std::size_t i = 0; i < r.nameIds.size(); ++i) setParam(ses, r.nameIds[i], named(i));
  } else if (const auto& md = ses.model()) {
    auto& lay = layouts_.forDevice(md->info.id);
    if (!r.mixId.empty()) lay.mixLabels[r.mixId] = name;
    for (std::size_t i = 0; i < r.channels.size(); ++i) lay.channels[r.channels[i]].label = named(i);
    markLayoutDirty();
  }
}

void Cabling::drawCables(std::vector<RigBox>& boxes) {
  auto* dl = ImGui::GetWindowDrawList();
  const ImVec2 mouse = ImGui::GetIO().MousePos;
  // The cables, and where the input they land on starts.
  std::optional<std::size_t> hotCable;
  std::string hotCableText;  // "<device> ADAT out 1-8 into <device>, from ADAT 1"
  for (std::size_t i = 0; i < layouts_.links.size(); ++i) {
    const auto& l = layouts_.links[i];
    auto* fb = findBox(boxes, l.from);
    auto* tb = findBox(boxes, l.to);
    if (!fb || !tb) continue;
    const auto o = std::ranges::find(fb->outs, l.fromPrefix, &RigJack::key);
    const auto in = std::ranges::find(tb->ins, l.toFirst, &RigJack::key);  // the input group that holds its first input
    if (o == fb->outs.end() || in == tb->ins.end()) continue;
    const bool hot = ImGui::IsWindowHovered() && nearCable(o->pos, in->pos, mouse);
    if (hot) {
      hotCable = i;
      hotCableText = std::format("{} {} into {}, from {}", fb->title, o->label, tb->title, l.toFirst);
    }
    drawCable(dl, o->pos, in->pos, hot ? theme::kBrandSpark : theme::kBrandElectric, hot ? 4.0f : 3.0f);
    dl->AddCircleFilled(o->pos, 4.0f, theme::kBrandSpark);
    dl->AddCircleFilled(in->pos, 4.0f, theme::kBrandElectric);
  }
  // Dragging a new cable from an output.
  auto& dragging = cableDrag_;
  for (const auto& b : boxes)
    for (const auto& j : b.outs) {
      ImGui::SetCursorScreenPos(ImVec2(j.pos.x - 9, j.pos.y - 9));
      ImGui::InvisibleButton(std::format("##out{}{}", b.backend, j.key).c_str(), ImVec2(18, 18));
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\nDrag to the inputs it's cabled into", j.label.c_str());
      if (ImGui::IsItemActivated()) dragging = std::pair{b.backend, j.key};
    }
  if (dragging) {
    auto* fb = findBox(boxes, dragging->first);
    const auto o = fb ? std::ranges::find(fb->outs, dragging->second, &RigJack::key) : std::vector<RigJack>::iterator{};
    if (!fb || o == fb->outs.end()) {
      dragging.reset();  // its device went meanwhile
    } else {
      drawCable(dl, o->pos, mouse, theme::kBrandSpark, 3.0f);
      if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        // Dropped: on an input jack of another device?
        for (const auto& tb : boxes)
          for (const auto& j : tb.ins)
            if (tb.backend != fb->backend && std::abs(mouse.x - j.pos.x) < 14 && std::abs(mouse.y - j.pos.y) < 12) {
              std::erase_if(layouts_.links, [&](const surface::DeviceLink& l) { return l.from == fb->backend && l.fromPrefix == o->key; });
              layouts_.links.push_back({.from = fb->backend, .fromPrefix = o->key, .count = o->count, .to = tb.backend, .toFirst = j.key});
              markLayoutDirty();
            }
        dragging.reset();
      }
    }
  }
  // Click a cable: where it starts on the inputs, or remove it.
  if (hotCable && !dragging) {
    ImGui::SetTooltip("%s\nClick to change or remove", hotCableText.c_str());
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
      cableEditing_ = *hotCable;
      ImGui::OpenPopup("##cable");
    }
  }
}

void Cabling::drawGearMenu() {
  if (!ImGui::BeginPopup("##gearedit")) return;
  if (auto it = std::ranges::find(layouts_.gear, gearEditing_, &surface::OtherGear::id); it != layouts_.gear.end()) {
    ImGui::SetNextItemWidth(200);
    if (ImGui::InputText("Name", gearName_.data(), gearName_.size()) && gearName_[0]) {
      it->name = gearName_.data();
      markLayoutDirty();
    }
    ImGui::Separator();
    if (ImGui::MenuItem(std::format("Remove {}", it->name).c_str())) {
      const auto from = std::string(surface::kGearPrefix) + it->id;
      std::erase_if(layouts_.links, [&](const surface::DeviceLink& l) { return l.from == from; });
      layouts_.gear.erase(it);
      markLayoutDirty();
    }
  }
  ImGui::EndPopup();
}

void Cabling::drawCableMenu() {
  if (!ImGui::BeginPopup("##cable")) return;
  if (cableEditing_ < layouts_.links.size()) {
    auto shortName = [](const std::string& id) {
      const auto* d = backends::findBackend(id);
      return d && !d->shortName.empty() ? d->shortName : id;
    };
    auto& l = layouts_.links[cableEditing_];
    ImGui::TextDisabled("%s: %d outputs into %s", shortName(l.from).c_str(), l.count, shortName(l.to).c_str());
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Starting at");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(140);
    if (const auto* dst = devices_.sessionFor(l.to); dst && dst->model() && ImGui::BeginCombo("##first", l.toFirst.c_str())) {
      for (const auto& ch : dst->model()->inputs)
        if (ch.kind != ChannelKind::Playback && ImGui::Selectable(ch.hardwareLabel.c_str(), ch.hardwareLabel == l.toFirst)) {
          l.toFirst = ch.hardwareLabel;
          markLayoutDirty();
        }
      ImGui::EndCombo();
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Remove this cable")) {
      layouts_.links.erase(layouts_.links.begin() + static_cast<std::ptrdiff_t>(cableEditing_));
      markLayoutDirty();
    }
  }
  ImGui::EndPopup();
}

void Cabling::drawAddGear() {
  if (ImGui::Button("+  Other gear...")) {
    gearName_.fill('\0');
    gearOutput_ = 0;
    gearCount_ = 8;
    ImGui::OpenPopup("##addgear");
  }
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Gear Tormix can't talk to but that's cabled into a device (an ADAT preamp, a converter):\n"
                      "shown here with its cable, and on the strips it feeds");
  if (!ImGui::BeginPopup("##addgear")) return;
  caption("OTHER GEAR");
  if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
  ImGui::SetNextItemWidth(220);
  ImGui::InputTextWithHint("##gearname", "Its name, e.g. Ultragain", gearName_.data(), gearName_.size());
  static constexpr std::array<std::pair<const char*, int>, 4> kOuts{{{"ADAT out", 8}, {"S/PDIF out", 2}, {"AES out", 2}, {"Line out", 8}}};
  const auto& chosen = kOuts[static_cast<std::size_t>(gearOutput_)];
  ImGui::SetNextItemWidth(140);
  if (ImGui::BeginCombo("##gearout", chosen.first)) {
    for (int i = 0; i < static_cast<int>(kOuts.size()); ++i)
      if (ImGui::Selectable(kOuts[static_cast<std::size_t>(i)].first, i == gearOutput_)) {
        gearOutput_ = i;
        gearCount_ = kOuts[static_cast<std::size_t>(i)].second;
      }
    ImGui::EndCombo();
  }
  ImGui::SameLine();
  ImGui::SetNextItemWidth(90);
  ImGui::InputInt("##gearcount", &gearCount_);
  gearCount_ = std::clamp(gearCount_, 1, 64);
  ImGui::SameLine();
  ImGui::TextDisabled("outputs");
  const std::string name = gearName_.data();
  ImGui::BeginDisabled(name.empty());
  if (ImGui::Button("Add", ImVec2(120, 0))) {
    std::string id = platform::slug(name);
    for (int n = 2; std::ranges::contains(layouts_.gear, id, &surface::OtherGear::id); ++n) id += std::to_string(n);
    layouts_.gear.push_back({id, name, {{kOuts[static_cast<std::size_t>(gearOutput_)].first, gearCount_}}});
    markLayoutDirty();
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  ImGui::TextDisabled("Then drag a cable from it.");
  ImGui::EndPopup();
}

}  // namespace tormix::desktop
