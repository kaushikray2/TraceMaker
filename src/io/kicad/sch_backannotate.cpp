// SPDX-License-Identifier: GPL-3.0-or-later
#include "io/kicad/sch_backannotate.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <utility>

#include <nlohmann/json.hpp>

#include "sexpr/sexpr.hpp"

namespace tmk::io::kicad {
namespace {

using sexpr::Document;
using sexpr::kNoNode;
using sexpr::NodeId;

// Quantise schematic coordinates to 0.01 mm (10 um) grid keys for exact wire/pin endpoint matching.
using GridPt = std::pair<std::int64_t, std::int64_t>;

GridPt quantise(double x, double y) {
  return {static_cast<std::int64_t>(std::llround(x * 100.0)), static_cast<std::int64_t>(std::llround(y * 100.0))};
}

std::string quote_sexpr(const std::string& s) {
  std::string out = "\"";
  for (const char c : s) {
    if (c == '"' || c == '\\') out += '\\';
    out += c;
  }
  out += '"';
  return out;
}

std::string fmt_coord(double v) {
  std::ostringstream os;
  os << std::fixed << std::setprecision(4) << v;
  std::string s = os.str();
  while (s.size() > 1 && s.back() == '0') s.pop_back();
  if (!s.empty() && s.back() == '.') s.pop_back();
  if (s == "-0") s = "0";
  return s;
}

struct LibPin {
  std::string number;
  double lx = 0, ly = 0;  // local coordinates in symbol space (Y up)
  int unit = 0, style = 0;  // the unit and body style it belongs to, 0 = all
};

struct LibSymbolDef {
  std::vector<LibPin> pins;
};

// Collects all pins from a `(lib_symbols (symbol "NAME" ...))` entry. Units are sub-symbols named NAME_unit_style.
void collect_lib_pins(const Document& doc, NodeId sym_node, int unit, int style, std::vector<LibPin>& out) {
  for (const NodeId c : doc.children(sym_node)) {
    if (!doc.is_list(c)) continue;
    const auto h = doc.head(c);
    if (h == "pin") {
      const NodeId at = doc.find(c, "at");
      const NodeId num = doc.find(c, "number");
      if (at != kNoNode && num != kNoNode) {
        const auto lx = doc.number_at(at, 1);
        const auto ly = doc.number_at(at, 2);
        const std::string n = doc.str_at(num, 1);
        if (lx && ly && !n.empty()) out.push_back({n, *lx, *ly, unit, style});
      }
    } else if (h == "symbol") {
      const std::string name = doc.str_at(c, 1);
      int u = unit, s = style;
      const auto last = name.rfind('_');
      const auto before = last == std::string::npos || last == 0 ? std::string::npos : name.rfind('_', last - 1);
      if (before != std::string::npos) {
        auto number = [](const std::string& d) { return !d.empty() && d.size() < 7 && d.find_first_not_of("0123456789") == std::string::npos ? std::stoi(d) : -1; };
        const int nu = number(name.substr(before + 1, last - before - 1)), ns = number(name.substr(last + 1));
        if (nu >= 0 && ns >= 0) u = nu, s = ns;
      }
      collect_lib_pins(doc, c, u, s, out);
    }
  }
}

std::map<std::string, LibSymbolDef> parse_lib_symbols(const Document& doc) {
  std::map<std::string, LibSymbolDef> defs;
  const NodeId lib = doc.find(doc.root(), "lib_symbols");
  if (lib == kNoNode) return defs;
  for (const NodeId sym : doc.find_all(lib, "symbol")) {
    const std::string id = doc.str_at(sym, 1);
    if (id.empty()) continue;
    LibSymbolDef def;
    collect_lib_pins(doc, sym, 0, 0, def.pins);
    defs[id] = std::move(def);
  }
  return defs;
}

// Transform symbol-local (lx, ly) (Y up) to sheet (x, y) (Y down).
std::pair<double, double> pin_to_sheet(double sx, double sy, int rot_deg, const std::string& mirror, double lx, double ly) {
  if (mirror == "x") ly = -ly;
  else if (mirror == "y") lx = -lx;
  const int r = ((rot_deg % 360) + 360) % 360;
  double rx = lx, ry = ly;
  if (r == 90) {
    rx = -ly;
    ry = lx;
  } else if (r == 180) {
    rx = -lx;
    ry = -ly;
  } else if (r == 270) {
    rx = ly;
    ry = -lx;
  }
  return {sx + rx, sy - ry};
}

struct PlacedSymbol {
  NodeId node = kNoNode;
  NodeId at_node = kNoNode;
  std::string ref;
  std::string lib_id;
  double sx = 0, sy = 0;
  int rot = 0;
  std::string mirror;  // "", "x", or "y"
  std::vector<LibPin> pins;             // of its unit and body style
  bool known = false;                   // its library symbol is in the file
  std::set<std::string> instance_refs;  // the references it has in the places its sheet is used
  int uses = 1;                         // how often one project uses its sheet
};

struct LabelInfo {
  NodeId node = kNoNode;
  NodeId text_node = kNoNode;
  std::string text;
  std::string kind;  // label, global_label, hierarchical_label
  GridPt pt{};
};

struct Wire {
  GridPt a{}, b{};
  bool end(GridPt p) const { return p == a || p == b; }
  // On the wire, ends included, within one grid step (a slanted wire's points are rounded).
  bool holds(GridPt p) const {
    if (end(p)) return true;
    const auto dx = b.first - a.first, dy = b.second - a.second, px = p.first - a.first, py = p.second - a.second;
    const auto len2 = dx * dx + dy * dy, along = px * dx + py * dy, off = px * dy - py * dx;
    return along > 0 && along < len2 && static_cast<double>(off) * static_cast<double>(off) <= static_cast<double>(len2);
  }
};

struct PinLabel {
  int label = -1;   // the only label of the pin's wiring, -1 = none that can be used
  std::string why;  // the reason for -1
};

struct SheetModel {
  std::string path;
  Document doc;
  std::map<std::string, LibSymbolDef> libs;
  std::vector<PlacedSymbol> symbols;
  std::vector<LabelInfo> labels;
  std::vector<Wire> wires;
  std::set<GridPt> junctions;
  std::map<GridPt, int> pin_count_at;
  std::map<GridPt, std::string> other_at;  // what else can join a net there: sheet pins, bus entries, net class flags
  std::vector<std::string> sheet_files;    // the files of the sheets on this one
  bool unknown_symbol = false;             // a symbol whose pins are not known

  static SheetModel load(const std::string& p) {
    SheetModel m;
    m.path = p;
    m.doc = Document::load(p);
    const Document& d = m.doc;
    m.libs = parse_lib_symbols(d);
    auto point = [&](NodeId n) -> std::optional<GridPt> {
      if (n == kNoNode) return std::nullopt;
      const auto x = d.number_at(n, 1), y = d.number_at(n, 2);
      if (!x || !y) return std::nullopt;
      return quantise(*x, *y);
    };
    for (const NodeId c : d.children(d.root())) {
      if (!d.is_list(c)) continue;
      const auto h = d.head(c);
      if (h == "symbol") {
        PlacedSymbol ps;
        ps.node = c;
        ps.at_node = d.find(c, "at");
        if (const NodeId lid = d.find(c, "lib_id"); lid != kNoNode) ps.lib_id = d.str_at(lid, 1);
        if (const NodeId own = d.find(c, "lib_name"); own != kNoNode) ps.lib_id = d.str_at(own, 1);  // the file's own copy of it
        if (const NodeId mir = d.find(c, "mirror"); mir != kNoNode) ps.mirror = d.str_at(mir, 1);
        if (ps.at_node != kNoNode) {
          ps.sx = d.number_at(ps.at_node, 1).value_or(0.0);
          ps.sy = d.number_at(ps.at_node, 2).value_or(0.0);
          ps.rot = static_cast<int>(std::llround(d.number_at(ps.at_node, 3).value_or(0.0)));
        }
        for (const NodeId prop : d.find_all(c, "property")) {
          if (d.str_at(prop, 1) == "Reference") {
            ps.ref = d.str_at(prop, 2);
            break;
          }
        }
        if (const NodeId ins = d.find(c, "instances"); ins != kNoNode)
          for (const NodeId project : d.find_all(ins, "project")) {
            const auto paths = d.find_all(project, "path");
            ps.uses = std::max(ps.uses, static_cast<int>(paths.size()));
            for (const NodeId path : paths)
              if (const NodeId r = d.find(path, "reference"); r != kNoNode) ps.instance_refs.insert(d.str_at(r, 1));
          }
        auto whole = [&](const char* key) {
          const NodeId n = d.find(c, key);
          return n == kNoNode ? 0 : static_cast<int>(std::llround(d.number_at(n, 1).value_or(0.0)));
        };
        const int unit = std::max(1, whole("unit")), style = std::max({1, whole("convert"), whole("body_style")});
        if (const auto it = m.libs.find(ps.lib_id); it != m.libs.end()) {
          ps.known = true;
          for (const auto& lp : it->second.pins) {
            if ((lp.unit != 0 && lp.unit != unit) || (lp.style != 0 && lp.style != style)) continue;
            ps.pins.push_back(lp);
            const auto [px, py] = pin_to_sheet(ps.sx, ps.sy, ps.rot, ps.mirror, lp.lx, lp.ly);
            m.pin_count_at[quantise(px, py)]++;
          }
        }
        m.unknown_symbol = m.unknown_symbol || !ps.known;
        if (!ps.ref.empty()) m.symbols.push_back(std::move(ps));
      } else if (h == "label" || h == "global_label" || h == "hierarchical_label") {
        const NodeId txt = d.child(c, 1);
        if (const auto pt = point(d.find(c, "at")); pt && txt != kNoNode) m.labels.push_back({c, txt, d.str(txt), std::string(h), *pt});
      } else if (h == "junction") {
        if (const auto pt = point(d.find(c, "at"))) m.junctions.insert(*pt);
      } else if (h == "netclass_flag" || h == "directive_label") {
        if (const auto pt = point(d.find(c, "at"))) m.other_at[*pt] = "a net class flag";
      } else if (h == "bus_entry") {
        const NodeId at = d.find(c, "at"), size = d.find(c, "size");
        if (at == kNoNode || size == kNoNode) continue;
        const double x = d.number_at(at, 1).value_or(0.0), y = d.number_at(at, 2).value_or(0.0);
        m.other_at[quantise(x, y)] = m.other_at[quantise(x + d.number_at(size, 1).value_or(0.0), y + d.number_at(size, 2).value_or(0.0))] = "a bus entry";
      } else if (h == "sheet") {
        for (const NodeId pin : d.find_all(c, "pin"))
          if (const auto pt = point(d.find(pin, "at"))) m.other_at[*pt] = "a pin of a sheet";
        for (const NodeId prop : d.find_all(c, "property"))
          if (const std::string key = d.str_at(prop, 1); key == "Sheetfile" || key == "Sheet file") m.sheet_files.push_back(d.str_at(prop, 2));
      } else if (h == "wire") {
        const NodeId pts = d.find(c, "pts");
        if (pts == kNoNode) continue;
        std::vector<GridPt> poly;
        for (const NodeId xy : d.find_all(pts, "xy"))
          if (const auto pt = point(xy)) poly.push_back(*pt);
        for (std::size_t i = 1; i < poly.size(); ++i) m.wires.push_back({poly[i - 1], poly[i]});
      }
    }
    return m;
  }

  // The label whose text names the net of the pin at `pin_pt`, if the pin's wiring on this sheet is that label and wires and
  // nothing else: only then does a new text on the label move this pin alone. What is unsure counts as joined.
  PinLabel find_exclusive_label(GridPt pin_pt) const {
    if (unknown_symbol) return {-1, "the sheet has a symbol without its library part, whose pins are not known"};
    if (const auto it = pin_count_at.find(pin_pt); it != pin_count_at.end() && it->second > 1) return {-1, "another pin lies on the pin"};
    std::set<GridPt> seen{pin_pt};
    std::vector<GridPt> todo{pin_pt};
    std::vector<char> taken(wires.size(), 0);
    while (!todo.empty()) {
      const GridPt cur = todo.back();
      todo.pop_back();
      for (std::size_t i = 0; i < wires.size(); ++i) {
        const Wire& w = wires[i];
        if (taken[i] || !w.holds(cur)) continue;
        if (!w.end(cur) && !junctions.count(cur)) return {-1, "wires of the net meet without a junction"};
        taken[i] = 1;
        auto reach = [&](GridPt p) {
          if (seen.insert(p).second) todo.push_back(p);
        };
        reach(w.a);
        reach(w.b);
        for (const GridPt& j : junctions)
          if (w.holds(j)) reach(j);
        for (const Wire& o : wires)
          for (const GridPt e : {o.a, o.b})
            if (w.holds(e)) reach(e);
      }
    }
    auto joined = [&](GridPt p) {
      if (seen.count(p)) return true;
      for (std::size_t i = 0; i < wires.size(); ++i)
        if (taken[i] && wires[i].holds(p)) return true;
      return false;
    };
    for (const auto& [p, n] : pin_count_at)
      if (p != pin_pt && joined(p)) return {-1, "the net is wired to another pin"};
    for (const auto& [p, what] : other_at)
      if (joined(p)) return {-1, "the net is wired to " + what};
    PinLabel out{-1, "the pin has no net label"};
    for (std::size_t i = 0; i < labels.size(); ++i)
      if (joined(labels[i].pt)) {
        if (out.label >= 0) return {-1, "the net has more than one label"};
        out = {static_cast<int>(i), ""};
      }
    return out;
  }
};

bool is_symmetric_two_pin(const PlacedSymbol& ps) {
  return ps.pins.size() == 2 && std::fabs(ps.pins[0].lx + ps.pins[1].lx) < 1e-3 && std::fabs(ps.pins[0].ly + ps.pins[1].ly) < 1e-3;
}

// Writes every file next to its place first and moves them there only when all are written.
void write_all(const std::vector<const SheetModel*>& sheets) {
  namespace fs = std::filesystem;
  std::vector<fs::path> made;
  try {
    for (const SheetModel* sh : sheets) {
      made.push_back(sh->path + ".tm-new");
      std::ofstream out(made.back(), std::ios::binary);
      out << sh->doc.write();
      out.close();
      if (!out) throw std::runtime_error("cannot write schematic: " + sh->path);
      std::error_code ec;
      fs::permissions(made.back(), fs::status(sh->path).permissions(), ec);
    }
    for (std::size_t i = 0; i < sheets.size(); ++i) fs::rename(made[i], fs::canonical(sheets[i]->path));
  } catch (...) {
    std::error_code ec;
    for (const auto& p : made) fs::remove(p, ec);
    throw;
  }
}

}  // namespace

std::vector<SchSwapEntry> read_swap_report(const std::string& json_path) {
  std::ifstream f(json_path);
  if (!f) throw std::runtime_error("cannot open swap report: " + json_path);
  nlohmann::json j;
  f >> j;
  if (!j.is_object() || !j.contains("swaps") || !j["swaps"].is_array()) {
    throw std::runtime_error("invalid swap report (missing \"swaps\" array): " + json_path);
  }
  std::vector<SchSwapEntry> out;
  for (const auto& item : j["swaps"]) {
    SchSwapEntry e;
    e.reference = item.value("footprint", "");
    e.pad_a = item.value("pad_a", "");
    e.pad_b = item.value("pad_b", "");
    e.net_a = item.value("net_a_before", "");
    e.net_b = item.value("net_b_before", "");
    if (!e.reference.empty() && !e.pad_a.empty() && !e.pad_b.empty()) out.push_back(std::move(e));
  }
  return out;
}

SchBackAnnotateResult backannotate_schematics(const std::vector<std::string>& sch_paths,
                                              const std::vector<SchSwapEntry>& swaps,
                                              bool dry_run) {
  SchBackAnnotateResult res;
  std::vector<SheetModel> sheets;
  sheets.reserve(sch_paths.size());
  std::set<std::string> given;
  for (const auto& p : sch_paths)
    if (given.insert(std::filesystem::weakly_canonical(p).string()).second) sheets.push_back(SheetModel::load(p));
  std::map<std::string, int> uses_of;  // file name -> sheets that show it
  for (const auto& sh : sheets)
    for (const auto& f : sh.sheet_files) ++uses_of[std::filesystem::path(f).filename().string()];

  // Track cumulative text of each label node across sequential swaps, and cumulative rotation of flipped symbols.
  std::map<std::pair<std::size_t, std::size_t>, std::string> label_text;
  std::map<std::pair<std::size_t, std::size_t>, int> sym_rot;

  for (const auto& sw : swaps) {
    const std::string name = sw.reference + " pins " + sw.pad_a + "<->" + sw.pad_b;
    std::string why = "symbol or pins not found in provided schematics";
    bool handled = false;
    for (std::size_t si = 0; si < sheets.size() && !handled; ++si) {
      SheetModel& sh = sheets[si];
      for (std::size_t sym_i = 0; sym_i < sh.symbols.size() && !handled; ++sym_i) {
        const PlacedSymbol& ps = sh.symbols[sym_i];
        const auto used = uses_of.find(std::filesystem::path(sh.path).filename().string());
        const int uses = std::max(ps.uses, used == uses_of.end() ? 1 : used->second);
        if (uses > 1 && (ps.ref == sw.reference || ps.instance_refs.count(sw.reference))) {
          why = "its sheet " + sh.path + " is used " + std::to_string(uses) + " times, and a change would reach the other parts drawn by the same symbol";
          continue;
        }
        if (ps.ref != sw.reference) continue;
        if (!ps.known) {
          why = "lib_symbol '" + ps.lib_id + "' not found";
          continue;
        }
        const LibPin* pa = nullptr;
        const LibPin* pb = nullptr;
        for (const auto& lp : ps.pins) {
          if (lp.number == sw.pad_a) pa = &lp;
          if (lp.number == sw.pad_b) pb = &lp;
        }
        if (!pa || !pb) continue;  // multi-unit symbol: pins may live on another unit/sheet
        handled = true;

        const int cur_rot = sym_rot.count({si, sym_i}) ? sym_rot[{si, sym_i}] : ps.rot;
        if (is_symmetric_two_pin(ps) && ps.at_node != kNoNode) {  // turning the part changes nothing else on the sheet
          const int new_rot = (cur_rot + 180) % 360;
          sym_rot[{si, sym_i}] = new_rot;
          res.applied_passive_flips++;
          res.applied.push_back(name + " (rotated 180 deg to " + std::to_string(new_rot) + " in " + sh.path + ")");
          continue;
        }
        const auto [ax, ay] = pin_to_sheet(ps.sx, ps.sy, cur_rot, ps.mirror, pa->lx, pa->ly);
        const auto [bx, by] = pin_to_sheet(ps.sx, ps.sy, cur_rot, ps.mirror, pb->lx, pb->ly);
        const PinLabel la = sh.find_exclusive_label(quantise(ax, ay)), lb = sh.find_exclusive_label(quantise(bx, by));
        std::string no = la.label < 0 ? "pin " + sw.pad_a + ": " + la.why : lb.label < 0 ? "pin " + sw.pad_b + ": " + lb.why : "";
        if (no.empty() && la.label == lb.label) no = "both pins are on one label";
        if (no.empty() && sh.labels[static_cast<std::size_t>(la.label)].kind != sh.labels[static_cast<std::size_t>(lb.label)].kind)
          no = "the labels are of different kinds (local, global or hierarchical), so their names are not exchangeable";
        if (!no.empty()) {
          res.skipped.push_back(name + ": " + no + " (change the schematic by hand)");
          continue;
        }
        const auto ka = std::make_pair(si, static_cast<std::size_t>(la.label));
        const auto kb = std::make_pair(si, static_cast<std::size_t>(lb.label));
        const std::string ta = label_text.count(ka) ? label_text[ka] : sh.labels[ka.second].text;
        const std::string tb = label_text.count(kb) ? label_text[kb] : sh.labels[kb.second].text;
        label_text[ka] = tb;
        label_text[kb] = ta;
        res.applied_label_swaps++;
        res.applied.push_back(name + " (labels \"" + ta + "\" <-> \"" + tb + "\" in " + sh.path + ")");
      }
    }
    if (!handled) res.skipped.push_back(name + ": " + why);
  }

  // Commit final label & rotation edits to each sheet's lossless Document.
  for (const auto& [key, new_txt] : label_text) {
    SheetModel& sh = sheets[key.first];
    const LabelInfo& li = sh.labels[key.second];
    if (new_txt != li.text) sh.doc.replace(li.text_node, quote_sexpr(new_txt));
  }
  for (const auto& [key, new_rot] : sym_rot) {
    SheetModel& sh = sheets[key.first];
    const PlacedSymbol& ps = sh.symbols[key.second];
    if (new_rot != ((ps.rot % 360) + 360) % 360) {
      sh.doc.replace(ps.at_node, "(at " + fmt_coord(ps.sx) + " " + fmt_coord(ps.sy) + " " + std::to_string(new_rot) + ")");
    }
  }

  std::vector<const SheetModel*> changed;
  for (const auto& sh : sheets)
    if (sh.doc.modified()) changed.push_back(&sh), res.modified_files.push_back(sh.path);
  if (!dry_run) write_all(changed);
  return res;
}

}  // namespace tmk::io::kicad
