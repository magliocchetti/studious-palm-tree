// IStreamer "null_streamer" (streaming=off): no asset streaming.
#include <memory>

#include "vi/refrender/feature.h"

namespace vi::refrender {
namespace {

class NullStreamer final : public IStreamer {
 public:
  void start(RenderServices&) override {}
};

const Registrar kRegistrar(FeatureKind::Streamer, "null_streamer", [] { return std::make_unique<NullStreamer>(); },
                           FeatureTraits{.setting_value = "off", .description = "no asset streaming"});

}  // namespace
}  // namespace vi::refrender
