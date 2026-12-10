// refrender.exe: the reference renderer / vi_tune stand-in (see vi/refrender/cli.h for the command line).
#include <windows.h>

#include <string>
#include <vector>

#include "vi/core/d3d12_agility.h"
#include "vi/core/win.h"
#include "vi/refrender/cli.h"

VI_D3D12_AGILITY_SDK_EXPORTS()

int wmain(int argc, wchar_t** argv) {
  std::vector<std::string> args;
  for (int i = 1; i < argc; ++i) args.push_back(vi::to_utf8(argv[i]));
  return vi::refrender::run_cli(args);
}
