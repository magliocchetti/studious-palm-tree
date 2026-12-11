// refrender_noactivate.exe: refrender.exe for the a_validation tests, whose windowed runs never activate their window.
// refrender.exe activates the window of every windowed run unless --no-activate is given (src/refrender/cli.cpp); these
// tests run while the owner uses the machine, and tune_e2e_etw drives the renderer through vi_tune with the in-tree
// manifest's command line, which has no --no-activate. So this host is refrender's own run_cli with --no-activate
// appended: command line, settings, outputs (post-roll included) and exit codes are exactly refrender's
// (vi/refrender/cli.h). Headless runs, --help and --dump-settings-schema ignore --no-activate.
#include <string>
#include <vector>

#include "vi/core/d3d12_agility.h"
#include "vi/core/win.h"
#include "vi/refrender/cli.h"

VI_D3D12_AGILITY_SDK_EXPORTS()

int wmain(int argc, wchar_t** argv) {
  std::vector<std::string> args;
  for (int i = 1; i < argc; ++i) args.push_back(vi::to_utf8(argv[i]));
  args.emplace_back("--no-activate");
  return vi::refrender::run_cli(args);
}
