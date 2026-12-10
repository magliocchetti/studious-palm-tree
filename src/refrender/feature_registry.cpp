#include <algorithm>
#include <exception>
#include <mutex>

#include "vi/refrender/feature.h"

namespace vi::refrender {

namespace {

struct Registry {
  std::mutex mutex;
  // unique_ptr: registrations never move, so pointers handed out stay valid for the process lifetime.
  std::vector<std::unique_ptr<FeatureRegistration>> entries;
};

// Function-local static: registrars in other translation units may run before any namespace-scope object here.
Registry& registry() {
  static Registry r;
  return r;
}

std::vector<const FeatureRegistration*> snapshot(const FeatureKind* only) {
  Registry& r = registry();
  std::vector<const FeatureRegistration*> out;
  {
    std::lock_guard lock(r.mutex);
    for (const auto& e : r.entries)
      if (!only || e->kind == *only) out.push_back(e.get());
  }
  // Registration order across translation units is unspecified: sort so every listing is deterministic.
  std::sort(out.begin(), out.end(), [](const FeatureRegistration* a, const FeatureRegistration* b) {
    if (a->kind != b->kind) return a->kind < b->kind;
    return a->traits.setting_value < b->traits.setting_value;
  });
  return out;
}

}  // namespace

const char* to_string(FeatureKind k) {
  switch (k) {
    case FeatureKind::Upscaler: return "upscaler";
    case FeatureKind::PresentPath: return "present_path";
    case FeatureKind::LatencyHook: return "latency_hook";
    case FeatureKind::Streamer: return "streamer";
  }
  return "?";
}

std::string_view setting_key(FeatureKind k) {
  switch (k) {
    case FeatureKind::Upscaler: return "upscaler";
    case FeatureKind::PresentPath: return "frame_gen";
    case FeatureKind::LatencyHook: return "xell";
    case FeatureKind::Streamer: return "streaming";
  }
  return {};
}

FeatureAvailability FeatureRegistration::availability() const {
  if (!traits.probe) return {};
  try {
    return traits.probe();
  } catch (const std::exception& e) {
    return {false, std::string("availability probe failed: ") + e.what()};
  } catch (...) {
    return {false, "availability probe failed"};
  }
}

bool register_feature(FeatureKind kind, std::string_view name, FeatureFactory factory, FeatureTraits traits) {
  if (name.empty() || !factory) return false;
  if (traits.setting_value.empty()) traits.setting_value = std::string(name);
  Registry& r = registry();
  std::lock_guard lock(r.mutex);
  for (const auto& e : r.entries)
    if (e->kind == kind && (e->name == name || e->traits.setting_value == traits.setting_value)) return false;
  auto reg = std::make_unique<FeatureRegistration>();
  reg->kind = kind;
  reg->name = std::string(name);
  reg->factory = std::move(factory);
  reg->traits = std::move(traits);
  r.entries.push_back(std::move(reg));
  return true;
}

Registrar::Registrar(FeatureKind kind, std::string_view name, FeatureFactory factory, FeatureTraits traits)
    : registered(register_feature(kind, name, std::move(factory), std::move(traits))) {}

std::vector<const FeatureRegistration*> registered_features() { return snapshot(nullptr); }

std::vector<const FeatureRegistration*> registered_features(FeatureKind kind) { return snapshot(&kind); }

const FeatureRegistration* find_feature(FeatureKind kind, std::string_view setting_value) {
  for (const FeatureRegistration* r : snapshot(&kind))
    if (r->traits.setting_value == setting_value) return r;
  return nullptr;
}

const FeatureRegistration* find_feature_by_name(FeatureKind kind, std::string_view name) {
  for (const FeatureRegistration* r : snapshot(&kind))
    if (r->name == name) return r;
  return nullptr;
}

const FeatureRegistration& selected_feature(FeatureKind kind, const Settings& s) {
  const std::string key(setting_key(kind));
  const std::string& v = s.text(key);
  const FeatureRegistration* reg = find_feature(kind, v);
  if (!reg) throw FeatureUnavailableError(key + "=" + v + ": no registered feature provides it");
  const FeatureAvailability a = reg->availability();
  if (!a.available)
    throw FeatureUnavailableError(key + "=" + v + " (feature '" + reg->name + "') is unavailable: " + a.reason);
  return *reg;
}

}  // namespace vi::refrender
