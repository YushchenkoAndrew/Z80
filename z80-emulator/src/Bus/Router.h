#pragma once

#include "src/Defs.h"
#include <algorithm>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <queue>
#include <vector>

namespace Bus {

// Orthogonal wire router for the schematic: A* over a sparse grid.
//
//   * The grid lines come from the things on the sheet: every pin tip (its row, and a few columns out from it),
//     and a few lanes around every chip, its title and every tag name. So wires run where a person would draw them,
//     not on a pixel grid, and the search stays small.
//   * Hard rules: a wire never touches a chip, a title, a tag name or the lead of a pin that is not its own end,
//     never runs along another net's wire and never ends on / touches one (that would look like a connection).
//   * Soft rules (the costs): short, few bends, few crossings, leave and enter pins horizontally, and a wire of the net
//     that is already drawn may be shared (a trunk), which is what makes the dots appear.
//
//   Reset();  Solid(..) / Lead(..) for everything on the sheet;  Done();
//   then for every net:  Find(a, b, mine) for each route, and Place(lines) when the net is final.
class Router {
public:
  using P = olc::vi2d;
  struct Rect { P a, b; };                                                          // corners, both included
  struct Wall { P a, b; };                                                          // a straight piece of wire; for a lead `a` is its tip
  struct End  { P pos; bool right; bool branch = false; int32_t span = 0; };        // the free end (tip) of a pin and which way its lead points.
                                                                                    // branch: the pin's line goes on past the tip (a name is written at its end) and a wire joins that line from above or below, not along it;
                                                                                    //         pos is the nearest point it may join, and it may join anywhere from there to `span` px further out: the search picks the best

  void Reset() { solids.clear(); leads.clear(); runs.clear(); walls.clear(); branches.clear(); xs.clear(); ys.clear(); }

  // a chip, a title, a tag name: nothing may touch it. `lanes` grid lines run round it: the first `pad` px away, then one every `step` px
  // (x and y apart: above and below a chip the lanes are a text row apart, beside it they are close).
  // `keep` = a margin of its own that no wire may enter, whatever grid line it follows (the lanes of other chips run right across the sheet,
  // so without it a wire can run a pixel or two from a chip): it must be smaller than `pad`, a wire is allowed on the lane itself
  void Solid(const Rect& r, const P& pad, int lanes, const P& step, const P& keep = P(0, 0)) {
    solids.push_back({ r, { r.a - keep, r.b + keep } });
    for (int k = 0; k < lanes; k++) {
      const P d = pad + step * k;
      xs.push_back(r.a.x - d.x); xs.push_back(r.b.x + d.x); ys.push_back(r.a.y - d.y); ys.push_back(r.b.y + d.y);
    }
  }
  void Solid(const Rect& r, int32_t pad, int lanes) { Solid(r, P(pad, pad), lanes, P(kStep, kStep)); }

  // the lead of a pin (tip = its free end): its row, and columns out from the tip, are grid lines.
  // `run` px past the tip are kept straight: no wire turns there, and a wire of another net does not come near them
  // (a bend or a vertical a pixel or two from a tip looks like a part of the pin, or like a connection to it)
  void Lead(const P& tip, const P& inner, int32_t run = kClear) {
    leads.push_back({ tip, inner });
    const int32_t out = tip.x > inner.x ? 1 : -1;
    ys.push_back(tip.y); xs.push_back(tip.x);
    for (int k = 0; k < kColumns; k++) xs.push_back(tip.x + out * (kLeg + k * kStep));
    Run(tip, out > 0, run);
  }

  // a wire leaving this tip must go straight on for `len` px (room for a name written above it)
  void Run(const P& tip, bool right, int32_t len) {
    const int32_t out = right ? 1 : -1;
    runs.push_back({ tip, P(tip.x + out * len, tip.y) });
    xs.push_back(tip.x + out * (len + 1));                                          // and there is a grid line where it may first turn
  }

  // the line of a pin that goes on past its tip, with a name at its end. Nothing may touch it, except that a wire of the pin's own net may join it
  // from the side anywhere from `from` to `to` px out from the tip (see End::branch)
  void Branch(const P& tip, bool right, int32_t from, int32_t to) {
    const int32_t out = right ? 1 : -1;
    const P a(tip.x + out * from, tip.y), b(tip.x + out * to, tip.y);
    branches.push_back({ Norm(P(tip.x + out, tip.y - 7), P(b.x, tip.y + 7)), a, std::min(a.x, b.x), std::max(a.x, b.x), tip.y });
    for (int32_t d = from; d <= to; d += kStep) xs.push_back(tip.x + out * d);        // columns to come down on
  }

  void Done() {
    for (auto* v : { &xs, &ys }) { std::sort(v->begin(), v->end()); v->erase(std::unique(v->begin(), v->end()), v->end()); }
  }

  void Place(const std::vector<std::vector<P>>& lines) {                            // a net is final: the next ones keep clear of it
    for (const auto& l : lines) for (size_t i = 1; i < l.size(); i++) walls.push_back({ l[i - 1], l[i] });
  }

  // the path from a to b (empty if there is none); `mine` = the pieces already drawn of the same net, which may be shared
  std::vector<P> Find(const End& a, const End& b, const std::vector<Wall>& mine) const {
    // look near first, further only if it has to be; the margins (strict) are given up only when there is no way without
    for (const auto& [reach, strict] : { std::pair{ 96, true }, { 320, true }, { 320, false }, { 1200, true }, { 1200, false } })
      if (auto p = Search(a, b, mine, reach, strict); !p.empty()) return p;
    return {};
  }

private:
  static constexpr int32_t kStep = 8, kLeg = 16, kColumns = 4;                      // lane spacing / first column out from a tip / how many
  static constexpr int32_t kSlot = 6, kSlots = 8;                                   // spare columns round the middle of a gap (a bus needs one each)
  static constexpr int32_t kPx = 4, kReuse = 2, kBend = 64, kTip = 200, kCross = 120;   // costs, in quarter pixels
  static constexpr int32_t kApart = 5;                                              // two nets side by side keep at least this far apart
  static constexpr int32_t kClear = 13;                                             // how far past a tip a wire stays straight / how near to the tip of a pin that is not its own a wire may come: a text row (14) less one
  static constexpr int32_t kUnknown = -2, kBlocked = -1;
  static constexpr int kBudget = 40000;                                             // states one search may look at: a route that cannot be made (chips on top of each other) must not hang the window

  struct Seg { int32_t x0, y0, x1, y1; };                                           // a horizontal or vertical piece, corners ordered
  static Seg Norm(const P& p, const P& q) { return { std::min(p.x, q.x), std::min(p.y, q.y), std::max(p.x, q.x), std::max(p.y, q.y) }; }
  static bool Hit(const Seg& e, const Seg& s) { return e.x1 >= s.x0 && e.x0 <= s.x1 && e.y1 >= s.y0 && e.y0 <= s.y1; }   // for two such pieces: do they share a point?

  struct Field {                                                                    // what is near one search
    struct Lead { Seg s, zone; P tip; };                                            // zone: the few pixels past the tip
    struct Branch { Seg band; P from; int32_t x0, x1, y; };                         // band: the line and a few px round it; from: the nearest point a wire may join; x0..x1: where it may join
    std::vector<Seg> solid, other, own, run; std::vector<Lead> lead; std::vector<Branch> branch; P a, b; bool strict = true;

    // what a wire piece p-q costs, or kBlocked
    int32_t Piece(const P& p, const P& q) const {
      const Seg e = Norm(p, q);
      for (const auto& r : solid) if (Hit(e, r)) return kBlocked;
      const int32_t len = e.x1 - e.x0 + e.y1 - e.y0;
      int32_t cost = len * kPx, shared = 0;
      for (const auto& t : branch) if (Hit(e, t.band)) {                          // the line of a named pin: only a wire of its own, from the side, at one of the points where it may join
        const bool vertical = e.x0 == e.x1 && e.x0 >= t.x0 && e.x0 <= t.x1;
        if (!(vertical && ((t.from == a && p.y == t.y) || (t.from == b && q.y == t.y)))) return kBlocked;
      }
      for (const auto& l : lead) {
        const bool mine = l.tip == a || l.tip == b;
        if (Hit(e, l.s)) {
          const bool single = std::max(e.x0, l.s.x0) == std::min(e.x1, l.s.x1) && std::max(e.y0, l.s.y0) == std::min(e.y1, l.s.y1);
          if (mine && single && P(std::max(e.x0, l.s.x0), std::max(e.y0, l.s.y0)) == l.tip) continue;   // out of / into its own pin
          return kBlocked;
        }
        if (!mine && strict && Hit(e, l.zone)) return kBlocked;                               // close to the tip of another pin: it would look connected to it
      }
      if (strict) for (const auto& w : other) {                                     // beside another net's wire, a few px away: it would look like one thick wire
        if (e.y0 == e.y1 && w.y0 == w.y1 && e.y0 != w.y0 && std::abs(e.y0 - w.y0) < kApart && std::min(e.x1, w.x1) > std::max(e.x0, w.x0)) return kBlocked;
        if (e.x0 == e.x1 && w.x0 == w.x1 && e.x0 != w.x0 && std::abs(e.x0 - w.x0) < kApart && std::min(e.y1, w.y1) > std::max(e.y0, w.y0)) return kBlocked;
      }
      for (const auto& w : other) {
        if (!Hit(e, w)) continue;
        const int32_t x0 = std::max(e.x0, w.x0), x1 = std::min(e.x1, w.x1), y0 = std::max(e.y0, w.y0), y1 = std::min(e.y1, w.y1);
        if (x0 != x1 || y0 != y1) return kBlocked;                                  // along another net's wire
        const P at(x0, y0);
        if (at == a || at == b) continue;                                           // (a pin that is in two nets)
        if ((at.x == w.x0 && at.y == w.y0) || (at.x == w.x1 && at.y == w.y1)) return kBlocked;   // touches the end of one
        if (at != p) cost += kCross;                                                // a crossing (one at p was paid for by the piece before)
      }
      for (const auto& w : own) if (Hit(e, w)) shared += std::min(e.x1, w.x1) - std::max(e.x0, w.x0) + std::min(e.y1, w.y1) - std::max(e.y0, w.y0);
      return cost - std::min(shared, len) * (kPx - kReuse);
    }

    bool Free(const P& p) const {                                                   // may a wire turn here?
      const Seg e = Norm(p, p);
      for (const auto& r : solid) if (Hit(e, r)) return false;
      for (const auto& l : lead)  if (Hit(e, l.s)) return false;
      for (const auto& t : branch) if (Hit(e, t.band)) return false;
      for (const auto& w : other) if (Hit(e, w)) return false;
      if (strict) for (const auto& r : run) if (Hit(e, r)) return false;            // too near a tip to turn
      return true;
    }
  };

  std::vector<P> Search(const End& a, const End& b, const std::vector<Wall>& mine, int32_t reach, bool strict) const {
    const P lo(std::min(a.pos.x, b.pos.x) - reach, std::min(a.pos.y, b.pos.y) - reach);
    const P hi(std::max(a.pos.x, b.pos.x) + reach, std::max(a.pos.y, b.pos.y) + reach);
    const bool facing = a.right != b.right && (a.right ? a.pos.x <= b.pos.x : b.pos.x <= a.pos.x);
    const int32_t mid = (a.pos.x + b.pos.x) / 2;

    const auto slice = [](const std::vector<int32_t>& v, int32_t from, int32_t to) { return std::vector<int32_t>(std::lower_bound(v.begin(), v.end(), from), std::upper_bound(v.begin(), v.end(), to)); };
    std::vector<int32_t> X = slice(xs, lo.x, hi.x), Y = slice(ys, lo.y, hi.y);
    if (facing) for (int k = -kSlots; k <= kSlots; k++) X.push_back(mid + k * kSlot);
    const auto drop = [](std::vector<int32_t>& v, int32_t p, int32_t q) {          // a grid line a few px from an end would only make a small jog
      v.erase(std::remove_if(v.begin(), v.end(), [&](int32_t t) { return (t != p && std::abs(t - p) < kStep) || (t != q && std::abs(t - q) < kStep); }), v.end());
    };
    drop(X, a.pos.x, b.pos.x); drop(Y, a.pos.y, b.pos.y);
    X.push_back(a.pos.x); X.push_back(b.pos.x); Y.push_back(a.pos.y); Y.push_back(b.pos.y);
    for (const End* e : { &a, &b }) if (e->branch) { Y.push_back(e->pos.y - kClear - 1); Y.push_back(e->pos.y + kClear + 1); }   // a wire joins a branch point from above or below, straight for a text row
    for (auto* v : { &X, &Y }) { std::sort(v->begin(), v->end()); v->erase(std::unique(v->begin(), v->end()), v->end()); }

    Field f; f.a = a.pos; f.b = b.pos; f.strict = strict;
    const auto near = [&](const P& p, const P& q) { return std::max(p.x, q.x) >= lo.x && std::min(p.x, q.x) <= hi.x && std::max(p.y, q.y) >= lo.y && std::min(p.y, q.y) <= hi.y; };
    for (const auto& r : solids) if (near(r.wide.a, r.wide.b)) f.solid.push_back(strict ? Norm(r.wide.a, r.wide.b) : Norm(r.core.a, r.core.b));
    for (const auto& w : leads) if (near(w.a, w.b)) {
      const bool right = w.a.x > w.b.x;                                             // the lead points right: its tip is the right end
      f.lead.push_back({ Norm(w.a, w.b), { right ? w.a.x : w.a.x - kClear, w.a.y, right ? w.a.x + kClear : w.a.x, w.a.y }, w.a });
    }
    for (const auto& w : runs)  if (near(w.a, w.b)) f.run.push_back(Norm(w.a, w.b));
    for (const End* e : { &a, &b }) if (e->branch) {                                // no turning within a text row above or below the places where a wire may join
      const int32_t far = e->pos.x + (e->right ? e->span : -e->span);
      f.run.push_back({ std::min(e->pos.x, far), e->pos.y - kClear, std::max(e->pos.x, far), e->pos.y + kClear });
    }
    for (const auto& t : branches) if (near(P(t.band.x0, t.band.y0), P(t.band.x1, t.band.y1))) f.branch.push_back(t);
    for (const auto& w : walls) if (near(w.a, w.b)) f.other.push_back(Norm(w.a, w.b));
    for (const auto& w : mine)  if (near(w.a, w.b)) f.own.push_back(Norm(w.a, w.b));

    const int nx = (int)X.size(), ny = (int)Y.size(), nodes = nx * ny;
    const auto index = [](int32_t v, const std::vector<int32_t>& L) { return (int)(std::lower_bound(L.begin(), L.end(), v) - L.begin()); };
    const auto columns = [&](const End& e) {                                        // the columns of an end where a wire may start / arrive: one, or along the line of a branch pin
      const int32_t far = e.pos.x + (e.branch ? (e.right ? e.span : -e.span) : 0);
      return std::pair{ index(std::min(e.pos.x, far), X), index(std::max(e.pos.x, far), X) };
    };
    const std::pair<int, int> sc = columns(a), gc = columns(b);                     // (plain variables: a lambda may not capture a structured binding before C++20)
    const int sx0 = sc.first, sx1 = sc.second, gx0 = gc.first, gx1 = gc.second;
    const int sy = index(a.pos.y, Y), gy = index(b.pos.y, Y);
    const auto isStart = [&](int ix, int iy) { return iy == sy && ix >= sx0 && ix <= sx1; };
    const auto isGoal  = [&](int ix, int iy) { return iy == gy && ix >= gx0 && ix <= gx1; };

    // a state = (node, the way the wire is heading): 0 left, 1 right, 2 up, 3 down
    static constexpr int dx[4] = { -1, 1, 0, 0 }, dy[4] = { 0, 0, -1, 1 };
    const int heading = a.right ? 1 : 0, natural = b.right ? 0 : 1;                 // out of a / into b the way a lead is drawn
    std::vector<int32_t> g(nodes * 4, INT_MAX), prev(nodes * 4, -1), piece(nodes * 4, kUnknown);
    std::vector<int8_t> turn(nodes, -1);

    const int32_t perPx = f.own.empty() ? kPx : kReuse;                             // the least a pixel can cost: with no wire of its own net near, all of them cost the full price
    const auto h = [&](int ix, int iy) { return perPx * (std::max({ 0, X[gx0] - X[ix], X[ix] - X[gx1] }) + std::abs(Y[iy] - Y[gy])); };
    struct Entry { int32_t f, h, state; bool operator>(const Entry& o) const { return f != o.f ? f > o.f : h > o.h; } };   // equal cost: the one nearer the goal first
    std::priority_queue<Entry, std::vector<Entry>, std::greater<>> open;
    for (int ix = sx0; ix <= sx1; ix++) {                                           // every point where a branch pin may be joined is a start (and costs nothing: the line is there anyway)
      const int start = (sy * nx + ix) * 4 + heading;
      g[start] = 0; open.push({ h(ix, sy), h(ix, sy), start });
    }

    for (int looked = 0; !open.empty() && looked < kBudget; looked++) {
      const auto [fcost, hcost, s] = open.top(); open.pop();
      const int d = s & 3, node = s >> 2, ix = node % nx, iy = node / nx;
      if (fcost - hcost > g[s]) continue;                                           // an old entry

      if (isGoal(ix, iy)) {                                                         // there: walk back, keep only the corners
        std::vector<P> path;
        for (int t = s; t >= 0; t = prev[t]) { const int m = t >> 2; path.push_back(P(X[m % nx], Y[m / nx])); }
        std::reverse(path.begin(), path.end());
        std::vector<P> out;
        for (const P& p : path) {
          while (out.size() >= 2 && ((out[out.size() - 2].x == out.back().x && out.back().x == p.x) || (out[out.size() - 2].y == out.back().y && out.back().y == p.y))) out.pop_back();
          out.push_back(p);
        }
        return out;
      }

      const bool atStart = isStart(ix, iy);
      for (int nd = 0; nd < 4; nd++) {
        if (nd == (d ^ 1)) continue;                                                // no U-turns
        const int jx = ix + dx[nd], jy = iy + dy[nd];
        if (jx < 0 || jy < 0 || jx >= nx || jy >= ny) continue;

        if (nd != d && !atStart) {                                                  // a corner needs a free point
          int8_t& t = turn[node];
          if (t < 0) t = f.Free(P(X[ix], Y[iy])) ? 1 : 0;
          if (!t) continue;
        }
        int32_t& p = piece[node * 4 + nd];
        if (p == kUnknown) p = f.Piece(P(X[ix], Y[iy]), P(X[jx], Y[jy]));
        if (p == kBlocked) continue;

        int32_t c = p;
        if (nd != d) {
          if (!(atStart && a.branch)) c += kBend;
          if (nd >= 2 && facing) c += std::abs(X[ix] - mid) / 2;                    // of the possible legs, the one nearest the middle
          if (atStart && !a.branch) c += kTip;                                      // a wire should leave its pin sideways, not up or down (from a branch point it leaves up or down)
        }
        if (isGoal(jx, jy) && nd != natural && !b.branch) c += kBend + kTip;  // ... and arrive the same way

        const int to = (jy * nx + jx) * 4 + nd;
        if (g[s] + c < g[to]) { g[to] = g[s] + c; prev[to] = s; open.push({ g[to] + h(jx, jy), h(jx, jy), to }); }
      }
    }
    return {};
  }

  struct Box { Rect core, wide; };                                                  // a thing, and the thing with its margin
  std::vector<Box> solids;
  std::vector<Wall> leads, runs, walls;
  std::vector<Field::Branch> branches;
  std::vector<int32_t> xs, ys;
};

};