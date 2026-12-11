# Scope boundary and legal context

This file records what studious-palm-tree may and may not use or do, and why, so that later work
does not drift. The code is title-agnostic: a game is described by a data manifest in
`config/games/`, never by code. For example, GTA VI's official PC release needs a new manifest that
cites its settings path, not a new build of this project.

## What this project is

A Windows 11 toolkit characterised and tuned for one machine (Core Ultra 7 258V, Arc 140V, 32 GiB
of shared memory), with two tracks:

- **Track A, `vi_tune`:** measures frame times and power from outside a game (thermal throttling
  only through proxies: this machine exposes no temperature sensor without admin rights) and finds
  the best settings for this laptop with paired, repeated runs. It is validated on an in-tree D3D12
  stand-in renderer and meant for official PC releases the owner owns. How it touches a game is
  limited on purpose (see "How Track A touches a game" below).
- **Track B, a console-translation study:** an x86-64 patcher and ISA bridge, and an RDNA2 shader
  decoder → IR → interpreter → HLSL/DXIL backend. Its test inputs are created in this repository
  (in-tree PE guests, random CPU states, and 15 original OpenCL kernels compiled with open-source
  clang for gfx1030), plus this machine's own Windows `kernel32.dll` and `ntdll.dll`, read from
  disk by the PE-parser and patcher tests. This is general-purpose technology in the same category
  as open-source emulators and compatibility layers; it translates no console title and contains no
  console SDK material.

## Visibility and licence

**Revision 2026-12-11: public.** The owner made the repository public on 2026-12-11, after the
checklist at the end of this file was closed. The 2026-12-09 revision below is kept as the record
of the private phase.

**Revision 2026-12-09: private now, public portfolio release when complete.** The repository was
private when checked through the GitHub API on 2026-12-09, and it will be made public when the work
is complete; the owner decides when (checklist at the end). Everything is therefore written to be
publishable at every commit. Rules about *what material may be used at all* do not depend on
visibility.

**Licence (chosen 2026-12-11):** code under Apache-2.0 (`LICENSE`, attribution in `NOTICE`);
documentation and measurement data under CC BY 4.0 (`NOTICE`, `README.md`); citation metadata in
`CITATION.cff`; third-party components in `THIRD_PARTY_NOTICES.md`.

### Allowed

1. **GPL/copyleft projects may be read for ideas, never copied.** Publishing would trigger
   copyleft obligations, so KytyPS5, AnyPS5, shadPS4, SharpEmu, Prosperity, WinDurango, XValkyrie
   and Cxbx-Reloaded are architecture references only (cited in docs); all code here is original
   and licensed Apache-2.0. Permissive code may be reused with its licence notice kept and recorded
   in `THIRD_PARTY_NOTICES.md`. Their prebuilt binaries and auto-updaters are never run.
2. **Title-specific work on games the owner legitimately owns** — e.g. tuning an official PC
   release on this hardware from outside the process. No game assets/data/logos are committed;
   game names appear only as compatibility targets ("works with"), never in the project's branding.
3. **Unlicensed-but-public code (e.g. CodeWalker)** may be read for understanding; not copied.
4. **Public `microsoft/GDK`:** the owner's call — downloading it means accepting Microsoft's GDK
   EULA (which binds on download). Microsoft Learn docs remain the default; so far the GDK is
   referenced by URL only (`security/DEPENDENCY_AUDIT.md` §3).

### Hard lines (unchanged)
1. **No leaked or pirated game builds** — including the leaked GTA VI Xbox Series build that every
   current GTA VI "PC port" is built from (Take-Two's DMCA notice of 2026-12-01 disabled ~2.7k such
   repositories: <https://github.com/github/dmca/blob/master/2026/12/2026-12-01-take-two.md>,
   <https://github.com/github/dmca/blob/master/2026/12/2026-12-01-take-two-6.md>).
2. **No leaked NDA SDK material** — GDKX, PS4/PS5 SDK docs/headers/libraries, from any mirror
   (including third-party file mirrors). `tools/ingest_ref_docs` keeps refusing such archives.
3. **No code derived from 1 or 2** — the VIctory / leak-port family is neither cloned nor read
   (metadata-only checks are used to reject it).
4. **No decryption / DRM-circumvention code.** `tools/ingest_dump` detects encrypted containers
   (SELF, PKG, XVD) and reports them; it contains no decryption code.

Malware scanning ("biohazard-lab" hygiene) is applied to *everything* that enters the machine, but
it addresses infection risk only — it cannot make unlawfully obtained material usable. Reference
documents indexed with provenance `licensed-confidential` are never read (`CLAUDE.md`).

## How Track A touches a game

The rules below are enforced in code, so a reader can check them rather than trust them.

| Area | Rule | Where it is enforced |
|---|---|---|
| Settings | Only the game's own settings files are changed, and only knobs that learn mode observed on this machine (or that the in-tree renderer defines) may be written; a fact from a cited source alone is never writable, and unverified leads are read-only. Every change is journaled before it is made and can be undone (`vi_tune recover`). | provenance rules in `src/tune/include/vi/tune/manifest.h`; manifests in `config/games/`; `src/tune` settings transactions and undo journal |
| Launch | A title with kernel anti-cheat is never launched directly: the manifest loader rejects a kernel-anti-cheat manifest with a direct launch mode or a process tier above T2. The GTA V manifests use the `manual` mode (the owner presses Play in the platform launcher) and mark GTA Online `forbidden_for_sweeps`. A platform-URI launch never obtains a process handle, and `vi_tune` refuses to launch anything while elevated. Direct launch is only for programs without anti-cheat, such as the stand-in renderer. | `src/tune/include/vi/tune/manifest.h`; `config/games/gtav_*.json`; `src/procctl/include/vi/procctl/launch.h` |
| Process control | Limited rights only. Anti-cheat titles are capped at tier T2 (query plus `SetProcessDefaultCpuSets`). No tier holds VM read/write/operation, thread-creation, handle-duplication or suspend/resume rights; procctl never enables the debug privilege, never opens threads of other processes, never uses hard affinity or undocumented registry keys. | `src/procctl/include/vi/procctl/procctl.h` (rights checked by `static_assert`) |
| Measurement | Frame times come from ETW events (Intel's MIT-licensed PresentMon `PresentData` library) and power from OS and driver telemetry without admin rights. Nothing reads or writes game memory, and nothing is injected into a game. | `src/capture`, `src/telemetry` |
| Other processes | Background shaping and power-mode changes stay off unless the owner opts in for a run or sweep, and a dry-run diff is shown first; system, input and anti-cheat processes are never shaped. | `vi_tune --shape`, `--power-mode`; `src/procctl/include/vi/procctl/shaper.h` |

## Rejected inputs from the original (LLM-generated) brief

Repository verdicts in full: `docs/KNOWLEDGE_INDEX.md` §4.

| Item | Finding (2026-12-09, GitHub API) |
|---|---|
| `Snatukins/victory-render-lab` | Non-fork copy of DMCA-disabled GTA VI port code; owner display name "EAC Bypasser 123"; `-ExecutionPolicy Bypass` launcher. **Rejected.** |
| `MRSEEO/VIctory-Intel-Arc` | Non-fork copy of three DMCA-disabled repos; squashed history (3 commits / 7.9 MB). **Rejected.** |
| `heydemoura/PS5_Longshot` | Opposite direction (PC→PS5 homebrew); affiliate ad in README. **Irrelevant.** |
| `nullbrik/RageForge`, `Sahilg93/arm64-recompiler` | **Do not exist** (HTTP 404) — fabricated by the generating model. |
| "Leaked SDK archives" (`2026.10-GDKX-MarkdownDocsOnly.ZIP`) | Confidential licensee material — **refused**. |

## Practical facts that matter regardless of legality

As of 2026-12-09; sources in `docs/KNOWLEDGE_INDEX.md` §6.

* GTA VI shipped on 2026-11-19 on PS5 and Xbox Series X|S only. No PC version had been announced
  (a Q1 2027 window was unconfirmed press reporting). This project waits for the official PC
  release; it supports no other way of running the game on this laptop.
* There is no public way to decrypt retail Xbox Series X|S packages, and running PS5 titles outside
  the console needs decrypted dumps from jailbroken consoles.
* On paper the PS5 GPU has 2.6× this laptop's FP32 throughput (10.28 vs 3.99 TFLOPS) and 3.3× its
  memory bandwidth (448 vs 136.5 GB/s); the best FP32 rate measured here is 2.54 TFLOPS
  (`config/hardware_profile.json`). By these numbers, even a working translation layer could not
  make a 30 fps PS5 workload run smoothly here at console settings (reasoning, not a measurement).

## Before the repository goes public (checklist)

The owner decides when to make the repository public. Status on 2026-12-11:

- [x] **Licence.** Apache-2.0 for code (`LICENSE`, `NOTICE`), CC BY 4.0 for documentation and
  measurement data (`NOTICE`, `README.md`), `CITATION.cff`, `THIRD_PARTY_NOTICES.md`.
- [x] **Neutral name.** The repository and the code are named studious-palm-tree (commit
  `3040149`); no "VI", "GTA" or Rockstar mark in the name, and there is no logo. The `vi_` code
  prefix and the `VI_*` build options are kept from the working title VI-NATIVE (`README.md`
  explains this). `README.md` and `NOTICE` state that the project is not affiliated with the
  trademark owners. Before the flip, `git grep -n -i "vi-native"` should list only historical
  records and the hash-locked corpus shim `tests/gpu_corpus/vi_amdgcn.h`.
- [x] **No game assets.** Tracked files include no images or game file formats (`git ls-files`,
  checked on 2026-12-11); game manifests ship only facts with a cited source, plus leads marked
  unverified and read-only.
- [x] **Commit identity.** All commits on all branches use the GitHub `noreply` address as author
  and committer (`git log --all --format='%ae|%ce'`: 13 of 13 on 2026-12-11, before the self-audit
  commit, which uses it too). Keep it for new commits.
- [x] **History sweep.** On 2026-12-11 a pattern check of `git log --all -p` (178,778 lines) found
  no `C:\Users\...` path other than placeholders; no e-mail address other than the GitHub
  `noreply` addresses and two test strings; no token or private-key pattern (GitHub tokens, AWS
  access keys, PEM private keys, Slack tokens); no Windows user SID, MAC address, serial number or
  computer name; and, as the only binary files ever committed, the 15 gfx1030 corpus objects in
  `tests/gpu_corpus/out/` (built from the repository's own kernels). A full read of everything
  that exists only in history (the 4 files deleted since, the 2,992 lines removed on `main`, and
  the 320 lines unique to the unmerged `wip/phase1-wave1` commit) found no secrets, personal data,
  vendor documents or SDK binaries. Two notes of the 2026-12-09 reference audit named a
  third-party repository owner and an owner's employer (public GitHub profile data); they are
  removed from the current tree, and the history, which keeps them, was not rewritten. The
  superseded `wip/phase1-wave1` branch (every file it added is on `main` in reviewed form) was
  deleted locally and on the remote.
- [x] **Self-audit.** Audit a fresh clone, so that only committed files are scanned (the audit
  walks the whole directory, which in the working tree includes `third_party/` and `build/`). The
  tool writes and prints paths redacted: the repository root as `<repo>`, an audited directory
  outside the repository as `<target>` and the user profile directory as `<home>`, so no absolute
  user path reaches the report wherever the clone sits. The git-ignored `build/` keeps the clone
  out of `git status`. The report and log entry it writes under `security/` are the record to
  commit:

  ```bash
  git clone --no-local . build/spt-audit
  .venv/Scripts/python.exe -I security/audit_repo.py audit studious-palm-tree --path build/spt-audit
  rm -rf build/spt-audit
  ```

  Run on the parking commit `2870283` (2026-12-11; the report
  `security/audit_reports/studious-palm-tree.json` and its entry in
  `security/DEPENDENCY_AUDIT_LOG.jsonl` are committed): 71 HIGH, 61 MEDIUM and 22 LOW findings in
  687 files, verdict BLOCK, which is expected for this repository. Every HIGH finding is explained:
  43 are the audit tool's own detection patterns (`security/audit_repo.py`), 8 its test fixtures
  (`tests/python/test_audit_repo.py`), 1 a rule description in `security/README.md`, 4 quotations of
  third-party findings in committed reports (`security/audit_reports/`), and 15 the gfx1030 corpus
  objects. The MEDIUM findings include this project's own `CLAUDE.md` (an agent-instruction file).
  An earlier trial on commit `3040149` gave the same counts in 669 files. Re-run before the flip,
  on `19b099c`: 166 HIGH, 95 MEDIUM and 29 LOW in 688 files. Every finding beyond the counts above
  is in the committed report of the previous run, which quotes each flagged line; every other file
  has the same counts as on `2870283`. That re-run's report is therefore not committed (each run
  would flag the previous report again). When re-running later, compare the per-file counts
  outside `security/audit_reports/studious-palm-tree.json`.
- [x] **CI: none, by decision (2026-12-11).** No CI is configured (no `.github/workflows/`): the
  gates need this laptop's Arc GPU, live ETW capture and the pinned toolchain, and the project is
  parked, so the local gate runs recorded in `STATE.md` are the evidence. If CI is wanted later:
  GitHub Actions on a Windows runner that fetches dependencies, builds, and runs the tests that
  need neither the Arc GPU nor live ETW capture; GPU and live-capture tests stay documented as
  local-only. The ctest labels `gpu` and `live` mark such tests; confirm that every one carries a
  label before relying on them. Whether hosted Windows runners provide the MSVC toolset
  `tools/devenv.py` expects is (unverified).
- [x] **Make the repository public** — the owner's decision, taken on 2026-12-11; the repository
  was made public right after commit `19b099c` was pushed. Checked from a logged-out client the
  same day: GitHub shows the Apache-2.0 licence and "Cite this repository", and `main` is the
  only branch.
