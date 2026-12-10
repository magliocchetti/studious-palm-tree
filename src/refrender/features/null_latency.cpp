// ILatencyHook "null_latency" (xell=off): no latency SDK; xell_* columns stay empty.
#include <memory>

#include "vi/refrender/feature.h"

namespace vi::refrender {
namespace {

class NullLatency final : public ILatencyHook {
 public:
  void init(RenderServices&) override {}
};

const Registrar kRegistrar(FeatureKind::LatencyHook, "null_latency", [] { return std::make_unique<NullLatency>(); },
                           FeatureTraits{.setting_value = "off", .description = "no latency hook"});

}  // namespace
}  // namespace vi::refrender
