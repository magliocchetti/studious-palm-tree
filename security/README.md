# security/ - dependency quarantine and offline data intake

All tools are stdlib-only Python and are run with the isolated project interpreter
(`.venv/Scripts/python.exe -I ...`). None of them ever executes, imports, builds or installs content
they inspect. Tests: `.venv/Scripts/python.exe -I -m pytest tests/python -q` (CTest: `python_tools`).

Third-party material reaches `third_party/` (git-ignored) by exactly two paths:

| Path | For | Checks | Record |
|---|---|---|---|
| `tools/fetch_deps.py` | vendor packages (NuGet, a GitHub release, a git tag, AMD's ISA XML) listed in `config/deps.manifest.json` | registry digest (or a trust-on-first-use pin), Authenticode of every PE file, Defender scan, safe extraction | `config/deps.lock.json`, `DEPENDENCY_AUDIT.md` §1 |
| quarantine -> audit -> promote (§1 below) | source trees cloned from GitHub | static audit, optional Defender scan, owner review, tree-digest check at promotion | `audit_reports/<name>.json`, `DEPENDENCY_AUDIT_LOG.jsonl`, `DEPENDENCY_AUDIT.md` §4–§5 |

State at parking (2026-12-11): two source trees are promoted because they are build inputs,
`third_party/GameTechDev__PresentMon` (v2.6.1) and `third_party/GPUOpen-Tools__isa_spec_manager`
(test-only oracle); 23 reference clones stay in `third_party/_quarantine/` as read-only references
that are never built. Details: `DEPENDENCY_AUDIT.md`.

## 1. Third-party code: quarantine -> audit -> promote

```text
third_party/_quarantine/<name>/      clone here first (e.g. owner__repo); nothing builds from here
security/audit_reports/<name>.json   latest audit report (overwritten per audit; promotion adds a record)
security/DEPENDENCY_AUDIT_LOG.jsonl  append-only log: one JSON record per audit / promotion / refusal
```

1. **Clone into quarantine** (never straight into `third_party/`): shallow, without hooks, LFS
   smudging or submodules:

   ```bash
   GIT_LFS_SKIP_SMUDGE=1 GIT_TERMINAL_PROMPT=0 git -c core.hooksPath=NUL -c submodule.recurse=false \
     clone --depth 1 --no-recurse-submodules [--branch <tag>] <url> third_party/_quarantine/<owner>__<repo>
   ```

2. **Audit** (static, read-only):
   `.venv/Scripts/python.exe -I security/audit_repo.py [audit] <name> [--defender] [--no-git]`
   - magic-byte detection of executables (PE/ELF/Mach-O/LNK: **HIGH**) and archives/bytecode (MEDIUM),
     regardless of file extension
   - suspicious text: encoded PowerShell, IEX download cradles, certutil/bitsadmin/mshta/rundll32/
     regsvr32 abuse, schtasks / Run-key persistence, Defender exclusions or tampering, `curl | sh`,
     `eval(atob(...))`, base64 blobs > 2 KB, browser-credential / wallet / Discord / Telegram paths,
     Discord webhooks, paste sites, IP-literal URLs. Some rules are one level lower in documentation.
   - build hooks: CMake `file(DOWNLOAD)` / `ExternalProject` / `FetchContent` / `execute_process`,
     `setup.py` / `pyproject.toml` backends, npm install scripts, GitHub workflows (secrets + network,
     `pull_request_target`), MSBuild `Exec` / build events / inline tasks, VS Code `folderOpen` tasks;
     git submodule URLs are listed
   - **agent-instruction files** (`CLAUDE.md`, `AGENTS.md`, `GEMINI.md`, `.cursorrules`, `.cursor/rules/`,
     `.github/copilot-instructions.md`, `.windsurfrules`, `.claude/`, `.mcp.json`, ...): MEDIUM - they are a
     prompt-injection surface for coding agents working in this repo
   - git metadata read from `.git` files (remotes, HEAD); `git rev-list --count HEAD` is the only git
     command run, pinned to the repo's own `.git` (`--git-dir`, never the enclosing checkout), with
     fsmonitor/hooks disabled, and is skipped if `.git/config` contains keys that can execute programs
     (those, and any active hook, are HIGH)
   - content the audit could not see (a directory that cannot be listed, a file that cannot be read) is
     HIGH (`unauditable`): it is never promoted silently
   - `--defender`: Microsoft Defender custom scan (`MpCmdRun -Scan -ScanType 3 -File <dir> -DisableRemediation`)

   Exit code **1 if any HIGH finding**, else 0 (2 for an invalid name or a missing directory).
   Verdict: BLOCK (HIGH) / REVIEW (MEDIUM) / PASS.
3. **Review** the report. HIGH findings must be understood (e.g. a prebuilt `.exe` in a tools folder);
   deleting a file to clear one is an owner decision, recorded in `DEPENDENCY_AUDIT.md`.
4. **Promote**: `.venv/Scripts/python.exe -I security/audit_repo.py promote <name>`
   - refused if the destination already exists, there is no report, the report does not describe this
     quarantine directory, the latest report has HIGH findings, or the tree changed since the audit
     (SHA-256 tree digest re-checked). HIGH findings can be overridden only with
     `--force --justification "..."` (recorded). A Defender exit code 2 (a threat or a scan error;
     MpCmdRun does not tell them apart) can never be forced.
   - agent-instruction files are renamed to `<file>.quarantined-agent-instructions` *before* the move,
     so they are never live under `third_party/`; the renames are recorded in the report and the log.
   - then `third_party/_quarantine/<name>` becomes `third_party/<name>` in **one atomic rename**. If
     the rename fails (on Windows, typically because another process, such as an editor's Git
     integration, holds a handle inside the tree), the agent-file renames are rolled back and the
     promotion is refused; there is never a copy-and-delete fallback. A failed rename is reported as
     `[WinError n] strerror` without the paths. Every record written to the report and the log, and
     every console message, has the repository root replaced by `<repo>`, an audited directory
     outside the repository (`audit <name> --path <dir>`, other than the quarantine directory) by
     `<target>`, and the user profile directory (from `USERPROFILE` / `HOME`) by `<home>`. The one
     exception is audit's "repository directory not found" message: a nonexistent `--path` outside
     the repository and the profile is shown unredacted (resolved to an absolute path).

## 2. Raw dumps: `tools/ingest_dump/ingest_dump.py`

`.venv/Scripts/python.exe -I tools/ingest_dump/ingest_dump.py [--root dumps/raw] [--out dumps/analysis] [--verify SHA256SUMS]`

Read-only, title-agnostic inventory: Defender scan of the root (MpCmdRun exit 2, a threat or a scan
error -> abort; `--no-defender` to skip), sorted walk, streaming SHA-256 with a resumable cache
(`hashcache.json`, keyed by relpath + size + mtime; `--rehash` ignores it), magic-byte format
identification, entropy labels, bounds-checked ELF/PE header parsing. Outputs `manifest.json`,
`modules.json` (ELF/PE candidates for the recompiler), `SUMMARY.md`. `--verify` checks a
sha256sum-style file (`<hex>  <relpath>`, paths relative to `--root`). Signed/encrypted containers
(SELF, PKG, XVD) are only reported: this toolkit does not decrypt; supply decrypted executables you
are legally entitled to. The output directory may not lie inside the input.

## 3. Reference docs: `tools/ingest_ref_docs/`

```bash
.venv/Scripts/python.exe -I tools/ingest_ref_docs/ingest_ref_docs.py --zip docs.zip [--name NAME] [--provenance public]
.venv/Scripts/python.exe -I tools/ingest_ref_docs/ingest_ref_docs.py --dir third_party/_quarantine/microsoft__DirectX-Specs --name dx-specs --provenance public
.venv/Scripts/python.exe -I tools/ingest_ref_docs/ingest_ref_docs.py --list
.venv/Scripts/python.exe -I tools/ingest_ref_docs/query.py "enhanced barriers" [--source NAME] [-n 10]
```

- `--zip`: Defender scan first (fails closed; `--no-defender` to skip explicitly), then only
  `.md .markdown .txt .rst .html .htm .json .yaml .yml .csv` members are extracted to
  `ref_docs_local/sources/<name>/`. Absolute paths, drive letters, `..`, `:` (ADS), reserved device
  names, symlinks and encrypted members are rejected; zip-bomb limits (`--max-files 200000`,
  `--max-total-bytes 4 GiB`, `--max-file-bytes 64 MiB`, `--max-ratio 200`) are enforced from the
  central directory *and* while streaming.
- `--provenance` is `public` or `unknown` (default). `--list` shows the indexed sources and
  `--remove NAME` drops one from the index (and its extracted copy, if any).
- Index: `ref_docs_local/index.sqlite` (SQLite FTS5; Markdown-heading-aware 2-4 KB chunks). The whole
  `ref_docs_local/` tree is git-ignored and must stay local.
- **Provenance gate**: names / top-level paths matching confidential console-SDK patterns (GDKX, XDK,
  Scarlett, Prospero, Orbis, PS5 SDK, PS4 SDK, NDA) are refused: that is confidential licensee
  material and indexing it would break clean-room separation. Only a licensed user may override with
  `--licensed-confidential --attest "<who / which agreement / why>"`; the source is then recorded as
  `licensed-confidential`, and `query.py` hides it unless `--include-confidential` is given.
  Re-ingesting a licensed-confidential source requires the override again (never a silent downgrade).
  **Clean-room implementers must never consult licensed-confidential sources.**

Exit codes: ingest_ref_docs 0 ok / 2 usage / 3 refused by provenance gate / 4 Defender / 5 zip-bomb
limits; query 0 hits / 1 no hits / 2 usage.

## 4. Toolchain integrity: `tools/security/toolchain_integrity.py`

`.venv/Scripts/python.exe -I tools/security/toolchain_integrity.py [--channel URL]`

Compares every installed MSVC STL/CRT header with Microsoft's official
`Microsoft.VC.<major>.<minor>.CRT.Headers.base` package (downloaded from the Visual Studio channel
manifest, SHA-256 verified) and writes `security/TOOLCHAIN_INTEGRITY.json`. It never modifies the
Visual Studio installation: an official copy of a corrupt header goes only to the project-local
`build/toolchain_overlay/msvc_include/`, which `tools/devenv.py` prepends to `INCLUDE` with a warning
on every use. Exit 0 clean, 2 corrupt file found, 1 with a one-line error when the check cannot run
(no Visual Studio found by `vswhere`, a download fails, the channel or manifest lacks the expected
item, the SHA-256 does not match, or a package member would land outside
`third_party/msvc_headers/<version>/`). The 2026-12-09 incident that motivated it is resolved (303
identical, 0 corrupt, no overlay): `DEPENDENCY_AUDIT.md` §2.
