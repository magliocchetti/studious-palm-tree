#!/usr/bin/env python3
"""Phase 1 measurement campaign (docs/PHASE1_DESIGN.md "campaign", wave 5) - one command, about an hour.

    .venv/Scripts/python.exe -I tools/campaign/run_campaign.py [--quick] [--only M2,M4,...] [--out DIR]
                                                               [--idle-minutes N] [--publish] [--allow-power-mode]

What it does, in order:
  1. Refuses to start when a tool is missing from build/release/bin; records the git commit, the dirty flag and the
     binaries' timestamps/hashes (and warns when they are older than their sources).
  2. Read-only preflight: `vi_tune doctor --json` and `vi_telemetry_probe --env` archived, AC power
     (GetSystemPowerStatus), running apps that make a run NOT QUIET (VS Code, browsers, Teams, Zoom, the WSL VM, build
     tools, ...), Defender / WSL state from doctor, then an idle wait (default 10 min; 0 with --quick) with the system
     CPU busy share measured over it. Nothing is closed, killed or changed: the owner fixes what the preflight lists
     (e.g. `wsl --shutdown`) and starts the campaign again.
  3. Prints the plan and an ETA, then runs M1-M8 and M10 (M9, the GTA V rehearsal, is recorded as manual/skipped).
     Every refrender window is non-activating; children use VI_DATA_DIR=<run>/data, so the owner's settings and
     vi_tune journal are never touched. Ctrl+C finishes the current step and still writes the summary.
  4. Writes <run>/summary.json + summary.md with a banner: QUIET, NOT QUIET (with reasons) or SMOKE (--quick).
  5. --publish copies the summary to docs/measurements/<date>_<run id>.md/.json (and M1's regenerated profile to
     config/hardware_profile.json + docs/HARDWARE_PROFILE.md) ONLY for a quiet, full, complete run with no failed
     measurement, a clean tree and fresh binaries; otherwise it refuses (exit 3) and says why.

Exit codes: 0 done, 1 a measurement failed, 2 usage / missing tools / non-empty --out, 3 publish refused,
130 stopped by Ctrl+C. stdlib only; run with the project venv in isolated mode (-I).
"""
from __future__ import annotations

import sys
from pathlib import Path

# `python -I` does not put the script directory on sys.path: add it explicitly for the sibling package.
sys.path.insert(0, str(Path(__file__).resolve().parent))

from campaign_lib.cli import main  # noqa: E402

if __name__ == "__main__":
    sys.exit(main())
