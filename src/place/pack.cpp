// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 SiliconBrane Inc.
#include "place/pack.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <optional>
#include <thread>

#include "core/rng.hpp"

namespace tmk::place {
namespace {

constexpr std::uint32_t kStage = 0x5041434B;  // "PACK"
constexpr double kLatticePoints = 20'000;     // places per part and turn, spread over the board
constexpr Coord kFinest = 100'000;

struct Outcome {
  Placement pl;
  std::vector<int> failed;
};

// All places are on one lattice, a place being the middle of the part's body. Which of them are legal among the fixed parts is
// worked out once; the searches then only look at the movable parts.
struct Spot {
  int x = 0, y = 0;
  std::uint8_t rot = 0;
  bool operator==(const Spot&) const = default;
};

class Packer {
 public:
  Packer(const Problem& p, const Placement& from, const PackOptions& o) : p_(p), from_(from), o_(o), L_(p), spots_(p.parts.size()), ok_(p.parts.size()) {
    std::vector<int> movable;
    for (std::size_t i = 0; i < p.parts.size(); ++i)
      if (p.parts[i].movable) movable.push_back(static_cast<int>(i));
    find_spots(movable);
    for (int i : movable) (spots_[z(i)].empty() ? nowhere_ : parts_).push_back(i);
  }

  const std::vector<int>& nowhere() const { return nowhere_; }

  // One search; stops early when `stop` says that a search with a lower number has succeeded.
  template <class Stop>
  Outcome run(int number, Stop&& stop) const {
    const RngStream rng(o_.seed, kStage, static_cast<std::uint64_t>(number));
    std::uint64_t k = 0;
    auto below = [&](std::size_t n) { return static_cast<std::size_t>(rng.u64(k++) % n); };
    const std::size_t n = parts_.size();
    std::vector<Spot> at(n);
    // The start: near where the part wants to be; later searches start wider apart.
    for (std::size_t a = 0; a < n; ++a) {
      const auto& s = spots_[z(parts_[a])];
      at[a] = s[below(s.size())];
      for (int t = 0; t < std::max(2, 200 >> std::min(number, 7)); ++t) {
        const Spot& c = s[below(s.size())];
        if (away(parts_[a], c) < away(parts_[a], at[a])) at[a] = c;
      }
    }
    std::vector<double> weight(n * n, 1.0);
    std::vector<int> hits(n, 0), bad;
    int pairs = 0;
    auto count = [&](std::size_t a, int by) {  // the conflicts of a, added or taken away
      for (std::size_t b = 0; b < n; ++b)
        if (b != a && clash(a, at[a], b, at[b])) hits[a] += by, hits[b] += by, pairs += by;
    };
    for (std::size_t a = 0; a < n; ++a)
      for (std::size_t b = a + 1; b < n; ++b)
        if (clash(a, at[a], b, at[b])) ++hits[a], ++hits[b], ++pairs;
    // Cost of a at s; gives up once it reaches `limit`.
    auto cost_at = [&](std::size_t a, const Spot& s, double limit) {
      double c = 1e-3 * away(parts_[a], s);
      for (std::size_t b = 0; b < n && c < limit; ++b)
        if (b != a && clash(a, s, b, at[b])) c += weight[a * n + b] * (1.0 + depth(a, s, b, at[b]));
      return c;
    };
    std::vector<Spot> best = at;
    int best_pairs = pairs;
    for (int m = 0; m < o_.moves && pairs > 0; ++m) {
      if ((m & 255) == 0 && stop()) break;
      bad.clear();
      for (std::size_t a = 0; a < n; ++a)
        if (hits[a]) bad.push_back(static_cast<int>(a));
      const std::size_t a = z(bad[below(bad.size())]);
      const int i = parts_[a];
      Spot to = at[a];
      double c = cost_at(a, to, 1e300);
      auto offer = [&](const Spot& s) {
        const double v = cost_at(a, s, c);
        if (v < c) c = v, to = s;
      };
      const auto& s = spots_[z(i)];
      for (int t = 0; t < 16; ++t) offer(s[below(s.size())]);
      for (int t = 0; t < 16; ++t) {  // a nudge: from one step up to 32, sometimes turned
        const int reach = 1 << below(6);
        const auto step = [&] { return static_cast<int>(below(static_cast<std::size_t>(2 * reach + 1))) - reach; };
        Spot q = at[a];
        q.x += step();
        q.y += step();
        if (below(4) == 0) q.rot = with_turn(q.rot, static_cast<int>(below(4)));
        if (legal(i, q)) offer(q);
      }
      if (to == at[a]) {  // no better place: what is in the way counts for more from now on
        for (std::size_t b = 0; b < n; ++b)
          if (b != a && clash(a, at[a], b, at[b])) weight[b * n + a] = weight[a * n + b] += 1.0;
        continue;
      }
      count(a, -1);
      at[a] = to;
      count(a, +1);
      if (pairs < best_pairs) best_pairs = pairs, best = at;
    }
    return leave_out(best);
  }

 private:
  const Problem& p_;
  const Placement& from_;
  const PackOptions& o_;
  const Legality L_;
  Coord step_ = kFinest;
  int nx_ = 1, ny_ = 1;
  std::vector<std::vector<Spot>> spots_;         // per part: legal places among the fixed parts
  std::vector<std::vector<std::uint8_t>> ok_;    // the same as a table: state, y, x
  std::vector<int> parts_, nowhere_;             // the parts with places, and those without any

  Point origin(int i, const Spot& s) const {
    const Box& b = p_.parts[z(i)].geom[z(s.rot)].body;
    return Point{p_.region.x0 + step_ * s.x - (b.x0 + b.x1) / 2, p_.region.y0 + step_ * s.y - (b.y0 + b.y1) / 2};
  }
  bool legal(int i, const Spot& s) const {
    if (s.x < 0 || s.y < 0 || s.x >= nx_ || s.y >= ny_) return false;
    return ok_[z(i)][(z(s.rot) * z(ny_) + z(s.y)) * z(nx_) + z(s.x)] != 0;
  }
  bool clash(std::size_t a, const Spot& s, std::size_t b, const Spot& t) const {
    const int i = parts_[a], q = parts_[b];
    return L_.pair_conflict(i, origin(i, s), s.rot, q, origin(q, t), t.rot);
  }
  double away(int i, const Spot& s) const {
    const Point d = origin(i, s) - from_.pos[z(i)];
    return std::hypot(static_cast<double>(d.x), static_cast<double>(d.y)) / 1e6;
  }
  // How far two parts are into each other (mm, by their boxes): what is nearly free is better than what is not.
  double depth(std::size_t a, const Spot& s, std::size_t b, const Spot& t) const {
    const Box &u = p_.parts[z(parts_[a])].geom[z(s.rot)].body, &v = p_.parts[z(parts_[b])].geom[z(t.rot)].body;
    const Coord x = (u.x1 - u.x0 + v.x1 - v.x0) / 2 - step_ * std::abs(s.x - t.x), y = (u.y1 - u.y0 + v.y1 - v.y0) / 2 - step_ * std::abs(s.y - t.y);
    return static_cast<double>(std::max<Coord>(0, std::min(x, y))) / 1e6;
  }

  // Parts to leave out so that no conflict remains: the one with the most conflicts first, the smaller of equals.
  Outcome leave_out(const std::vector<Spot>& at) const {
    Outcome r;
    r.pl = from_;
    const std::size_t n = parts_.size();
    std::vector<std::vector<std::size_t>> with(n);
    for (std::size_t a = 0; a < n; ++a)
      for (std::size_t b = 0; b < n; ++b)
        if (b != a && clash(a, at[a], b, at[b])) with[a].push_back(b);
    for (;;) {
      std::size_t w = n;
      for (std::size_t a = 0; a < n; ++a)
        if (!with[a].empty() && (w == n || with[a].size() > with[w].size() ||
                                 (with[a].size() == with[w].size() && p_.parts[z(parts_[a])].area < p_.parts[z(parts_[w])].area)))
          w = a;
      if (w == n) break;
      for (std::size_t b : with[w]) std::erase(with[b], w);
      with[w].clear();
      r.failed.push_back(parts_[w]);
    }
    for (std::size_t a = 0; a < n; ++a) r.pl.pos[z(parts_[a])] = origin(parts_[a], at[a]), r.pl.rot[z(parts_[a])] = at[a].rot;
    for (const std::vector<int>* l : {static_cast<const std::vector<int>*>(&r.failed), &nowhere_})
      for (int i : *l) r.pl.pos[z(i)] = p_.parts[z(i)].pos0, r.pl.rot[z(i)] = 0;
    return r;
  }

  void find_spots(const std::vector<int>& movable) {
    const Box& r = p_.region;
    const double area = static_cast<double>(r.x1 - r.x0) * static_cast<double>(r.y1 - r.y0);
    step_ = std::max(kFinest, static_cast<Coord>(std::sqrt(area / kLatticePoints)));
    nx_ = static_cast<int>((r.x1 - r.x0) / step_) + 1;
    ny_ = static_cast<int>((r.y1 - r.y0) / step_) + 1;
    std::atomic<std::size_t> next{0};
    auto work = [&] {
      Legality L(p_);
      for (std::size_t i = 0; i < p_.parts.size(); ++i)
        if (!p_.parts[i].movable) L.insert(static_cast<int>(i), from_.pos[i], from_.rot[i]);
      for (std::size_t n = next++; n < movable.size(); n = next++) {
        const int i = movable[n];
        const int states = p_.parts[z(i)].may_flip() ? kStates : 4;
        auto& ok = ok_[z(i)];
        ok.assign(z(kStates) * z(nx_) * z(ny_), 0);
        std::size_t at = 0;
        for (int s = 0; s < states; ++s)
          for (int y = 0; y < ny_; ++y)
            for (int x = 0; x < nx_; ++x, ++at) {
              const Spot c{x, y, static_cast<std::uint8_t>(s)};
              if (!L.legal(i, origin(i, c), s)) continue;
              ok[at] = 1;
              spots_[z(i)].push_back(c);
            }
      }
    };
    std::vector<std::thread> pool;
    for (int t = 1; t < std::max(1, o_.threads); ++t) pool.emplace_back(work);
    work();
    for (auto& t : pool) t.join();
  }
};

}  // namespace

PackResult pack(const Problem& p, const Placement& from, const PackOptions& o) {
  const Packer s(p, from, o);
  PackResult r;
  r.nowhere = s.nowhere();
  std::vector<std::optional<Outcome>> got(z(std::max(1, o.starts)));
  std::atomic<int> next{0}, won{static_cast<int>(got.size())};
  auto work = [&] {
    for (int n = next++; n < static_cast<int>(got.size()) && n < won; n = next++) {
      auto out = s.run(n, [&] { return won.load() < n; });
      if (won.load() < n) continue;
      if (out.failed.empty())
        for (int w = won; n < w && !won.compare_exchange_weak(w, n);) {
        }
      got[z(n)] = std::move(out);
    }
  };
  std::vector<std::thread> pool;
  for (int t = 1; t < std::max(1, o.threads); ++t) pool.emplace_back(work);
  work();
  for (auto& t : pool) t.join();
  // The first complete one, else the one that leaves out the least.
  for (std::size_t n = 0; n < got.size() && static_cast<int>(n) <= won; ++n)
    if (got[n] && (r.start < 0 || got[n]->failed.size() < got[z(r.start)]->failed.size())) r.start = static_cast<int>(n);
  r.pl = std::move(got[z(r.start)]->pl);
  r.failed = got[z(r.start)]->failed;
  r.failed.insert(r.failed.end(), r.nowhere.begin(), r.nowhere.end());
  std::sort(r.failed.begin(), r.failed.end());
  return r;
}

}  // namespace tmk::place
