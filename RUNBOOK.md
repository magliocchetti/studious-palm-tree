# RUNBOOK

## 1. Inputs and where they go

| Input | Drop it here | What happens | Notes |
|---|---|---|---|
| Binaries / data you are entitled to analyze (your own builds, homebrew, test ELF/PE, open-source game builds) | `dumps/raw/` (any sub-folders) | `tools/ingest_dump/ingest_dump.py` Defender-scans, SHA-256s, classifies formats, parses ELF/PE metadata, flags encrypted containers → `dumps/analysis/` | Never modified. Git-ignored. **Not for leaked builds or commercial titles you intend to port** (`docs/SCOPE_AND_LEGAL.md`). Optional checksum file: `dumps/raw/SHA256SUMS` (`<hex>  <relpath>`). |
| Public documentation archives (`.zip` of Markdown/HTML/text — e.g. Microsoft Learn exports, specs) | `ref_docs_local/inbox/` | `tools/ingest_ref_docs/ingest_ref_docs.py --zip <file>` Defender-scans, extracts text-only (zip-slip/zip-bomb safe) into `ref_docs_local/sources/`, indexes into SQLite FTS5 | Confidential console-SDK docs (GDKX, PS4/PS5 SDK) are **refused** by design. |
| Public doc trees already on disk (e.g. `third_party/DirectX-Specs`) | — | `ingest_ref_docs.py --dir <path> --name <name>` | Query: `tools/ingest_ref_docs/query.py "<terms>"` |

Commands (from the repo root):
```
.venv/Scripts/python.exe -I tools/ingest_dump/ingest_dump.py --root dumps/raw
.venv/Scripts/python.exe -I tools/ingest_ref_docs/ingest_ref_docs.py --zip ref_docs_local/inbox/<file>.zip --name <name>
.venv/Scripts/python.exe -I tools/ingest_ref_docs/query.py "ExecuteIndirect" -n 10
build/release/bin/vi_recomp.exe info <binary>      # then: cfg / scan / disasm / lift
```

## 2. What `CONTINUE` does

`CONTINUE` resumes the **title-agnostic** roadmap (`docs/ROADMAP.md`) from the first unchecked item
in `STATE.md` §"Next". Each iteration follows the loop below and ends with a commit + `STATE.md`
update. It does **not** start any game-specific port.

```
Analyze ──► Implement ──► Build ──► Test (unit + differential) ──► Run probes/benchmarks ──► Review ──► Commit
   ▲                                                                                              │
   └──────────────────────────────── STATE.md "Next" list ◄──────────────────────────────────────┘
```

Gates per iteration: green `devenv.py build release`; `pytest tests/python` green; no new
`/W4` warnings in project code; any performance claim backed by a `hw_probe` / PIX / PresentMon
measurement on AC power; dependency changes go through `fetch_deps.py` or quarantine → audit → promote.

## 3. Maintenance

* **Repair Visual Studio** (Installer → Visual Studio Community 2026 → More → Repair), then run
  `tools/security/toolchain_integrity.py`; when it reports 0 corrupt files delete
  `build/toolchain_overlay/` (devenv stops warning).
* Driver updates: re-run `hw_probe` and diff `config/hardware_profile.json` (SM level, Work Graphs,
  LinAlg support are driver-dependent).
* Dependency bumps: edit `config/deps.manifest.json`, run `fetch_deps.py`, review the lock diff.
