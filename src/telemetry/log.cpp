// TelemetryLog JSON Lines serialisation and the small enum <-> string helpers of the public API.
#include <cmath>
#include <cstdio>
#include <string>

#include "vi/core/fs.h"
#include "vi/core/json_read.h"
#include "vi/telemetry/telemetry.h"

namespace vi::telemetry {

const char* to_string(SourceKind k) {
  switch (k) {
    case SourceKind::Emi: return "emi";
    case SourceKind::Igcl: return "igcl";
    case SourceKind::Pdh: return "pdh";
    case SourceKind::Battery: return "battery";
    case SourceKind::PowerMode: return "power_mode";
  }
  return "unknown";
}

std::optional<SourceKind> source_kind_from_string(std::string_view s) {
  for (SourceKind k : kAllSourceKinds)
    if (s == to_string(k)) return k;
  return std::nullopt;
}

const char* to_string(PowerEventKind k) {
  switch (k) {
    case PowerEventKind::EffectiveMode: return "effective_mode";
    case PowerEventKind::PowerSource: return "power_source";
  }
  return "unknown";
}

std::string to_string(const Luid& l) {
  char b[32];
  std::snprintf(b, sizeof b, "0x%08X_0x%08X", static_cast<unsigned>(l.high), static_cast<unsigned>(l.low));
  return b;
}

const SourceInfo* TelemetryLog::source(SourceKind k) const {
  for (const auto& s : sources)
    if (s.kind == k) return &s;
  return nullptr;
}

namespace {

constexpr int kSchema = 1;
constexpr const char* kHeaderType = "vi_telemetry_log";

json::Value num(double d) { return std::isfinite(d) ? json::Value(d) : json::Value(nullptr); }

std::string dump_line(const json::Value& v) {
  json::DumpOptions o;
  o.indent = 0;
  o.round_trip_doubles = true;
  return v.dump(o);
}

std::string err_at(size_t line, const std::string& what) { return "line " + std::to_string(line) + ": " + what; }

const json::Value* member(const json::Value& o, std::string_view k) { return o.find(k); }

std::optional<std::string> get_string(const json::Value& o, std::string_view k) {
  const auto* v = member(o, k);
  if (!v || !v->as_string()) return std::nullopt;
  return *v->as_string();
}

std::optional<double> get_number_or_null(const json::Value& o, std::string_view k) {
  const auto* v = member(o, k);
  if (!v) return std::nullopt;
  if (v->is_null()) return kNaN;
  return v->as_double();
}

}  // namespace

std::string TelemetryLog::to_jsonl() const {
  std::string out;
  json::Value h = json::Value::object();
  h["type"] = kHeaderType;
  h["schema"] = kSchema;
  h["qpc_freq"] = qpc_freq;
  out += dump_line(h);
  out += '\n';
  for (const auto& s : sources) {
    json::Value v = json::Value::object();
    v["type"] = "source";
    v["kind"] = to_string(s.kind);
    v["available"] = s.available;
    v["reason"] = s.reason;
    v["version"] = s.version;
    v["hz"] = num(s.hz);
    auto& ch = v["channels"] = json::Value::array();
    for (const auto& c : s.channels) ch.push(c);
    v["meta"] = s.meta.is_null() ? json::Value::object() : s.meta;
    out += dump_line(v);
    out += '\n';
  }
  for (const auto& s : samples) {
    json::Value v = json::Value::object();
    v["type"] = "sample";
    v["kind"] = to_string(s.kind);
    v["qpc"] = s.qpc;
    v["t"] = num(s.source_time_s);
    auto& vals = v["v"] = json::Value::array();
    if (auto* a = vals.mutable_array()) a->reserve(s.values.size());
    for (double d : s.values) vals.push(num(d));
    out += dump_line(v);
    out += '\n';
  }
  for (const auto& e : power_events) {
    json::Value v = json::Value::object();
    v["type"] = "power_event";
    v["qpc"] = e.qpc;
    v["event"] = to_string(e.kind);
    v["old"] = e.old_value;
    v["new"] = e.new_value;
    v["initial"] = e.initial;
    v["description"] = e.description;
    out += dump_line(v);
    out += '\n';
  }
  return out;
}

std::expected<void, std::string> TelemetryLog::write_jsonl(const std::filesystem::path& path) const {
  auto r = fs::atomic_write(path, to_jsonl());
  if (!r) return std::unexpected("cannot write telemetry log: " + r.error().message);
  return {};
}

std::expected<TelemetryLog, std::string> TelemetryLog::parse_jsonl(std::string_view text) {
  TelemetryLog log;
  bool have_header = false;
  size_t line_no = 0;
  size_t pos = 0;
  while (pos < text.size()) {
    size_t nl = text.find('\n', pos);
    if (nl == std::string_view::npos) nl = text.size();
    std::string_view line = text.substr(pos, nl - pos);
    pos = nl + 1;
    ++line_no;
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    if (line.empty()) continue;
    auto parsed = json::parse(line);
    if (!parsed) return std::unexpected(err_at(line_no, "invalid JSON: " + json::to_string(parsed.error())));
    const json::Value& v = *parsed;
    if (!v.is_object()) return std::unexpected(err_at(line_no, "not a JSON object"));
    const auto type = get_string(v, "type");
    if (!type) return std::unexpected(err_at(line_no, "missing \"type\""));
    if (!have_header) {
      if (*type != kHeaderType) return std::unexpected(err_at(line_no, "first line is not a vi_telemetry_log header"));
      const auto* schema = member(v, "schema");
      if (!schema || schema->as_int64() != kSchema) return std::unexpected(err_at(line_no, "unsupported schema"));
      const auto* f = member(v, "qpc_freq");
      if (!f || !f->as_int64() || *f->as_int64() <= 0) return std::unexpected(err_at(line_no, "bad qpc_freq"));
      log.qpc_freq = *f->as_int64();
      have_header = true;
      continue;
    }
    if (*type == "source") {
      SourceInfo s;
      const auto kind = get_string(v, "kind");
      const auto k = kind ? source_kind_from_string(*kind) : std::nullopt;
      if (!k) return std::unexpected(err_at(line_no, "source: unknown kind"));
      if (log.source(*k)) return std::unexpected(err_at(line_no, "source: duplicate kind"));
      s.kind = *k;
      const auto* avail = member(v, "available");
      if (!avail || !avail->as_bool()) return std::unexpected(err_at(line_no, "source: bad \"available\""));
      s.available = *avail->as_bool();
      s.reason = get_string(v, "reason").value_or("");
      s.version = get_string(v, "version").value_or("");
      const auto hz = get_number_or_null(v, "hz");
      if (!hz) return std::unexpected(err_at(line_no, "source: bad \"hz\""));
      s.hz = *hz;
      const auto* ch = member(v, "channels");
      if (!ch || !ch->as_array()) return std::unexpected(err_at(line_no, "source: bad \"channels\""));
      for (const auto& c : *ch->as_array()) {
        if (!c.as_string()) return std::unexpected(err_at(line_no, "source: channel is not a string"));
        s.channels.push_back(*c.as_string());
      }
      if (const auto* m = member(v, "meta")) s.meta = m->clone();
      log.sources.push_back(std::move(s));
    } else if (*type == "sample") {
      RawSample s;
      const auto kind = get_string(v, "kind");
      const auto k = kind ? source_kind_from_string(*kind) : std::nullopt;
      if (!k) return std::unexpected(err_at(line_no, "sample: unknown kind"));
      const SourceInfo* src = log.source(*k);
      if (!src) return std::unexpected(err_at(line_no, "sample before its source line"));
      s.kind = *k;
      const auto* q = member(v, "qpc");
      if (!q || !q->as_int64()) return std::unexpected(err_at(line_no, "sample: bad \"qpc\""));
      s.qpc = *q->as_int64();
      const auto t = get_number_or_null(v, "t");
      if (!t) return std::unexpected(err_at(line_no, "sample: bad \"t\""));
      s.source_time_s = *t;
      const auto* vals = member(v, "v");
      if (!vals || !vals->as_array()) return std::unexpected(err_at(line_no, "sample: bad \"v\""));
      const auto& arr = *vals->as_array();
      if (arr.size() != src->channels.size())
        return std::unexpected(err_at(line_no, "sample: " + std::to_string(arr.size()) + " values for " +
                                                   std::to_string(src->channels.size()) + " channels"));
      s.values.reserve(arr.size());
      for (const auto& x : arr) {
        if (x.is_null()) {
          s.values.push_back(kNaN);
        } else if (auto d = x.as_double()) {
          s.values.push_back(*d);
        } else {
          return std::unexpected(err_at(line_no, "sample: value is not a number"));
        }
      }
      log.samples.push_back(std::move(s));
    } else if (*type == "power_event") {
      PowerEvent e;
      const auto* q = member(v, "qpc");
      if (!q || !q->as_int64()) return std::unexpected(err_at(line_no, "power_event: bad \"qpc\""));
      e.qpc = *q->as_int64();
      const auto ev = get_string(v, "event");
      if (ev == "effective_mode") e.kind = PowerEventKind::EffectiveMode;
      else if (ev == "power_source") e.kind = PowerEventKind::PowerSource;
      else return std::unexpected(err_at(line_no, "power_event: unknown event"));
      const auto* o = member(v, "old");
      const auto* n = member(v, "new");
      const auto* init = member(v, "initial");
      if (!o || !o->as_int64() || !n || !n->as_int64() || !init || !init->as_bool())
        return std::unexpected(err_at(line_no, "power_event: bad old/new/initial"));
      e.old_value = *o->as_int64();
      e.new_value = *n->as_int64();
      e.initial = *init->as_bool();
      e.description = get_string(v, "description").value_or("");
      log.power_events.push_back(std::move(e));
    } else {
      return std::unexpected(err_at(line_no, "unknown line type \"" + *type + "\""));
    }
  }
  if (!have_header) return std::unexpected("empty telemetry log (no header line)");
  return log;
}

std::expected<TelemetryLog, std::string> TelemetryLog::read_jsonl(const std::filesystem::path& path) {
  auto text = fs::read_file(path, size_t{2} << 30);
  if (!text) return std::unexpected("cannot read telemetry log: " + text.error().message);
  return parse_jsonl(*text);
}

}  // namespace vi::telemetry
