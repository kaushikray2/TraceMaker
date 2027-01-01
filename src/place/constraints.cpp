// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 SiliconBrane Inc.
#include "place/constraints.hpp"

#include <cmath>
#include <fstream>
#include <set>
#include <sstream>
#include <stdexcept>

#include <nlohmann/json.hpp>

namespace tmk::place {

namespace {

using nlohmann::json;

struct Reader {
  const std::string& source;

  [[noreturn]] void fail(const std::string& where, const std::string& what) const { throw std::runtime_error(source + ": " + where + ": " + what); }

  void only_keys(const json& j, const std::set<std::string>& allowed, const std::string& where) const {
    if (!j.is_object()) fail(where, "must be an object");
    for (const auto& [k, v] : j.items())
      if (!allowed.count(k)) fail(where, "unknown key \"" + k + "\"");
  }
  const json& list(const json& j, const char* key) const {
    static const json none = json::array();
    if (!j.contains(key)) return none;
    if (!j[key].is_array()) fail(key, "must be a list");
    return j[key];
  }
  std::string text(const json& j, const std::string& key, const std::string& where) const {
    if (!j.contains(key) || !j[key].is_string() || j[key].get<std::string>().empty()) fail(where + "." + key, "a name is required");
    return j[key].get<std::string>();
  }
  std::vector<std::string> names(const json& j, const std::string& where) const {
    if (!j.is_array() || j.empty()) fail(where, "must be a list of references");
    std::vector<std::string> out;
    for (const auto& e : j) {
      if (!e.is_string() || e.get<std::string>().empty()) fail(where, "must be a list of references");
      out.push_back(e.get<std::string>());
    }
    return out;
  }
  Coord mm(const json& j, const std::string& where, double lo, double hi) const {
    if (!j.is_number()) fail(where, "must be a number of millimetres");
    const double v = j.get<double>();
    if (!std::isfinite(v) || v < lo || v > hi) fail(where, "out of range");
    return static_cast<Coord>(std::llround(v * 1e6));
  }
};

}  // namespace

bool Constraints::has_soft() const {
  for (const auto& d : distances)
    if (d.soft) return true;
  return false;
}

Constraints parse_constraints(std::string_view text, const std::string& source) {
  json j;
  try {
    j = json::parse(text);
  } catch (const json::parse_error& e) {
    throw std::runtime_error(source + ": not valid JSON: " + e.what());
  }
  const Reader r{source};
  r.only_keys(j, {"version", "note", "ties", "distances", "rooms", "fixed"}, "file");
  if (!j.contains("version") || !j["version"].is_number_integer() || j["version"].get<int>() != 1) r.fail("version", "must be 1");
  Constraints c;
  c.source = source;
  if (j.contains("note")) {
    if (!j["note"].is_string()) r.fail("note", "must be text");
    c.note = j["note"].get<std::string>();
  }
  std::size_t i = 0;
  for (const auto& e : r.list(j, "ties")) {
    const std::string w = "ties[" + std::to_string(i++) + "]";
    r.only_keys(e, {"part", "pad", "to", "to_pad", "weight"}, w);
    TieSpec t{r.text(e, "part", w), r.text(e, "pad", w), r.text(e, "to", w), r.text(e, "to_pad", w), w, 10};
    if (t.part == t.to) r.fail(w, "ties a part to itself");
    if (e.contains("weight")) {
      if (!e["weight"].is_number_integer() || e["weight"].get<int>() < 1 || e["weight"].get<int>() > 1000) r.fail(w + ".weight", "must be a whole number from 1 to 1000");
      t.weight = e["weight"].get<int>();
    }
    c.ties.push_back(std::move(t));
  }
  i = 0;
  for (const auto& e : r.list(j, "distances")) {
    const std::string w = "distances[" + std::to_string(i++) + "]";
    r.only_keys(e, {"a", "b", "except", "mm", "soft"}, w);
    DistanceSpec d;
    d.where = w;
    if (!e.contains("a") || !e.contains("b") || !e.contains("mm")) r.fail(w, "needs a, b and mm");
    d.a = r.names(e["a"], w + ".a");
    if (e["b"].is_string() && e["b"].get<std::string>() == "*") d.all = true;
    else d.b = r.names(e["b"], w + ".b");
    if (e.contains("except") && !e["except"].empty()) d.except = r.names(e["except"], w + ".except");
    d.need = r.mm(e["mm"], w + ".mm", 0, 200);
    if (e.contains("soft")) {
      if (!e["soft"].is_boolean()) r.fail(w + ".soft", "must be true or false");
      d.soft = e["soft"].get<bool>();
    }
    c.distances.push_back(std::move(d));
  }
  i = 0;
  for (const auto& e : r.list(j, "rooms")) {
    const std::string w = "rooms[" + std::to_string(i++) + "]";
    r.only_keys(e, {"name", "refs", "rect"}, w);
    if (!e.contains("refs") || !e.contains("rect")) r.fail(w, "needs refs and rect");
    RoomSpec m;
    m.where = w;
    m.refs = r.names(e["refs"], w + ".refs");
    if (!e["rect"].is_array() || e["rect"].size() != 4) r.fail(w + ".rect", "must be [left, top, right, bottom] in millimetres");
    Coord v[4];
    for (std::size_t k = 0; k < 4; ++k) v[k] = r.mm(e["rect"][k], w + ".rect", -1e5, 1e5);
    if (v[0] >= v[2] || v[1] >= v[3]) r.fail(w + ".rect", "is empty");
    m.rect = Box{v[0], v[1], v[2], v[3]};
    c.rooms.push_back(std::move(m));
  }
  if (j.contains("fixed") && !r.list(j, "fixed").empty()) c.fixed = r.names(j["fixed"], "fixed");
  return c;
}

Constraints read_constraints(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) throw std::runtime_error(path + ": cannot be read");
  std::stringstream s;
  s << f.rdbuf();
  return parse_constraints(s.str(), path);
}

}  // namespace tmk::place
