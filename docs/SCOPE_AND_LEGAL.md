# Scope boundary & legal context

This file records *why* the project is title-agnostic, so later sessions don't drift.

## What this project is

A native Windows 11 runtime + x86-64 binary-analysis toolkit, characterized and tuned for one
machine (Core Ultra 7 258V / Arc 140V / 32 GB UMA). It is general-purpose technology in the same
category as open-source emulators and compatibility layers: hardware probing, a D3D12/Xe2 backend,
a hybrid-core job system, guest memory management, ELF/PE loaders, CFG recovery, ISA-compatibility
patching, a C++ lifter with differential testing, and file-inventory/doc-indexing tools.

## Revision 2026-12-09: private now, public portfolio release when complete

The repo is private today (verified via the GitHub API) and will be made public once the work is
complete. Everything is therefore written to be publishable at every commit. Rules about *what
material may be used at all* do not depend on visibility.

### Allowed
1. **GPL/copyleft projects may be read for ideas, never copied.** Publishing would trigger
   copyleft obligations, so KytyPS5, AnyPS5, shadPS4, SharpEmu, Prosperity, WinDurango, XValkyrie
   and Cxbx-Reloaded are architecture references only (cited in docs); all code here is original
   (planned license: Apache-2.0). Permissive code may be reused with notices kept. Their prebuilt
   binaries and auto-updaters are never run.
2. **Title-specific work on games the owner legitimately owns** — e.g. tuning an official PC
   release on this hardware from outside the process. No game assets/data/logos are committed;
   game names appear only as compatibility targets ("works with"), never in the project's branding.
3. **Unlicensed-but-public code (e.g. CodeWalker)** may be read for understanding; not copied.
4. **Public `microsoft/GDK`:** the owner's call — downloading it means accepting Microsoft's GDK
   EULA (which binds on download). Microsoft Learn docs remain the default.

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
it addresses infection risk only — it cannot make unlawfully obtained material usable.

## Rejected inputs from the original (LLM-generated) brief

| Item | Finding (2026-12-09, GitHub API) |
|---|---|
| `Snatukins/victory-render-lab` | Non-fork copy of DMCA-disabled GTA VI port code; owner display name "EAC Bypasser 123"; `-ExecutionPolicy Bypass` launcher. **Rejected.** |
| `MRSEEO/VIctory-Intel-Arc` | Non-fork copy of three DMCA-disabled repos; squashed history (3 commits / 7.9 MB). **Rejected.** |
| `heydemoura/PS5_Longshot` | Opposite direction (PC→PS5 homebrew); affiliate ad in README. **Irrelevant.** |
| `nullbrik/RageForge`, `Sahilg93/arm64-recompiler` | **Do not exist** (HTTP 404) — fabricated by the generating model. |
| "Leaked SDK archives" (`2026.10-GDKX-MarkdownDocsOnly.ZIP`) | Confidential licensee material — **refused**. |

## Practical facts that matter regardless of legality

* GTA VI shipped 2026-11-19 on PS5 and Xbox Series X|S only; no PC version announced (a Q1 2027
  window is press rumor only). An official PC release will outperform any port on this laptop.
* No public method decrypts retail Xbox Series X|S packages; PS5 dumping requires a jailbroken
  console on exploitable firmware.
* This laptop's GPU is ~2.6× weaker in FP32 and ~3.3× lower in memory bandwidth than a PS5
  (`docs/ARCHITECTURE.md` §2). Even a working translation layer cannot make a 30 fps PS5 workload
  "ultra-smooth" here.

## Before the repository goes public (checklist)
- [ ] Choose the license (recommended Apache-2.0) and add `LICENSE` + `THIRD_PARTY_NOTICES.md`.
- [ ] Rename the project to neutral branding (no "VI"/"GTA"/Rockstar marks in name, logo or repo).
- [ ] Commit identity: use the GitHub `noreply` address (rewrite history before first public push).
- [ ] `git log -p` sweep: no secrets, no local paths with personal data, no vendor PDFs/SDK binaries.
- [ ] Re-run `security/audit_repo.py --path .` on the repo itself; zero HIGH findings.
- [ ] CI (GitHub Actions, windows-latest): build + CPU-only tests; GPU tests documented as local-only.
