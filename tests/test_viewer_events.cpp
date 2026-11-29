// SPDX-License-Identifier: GPL-3.0-or-later
// Issue 82: a post-route pass that removes or rewrites result copper must tell the viewer, naming the
// ids the items were announced under - minting ids from result positions would remove different objects
// from the scene. The result of a streamed run carries each item's viewer id (its index in the router's
// working board, the protocol's numbering), the passes keep the ids parallel to the copper, and
// route_job follows a kept pass with the remove / add / re-add events that make the scene match the
// copper as written.
//
// Construction (the issue 75 warm start): a warm start hands the run a finished route whose only
// connection carries a via jog (F.Cu - via - B.Cu - via - F.Cu on one straight line). The job records
// its event stream (job.record). With the length rule at [19, 40] mm the --optimize-copper collapse is
// kept: the two vias and the middle track come off, and the two outer tracks merge into one - the
// recorded stream must remove exactly the ids those items were announced under, re-add the survivor
// under its own id with the merged geometry, and leave a scene identical to the written copper. With
// the rule at [21, 40] mm the pass is refused and the stream must contain no remove at all. Without a
// sink the same job carries no identity and writes the same copper.
#include <catch2/catch_test_macros.hpp>

#include <unistd.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "app/route_job.hpp"

using namespace tmk;
namespace fs = std::filesystem;

namespace {

// 30 x 20 mm, two copper layers. Nets: 1 GND, 2 P (2 x 2 mm pads at (5, 10) and (25, 10)
// on F.Cu), 3 S - the board dialect of tests/test_optimize_copper_lengths.cpp.
std::string board_text(const std::string& extra) {
  return R"((kicad_pcb (version 20240108) (generator "pcbnew")
  (general (thickness 1.6))
  (layers (0 "F.Cu" signal) (31 "B.Cu" signal) (44 "Edge.Cuts" user))
  (setup (pad_to_mask_clearance 0))
  (net 0 "") (net 1 "GND") (net 2 "P") (net 3 "S")
  (footprint "T:P" (layer "F.Cu") (at 5 10) (property "Reference" "R1")
    (pad "1" smd rect (at 0 0) (size 2 2) (layers "F.Cu") (net 2 "P")))
  (footprint "T:P" (layer "F.Cu") (at 25 10) (property "Reference" "R2")
    (pad "1" smd rect (at 0 0) (size 2 2) (layers "F.Cu") (net 2 "P")))
  (gr_rect (start 0 0) (end 30 20) (stroke (width 0.1) (type default)) (fill none) (layer "Edge.Cuts"))
)" + extra + ")\n";
}

// The jog, as a routed board's copper: F.Cu into a via at (12, 10), B.Cu to (15, 10),
// a via back up, F.Cu to the far pad.
const char* kJog = R"(  (segment (start 5 10) (end 12 10) (width 0.25) (layer "F.Cu") (net 2))
  (via (at 12 10) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu") (net 2))
  (segment (start 12 10) (end 15 10) (width 0.25) (layer "B.Cu") (net 2))
  (via (at 15 10) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu") (net 2))
  (segment (start 15 10) (end 25 10) (width 0.25) (layer "F.Cu") (net 2))
)";

std::string project() {
  return R"({
  "board": {"design_settings": {"rules": {"min_track_width": 0.1, "min_clearance": 0.15}}},
  "net_settings": {"classes": [{"name": "Default", "track_width": 0.25, "clearance": 0.2, "via_diameter": 0.6, "via_drill": 0.3},
                               {"name": "TUNED", "priority": 0}],
                   "netclass_patterns": [{"pattern": "P", "netclass": "TUNED"}]}
})";
}

std::string dru(int min_mm) {
  return "(version 1)\n\n(rule TUNED\n   (condition \"A.hasNetclass('TUNED')\")\n   (constraint length (min " + std::to_string(min_mm) +
         "mm) (max 40mm))\n)\n";
}

struct Dir {
  fs::path dir;
  explicit Dir(const std::string& name) : dir(fs::temp_directory_path() / ("tmk_viewer_" + name + "_" + std::to_string(::getpid()))) {
    fs::remove_all(dir);
    fs::create_directories(dir);
  }
  ~Dir() { fs::remove_all(dir); }
};

struct Fixture {
  Dir d;
  fs::path pcb, warm, out, events;
  explicit Fixture(const std::string& tag, int min_mm)
      : d(tag), pcb(d.dir / "b.kicad_pcb"), warm(d.dir / "warm.kicad_pcb"), out(d.dir / "out.kicad_pcb"), events(d.dir / "events.jsonl") {
    std::ofstream(pcb) << board_text("");
    std::ofstream(d.dir / "b.kicad_pro") << project();
    std::ofstream(d.dir / "b.kicad_dru") << dru(min_mm);
    std::ofstream(warm) << board_text(kJog);
  }
  app::RouteJobResult run(bool record) {
    app::RouteJob job;
    job.in = pcb.string();
    job.out = out.string();
    job.warm_pcb = warm.string();
    job.optimize_copper = true;
    job.variants = 1;
    job.threads = 1;
    job.opt.optimize = false;  // the router's own clean-up would take the jog itself (issue 75)
    job.opt.work_budget = 1'000'000;
    if (record) job.record = events.string();
    return app::run_route_job(job);
  }
};

struct Geom {
  std::int64_t ax, ay, bx, by;
  int layer;
  bool operator<(const Geom& o) const {
    if (ax != o.ax) return ax < o.ax;
    if (ay != o.ay) return ay < o.ay;
    if (bx != o.bx) return bx < o.bx;
    if (by != o.by) return by < o.by;
    return layer < o.layer;
  }
  bool operator==(const Geom& o) const { return ax == o.ax && ay == o.ay && bx == o.bx && by == o.by && layer == o.layer; }
};

constexpr std::int64_t M = 1'000'000;
const Geom kOuterA{5 * M, 10 * M, 12 * M, 10 * M, 0};
const Geom kMid{12 * M, 10 * M, 15 * M, 10 * M, 1};
const Geom kOuterB{15 * M, 10 * M, 25 * M, 10 * M, 0};
const Geom kMerged{5 * M, 10 * M, 25 * M, 10 * M, 0};

// The recorded stream, reduced to what the viewer does with it: adds keyed by id (a re-add replaces),
// removes applied on top, in file order - the viewer server's own bookkeeping, replayed.
struct Stream {
  std::map<std::int64_t, Geom> track_adds;   // id -> geometry of the FIRST add (the announcement)
  std::map<std::int64_t, Geom> via_adds;     // id -> position in ax/ay (layer unused)
  std::vector<std::int64_t> track_removes, via_removes;
  std::map<std::int64_t, Geom> scene_tracks;  // adds minus removes, as a late client would rebuild them
  std::map<std::int64_t, Geom> scene_vias;
};

Stream read_stream(const fs::path& path) {
  Stream s;
  std::ifstream in(path);
  REQUIRE(in.good());
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty()) continue;
    const auto j = nlohmann::json::parse(line, nullptr, false);
    if (!j.is_object() || !j.contains("type")) continue;
    const std::string type = j["type"].get<std::string>();
    if (type == "track_add") {
      const auto& t = j["track"];
      const Geom g{t["a"][0].get<std::int64_t>(), t["a"][1].get<std::int64_t>(), t["b"][0].get<std::int64_t>(),
                   t["b"][1].get<std::int64_t>(), t["layer"].get<int>()};
      const auto id = t["id"].get<std::int64_t>();
      s.track_adds.emplace(id, g);
      s.scene_tracks[id] = g;
    } else if (type == "via_add") {
      const auto& v = j["via"];
      const Geom g{v["p"][0].get<std::int64_t>(), v["p"][1].get<std::int64_t>(), 0, 0, 0};
      const auto id = v["id"].get<std::int64_t>();
      s.via_adds.emplace(id, g);
      s.scene_vias[id] = g;
    } else if (type == "track_remove") {
      const auto id = j["id"].get<std::int64_t>();
      s.track_removes.push_back(id);
      s.scene_tracks.erase(id);
    } else if (type == "via_remove") {
      const auto id = j["id"].get<std::int64_t>();
      s.via_removes.push_back(id);
      s.scene_vias.erase(id);
    }
  }
  return s;
}

std::int64_t id_of(const std::map<std::int64_t, Geom>& adds, const Geom& g) {
  for (const auto& [id, v] : adds)
    if (v == g) return id;
  return -1;
}

}  // namespace

TEST_CASE("viewer events: a kept optimize-copper collapse removes the announced ids and re-adds the survivor", "[viewer_events]") {
  Fixture f("kept", 19);
  const auto r = f.run(true);
  INFO(r.summary.dump(1));
  REQUIRE(r.result.routed == 1);
  REQUIRE(r.summary["optimize_copper"]["kept"] == true);
  REQUIRE(r.summary["optimize_copper"]["collapsed"] == 1);
  REQUIRE(r.result.tracks.size() == 1);
  CHECK(r.result.vias.empty());
  // The result carries the surviving track's viewer id; the vias are gone, with their ids.
  REQUIRE(r.result.track_ids.size() == 1);
  CHECK(r.result.via_ids.empty());

  const Stream s = read_stream(f.events);
  // The jog copper was announced (the warm adoption announces like a commit): find its ids by geometry.
  const std::int64_t a_id = id_of(s.track_adds, kOuterA), m_id = id_of(s.track_adds, kMid), b_id = id_of(s.track_adds, kOuterB);
  REQUIRE(a_id >= 0);
  REQUIRE(m_id >= 0);
  REQUIRE(b_id >= 0);
  const Geom via1{12 * M, 10 * M, 0, 0, 0}, via2{15 * M, 10 * M, 0, 0, 0};
  const std::int64_t v1_id = id_of(s.via_adds, via1), v2_id = id_of(s.via_adds, via2);
  REQUIRE(v1_id >= 0);
  REQUIRE(v2_id >= 0);

  // The removes name exactly the collapsed items: both vias, the middle track, and the outer track the
  // merge dropped - never the survivor, never anything else.
  const std::int64_t survivor = r.result.track_ids[0];
  CHECK((survivor == a_id || survivor == b_id));
  const std::int64_t dropped = survivor == a_id ? b_id : a_id;
  const std::set<std::int64_t> want_track_removes{m_id, dropped};
  CHECK(std::set<std::int64_t>(s.track_removes.begin(), s.track_removes.end()) == want_track_removes);
  const std::set<std::int64_t> want_via_removes{v1_id, v2_id};
  CHECK(std::set<std::int64_t>(s.via_removes.begin(), s.via_removes.end()) == want_via_removes);

  // The survivor was re-added under its own id with the merged geometry (an add replaces by id), and the
  // scene the stream leaves behind is exactly the copper that was written.
  REQUIRE(s.scene_tracks.size() == 1);
  CHECK(s.scene_tracks.begin()->first == survivor);
  CHECK(s.scene_tracks.begin()->second == kMerged);
  CHECK(s.scene_vias.empty());
  const auto& t = r.result.tracks[0];
  CHECK(Geom{t.a.x, t.a.y, t.b.x, t.b.y, t.layer} == kMerged);
}

TEST_CASE("viewer events: a refused optimize-copper pass publishes no removes", "[viewer_events]") {
  Fixture f("refused", 21);
  const auto r = f.run(true);
  INFO(r.summary.dump(1));
  REQUIRE(r.result.routed == 1);
  REQUIRE(r.summary["optimize_copper"]["kept"] == false);
  REQUIRE(r.result.tracks.size() == 3);
  REQUIRE(r.result.vias.size() == 2);
  REQUIRE(r.result.track_ids.size() == 3);
  REQUIRE(r.result.via_ids.size() == 2);

  const Stream s = read_stream(f.events);
  CHECK(s.track_removes.empty());
  CHECK(s.via_removes.empty());
  // The scene is still the jog, under the very ids the result carries.
  REQUIRE(s.scene_tracks.size() == 3);
  REQUIRE(s.scene_vias.size() == 2);
  for (std::size_t i = 0; i < r.result.tracks.size(); ++i) {
    const auto& t = r.result.tracks[i];
    const auto it = s.scene_tracks.find(r.result.track_ids[i]);
    REQUIRE(it != s.scene_tracks.end());
    CHECK(it->second == Geom{t.a.x, t.a.y, t.b.x, t.b.y, t.layer});
  }
}

TEST_CASE("viewer events: without a sink the same job carries no identity and writes the same copper", "[viewer_events]") {
  Fixture f("nosink", 19);
  const auto r = f.run(false);
  INFO(r.summary.dump(1));
  REQUIRE(r.result.routed == 1);
  REQUIRE(r.summary["optimize_copper"]["kept"] == true);
  CHECK(r.result.track_ids.empty());
  CHECK(r.result.via_ids.empty());
  REQUIRE(r.result.tracks.size() == 1);
  CHECK(r.result.vias.empty());
  const auto& t = r.result.tracks[0];
  CHECK(Geom{t.a.x, t.a.y, t.b.x, t.b.y, t.layer} == kMerged);
}
