#pragma once

#include "include/Typelist.h"
#include "src/Bus/Datasheet.h"
#include "src/Bus/Library.h"
#include "src/Bus/Router.h"
#include "src/Defs.h"
#include "src/Window/KeyEventListener.h"
#include "src/Window/Menu.h"
#include "src/Window/Window.h"
#include <algorithm>
#include <atomic>
#include <bitset>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>


namespace Bus {

// What the schematic draws: chips (one Datasheet each, from Library) placed on a sheet and wired together.
// The Lua file lists parts, nets and notes and merges SCHEMATIC_LAYOUT; Load() calls SCHEMATIC.build() and reads what it left:
//   parts  { id = "D5", type = "AND", title = "D5 AND", x =, y =, bx =, by = }   type = name of a datasheet (Library::Find);
//                                                          x,y = position now, bx,by = position written in the Lua file ("Reset moves");
//                                                          a part with no bx,by was not placed there: Load() parks it in a column to the right
//   nets   a map: net name -> { pins = { "D1.RD", "D2.OE", ... }, routes = { { from = "D1.RD", to = "D2.OE", dx = 150 }, ... } }
//            * the name is the wire id used by Set / Bind / Hit; every pin of a net carries the same signal
//            * a route is drawn from its `from` pin to its `to` pin (dx = distance of the vertical leg from `from`, optional)
//            * a pin that is in no route is drawn as a tag: a short stub with the net name next to it
//            * tagged = { "D1.RD", ... }: pins that are drawn as a tag even if a route ends there (the line goes on past the tip, the wire joins it, the name is at its end)
//   notes  { x =, y =, text = "..." }
// Routing and parking are done here, not in Lua: C++ knows the symbol sizes, and wires follow a chip that is dragged.
// Everything sits on a grid of kGrid (14) px, drawn as dots: chips are snapped to it, their pins are on its lines, and wires only run from dot to dot.
class Schematic : public Window::KeyEventListener, public Window::Window {
  struct Net;
  struct Node { size_t component, pin; };
  struct Tag { olc::vi2d pos; int32_t w; olc::vi2d tip; };                          // top-left of the name, its width, the tip of its pin
  struct Route { std::string from, to; float dx = 0; };
  using Port = Router::End;                                                         // free end of the stub, which way it points
  struct Anchor { olc::vi2d inner, outer; };                                        // a pin's lead: from the chip's edge to its tip
  struct Component { std::string id; olc::vi2d pos; const Datasheet* datasheet; std::vector<const Net*> tags; std::vector<char> wired; std::vector<int32_t> net; std::vector<int32_t> ext; int32_t rows[2] = { 0, 0 }; };   // wired: the pin is the end of a route (a tag on it is written on the wire); ext: cells the line of a name was lengthened by, to let a wire of another net pass in front of it; net: index in `nets` of the net of each pin, -1 none; rows: how many pin rows each side has

  struct Net   {
    std::string name, id;
    std::vector<std::string> pins, tags;                                          // all pins / the pins that are in no route
    std::vector<Route> routes;
    std::vector<olc::vi2d> dots; 
    std::vector<std::vector<olc::vi2d>> lines;
    olc::vi2d label; 
  };

  struct Note  { olc::vf2d pos; std::string text; olc::Pixel color; };

public:
  Schematic(PixelGameEngine* engine, std::string id): Window::Base(engine), Window::Window(engine, std::move(id)), ::Window::KeyEventListener(engine) {
    menu = std::make_unique<::Window::Menu>(
      engine,
      ::Window::MenuT::Init({
      { "Layout", {
        { "Print moved parts", [this](void*) { PrintLayout(false); return nullptr; } },
        { "Print all parts",   [this](void*) { PrintLayout(true);  return nullptr; } },
        { "Reset moves",       [this](void*) { ResetMoves();       return nullptr; } },
      } },
      { "View", {
        // { "Fit",        [this](void*) { Fit();                    return nullptr; } },
        { "Colour wires by level", [this](void*) { tintWires = !tintWires; return nullptr; } },
      } },
    }));
  }

  // ---------------------------------------------------------------- live signals
  void Bind(const std::string& net, std::function<bool()> fn) { signals[net] = std::move(fn); }

  // one bit of a register; active-low latches ("0 = requested") are shown as asserted when the bit is 0
  void BindBit(const std::string& net, std::function<uint8_t()> reg, int bit, bool activeLow = false) {
    signals[net] = [reg = std::move(reg), bit, activeLow] { const bool b = (reg() >> bit) & 1; return activeLow ? !b : b; };
  }

  // push the level of a wire from C++:  Set("INT7", true)  ->  the wire turns green, false -> red, Clear() -> back to plain teal.
  // Safe from any thread (the emulator thread can call it every clock); returns false if there is no wire with that id.
  // A wire with a level is drawn green (1) / red (0); hover or select it to see the 0 / 1 written next to it. Bind()/BindBit() are polled once per frame and win over a pushed level; Hit() shows a 1 on top of both.
  bool Set(const std::string& wire, bool level) { if (!ready) return false; auto it = states.find(wire); if (it == states.end()) return false; it->second.store(level ? 1 : 0); return true; }
  bool Clear(const std::string& wire) { if (!ready) return false; auto it = states.find(wire); if (it == states.end()) return false; it->second.store(kLevelUnset); return true; }

  // a bus: SetBus("A", 0x1234, 16) sets A0..A15, one bit each (bits that are no wire on the sheet are skipped)
  void SetBus(const std::string& prefix, uint32_t value, int bits) { for (int i = 0; i < bits; i++) Set(prefix + std::to_string(i), (value >> i) & 1); }

  // -1 = not set, 0 = low, 1 = high (what Set() stored; not the Bind() result)
  int State(const std::string& wire) const { if (!ready) return kLevelUnset; auto it = states.find(wire); return it == states.end() ? kLevelUnset : it->second.load(); }

  // one-clock pulses (IO8, KEYBOARD, ...) are far too short to see; Hit() keeps the wire lit for `frames` frames
  void Strobe(const std::string& net) { strobes.try_emplace(net).first->second.store(0); }   // UI thread, once, before the CPU runs
  void Hit(const std::string& net, int frames = 30) { auto it = strobes.find(net); if (it != strobes.end()) it->second.store(frames); }   // any thread (map is not modified)

  // ---------------------------------------------------------------- loading

  // Can run on another thread while the window is drawn: the scene is rebuilt with `scene` held, and Process() / Draw() leave it alone until it is done.
  // (This object's Lua is only used here. Set() / State() / Clear() never wait for it: `states` is filled by the first Load(), before `ready` is set, and not changed after.)
  bool Load(const std::string& root = "SCHEMATIC") {
    if (!lua.DoFile(GameEngine->lua.GetOr("SCHEMATIC", ""))) return false;
    if (lua.TypeOf(root) != "table") return false;

    std::lock_guard<std::mutex> guard(mutex);
    drag = -1; hoverPart = -1; hoverNet.clear(); selectedNet.clear();               // (they point into what is about to be replaced)
    chips.clear(); notes.clear(); nets.clear(); nodes.clear();

    // std::map<std::string, olc::vf2d> newBase;
    std::vector<std::pair<size_t, bool>> unplaced;                                // (part index, has no position at all)
    std::map<std::string, std::set<std::string>> newPins;

    for (size_t i = 1, n = lua.Length(root + ".parts"); i <= n; i++) {
      const std::string p = root + ".parts." + std::to_string(i);
      const std::string id = lua.GetOr(p + ".id", ""), type = lua.GetOr(p + ".type", "");
      const auto x = lua.Get<int32_t>(p + ".x"), y = lua.Get<int32_t>(p + ".y");

      const Datasheet* ds = Library::Find(type);
      if (!ds) { Warn("unknown part type \"" + type + "\""); continue; }

      Component chip; chip.id = id; chip.datasheet = ds;
      chip.tags.assign(ds->pins.size(), nullptr); chip.wired.assign(ds->pins.size(), 0); chip.net.assign(ds->pins.size(), -1); chip.ext.assign(ds->pins.size(), 0);
      for (const auto& pin : ds->pins) chip.rows[pin.side] = std::max(chip.rows[pin.side], pin.row + 1);

      if (x && y) chip.pos = Snap({ *x, *y });                                      // chips sit on the grid
      chips.push_back(std::move(chip));

      for (size_t k = 0; k < ds->pins.size(); k++) {
        if (ds->pins[k].name == "_") continue;
        nodes.emplace(id + "." + ds->pins[k].name, Node{ chips.size() - 1, k });
      }
    }

    // for (auto& c : chips) {
    // }

    // const size_t ci = chips.size();

    // float parkX = 200.f, parkY = 0.f;                                             // chips with no position: a column to the right of the placed ones
    // for (const auto& p : newParts) if (const auto b = newBase.find(p.id); b != newBase.end()) parkX = std::max(parkX, b->second.x + p.size.x + 200.f);
    // for (const auto& [i, noPos] : unplaced) {
    //   auto& p = newParts[i];
    //   newBase[p.id] = { parkX, parkY };
    //   if (noPos) p.pos = newBase[p.id];                                           // (a chip that is only in SCHEMATIC_LAYOUT keeps that position)
    //   parkY += p.size.y + 40.f;
    // }

    // "ID.PIN" -> (part, pin), the same key as a net uses (marks stripped)
    // std::map<std::string, std::pair<size_t, size_t>> newIndex;
    // for (size_t i = 0; i < newParts.size(); i++) for (size_t k = 0; k < newParts[i].pins.size(); k++)
    //   newIndex.emplace(newParts[i].id + "." + StripMarks(newParts[i].pins[k].name), std::make_pair(i, k));

    std::set<std::string> reported;                                               // each bad pin is reported once
    std::map<std::string, std::string> owner;                                     // pin key -> the net it is in (a pin is in one net)
    auto names = lua.Keys(root + ".nets");
    std::sort(names.begin(), names.end());                                        // Lua's table order is arbitrary, the drawing should not be
    for (const auto& name : names) {
      const std::string p = root + ".nets." + name;
      Net net; net.name = name; net.id = name;
      if (!net.id.empty() && net.id.front() == '/') net.id.erase(0, 1);

      const auto pinOf = [&](const std::string& ref) -> std::string {            // "D5.<A" -> "D5.A", added to the net once; "" if there is no such pin
        const auto dot = ref.find('.');
        const std::string key = dot == std::string::npos ? "" : ref.substr(0, dot) + "." + StripMarks(ref.substr(dot + 1));
        if (!nodes.count(key)) { if (reported.insert(name + " " + key).second) Warn("net " + name + ": no pin \"" + ref + "\""); return ""; }
        if (newPins[name].insert(key).second) {
          if (const auto o = owner.emplace(key, name); !o.second) Warn("pin " + key + " is in two nets: " + o.first->second + " and " + name);
          net.pins.push_back(key);
        }
        return key;
      };

      if (const auto pins = lua.Get<std::vector<std::string>>(p + ".pins")) for (const auto& ref : *pins) pinOf(ref);
      std::set<std::string> routed;
      for (size_t j = 1, m = lua.Length(p + ".routes"); j <= m; j++) {
        const std::string rp = p + ".routes." + std::to_string(j);
        Route r; r.from = pinOf(lua.GetOr(rp + ".from", "")); r.to = pinOf(lua.GetOr(rp + ".to", ""));
        if (r.from.empty() || r.to.empty() || r.from == r.to) continue;
        if (const auto dx = lua.Get<float>(rp + ".dx")) r.dx = *dx;
        routed.insert(r.from); routed.insert(r.to);
        net.routes.push_back(std::move(r));
      }
      std::set<std::string> named;                                                  // pins that carry the name of the net (tags()): written as a tag even if a route ends there (then the pin is a branch pin)
      if (const auto tagged = lua.Get<std::vector<std::string>>(p + ".tagged")) for (const auto& ref : *tagged) if (const auto key = pinOf(ref); !key.empty()) named.insert(key);
      for (const auto& key : net.pins) if (!routed.count(key) || named.count(key)) net.tags.push_back(key);
      nets.push_back(std::move(net));
    }

    for (size_t i = 1, n = lua.Length(root + ".notes"); i <= n; i++) {
      const std::string p = root + ".notes." + std::to_string(i);
      auto text = lua.GetOr(p + ".text", "");

      Note note; note.color = Color::DARK_GREY; note.pos = { lua.GetOr(p + ".x", 0.f), lua.GetOr(p + ".y", 0.f) };

      if (!text.empty() && text.front() == '?') text.erase(0, 1), note.color = Color::BLUE;
      if (!text.empty() && text.front() == '!') text.erase(0, 1), note.color = Color::RED;
      if (!text.empty() && text.front() == '^') text.erase(0, 1), note.color = Color::DARK_YELLOW;
      if (!text.empty() && text.front() == '*') text.erase(0, 1), note.color = Color::GREEN;

      note.text = text; notes.push_back(std::move(note));
    }

    netPins = std::move(newPins);
    // base = std::move(newBase); 
    for (const auto& n : nets) for (const auto& key : n.tags) { const auto& r = nodes.at(key); chips[r.component].tags[r.pin] = &n; }
    for (size_t i = 0; i < nets.size(); i++) for (const auto& key : nets[i].pins) { const auto& r = nodes.at(key); chips[r.component].net[r.pin] = (int32_t)i; }
    for (const auto& n : nets) for (const auto& r : n.routes) for (const auto* key : { &r.from, &r.to }) { const auto& at = nodes.at(*key); chips[at.component].wired[at.pin] = 1; }
    if (!ready) {                                                                   // Set() may be called from the emulator thread at any moment: the map is only changed before it can see it
      for (const auto& [wire, pins] : netPins) states.try_emplace(wire).first->second.store(kLevelUnset);
      ready = true;                                                                 // (a wire that first appears in a later Load() has no level to set)
    }
    // hoverNet.clear(); hoverPart = -1; drag = -1; if (!netPins.count(selectedNet)) selectedNet.clear();

    return Resolve(), true;
  }

  // ---------------------------------------------------------------- layout (what you paste into Lua)
  std::vector<std::string> LayoutLines(bool all) const {
    std::vector<std::string> out; int count = 0;
    for (const auto& p : chips) {
      const auto b = base.find(p.id);
      if (!all && b != base.end() && b->second == p.pos) continue;
      char buf[160]; const std::string key = IsIdent(p.id) ? p.id : "[\"" + p.id + "\"]";
      std::snprintf(buf, sizeof buf, "  %s = { x = %d, y = %d },", key.c_str(), p.pos.x, p.pos.y);
      out.push_back(buf); count++;
    }
    out.insert(out.begin(), "SCHEMATIC_LAYOUT = {");
    out.insert(out.begin(), std::string("-- paste into config.lua (pixels): ") + std::to_string(count) + (all ? " part(s)" : " moved part(s)"));
    out.push_back("}");
    return out;
  }

  void PrintLayout(bool all) {
    std::unique_lock<std::mutex> guard(mutex, std::try_to_lock);
    if (!guard.owns_lock()) return;                                                 // still loading
    for (const auto& l : LayoutLines(all)) std::puts(l.c_str());
    std::fflush(stdout);
  }

  void ResetMoves() {
    std::unique_lock<std::mutex> guard(mutex, std::try_to_lock);
    if (!guard.owns_lock()) return;
    for (auto& p : chips) if (auto b = base.find(p.id); b != base.end()) p.pos = b->second;
    Resolve();
  }

  // ---------------------------------------------------------------- view
  // the view is only panned (pixels): drag, two-finger scroll (wheel), Shift + wheel for sideways, H J K L
  bool IsMouseOver() const {
    const olc::vi2d mouse = GameEngine->GetMousePos(), pos = Origin(), area = Area();
    return !(mouse.x < pos.x || mouse.y < pos.y || mouse.x >= pos.x + area.x || mouse.y >= pos.y + area.y);
  }

  inline void Focus(bool state) override { ::Window::KeyEventListener::Focus(state); menu->Focus(false); }

  // ---------------------------------------------------------------- frame
  void Preprocess() override {
    if (IsMouseOver()) {
      const int wheelH = GameEngine->GetMouseWheelH(), wheel = GameEngine->GetMouseWheel();
      if (GameEngine->GetKey(olc::Key::SHIFT).bHeld) {                              // Shift + wheel: zoom out / in (some systems turn Shift + wheel into a sideways one, so take either)
        if (const int step = wheel ? wheel : wheelH) {
          const olc::vi2d mouse = GameEngine->GetMousePos(), under = ToWorld(mouse);   // the point of the sheet under the mouse stays under it
          nZoom = std::clamp(nZoom - (int)std::lround(step / 120.f * kZoomStep), kZoomMin, kZoomMax);
          offset = mouse - Origin() - ZoomOut(under);
        }
      } else {
        if (wheelH) offset.x -= wheelH / 120.f * kWheelPanStep;                     // swipe right = view moves right
        if (wheel)  offset.y += wheel / 120.f * kWheelPanStep;
      }
    }

    menu->Preprocess();
  }

  void Process() override {
    menu->Process();                                                              // (its callbacks take `scene` themselves)

    std::unique_lock<std::mutex> guard(mutex, std::try_to_lock);
    if (!guard.owns_lock()) return;                                               // Load() is building the scene on another thread

    values.clear();                                                               // sample every signal once per frame: pushed levels, then bound ones, then strobes
    for (auto& [name, st] : states) if (const int v = st.load(); v != kLevelUnset) values[name] = v;
    for (auto& [name, fn] : signals) values[name] = fn() ? 1 : 0;
    for (auto& [name, cnt] : strobes) { int v = cnt.load(); if (v > 0) { values[name] = 1; cnt.compare_exchange_strong(v, v - 1); } }

    const olc::vi2d mouse = GameEngine->GetMousePos();
    if (menu->bEnabled) { prevMouse = mouse; return; }                            // the menu owns the mouse

    const olc::vi2d world = ToWorld(mouse);

    if (drag >= 0) {                                                              // moving a part (keeps working outside the window)
      if (GameEngine->GetMouse(0).bHeld) {
        const olc::vi2d want = Snap(world - grab);
        if (want != chips[drag].pos) chips[drag].pos = want, Resolve(drag);
      } else drag = -1, Resolve();
    }

    if (IsMouseOver() && drag < 0) {

      // if (GameEngine->GetMouse(0).bHeld || GameEngine->GetMouse(2).bHeld) offset += mouse - prevMouse;

      // hoverNet.clear(); hoverPart = -1;
      // for (int i = (int)parts.size() - 1; i >= 0; i--) {                          // last drawn = on top
      //   const auto& p = parts[i];
      //   if (world.x >= p.pos.x && world.y >= p.pos.y && world.x < p.pos.x + p.size.x && world.y < p.pos.y + p.size.y) { hoverPart = i; break; }
      // }
      // if (hoverPart < 0) {
      //   float best = 5.f;                                                          // 5 pixels
      //   for (const auto& n : nets) for (const auto& l : n.lines) for (size_t i = 1; i < l.pts.size(); i++) {
      //     const float d = DistSeg(world, l.pts[i - 1], l.pts[i]);
      //     if (d < best) best = d, hoverNet = n.name;
      //   }
      // }

    //   if (GameEngine->GetMouse(0).bPressed) {
    //     if (hoverPart >= 0 && edit) drag = hoverPart, grab = world - parts[hoverPart].pos;
    //     else selectedNet = hoverNet;                                              // click empty space -> clear
    //   }
    } else if (drag < 0) {
      hoverNet.clear(); hoverPart = -1;
    }
    prevMouse = mouse;
  }

  // The scene is drawn 1:1 into an off-screen sprite (olc has no scissor, so this is what clips the symbols to the window),
  // then the sprite is blitted into the window.
  void Draw() override {
    std::unique_lock<std::mutex> guard(mutex, std::try_to_lock);
    if (!guard.owns_lock()) return;

    const olc::vi2d lo = absolute + vOffset, hi = absolute + size - olc::vi2d(1, 1);
    const olc::vi2d view = olc::vi2d(Area());
    const olc::vi2d scene(std::max(1, view.x), std::max(1, view.y - kStatusBarHeight));

    DrawGrid();

    for (const auto& chip : chips) {
      DrawSymbol(chip, Color::GREY);
    }

    for (const auto& note : notes) Text(ZoomOut(olc::vi2d(note.pos)) + offset, note.text, note.color);

    // nets: normal first, highlighted on top
    for (int pass = 0; pass < 2; pass++) for (const auto& n : nets) {
      const bool lit = n.name == hoverNet || n.name == selectedNet;
      if (lit != (pass == 1)) continue;
      // const olc::Pixel col = Color(&n);
      const olc::Pixel col = Color::GREY;

      for (const auto& l : n.lines) for (size_t i = 1; i < l.size(); i++) GameEngine->DrawLine(ZoomOut(l[i - 1]) + offset, ZoomOut(l[i]) + offset, col);
      for (const auto& d : n.dots) GameEngine->FillCircle(ZoomOut(d) + offset, std::max(1, ZoomOut(kDotRadius)), col);

      if (n.label.x || n.label.y) {
        const int w = ZoomOut((int)n.id.size() * vStep.x);
        Text(ZoomOut(n.label) + offset + olc::vi2d(-w / 2, -ZoomOut(10)), n.name, col);
      }
    }

    // for (const auto& n : nets) for (const auto& l : n.labels) GameEngine->DrawString(I(l.pos + offset), l.text, olc::Pixel(230, 220, 100));

    // the 0 / 1 is written only for the hovered or selected wire (that wire is drawn yellow / white, so the digit carries the level):
    // at both ends of a routed wire, at the pin of a tag
    // for (const auto& n : nets) {
    //   if (n.name != hoverNet && n.name != selectedNet) continue;
    //   const auto v = values.find(n.name);
    //   if (v == values.end()) continue;
    //   for (const auto& l : n.lines) {
    //     const auto& pts = l.pts; const size_t last = pts.size() - 1;
    //     DrawLevel(pts[0], pts[1].x - pts[0].x, v->second);
    //     if (!l.tag) DrawLevel(pts[last], pts[last - 1].x - pts[last].x, v->second);
    //   }
    // }

    // // status bar
    // const int rows = (int)((size.x - vOffset.x) / 8);
    // std::string line; olc::Pixel lineCol(200, 200, 200);
    // if (!hoverNet.empty() || !selectedNet.empty()) {
    //   const std::string& n = hoverNet.empty() ? selectedNet : hoverNet;
    //   const auto v = values.find(n);
    //   line = n + (v == values.end() ? "" : v->second ? " = 1" : " = 0") + "  |";
    //   if (auto it = netPins.find(n); it != netPins.end()) for (const auto& pin : it->second) line += " " + pin;
    // } else if (hoverPart >= 0 || drag >= 0) {
    //   const auto& p = chips[drag >= 0 ? drag : hoverPart]; char pos[48]; std::snprintf(pos, sizeof pos, "  (%g, %g)", p.pos.x, p.pos.y);
    //   // line = p.title + pos;
    // }
    // if ((int)line.size() > rows) line.resize(rows);
    // GameEngine->DrawString(olc::vi2d(lo.x + 2, hi.y - 9), line, lineCol);
    // if (edit) GameEngine->DrawString(olc::vi2d(hi.x - 8 * 4 - 4, lo.y + 2), "EDIT", olc::Pixel(220, 160, 60));

    menu->Draw();
  }

  void DrawSymbol(const Component& chip, olc::Pixel color = Color::GREY) {
    const auto view = [&](olc::vi2d world) { return ZoomOut(world) + offset; };    // a point of the sheet -> where it is on the screen (distances between a text and its point are zoomed too)
    const olc::vi2d size = SizeOf(chip);
    const olc::vi2d absolute = view(chip.pos), corner = view(chip.pos + size);      // the chip on the screen: top-left and bottom-right
    auto pos = absolute - olc::vi2d(0, ZoomOut(vStep.y));
 
    GameEngine->DrawRect(absolute, corner - absolute, color);
    Text(pos, chip.datasheet->name, Color::WHITE);

    const int32_t w = ZoomOut((int32_t)chip.datasheet->label.size() * vStep.x);
    Text(pos + olc::vi2d((corner.x - absolute.x - w) / 2, ZoomOut(vStep.y + 6)), chip.datasheet->label, Color::DARK_GREY);

    pos.x += ZoomOut((int32_t)(chip.datasheet->name.size() + 1) * vStep.x);
    Text(pos, "[" + chip.id + "]", Color::VERY_DARK_YELLOW);


    for (int32_t i = 0; i < chip.datasheet->pins.size(); ++i) {
      const auto& pin = chip.datasheet->pins[i];
      if (pin.name == "_") continue;

      const auto a = AnchorOf(chip, i);                                             // (on the sheet)
      const olc::vi2d inner = view(a.inner), outer = view(a.outer);
      const auto p = std::to_string(pin.pin);

      const int32_t y = inner.y - ZoomOut(3);
      const int32_t w = ZoomOut((int32_t)pin.name.size() * vStep.x);
      const int32_t tx = pin.side ? corner.x - w - ZoomOut(6) : absolute.x + ZoomOut(8);
      const int32_t px = pin.side ? corner.x + ZoomOut(4) : absolute.x - ZoomOut((int32_t)p.size() * vStep.x) - ZoomOut(2);

      Text(olc::vi2d(tx, y), pin.name, olc::DARK_GREY);
      if (pin.pin) Text(olc::vi2d(px, y - ZoomOut(7)), p, olc::VERY_DARK_GREY);
      if (pin.inverted) GameEngine->DrawLine(olc::vi2d(tx, y - ZoomOut(2)), olc::vi2d(tx + w - ZoomOut(2), y - ZoomOut(2)), olc::DARK_GREY);

      const olc::vi2d start = pin.side ? inner : outer;
      const olc::vi2d end   = pin.side ? outer : inner;
 
      if (!pin.state) GameEngine->DrawLine(start, end, color);
      const int32_t head = std::max(1, ZoomOut(kArrowHead));                        // the arrow head and the little circle of an inverted pin shrink with the sheet
      if (pin.inverted) GameEngine->DrawCircle(inner + olc::vi2d(pin.side ? -ZoomOut(1) : ZoomOut(1), 0), std::max(1, ZoomOut(kInvertRadius)), color);
      if (pin.state & Datasheet::State::INPUT)  GameEngine->DrawArrow(end, start, color, 0xFFFFFFFF, head);
      if (pin.state & Datasheet::State::OUTPUT) GameEngine->DrawArrow(start, end, color, 0xFFFFFFFF, head);


      if (const Net* n = chip.tags[i]) {
        const Tag t = TagAt(chip, i);                                               // (on the sheet)
        const int32_t tw = ZoomOut(t.w);
        const olc::vi2d tp(pin.side ? view(t.pos).x : view(t.pos + olc::vi2d(t.w, 0)).x - tw, y);   // the name starts / ends where its place on the sheet starts / ends
        const auto pulled = n->id == VCC || n->id == GND;
        const auto inverted = n->id.size() != n->name.size();

        Text(tp, n->id, Color(n));
        if (const int32_t cells = (chip.wired[i] ? kTagLineCells : 0) + chip.ext[i]; cells > 0)
          GameEngine->DrawLine(outer, view(a.outer + olc::vi2d((pin.side ? 1 : -1) * cells * kGrid, 0)), Color::GREY);   // the line goes on to the name (further when a wire of another net passes in front of it)
        if (!pulled && pin.inverted ^ inverted) GameEngine->DrawLine(olc::vi2d(tp.x, tp.y - ZoomOut(2)), olc::vi2d(tp.x + tw - ZoomOut(2), tp.y - ZoomOut(2)), Color(n));
      }
    }
  }

public:
  ::Window::StrokeAction Process(Int2Type<olc::Key::ESCAPE>) { return menu->Reset(), menu->Focus(false), nullptr; }
  ::Window::StrokeAction Process(Int2Type<olc::Key::EQUALS>) { nZoom = std::clamp(nZoom - kZoomStep, kZoomMin, kZoomMax); return nullptr; }
  ::Window::StrokeAction Process(Int2Type<olc::Key::MINUS>)  { nZoom = std::clamp(nZoom + kZoomStep, kZoomMin, kZoomMax); return nullptr; }
  ::Window::StrokeAction Process(Int2Type<olc::Key::SHIFT>, Int2Type<olc::Key::OEM_2>) { return menu->bEnabled = true, menu->Focus(true), nullptr; }
  ::Window::StrokeAction Process(Int2Type<olc::Key::CTRL>,  Int2Type<olc::Key::R>) { return GameEngine->Event(Int2Type<BUILD_SCHEMATIC>()), nullptr; }

  ::Window::StrokeAction Process(Int2Type<olc::Key::H>) { return menu->bEnabled ? nullptr : (offset.x += kKeyPanStep, nullptr); }
  ::Window::StrokeAction Process(Int2Type<olc::Key::L>) { return menu->bEnabled ? nullptr : (offset.x -= kKeyPanStep, nullptr); }
  ::Window::StrokeAction Process(Int2Type<olc::Key::K>) { return menu->bEnabled ? nullptr : (offset.y += kKeyPanStep, nullptr); }
  ::Window::StrokeAction Process(Int2Type<olc::Key::J>) { return menu->bEnabled ? nullptr : (offset.y -= kKeyPanStep, nullptr); }

  const ::Window::StrokeT<>& GetCommands() const override { return Schematic::commands; }

private:
  // ---------------------------------------------------------------- helpers
  olc::vi2d Area() const { return olc::vi2d(size - vOffset); }                    // drawable content area
  olc::vi2d Origin() const { return olc::vi2d(absolute + vOffset); }
  olc::vi2d ZoomOut(olc::vi2d v) const { return v * kZoomMin / nZoom; }           // a point / size of the sheet as it is drawn at the current zoom (100% = as it is)
  int32_t ZoomOut(int32_t v) const { return v * kZoomMin / nZoom; }               // the same for one number (a width, a distance)
  void Text(olc::vi2d pos, const std::string& text, olc::Pixel color) {           // text as big as the zoom: the font has one size, so when zoomed out it is drawn as a decal, a smaller one
    if (nZoom == kZoomMin) GameEngine->DrawString(pos, text, color);
    else GameEngine->DrawStringDecal(olc::vf2d(pos), text, color, olc::vf2d(1.f, 1.f) * (float)kZoomMin / (float)nZoom);
  }
  olc::vi2d ToScreen(olc::vi2d w) const { return Origin() + ZoomOut(w) + offset; }
  olc::vi2d ToWorld(olc::vi2d s) const { return (s - Origin() - offset) * nZoom / kZoomMin; }
  static olc::vi2d Snap(olc::vi2d w) { return olc::vi2d((int32_t)std::lround((float)w.x / kGrid) * kGrid, (int32_t)std::lround((float)w.y / kGrid) * kGrid); }   // to the nearest grid point

  // everything is on the grid: chips are put on it, and their size, the rows of their pins and the length of the leads are whole cells, so every tip is a grid point
  olc::vi2d SizeOf(const Component& c) const {                                      // the datasheet's size, rounded up to whole cells
    const olc::vi2d s(c.datasheet->GetSize());
    return olc::vi2d((s.x + kGrid - 1) / kGrid * kGrid, (s.y + kGrid - 1) / kGrid * kGrid);
  }

  Anchor AnchorOf(const Component& c, size_t i) const {                             // where pin i is. The pins of a side are in the middle of it, one on every grid line;
    const auto& pin = c.datasheet->pins[i];                                         // a pin with a name has a long lead (room for the name), one with only a wire a short one
    const olc::vi2d size = SizeOf(c);
    const int32_t line = std::max(0, (size.y / kGrid - 1 - c.rows[pin.side]) / 2) + pin.row + 1;
    const int32_t y = c.pos.y + line * kGrid, x = pin.side ? c.pos.x + size.x : c.pos.x, lead = c.tags[i] ? kLeadTag : kLeadWire;
    return { olc::vi2d(x, y), olc::vi2d(x + (pin.side ? lead : -lead), y) };
  }

  void DrawGrid() {                                                                 // a dot on every grid point: the points the wires run on
    const olc::vi2d from = Origin(), to = from + Area(), a = ToWorld(from), b = ToWorld(to);
    const int32_t cell = ZoomOut(kGrid), every = cell >= 6 ? 1 : cell >= 3 ? 2 : 4;   // zoomed far out the dots would be a fog: one in 2, one in 4
    const auto first = [&](int32_t v) { const int32_t i = (int32_t)std::floor((float)v / kGrid); return i - ((i % every) + every) % every; };
    for (int32_t gy = first(a.y); gy * kGrid <= b.y; gy += every) for (int32_t gx = first(a.x); gx * kGrid <= b.x; gx += every) {
      const olc::vi2d p = ZoomOut(olc::vi2d(gx * kGrid, gy * kGrid)) + offset;
      if (p.x >= from.x && p.y >= from.y && p.x < to.x && p.y < to.y) GameEngine->Draw(p, gridColor);
    }
  }
  static std::string StripMarks(std::string s) {                                  // "<A", "A>", ">A", "/A", "<A>" -> "A"
    const auto mark = [](char c) { return c == '<' || c == '>' || c == '/'; };
    while (!s.empty() && mark(s.front())) s.erase(0, 1);
    while (!s.empty() && mark(s.back())) s.pop_back();
    return s;
  }
  static bool IsIdent(const std::string& s) { if (s.empty() || std::isdigit((unsigned char)s[0])) return false; for (char c : s) if (!std::isalnum((unsigned char)c) && c != '_') return false; return true; }
  static void Warn(const std::string& s) { std::fprintf(stderr, "schematic: %s\n", s.c_str()); }
  // static olc::vi2d I(olc::vi2d v) { return olc::vi2d((int)std::lround(v.x), (int)std::lround(v.y)); }

  Tag TagAt(const Component& c, size_t i, int32_t ext = -1) const {                 // ext: cells the name was moved forward (-1: as it is now)
    const auto& pin = c.datasheet->pins[i];
    const Anchor an = AnchorOf(c, i);
    const int32_t w = (int32_t)c.tags[i]->id.size() * vStep.x;
    const int32_t off = ((c.wired[i] ? kTagLineCells : 0) + (ext < 0 ? c.ext[i] : ext)) * kGrid;   // a pin that is wired as well: its line goes on past the tip, with the name at the end
    return { olc::vi2d(pin.side ? an.outer.x + off + 4 : an.outer.x - off - 4 - w, an.inner.y - 3), w, an.outer };
  }

  Port PinAt(const std::string& key) const {
    const Node& r = nodes.at(key);
    const Component& c = chips[r.component];
    const bool right = c.datasheet->pins[r.pin].side == Datasheet::RIGHT, branch = c.tags[r.pin] && c.wired[r.pin];
    return { AnchorOf(c, r.pin).outer, right, branch ? kTagLineCells : 0 };         // the tip; a pin with a name and a wire: the wire joins its line (the router picks where)
  }

  // a route drawn without a search: { dx = .. } from Lua gives the leg, and it is what is left when the search finds nothing
  static std::vector<olc::vi2d> Manual(const Port& a, const Port& b, float dx) {
    const auto join = [](const Port& p) { return olc::vi2d(p.pos.x + (p.line ? (p.right ? kGrid : -kGrid) : 0), p.pos.y); };   // (a named pin: the first point of its line)
    const olc::vi2d from = join(a), to = join(b);
    std::vector<olc::vi2d> pts{ from };
    if (from.y != to.y) {
      const int32_t leg = Snap(olc::vi2d((int32_t)std::lround(dx != 0.f ? from.x + dx : (from.x + to.x) / 2.f), 0)).x;
      pts.push_back({ leg, from.y }); pts.push_back({ leg, to.y });
    }
    pts.push_back(to);
    pts.erase(std::unique(pts.begin(), pts.end()), pts.end());
    return pts;
  }

  // the grid points of a straight piece a-b with the ways the piece leaves each of them (1 left, 2 right, 4 up, 8 down)
  template <class F> static void Walk(olc::vi2d a, olc::vi2d b, F&& f) {
    const int sx = (b.x > a.x) - (b.x < a.x), sy = (b.y > a.y) - (b.y < a.y);
    const int fwd = sx > 0 ? 2 : sx < 0 ? 1 : sy < 0 ? 4 : 8, back = ((fwd & 5) << 1) | ((fwd & 10) >> 1);
    const int steps = std::max(std::abs(b.x - a.x), std::abs(b.y - a.y)) / kGrid;
    for (int k = 0; k <= steps; k++) f(olc::vi2d(a.x + sx * k * kGrid, a.y + sy * k * kGrid), (k > 0 ? back : 0) | (k < steps ? fwd : 0));
  }

  void Resolve(int moving = -1) {                                                   // moving = the chip being dragged: only its nets are routed again until it is dropped
    router.Reset();                                                                 // everything a wire has to keep clear of
    for (const auto& c : chips) {
      const int32_t title = (int32_t)(c.datasheet->name.size() + c.id.size() + 3) * vStep.x;   // "NAME [ID]" is drawn above the chip
      router.Block({ c.pos, c.pos + SizeOf(c) });                                   // the body
      router.Block({ c.pos - olc::vi2d(0, 16), c.pos + olc::vi2d(title, -4) }, false);   // the title (text: a wire may cross it if it must)
      for (size_t i = 0; i < c.datasheet->pins.size(); i++) {
        if (c.datasheet->pins[i].name == "_") continue;
        const Anchor an = AnchorOf(c, i);
        const bool branch = c.tags[i] && c.wired[i];
        router.Lead(an.outer, an.inner, branch ? kTagLineCells : 0, c.wired[i] ? c.net[i] : -1, c.tags[i] ? kNameRoom : 0, c.tags[i] ? (int32_t)c.tags[i]->id.size() * vStep.x : 0);   // a pin with a name and a wire: its line goes on, a wire of its net joins it somewhere on it
      }
    }
    router.Done();

    const auto touches = [&](const Net& n) {
      if (moving < 0) return true;
      for (const auto& key : n.pins) if ((int)nodes.at(key).component == moving) return true;
      return false;
    };
    if (moving >= 0) for (const auto& n : nets) if (!touches(n)) router.Place(n.lines);   // the others keep their wires

    for (size_t ni = 0; ni < nets.size(); ni++) {
      Net& n = nets[ni];
      if (!touches(n)) continue;
      n.dots.clear(); n.label = { 0, 0 };
      n.lines.assign(n.routes.size(), {});

      std::vector<std::pair<Port, Port>> ends;
      for (const auto& r : n.routes) ends.push_back({ PinAt(r.from), PinAt(r.to) });

      // each route is searched with the others of its net in place, so it may join them (only those it is connected to through a shared pin: two separate
      // wires that carry the same name, like A6 at two chips, are not drawn as one); the second round lets the first routes see the later ones
      std::vector<size_t> group(n.routes.size());
      for (size_t i = 0; i < group.size(); i++) group[i] = i;
      const auto root = [&](size_t i) { while (group[i] != i) i = group[i]; return i; };
      std::map<std::string, size_t> pinRoute;
      for (size_t i = 0; i < n.routes.size(); i++) for (const auto* key : { &n.routes[i].from, &n.routes[i].to }) {
        const auto [at, fresh] = pinRoute.emplace(*key, i);
        if (!fresh) group[root(i)] = root(at->second);
      }
      std::vector<Router::Wall> mine;
      for (int round = 0; round < (n.routes.size() > 1 ? 2 : 1); round++) for (size_t i = 0; i < n.routes.size(); i++) {
        const auto& [a, b] = ends[i];
        if (n.routes[i].dx != 0.f) { n.lines[i] = Manual(a, b, n.routes[i].dx); continue; }
        mine.clear();
        for (size_t j = 0; j < n.lines.size(); j++) if (j != i && root(j) == root(i)) for (size_t k = 1; k < n.lines[j].size(); k++) mine.push_back({ n.lines[j][k - 1], n.lines[j][k] });
        if (auto pts = router.Find(a, b, (int)ni, mine); !pts.empty()) n.lines[i] = std::move(pts);
        else if (n.lines[i].empty()) n.lines[i] = Manual(a, b, 0.f);
      }
      router.Place(n.lines);                                                        // the net is final: the next nets keep clear of it

      int best = 0;                                                                 // the name goes above the longest horizontal piece of the net
      for (const auto& l : n.lines) for (size_t i = 1; i < l.size(); i++)
        if (const int len = std::abs(l[i].x - l[i - 1].x); l[i].y == l[i - 1].y && len > best)
          best = len, n.label = { (l[i].x + l[i - 1].x) / 2, l[i].y };
      bool written = false;                                                         // the name is written at a pin of the net already (a branch pin)
      for (const auto& e : ends) written = written || e.first.line || e.second.line;
      if (n.name.front() == '_' || written || best < (int)n.id.size() * vStep.x + 16) n.label = { 0, 0 };   // auto name, or written at a pin, or too short for the text

      struct Join { olc::vi2d at; const Port* port; };                              // where each end of each route really is: a wire joins the line of a named pin wherever the router found best
      std::vector<Join> joins;
      for (size_t i = 0; i < n.lines.size(); i++) {
        joins.push_back({ n.lines[i].front(), &ends[i].first });
        joins.push_back({ n.lines[i].back(),  &ends[i].second });
      }
      for (const auto& j : joins) if (j.port->line && std::find(n.dots.begin(), n.dots.end(), j.at) == n.dots.end()) n.dots.push_back(j.at);
      if (n.lines.size() < 2) continue;                                             // one route cannot branch

      std::map<std::pair<int32_t, int32_t>, int> meet;                              // every grid point of the net's wires with the ways they leave it: the wires, and the pins (a pin is an arm of a junction too)
      for (const auto& l : n.lines) for (size_t k = 1; k < l.size(); k++) Walk(l[k - 1], l[k], [&](olc::vi2d p, int ways) { meet[{ p.x, p.y }] |= ways; });
      for (const auto& j : joins) meet[{ j.at.x, j.at.y }] |= j.port->line ? 3 : j.port->right ? 1 : 2;   // (the line of a named pin runs through the point where a wire joins it)
      for (const auto& [at, ways] : meet) {                                         // 3 or more arms: a junction
        const olc::vi2d p(at.first, at.second);
        if (std::bitset<4>(ways).count() >= 3 && std::find(n.dots.begin(), n.dots.end(), p) == n.dots.end()) n.dots.push_back(p);
      }
    }
    PlaceNames();
  }

  void PlaceNames() {                                                               // a wire of another net crosses in front of a name: the line goes on and the name moves forward, past the wire
    std::map<int32_t, std::vector<std::pair<int32_t, int32_t>>> up;                 // the vertical pieces of all wires, by x
    for (const auto& n : nets) for (const auto& l : n.lines) for (size_t k = 1; k < l.size(); k++)
      if (l[k].x == l[k - 1].x && l[k].y != l[k - 1].y) up[l[k].x].push_back({ std::min(l[k].y, l[k - 1].y), std::max(l[k].y, l[k - 1].y) });
    for (auto& c : chips) for (size_t i = 0; i < c.datasheet->pins.size(); i++) {
      c.ext[i] = 0;
      if (!c.tags[i] || c.datasheet->pins[i].name == "_") continue;
      const Anchor an = AnchorOf(c, i);
      const int32_t out = c.datasheet->pins[i].side ? 1 : -1, base = (c.wired[i] ? kTagLineCells : 0);
      for (int32_t k = router.Room(an.outer); k >= 1 && !c.ext[i]; k--) {                // (only where the router let a wire cross)
        const auto at = up.find(an.outer.x + out * (base + k) * kGrid);
        if (at != up.end()) for (const auto& [y0, y1] : at->second) if (y0 < an.outer.y && an.outer.y < y1) { c.ext[i] = k + 1; break; }
      }
    }
  }

  olc::Pixel Color(const Net* net) const {
    if (net->name == VCC) return Color::RED;
    if (net->name == GND) return Color::BLUE;
    // if (net->name == hoverNet) return olc::YELLOW;
    // if (tintWires) if (auto it = values.find(net->name); it != values.end()) return LevelColor(it->second);   // 1 = green, 0 = red
    // return olc::Pixel(60, 150, 140);                                              // no level (never Set / Bound): plain teal
    if (net->name.empty() || net->name.front() == '_') return Color::GREY;

    return Color::YELLOW;
  }

private:
  inline static const char* VCC = "Vcc";
  inline static const char* GND = "GND";

  const olc::vi2d vStep = olc::vi2d(8, 14);

  static constexpr float   kKeyPanStep = 48.f;                      // H J K L: pixels the view moves per key press
  static constexpr float   kWheelPanStep = 30.f;                    // pixels the view moves per notch of the mouse wheel
  static constexpr int32_t kGrid = Router::kGrid;                   // px between two grid points: the dots, and where chips, pins and wires are
  static constexpr int32_t kLeadWire = kGrid;                       // the lead of a pin that only has a wire: one cell
  static constexpr int32_t kLeadTag = 3 * kGrid;                    // the lead of a pin with a name (a tag): three cells, the name is written at its tip
  static constexpr int32_t kNameRoom = 4;                           // past the end of the line of a name: this many cells where a wire of another net may cross it (the name then moves forward, past the wire)
  static constexpr int32_t kTagLineCells = 3;                       // a pin with a name and a wire: its line goes on this many cells past the tip, the name is at its end, and the wire may join it anywhere on it (the router picks the point that makes the straightest wire)
  static constexpr int32_t kArrowHead = 7, kInvertRadius = 3, kDotRadius = 2;   // pixels at 100%: the head of a pin's arrow (the default of DrawArrow), the circle of an inverted pin, a junction dot
  static constexpr int32_t kLevelUnset = -1;                        // a wire that has no level pushed with Set()
  static constexpr int32_t kStatusBarHeight = 12;                   // bottom 12 px belong to the status bar
  static constexpr int32_t kZoomMin = 100, kZoomMax = 500, kZoomStep = 20;   // nZoom limits in percent (100 = 1:1, 500 = the sheet drawn five times smaller) / change per notch of the wheel
  const olc::vi2d vOffset = olc::vi2d(2, 14);
  const olc::Pixel gridColor = olc::Pixel(46, 52, 66);                            // the dots of the grid

  LuaScript lua;
  std::mutex mutex;                                                               // the only lock: chips, nets, notes, nodes, the router and what points into them (held by Load(), Process(), Draw() and the menu actions)
  std::atomic<bool> ready = false;                                                // `states` is filled

  std::vector<Net>  nets;
  std::vector<Component> chips;
  Router router;
  std::vector<Note> notes;

  std::map<std::string, std::set<std::string>> netPins;
  std::map<std::string, olc::vi2d> base;                                          // positions as written in SCHEMATIC.layout
  std::unordered_map<std::string, Node> nodes;

  std::unordered_map<std::string, std::function<bool()>> signals;
  std::unordered_map<std::string, std::atomic<int>> strobes;
  std::unordered_map<std::string, std::atomic<int>> states;                       // one per wire id, created in Load() and never modified after, so Set() is thread safe
  std::unordered_map<std::string, int> values;                                    // sampled once per frame in Process()

  // std::unique_ptr<olc::Sprite> layer;                                             // the scene, drawn off-screen so that it is clipped to the window
  olc::vi2d offset = { 40, 40 }, prevMouse = { 0, 0 }, grab = { 0, 0 };   // where the scene is scrolled to, in pixels
  int nZoom = kZoomMin;                                                           // zoom out, in percent: kZoomMin .. kZoomMax (Shift + wheel)
  bool edit = true, tintWires = true; int drag = -1;
  std::string hoverNet, selectedNet; int hoverPart = -1;

  static const ::Window::StrokeT<> commands;
};

inline const Window::StrokeT<> Schematic::commands = ::Window::StrokeT<>::Init({
  { Int2Type<olc::Key::H>(),      [](void* self, auto... keys) { return Self<Schematic>(self)->Process(keys...); } },
  { Int2Type<olc::Key::J>(),      [](void* self, auto... keys) { return Self<Schematic>(self)->Process(keys...); } },
  { Int2Type<olc::Key::K>(),      [](void* self, auto... keys) { return Self<Schematic>(self)->Process(keys...); } },
  { Int2Type<olc::Key::L>(),      [](void* self, auto... keys) { return Self<Schematic>(self)->Process(keys...); } },
  { Int2Type<olc::Key::ESCAPE>(), [](void* self, auto... keys) { return Self<Schematic>(self)->Process(keys...); } },
  { Int2Type<olc::Key::EQUALS>(), [](void* self, auto... keys) { return Self<Schematic>(self)->Process(keys...); } },
  { Int2Type<olc::Key::MINUS>(),  [](void* self, auto... keys) { return Self<Schematic>(self)->Process(keys...); } },
  { Int2Type<olc::Key::SHIFT>(), {
    { Int2Type<olc::Key::OEM_2>(), [](void* self, auto... keys) { return Self<Schematic>(self)->Process(keys...); } },
  }},
  { Int2Type<olc::Key::CTRL>(), {
    { Int2Type<olc::Key::R>(), [](void* self, auto... keys) { return Self<Schematic>(self)->Process(keys...); } },
  }}
});

};