// vi_runtime_probe: prints the CPU/memory/power probe as JSON on stdout.
//   vi_runtime_probe            -> topology, cpuid, memory, power
//   vi_runtime_probe --bench    -> + bounded CPU micro-benchmarks (<= 45 s)
//   vi_runtime_probe --smoke    -> + tiny benchmark configuration (sub-second)
//   -o <file>                   -> also write the JSON to <file>
#include <cstdio>
#include <cstring>
#include <exception>
#include <string>

#include "vi/core/log.h"
#include "vi/runtime/probe.h"

int main(int argc, char** argv) {
  bool bench = false, smoke = false;
  const char* out_path = nullptr;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--bench") == 0) bench = true;
    else if (std::strcmp(argv[i], "--smoke") == 0) bench = smoke = true;
    else if (std::strcmp(argv[i], "-o") == 0 && i + 1 < argc) out_path = argv[++i];
    else {
      std::fprintf(stderr, "usage: %s [--bench|--smoke] [-o file.json]\n", argv[0]);
      return 2;
    }
  }
  try {
    const auto cfg = smoke ? vi::runtime::CpuBenchConfig::smoke() : vi::runtime::CpuBenchConfig{};
    const std::string text = vi::runtime::probe_cpu(bench, cfg).dump(2);
    std::fwrite(text.data(), 1, text.size(), stdout);
    std::fputc('\n', stdout);
    if (out_path) {
      FILE* f = std::fopen(out_path, "wb");
      if (!f) {
        VI_ERROR("cannot open %s", out_path);
        return 1;
      }
      std::fwrite(text.data(), 1, text.size(), f);
      std::fclose(f);
    }
  } catch (const std::exception& e) {
    VI_ERROR("probe failed: %s", e.what());
    return 1;
  }
  return 0;
}
