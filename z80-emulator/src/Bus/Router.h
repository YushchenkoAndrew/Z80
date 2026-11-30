#pragma once

#include "src/Defs.h"
#include <algorithm>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <queue>
#include <vector>

namespace Bus {

// Orthogonal wire router for the schematic: A* over a plain grid, one point every kGrid (14) px, the same dots the window draws.
//
//   * A wire is a path from grid point to grid point, one step = one cell. Nothing else: no lanes, no margins, no pixel arithmetic.
//   * Hard rules: a wire never touches a chip, the lead of a pin that is not its own end, and never uses a grid edge of another net.
//     Text (a chip's title, the name of a tag) is avoided too, but may be crossed if there is no other way (the last search of Find).
//   * Two nets may cross, but only straight through a point, one going across, the other up/down. A bend or a T of one net on a point
//     of another one would look like a connection, so that is not allowed either.
//   * Soft rules (the costs): short, few bends, few crossings, and a wire of the net that is already drawn may be shared (a trunk),
//     which is what makes the dots appear.
//   * A wire leaves a pin straight out, and arrives at one the same way (a pin's wire never turns right on the tip).
//   * The name of a pin (a tag) is written at the end of its line. Past that end there is room (`room` cells) where another net's wire may cross straight
//     up/down: the caller then lengthens the line and moves the name forward, past the wire (see Lead).
//
//   Reset();  Block(..) / Lead(..) for everything on the sheet;  Done();
//   then for every net:  Find(a, b, net, mine) for each route, and Place(lines) when the net is final.
class Router {
public:
  using P = olc::vi2d;
  static constexpr int32_t kGrid = 14;                                              // px between two grid points. Everything handed to the router (chips, tips) must be on the grid
  struct Rect { P a, b; };                                                          // corners, both included
  struct Wall { P a, b; };                                                          // a straight piece of wire
  struct End  { P pos; bool right; int32_t line = 0; };                             // the free end (tip) of a pin and which way its lead points.
                                                                                    // line > 0: the pin's line goes on past the tip for `line` cells (a name is written at its end) and a wire of its net
                                                                                    //           may join it from above or below at any of those points (not at the tip itself): the search picks the best

  void Reset() { shapes.clear(); leads.clear(); nx = ny = 0; }

  // something no wire may touch: a chip, or (hard = false) a text a wire would rather not cross
  void Block(const Rect& r, bool hard = true) { shapes.push_back({ Norm(r.a, r.b), hard }); }

  // the lead of a pin, from the chip's edge (inner) to its tip, and `line` cells more if the pin's line goes on (see End::line).
  // net = the net of the pin if a wire is going to leave it (the point right outside the tip is kept for that net), -1 if none will
  // room > 0: the pin has a name (nameW px wide) written past the end of its line: for up to `room` cells beyond that end another net's wire may cross the line
  // (straight up/down, never along it; fewer cells when something else is too near). The name moves forward past such a wire, so the router keeps clear
  // of the place it would be at the furthest. How many cells that is: see Room()
  void Lead(const P& tip, const P& inner, int32_t line = 0, int net = -1, int32_t room = 0, int32_t nameW = 0) { leads.push_back({ tip, inner, line, net, room, nameW, 0 }); }

  // the cells past the end of the line of the pin at `tip` where a wire may cross it (valid after Done())
  int32_t Room(const P& tip) const { for (const auto& l : leads) if (l.tip.x == tip.x && l.tip.y == tip.y) return l.zone; return 0; }

  // after the last Block() / Lead(): build the grid
  void Done() {
    P lo(INT_MAX, INT_MAX), hi(INT_MIN, INT_MIN);
    const auto grow = [&](const P& p) { lo = P(std::min(lo.x, p.x), std::min(lo.y, p.y)); hi = P(std::max(hi.x, p.x), std::max(hi.y, p.y)); };
    for (const auto& s : shapes) { grow(s.r.a); grow(s.r.b); }
    for (const auto& l : leads) { grow(l.tip); grow(l.inner); grow(l.tip + P((l.tip.x > l.inner.x ? 1 : -1) * ((l.line + l.room + 1) * kGrid + 6 + l.nameW), 0)); }
    if (lo.x > hi.x) lo = hi = P(0, 0);

    gx = FloorDiv(lo.x, kGrid) - kMargin; gy = FloorDiv(lo.y, kGrid) - kMargin;       // room round the sheet to go round it
    nx = CeilDiv(hi.x, kGrid) + kMargin - gx + 1;  ny = CeilDiv(hi.y, kGrid) + kMargin - gy + 1;
    const size_t n = (size_t)nx * ny;
    node.assign(n, 0); right.assign(n, 0); down.assign(n, 0); arms.assign(n, 0); keep1.assign(n, -1); keep2.assign(n, -1);

    for (const auto& s : shapes) Mark(s.r, s.hard ? kHard : kSoft);

    for (auto& l : leads) {
      const int32_t out = l.tip.x > l.inner.x ? 1 : -1;
      const int32_t from = std::min(l.inner.x, l.tip.x + out * l.line * kGrid), to = std::max(l.inner.x, l.tip.x + out * l.line * kGrid);
      const int iy = Cell(l.tip).y, x0 = CeilDiv(from, kGrid) - gx, x1 = FloorDiv(to, kGrid) - gx;
      if (iy < 0 || iy >= ny) continue;
      for (int ix = std::max(x0, 0); ix <= std::min(x1, nx - 1); ix++) {             // the points of the lead are taken, and the pieces between them (a wire may not run along it)
        node[iy * nx + ix] |= kHard;
        if (ix < x1 && ix + 1 < nx) right[iy * nx + ix] |= kHard;
      }
      if (l.net < 0 || l.line > 0) continue;                                         // the point right outside the tip belongs to the net of the pin
      const P front = Cell(l.tip + P(out * kGrid, 0));
      if (front.x < 0 || front.x >= nx || front.y < 0 || front.y >= ny) continue;
      int16_t& k1 = keep1[front.y * nx + front.x]; int16_t& k2 = keep2[front.y * nx + front.x];
      if (k1 < 0 || k1 == l.net) k1 = (int16_t)l.net; else k2 = (int16_t)l.net;
    }

    // the zones past the names: a point stays a zone only while it, and the one after it, are free (a pin that has no other way out than through it would be stuck:
    // a wire may not turn on a zone point), and it is not the point in front of a pin's tip
    for (auto& l : leads) {
      if (l.room <= 0) continue;
      const int32_t out = l.tip.x > l.inner.x ? 1 : -1;
      const int iy = Cell(l.tip).y, end = Cell(P(l.tip.x + out * l.line * kGrid, l.tip.y)).x;
      if (iy < 0 || iy >= ny) continue;
      const auto free = [&](int ix) { return ix >= 0 && ix < nx && !(node[iy * nx + ix] & (kHard | kSoft)); };
      const auto kept = [&](int ix) { return keep1[iy * nx + ix] >= 0 || keep2[iy * nx + ix] >= 0; };
      for (int k = 1; k <= l.room; k++) {
        const int ix = end + out * k;
        if (!free(ix) || !free(ix + out) || kept(ix) || kept(ix + out)) break;
        l.zone = k;
      }
      for (int k = 1; k <= l.zone; k++) {
        node[iy * nx + end + out * k] |= kZone;
        right[iy * nx + (out > 0 ? end + k - 1 : end - k)] |= kHard;                   // (the piece between this point and the one before it)
      }
      // the place of the name at the furthest (or, with no zone, as it is): no wire without need
      const int32_t begin = l.tip.x + out * (l.line * kGrid + (l.zone ? (l.zone + 1) * kGrid : 2));
      const int32_t last = l.tip.x + out * ((l.line + l.zone + 1) * kGrid + 6 + l.nameW);
      Mark(Norm(P(begin, l.tip.y - 7), P(last, l.tip.y + 7)), kSoft);
    }
  }

  // a net is final: the next ones keep clear of it. Its points must be on the grid (a path from Find is)
  void Place(const std::vector<std::vector<P>>& lines) {
    for (const auto& l : lines) for (size_t i = 1; i < l.size(); i++) Walk(l[i - 1], l[i], [&](int ix, int iy, int bits) { if (ix >= 0 && iy >= 0 && ix < nx && iy < ny) arms[iy * nx + ix] |= (uint8_t)bits; });
  }

  // the path from a to b as its corners (empty if there is none); `mine` = the pieces already drawn of the same net, which may be shared
  std::vector<P> Find(const End& a, const End& b, int net, const std::vector<Wall>& mine) const {
    if (nx == 0) return {};
    // look near first, further only if it has to be; the soft rules (text, the points kept for other pins) are given up only when there is no way without
    for (const auto& [reach, strict] : { std::pair{ 7, true }, { 24, true }, { 24, false }, { 90, true }, { 90, false } })
      if (auto p = Search(a, b, net, mine, reach, strict); !p.empty()) return p;
    return {};
  }

private:
  static constexpr int kMargin = 20;                                                // cells of free room round the outermost chip
  static constexpr int32_t kStep = 8, kReuse = 3, kBend = 12, kCross = 20, kPush = 10;   // costs: a cell, a cell of a wire of the net that is already there, a corner, a crossing, a crossing that pushes a name further out
  static constexpr int kBudget = 60000;                                             // states one search may look at: a route that cannot be made must not hang the window

  enum Dir { LEFT, RIGHT, UP, DOWN };                                               // the way a wire is heading; 1 << Dir is its bit in `arms`, and d ^ 1 is the way back
  static constexpr int dx[4] = { -1, 1, 0, 0 }, dy[4] = { 0, 0, -1, 1 };
  static constexpr uint8_t kHard = 1, kSoft = 2, kZone = 4;                         // (kZone: a point where a wire may only cross straight up/down)
  static constexpr uint8_t kAcross = 3, kUpDown = 12;                               // a wire straight through a point: left+right, up+down

  static int32_t FloorDiv(int32_t a, int32_t b) { return a / b - ((a % b != 0) && ((a < 0) != (b < 0))); }
  static int32_t CeilDiv(int32_t a, int32_t b) { return -FloorDiv(-a, b); }
  static Rect Norm(const P& p, const P& q) { return { P(std::min(p.x, q.x), std::min(p.y, q.y)), P(std::max(p.x, q.x), std::max(p.y, q.y)) }; }

  P Cell(const P& p) const { return P(FloorDiv(p.x + kGrid / 2, kGrid) - gx, FloorDiv(p.y + kGrid / 2, kGrid) - gy); }   // the grid point nearest to p, as column / row of the arrays

  // p-q straight, on the grid: every point on it with the ways the wire leaves it: f(column, row, bits)
  template <class F> void Walk(const P& p, const P& q, F&& f) const {
    const P a = Cell(p), b = Cell(q);
    const int sx = (b.x > a.x) - (b.x < a.x), sy = (b.y > a.y) - (b.y < a.y);
    const int dir = sx > 0 ? RIGHT : sx < 0 ? LEFT : sy < 0 ? UP : DOWN, steps = std::max(std::abs(b.x - a.x), std::abs(b.y - a.y));
    for (int k = 0; k <= steps; k++) f(a.x + sx * k, a.y + sy * k, (k > 0 ? 1 << (dir ^ 1) : 0) | (k < steps ? 1 << dir : 0));
  }

  // what a rectangle touches: the points inside it, and the pieces between two points that it touches or contains
  void Mark(const Rect& r, uint8_t bit) {
    const int c0 = CeilDiv(r.a.x, kGrid) - gx, c1 = FloorDiv(r.b.x, kGrid) - gx, r0 = CeilDiv(r.a.y, kGrid) - gy, r1 = FloorDiv(r.b.y, kGrid) - gy;
    const int e0 = CeilDiv(r.a.x - kGrid, kGrid) - gx, f0 = CeilDiv(r.a.y - kGrid, kGrid) - gy;   // first piece that reaches into it
    for (int iy = std::max(r0, 0); iy <= std::min(r1, ny - 1); iy++) {
      for (int ix = std::max(c0, 0); ix <= std::min(c1, nx - 1); ix++) node[iy * nx + ix] |= bit;
      for (int ix = std::max(e0, 0); ix <= std::min(c1, nx - 2); ix++) right[iy * nx + ix] |= bit;
    }
    for (int ix = std::max(c0, 0); ix <= std::min(c1, nx - 1); ix++)
      for (int iy = std::max(f0, 0); iy <= std::min(r1, ny - 2); iy++) down[iy * nx + ix] |= bit;
  }

  std::vector<P> Search(const End& a, const End& b, int net, const std::vector<Wall>& mine, int reach, bool strict) const {
    const P ca = Cell(a.pos), cb = Cell(b.pos);
    if (ca.x < 0 || cb.x < 0 || ca.y < 0 || cb.y < 0 || ca.x >= nx || cb.x >= nx || ca.y >= ny || cb.y >= ny) return {};
    const int lx = std::max(0, std::min(ca.x, cb.x) - reach), hx = std::min(nx - 1, std::max(ca.x, cb.x) + reach);   // the part of the grid that is looked at
    const int ly = std::max(0, std::min(ca.y, cb.y) - reach), hy = std::min(ny - 1, std::max(ca.y, cb.y) + reach);
    const int wx = hx - lx + 1, wy = hy - ly + 1;
    const auto local = [&](int x, int y) { return (y - ly) * wx + (x - lx); };

    std::vector<uint8_t> own(wx * wy, 0);                                           // the arms of the net's own wires
    for (const auto& w : mine) Walk(w.a, w.b, [&](int ix, int iy, int bits) { if (ix >= lx && ix <= hx && iy >= ly && iy <= hy) own[local(ix, iy)] |= (uint8_t)bits; });

    const uint8_t seen = strict ? kHard | kSoft : kHard;
    const int ao = a.right ? 1 : -1, bo = b.right ? 1 : -1;
    const int startX0 = std::min(ca.x + (a.line ? ao : 0), ca.x + ao * a.line), startX1 = std::max(ca.x + (a.line ? ao : 0), ca.x + ao * a.line);   // the points a wire may start from
    const int goalX0  = std::min(cb.x + (b.line ? bo : 0), cb.x + bo * b.line), goalX1  = std::max(cb.x + (b.line ? bo : 0), cb.x + bo * b.line);   // and arrive at: one, or along the line of a named pin
    const int natural = b.right ? LEFT : RIGHT;                                     // the way a wire goes into a pin
    const bool facing = a.right != b.right && (a.right ? ca.x <= cb.x : cb.x <= ca.x);
    const int mid = (ca.x + cb.x) / 2;
    const auto isGoalPoint = [&](int x, int y) { return y == cb.y && x >= goalX0 && x <= goalX1; };
    const auto isGoal = [&](int x, int y, int d) { return isGoalPoint(x, y) && (b.line ? d >= UP : d == natural); };   // (onto a line it comes down from above or up from below)

    const int32_t perCell = mine.empty() ? kStep : kReuse;                          // the least a cell can cost
    const auto h = [&](int x, int y) { return perCell * (std::max({ 0, goalX0 - x, x - goalX1 }) + std::abs(y - cb.y)); };

    std::vector<int32_t> g((size_t)wx * wy * 4, INT_MAX), prev((size_t)wx * wy * 4, -1);
    struct Entry { int32_t f, h, state; bool operator>(const Entry& o) const { return f != o.f ? f > o.f : h > o.h; } };   // equal cost: the one nearer the goal first
    std::priority_queue<Entry, std::vector<Entry>, std::greater<>> open;
    for (int x = startX0; x <= startX1; x++) for (int d : { a.line ? UP : (a.right ? RIGHT : LEFT), a.line ? DOWN : (a.right ? RIGHT : LEFT) }) {   // from a pin's tip straight out, from its line up or down
      const int s = local(x, ca.y) * 4 + d;
      if (g[s] == 0) continue;
      g[s] = 0; open.push({ h(x, ca.y), h(x, ca.y), s });
    }

    for (int looked = 0; !open.empty() && looked < kBudget; looked++) {
      const auto [fcost, hcost, s] = open.top(); open.pop();
      if (fcost - hcost > g[s]) continue;                                           // an old entry
      const int d = s & 3, at = s >> 2, x = at % wx + lx, y = at / wx + ly, gn = y * nx + x;

      if (isGoal(x, y, d)) {                                                        // there: walk back, keep only the corners
        std::vector<P> path;
        for (int t = s; t >= 0; t = prev[t]) { const int m = t >> 2; path.push_back(P((m % wx + lx + gx) * kGrid, (m / wx + ly + gy) * kGrid)); }
        std::reverse(path.begin(), path.end());
        std::vector<P> out;
        for (const P& p : path) {
          while (out.size() >= 2 && ((out[out.size() - 2].x == out.back().x && out.back().x == p.x) || (out[out.size() - 2].y == out.back().y && out.back().y == p.y))) out.pop_back();
          out.push_back(p);
        }
        return out;
      }

      const bool first = prev[s] < 0;                                               // the start: the wire goes on the way it was set off (no corner on a tip, or on the line of a pin)
      for (int nd = 0; nd < 4; nd++) {
        if (nd == (d ^ 1)) continue;                                                // no U-turns
        if (nd != d && (first || arms[gn] || (node[gn] & kZone))) continue;         // a corner needs a point of its own (not one that is crossing a wire of another net, or a name's line)
        const int mx = x + dx[nd], my = y + dy[nd];
        if (mx < lx || my < ly || mx > hx || my > hy) continue;
        const int gm = my * nx + mx;

        if ((nd < 2 ? right[std::min(gn, gm)] : down[std::min(gn, gm)]) & seen) continue;   // runs into something
        if ((node[gm] & seen) && !isGoal(mx, my, nd)) continue;
        if ((node[gm] & kZone) && nd < 2) continue;                                 // (only straight across)
        if (strict && ((keep1[gm] >= 0 && keep1[gm] != net) || (keep2[gm] >= 0 && keep2[gm] != net))) continue;   // the point in front of the tip of another net's pin
        if (arms[gn] & (1 << nd)) continue;                                         // along a wire of another net
        int32_t c = ((own[local(x, y)] >> nd) & 1 ? kReuse : kStep) + ((node[gm] & kZone) ? kPush : 0);
        if (arms[gm]) {
          if (arms[gm] != (nd < 2 ? kUpDown : kAcross)) continue;                   // a corner / a T / an end of another net's wire
          c += kCross;                                                              // straight across it
        }
        if (nd != d) c += kBend + (facing && nd >= UP ? std::abs(x - mid) : 0);     // of the possible legs, the one nearest the middle

        const int to = local(mx, my) * 4 + nd;
        if (g[s] + c < g[to]) { g[to] = g[s] + c; prev[to] = s; open.push({ g[to] + h(mx, my), h(mx, my), to }); }
      }
    }
    return {};
  }

  struct Shape { Rect r; bool hard; };
  struct LeadShape { P tip, inner; int32_t line; int net; int32_t room, nameW, zone; };
  std::vector<Shape> shapes;                                                        // what is on the sheet, until Done()
  std::vector<LeadShape> leads;

  int nx = 0, ny = 0, gx = 0, gy = 0;                                               // the grid: nx * ny points, the first one is at (gx, gy) * kGrid
  std::vector<uint8_t> node, right, down;                                           // per point: kHard / kSoft = a thing is there; per piece to the right / downwards of a point: a thing is in the way
  std::vector<uint8_t> arms;                                                        // per point: the ways wires of nets that are placed already leave it (1 << Dir)
  std::vector<int16_t> keep1, keep2;                                                // per point: the net(s) whose pin it is in front of, -1 none
};

};