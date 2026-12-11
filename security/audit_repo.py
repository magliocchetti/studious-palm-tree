#!/usr/bin/env python3
"""audit_repo -- static, pre-execution audit of a third-party repository held in quarantine.

NEVER executes, imports, builds or installs anything from the audited tree. Files are only read.
The single external program it may run is `git rev-list --count HEAD` (read-only, with fsmonitor and
hooks disabled, and skipped entirely when the repository's own git config is suspicious), plus an
optional Microsoft Defender custom scan (--defender).

Checks
  a. executables (PE/ELF/Mach-O/LNK) and archives anywhere in the tree, by MAGIC BYTES (not extension)
  b. suspicious text patterns (encoded PowerShell, IEX download cradles, LOLBins, persistence,
     Defender tampering, curl|sh, eval(atob()), large base64 blobs, infostealer paths for browser /
     wallet / Discord / Telegram data, webhook and paste-site URLs, IP-literal URLs)
  c. build-system network/exec hooks (CMake file(DOWNLOAD)/ExternalProject/FetchContent/
     execute_process, setup.py/pyproject build hooks, package.json install scripts, GitHub workflows
     using secrets with network fetches, MSBuild Exec/inline tasks, VS Code folderOpen tasks) and git
     submodule URLs
  d. agent-instruction files (CLAUDE.md, AGENTS.md, GEMINI.md, .cursorrules, .cursor/rules,
     .github/copilot-instructions.md, .windsurfrules, ...) -- a prompt-injection surface: MEDIUM
  e. git metadata (remote URLs, HEAD, commit count; dangerous .git/config keys; active hooks)
  f. optional Defender scan (--defender)

Usage
  .venv/Scripts/python.exe -I security/audit_repo.py [audit] <name> [--path DIR] [--defender] [--no-git]
  .venv/Scripts/python.exe -I security/audit_repo.py promote <name> [--force --justification "..."]

  audit   : writes security/audit_reports/<name>.json, prints a summary, appends a record to
            security/DEPENDENCY_AUDIT_LOG.jsonl. Exit 1 if any HIGH finding, else 0 (2 = usage).
  promote : only if the latest report has no HIGH findings (or --force --justification "..."; a
            Defender scan that reported a threat or a scan error can never be forced) AND the tree
            is byte-identical to the audited one: renames agent-instruction files to
            <file>.quarantined-agent-instructions, then moves third_party/_quarantine/<name> ->
            third_party/<name>. Exit 0 promoted, 1 refused, 2 usage.

  Paths in written records and on the console are redacted: the repository root becomes <repo>,
  an audited directory outside the repository (other than the quarantine directory) <target>,
  and the user profile directory <home>.
"""
from __future__ import annotations

import argparse
import bisect
import datetime as _dt
import hashlib
import ipaddress
import json
import os
import re
import shutil
import subprocess
import sys
import tomllib
from collections import Counter
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Iterator

TOOL_VERSION = "1.0.0"
REPORT_SCHEMA = "vi.audit_repo.report/1"
ROOT = Path(__file__).resolve().parents[1]
QUARANTINE_ROOT = ROOT / "third_party" / "_quarantine"
THIRD_PARTY_ROOT = ROOT / "third_party"
REPORT_DIR = ROOT / "security" / "audit_reports"
AUDIT_LOG = ROOT / "security" / "DEPENDENCY_AUDIT_LOG.jsonl"
DEFAULT_DEFENDER = Path(r"C:\Program Files\Windows Defender\MpCmdRun.exe")
NEUTRALIZED_SUFFIX = ".quarantined-agent-instructions"

HIGH, MEDIUM, LOW, INFO = "HIGH", "MEDIUM", "LOW", "INFO"
SEVERITIES = (HIGH, MEDIUM, LOW, INFO)
_DOWNGRADE = {HIGH: MEDIUM, MEDIUM: LOW, LOW: INFO, INFO: INFO}

NAME_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]{0,127}$")
MAX_TEXT_SCAN = 16 * 1024 * 1024     # text beyond this is hashed but not pattern-scanned
MAX_PER_RULE_PER_FILE = 10
MAX_REPORTED_FINDINGS = 20_000
CONSOLE_LIMITS = {HIGH: 60, MEDIUM: 25}  # findings printed per severity; LOW/INFO stay in the report only
DOC_EXTS = frozenset({".md", ".markdown", ".rst", ".txt", ".html", ".htm", ".adoc"})


def utc_now() -> str:
    return _dt.datetime.now(_dt.timezone.utc).replace(microsecond=0).isoformat().replace("+00:00", "Z")


def _home_dirs() -> list[Path]:
    """The user profile directory as the environment names it (USERPROFILE, HOME), plus its resolved
    form. Read at call time, never hard-coded; a relative value or a filesystem root is ignored,
    because redacting it would rewrite every path."""
    out: list[Path] = []
    for var in ("USERPROFILE", "HOME"):
        value = os.environ.get(var, "").strip()
        if not value:
            continue
        p = Path(value)
        if not p.is_absolute() or p.parent == p:
            continue
        for q in (p, p.resolve()):
            if q not in out:
                out.append(q)
    return out


def _path_forms(p: Path) -> set[str]:
    """Every spelling of p that a record or console line can contain: raw and posix, each also
    JSON-escaped and repr()-escaped-then-JSON-escaped (str(OSError) inside a record)."""
    forms: set[str] = set()
    for raw in (str(p), p.as_posix()):
        forms.update((raw, json.dumps(raw)[1:-1], json.dumps(raw.replace("\\", "\\\\"))[1:-1]))
    return forms


def _redact_paths(text: str, target: Path | None = None) -> str:
    """Replace machine-specific path prefixes so audit records and console output are publishable
    and machine-independent: the repository root becomes "<repo>", `target` (the audited directory,
    passed only when it lies outside the repository, see _redaction_target) becomes "<target>", and
    the user profile directory becomes "<home>".

    promote compares a report's path with the redacted form of the quarantine directory, so it must
    redact with this same function. The longest prefix wins (the repository usually lies inside the
    user profile). A prefix is replaced even when more characters of the same name follow it, so a
    sibling directory such as "<profile>.old" never shows the user name."""
    roots: list[tuple[Path, str]] = [(ROOT, "<repo>")]
    if target is not None:
        roots.append((target, "<target>"))
    roots += [(h, "<home>") for h in _home_dirs()]
    subs: dict[str, tuple[str, str]] = {}
    for root, token in roots:
        for form in _path_forms(root):
            subs.setdefault(form.lower(), (form, token))  # the first root listed wins an identical form
    for form, token in sorted(subs.values(), key=lambda ft: len(ft[0]), reverse=True):
        text = re.sub(re.escape(form), token, text, flags=re.IGNORECASE)
    return text


def _redaction_target(audited: Path, quarantine_dir: Path) -> Path | None:
    """The audited directory, when it is to be redacted as "<target>": a directory outside the
    repository that is not the quarantine directory. A tree inside the repository keeps its
    "<repo>/..." path, and a quarantine directory keeps the path promote matches the report by.
    A filesystem root (the root of a drive such as E:) is never a target: it names no user, and its
    raw form ends in a separator, which would also match the backslash that starts a JSON escape
    sequence and corrupt the record."""
    audited, quarantine_dir = audited.resolve(), quarantine_dir.resolve()
    if audited == quarantine_dir or audited.parent == audited or audited.is_relative_to(ROOT.resolve()):
        return None
    return audited


def _configure_stdio() -> None:
    for s in (sys.stdout, sys.stderr):
        try:
            s.reconfigure(errors="backslashreplace")  # type: ignore[union-attr]
        except (AttributeError, ValueError):
            pass


# =============================================================================================
# Text rules
# =============================================================================================
@dataclass(frozen=True)
class Rule:
    id: str
    severity: str
    message: str
    regex: re.Pattern[str]
    doc_downgrade: bool = False  # one level lower inside documentation (.md/.rst/.txt/.html)


def _ri(p: str) -> re.Pattern[str]:
    return re.compile(p, re.IGNORECASE)


# Path separator between two components: \ or / in one literal, or split across string literals
# ('a', 'b' / "a" + "b" / 'a' / 'b') as in os.path.join / pathlib code.
_SEP = r"(?:[\\/]+|['\"]\s*[,+/]\s*['\"])"

RULES: list[Rule] = [
    Rule("ps_encoded_command", HIGH, "PowerShell -EncodedCommand (obfuscated command line)",
         _ri(r"\b(?:powershell|pwsh)(?:\.exe)?\b[^\n]{0,300}?\s[-/](?:e|ec|en|enc\w*)\s+['\"]?[A-Za-z0-9+/]{16,}={0,2}"
             r"|(?<![\w-])-encodedcommand\b")),
    Rule("download_cradle", HIGH, "download-and-execute cradle (IEX/Invoke-Expression + web download)",
         _ri(r"(?:\biex\b|invoke-expression)[^\n]{0,300}?(?:downloadstring|downloadfile|invoke-webrequest|\biwr\b"
             r"|invoke-restmethod|\birm\b|net\.webclient)"
             r"|(?:downloadstring|invoke-webrequest|\biwr\b|invoke-restmethod|\birm\b)[^\n]{0,300}?\|\s*(?:iex|invoke-expression)\b"),
         doc_downgrade=True),
    Rule("invoke_expression", MEDIUM, "Invoke-Expression / IEX (dynamic code execution)",
         _ri(r"\binvoke-expression\b|(?<![\w-])iex\s*[(\$'\"]|\|\s*iex\b"), doc_downgrade=True),
    Rule("download_cmdlet", MEDIUM, "PowerShell/.NET download primitive",
         _ri(r"\b(?:DownloadString|DownloadFile|DownloadData|Invoke-WebRequest|Invoke-RestMethod|Start-BitsTransfer)\b"
             r"|\bNet\.WebClient\b"), doc_downgrade=True),
    Rule("certutil_abuse", HIGH, "certutil used to decode/download (LOLBin abuse)",
         _ri(r"\bcertutil(?:\.exe)?\b[^\n]{0,200}?[-/](?:decode|decodehex|urlcache|encode|verifyctl)\b"),
         doc_downgrade=True),
    Rule("bitsadmin", HIGH, "bitsadmin (background download / persistence LOLBin)",
         _ri(r"\bbitsadmin(?:\.exe)?\b"), doc_downgrade=True),
    Rule("mshta", HIGH, "mshta (HTML application host, common malware launcher)",
         _ri(r"\bmshta(?:\.exe)?\b"), doc_downgrade=True),
    Rule("rundll32_url", HIGH, "rundll32 invoked with a URL, script or UNC path",
         _ri(r"\brundll32(?:\.exe)?\b[^\n]{0,300}?(?:https?://|javascript:|vbscript:|\\\\[\w.$-]+\\)")),
    Rule("regsvr32_remote", HIGH, "regsvr32 remote scriptlet (/i:http, scrobj.dll)",
         _ri(r"\bregsvr32(?:\.exe)?\b[^\n]{0,300}?/i:\s*['\"]?(?:https?|ftp)://|\bscrobj\.dll\b")),
    Rule("schtasks_create", HIGH, "scheduled-task creation (persistence)",
         _ri(r"\bschtasks(?:\.exe)?\b[^\n]{0,200}?/create\b|\bRegister-ScheduledTask\b"), doc_downgrade=True),
    Rule("registry_run_key", HIGH, "Run/RunOnce registry autostart (persistence)",
         # \\+ : also matches escaped separators inside C/C#/Python/JS string literals ("...\\Run")
         _ri(r"(?:\breg(?:\.exe)?\s+add\b|\b(?:New|Set)-ItemProperty\b)[^\n]{0,300}?\\+CurrentVersion\\+Run(?:Once|Services)?\b"),
         doc_downgrade=True),
    Rule("defender_exclusion", HIGH, "adds a Microsoft Defender exclusion",
         _ri(r"\b(?:Set|Add)-MpPreference\b[^\n]{0,300}?-Exclusion(?:Path|Process|Extension|IpAddress)\b"
             r"|\\+Windows Defender\\+Exclusions\b")),
    Rule("defender_disable", HIGH, "disables or tampers with Microsoft Defender",
         _ri(r"\bSet-MpPreference\b[^\n]{0,300}?-Disable\w+"
             r"|\bDisable(?:AntiSpyware|AntiVirus|RealtimeMonitoring|BehaviorMonitoring|IOAVProtection|ScriptScanning"
             r"|BlockAtFirstSeen)\b|\bsc(?:\.exe)?\s+(?:stop|delete|config)\s+WinDefend\b"
             r"|\bMpCmdRun(?:\.exe)?\b[^\n]{0,100}?-RemoveDefinitions\b")),
    Rule("pipe_to_shell", HIGH, "remote script piped into a shell (curl|bash, wget|sh)",
         _ri(r"\b(?:curl|wget)\b[^\n|;]{0,300}\|\s*(?:sudo\s+(?:-\S+\s+)*)?(?:ba|z|da|k|fi)?sh\b"
             r"|\b(?:ba|z)?sh\s+(?:-c\s+)?['\"]?\$\(\s*(?:curl|wget)\b|\b(?:ba|z)?sh\s+<\(\s*(?:curl|wget)\b"),
         doc_downgrade=True),
    Rule("eval_decoded", HIGH, "executes decoded/obfuscated code (eval(atob(...)) and equivalents)",
         _ri(r"\beval\s*\(\s*(?:window\.)?atob\s*\(|\bFunction\s*\(\s*atob\s*\("
             r"|\beval\s*\(\s*Buffer\.from\s*\([^\n]{0,300}?base64"
             r"|\bexec\s*\(\s*(?:base64\.b64decode|zlib\.decompress|marshal\.loads|codecs\.decode)\s*\("
             r"|\[(?:System\.)?Reflection\.Assembly\]::Load\s*\(")),
    # Case-sensitive on purpose: these are exact on-disk names used by Chromium/Firefox profiles.
    Rule("browser_credentials", HIGH, "browser credential/cookie store path (infostealer indicator)",
         re.compile(r"Login Data|Web Data|cookies\.sqlite|key4\.db|logins\.json"
                    r"|(?:User Data|Chrome|Edge|Brave|Opera)" + _SEP + r"[^\n]{0,80}?Local State|[\"']Local State[\"']")),
    Rule("crypto_wallet", HIGH, "cryptocurrency wallet path (infostealer indicator)",
         _ri(r"\bwallet\.dat\b|\bmetamask\b|nkbihfbeogaeaoehlefnkodbefgpgknn|\bexodus" + _SEP + r"|exodus\.wallet"
             r"|\belectrum" + _SEP + r"wallets\b|\\Ethereum\\keystore\b")),
    Rule("discord_token_store", HIGH, "Discord/Chromium Local Storage leveldb path (token theft indicator)",
         _ri(r"Local Storage" + _SEP + r"leveldb|discord(?:canary|ptb)?" + _SEP + r"Local Storage")),
    Rule("telegram_tdata", HIGH, "Telegram Desktop tdata session path (session theft indicator)",
         _ri(r"Telegram Desktop" + _SEP + r"tdata|[\\/]tdata[\\/]")),
    Rule("discord_webhook", HIGH, "Discord webhook URL (common exfiltration channel)",
         _ri(r"discord(?:app)?\.com/api/webhooks/")),
    Rule("telegram_bot_api", MEDIUM, "Telegram bot API endpoint (possible exfiltration channel)",
         _ri(r"api\.telegram\.org/bot")),
    Rule("paste_site", MEDIUM, "paste-site / raw gist URL (payload staging)",
         _ri(r"\b(?:pastebin\.com|paste\.ee|hastebin\.com|ghostbin\.\w+|rentry\.co|gist\.githubusercontent\.com)\b")),
]
# Literal substrings at least one of which every match of the rule must contain (lower-case unless the
# rule is case-sensitive). Python's `re` cannot use a literal-prefix fast path for case-insensitive
# alternations, so a regex is only run on files that contain a trigger; the substring test runs at C
# speed. Without this prefilter a 3 MB text file costs ~20 s; with it, well under a second.
RULE_TRIGGERS: dict[str, tuple[str, ...]] = {
    "ps_encoded_command": ("powershell", "pwsh", "-encodedcommand"),
    "download_cradle": ("iex", "invoke-expression"),
    "invoke_expression": ("iex", "invoke-expression"),
    "download_cmdlet": ("downloadstring", "downloadfile", "downloaddata", "invoke-webrequest", "invoke-restmethod",
                        "start-bitstransfer", "net.webclient"),
    "certutil_abuse": ("certutil",),
    "bitsadmin": ("bitsadmin",),
    "mshta": ("mshta",),
    "rundll32_url": ("rundll32",),
    "regsvr32_remote": ("regsvr32", "scrobj.dll"),
    "schtasks_create": ("schtasks", "register-scheduledtask"),
    "registry_run_key": ("currentversion",),
    "defender_exclusion": ("mppreference", "windows defender"),
    "defender_disable": ("set-mppreference", "disableantispyware", "disableantivirus", "disablerealtimemonitoring",
                         "disablebehaviormonitoring", "disableioavprotection", "disablescriptscanning",
                         "disableblockatfirstseen", "windefend", "mpcmdrun"),
    "pipe_to_shell": ("curl", "wget"),
    "eval_decoded": ("atob", "base64", "zlib.decompress", "marshal.loads", "codecs.decode", "reflection.assembly]::load"),
    "browser_credentials": ("Login Data", "Web Data", "cookies.sqlite", "key4.db", "logins.json", "Local State"),
    "crypto_wallet": ("wallet.dat", "metamask", "nkbihfbeogaeaoehlefnkodbefgpgknn", "exodus", "electrum",
                      "\\ethereum\\keystore"),
    "discord_token_store": ("local storage",),
    "telegram_tdata": ("tdata",),
    "discord_webhook": ("/api/webhooks/",),
    "telegram_bot_api": ("api.telegram.org/bot",),
    "paste_site": ("pastebin.com", "paste.ee", "hastebin.com", "ghostbin.", "rentry.co", "gist.githubusercontent.com"),
}
CASE_SENSITIVE_RULES = frozenset({"browser_credentials"})
assert {r.id for r in RULES} == set(RULE_TRIGGERS), "every text rule needs prefilter triggers"

IP_URL_PREFILTER = re.compile(r"://\d")  # literal prefix: fast
IP_URL_RE = re.compile(r"\b(?:https?|ftp|wss?)://(\d{1,3}(?:\.\d{1,3}){3})(?::\d+)?", re.IGNORECASE)
B64_RUN_RE = re.compile(r"(?<![A-Za-z0-9+/])[A-Za-z0-9+/]{2048,}={0,2}")
B64_LINE_RE = re.compile(r"[ \t]*[A-Za-z0-9+/]{40,}={0,2}[ \t]*")
DATA_URI_TAIL_RE = re.compile(r"data:[\w/+.-]+;base64,\s*$", re.IGNORECASE)

# ---- agent-instruction / agent-configuration files ----
AGENT_FILE_NAMES = frozenset({"claude.md", "claude.local.md", "agents.md", "agent.md", "gemini.md", ".cursorrules",
                              ".windsurfrules", ".clinerules", "copilot-instructions.md", ".mcp.json"})
AGENT_DIRS: list[tuple[str, ...]] = [(".cursor", "rules"), (".windsurf", "rules"), (".github", "instructions"),
                                     (".github", "prompts"), (".claude",), (".gemini",), (".clinerules",)]


def is_agent_file(rel: str) -> bool:
    parts = rel.lower().split("/")
    if parts[-1].endswith(NEUTRALIZED_SUFFIX):
        return False
    if parts[-1] in AGENT_FILE_NAMES:
        return True
    # Inside an agent directory, or the path *is* one: a symlink/junction to a directory (which the
    # walk does not enter, but an agent would follow) or a plain file such as a legacy `.cursor/rules`.
    for marker in AGENT_DIRS:
        n = len(marker)
        if any(tuple(parts[i:i + n]) == marker for i in range(len(parts) - n + 1)):
            return True
    return False


# =============================================================================================
# Binary classification by magic bytes
# =============================================================================================
def classify_binary(head: bytes, rel: str) -> tuple[str, str, str] | None:
    """(kind, severity, description) for executables / archives / bytecode, else None.
    Signatures: PE/COFF spec (MZ + PE\\0\\0), System V gABI (\\x7fELF), Apple mach-o/loader.h and
    mach-o/fat.h (FEEDFACE/FEEDFACF/CAFEBABE and byte-swapped forms), MS-SHLLINK (LNK header),
    MS-CFB (OLE), WebAssembly binary format (\\0asm), PKWARE APPNOTE (ZIP), 7zFormat.txt, RARLAB
    technote, RFC 1952 (gzip), xz-file-format, RFC 8878 (zstd), lz4 frame format, MS-CAB (MSCF),
    POSIX ustar, ar(5) ("!<arch>")."""
    h = head
    if h[:2] == b"MZ" and len(h) >= 64 and b"\x00" in h[:64]:
        desc = "MZ executable"
        e_lfanew = int.from_bytes(h[0x3C:0x40], "little")
        if e_lfanew + 4 <= len(h) and h[e_lfanew:e_lfanew + 4] == b"PE\x00\x00":
            desc = "PE executable/DLL"
        return "executable", HIGH, desc
    if h[:4] == b"\x7fELF" and len(h) > 5 and h[4] in (1, 2):
        return "executable", HIGH, "ELF executable/shared object"
    if h[:4] in (b"\xfe\xed\xfa\xce", b"\xfe\xed\xfa\xcf", b"\xce\xfa\xed\xfe", b"\xcf\xfa\xed\xfe"):
        return "executable", HIGH, "Mach-O executable"
    if h[:4] in (b"\xca\xfe\xba\xbe", b"\xca\xfe\xba\xbf") and len(h) >= 8:
        # Mach-O universal header and Java class files share CAFEBABE; nfat_arch is small for fat binaries.
        if 0 < int.from_bytes(h[4:8], "big") < 64:
            return "executable", HIGH, "Mach-O universal binary"
        return "bytecode", MEDIUM, "Java class file"
    if h[:8] == b"\x4c\x00\x00\x00\x01\x14\x02\x00":
        return "executable", HIGH, "Windows shortcut (LNK) - common malware launcher"
    if h[:8] == b"\xd0\xcf\x11\xe0\xa1\xb1\x1a\xe1":
        return "archive", MEDIUM, "OLE compound file (MSI installer or legacy Office document, may carry macros)"
    if h[:4] == b"\x00asm":
        return "bytecode", MEDIUM, "WebAssembly module"
    if rel.lower().endswith(".pyc") and h[2:4] == b"\r\n":
        return "bytecode", MEDIUM, "compiled Python bytecode"
    archives = [
        (b"PK\x03\x04", "ZIP-based archive (zip/jar/whl/nupkg/docx/...)"), (b"PK\x05\x06", "ZIP archive (empty)"),
        (b"PK\x07\x08", "ZIP archive (spanned)"), (b"7z\xbc\xaf\x27\x1c", "7-Zip archive"),
        (b"Rar!\x1a\x07", "RAR archive"), (b"\x1f\x8b", "gzip stream"), (b"\xfd7zXZ\x00", "xz stream"),
        (b"\x28\xb5\x2f\xfd", "Zstandard stream"), (b"\x04\x22\x4d\x18", "LZ4 frame"),
        (b"MSCF", "Microsoft cabinet"), (b"!<arch>\n", "ar archive / static library (prebuilt object code)"),
    ]
    for magic, desc in archives:
        if h.startswith(magic):
            return "archive", MEDIUM, desc
    if h[:3] == b"BZh" and len(h) > 3 and 0x31 <= h[3] <= 0x39:
        return "archive", MEDIUM, "bzip2 stream"
    if h[257:262] == b"ustar":
        return "archive", MEDIUM, "tar archive"
    return None


def decode_for_scan(data: bytes) -> str | None:
    """Text for pattern scanning, or None when the content is binary."""
    if data.startswith(b"\xef\xbb\xbf"):
        return data[3:].decode("utf-8", errors="replace")
    if data.startswith((b"\xff\xfe", b"\xfe\xff")):
        return data.decode("utf-16", errors="replace")
    sample = data[:8192]
    if b"\x00" in sample:
        odd, even = sample[1::2], sample[0::2]
        # UTF-16LE without BOM (PowerShell/.reg exports): NULs in nearly every odd byte only.
        if len(odd) >= 16 and odd.count(0) >= 0.8 * len(odd) and even.count(0) <= 0.1 * len(even):
            return data.decode("utf-16-le", errors="replace")
        return None
    ctrl = sum(1 for b in sample if b < 9 or 13 < b < 32)
    if sample and ctrl / len(sample) > 0.05:
        return None
    return data.decode("utf-8", errors="replace")


# =============================================================================================
# Findings
# =============================================================================================
class Findings:
    def __init__(self) -> None:
        self.items: list[dict[str, Any]] = []
        self.counts: Counter[str] = Counter()

    def add(self, severity: str, rule: str, file: str | None, message: str, line: int | None = None,
            excerpt: str | None = None, **extra: Any) -> None:
        self.counts[severity] += 1
        if len(self.items) < MAX_REPORTED_FINDINGS:
            f: dict[str, Any] = {"severity": severity, "rule": rule, "file": file, "line": line, "message": message}
            if excerpt:
                f["excerpt"] = excerpt
            f.update(extra)
            self.items.append(f)

    def sorted(self) -> list[dict[str, Any]]:
        order = {s: i for i, s in enumerate(SEVERITIES)}
        return sorted(self.items, key=lambda f: (order[f["severity"]], f["file"] or "", f["line"] or 0, f["rule"]))


class _Lines:
    """Lazy offset -> line-number mapping."""

    def __init__(self, text: str) -> None:
        self.text = text
        self._nl: list[int] | None = None

    def line(self, pos: int) -> int:
        if self._nl is None:
            self._nl = [m.start() for m in re.finditer("\n", self.text)]
        return bisect.bisect_right(self._nl, pos - 1) + 1 if pos else 1

    def excerpt(self, start: int, end: int) -> str:
        t = self.text
        ls = t.rfind("\n", 0, start) + 1
        le = t.find("\n", end)
        line = t[ls: len(t) if le < 0 else le].rstrip("\r")
        if len(line) > 240:
            a = max(0, start - ls - 80)
            line = ("..." if a else "") + line[a:a + 240] + ("..." if a + 240 < len(line) else "")
        return "".join(ch if ch.isprintable() or ch == "\t" else "?" for ch in line).strip()


HEX_CHARS = "0123456789abcdefABCDEF"


def _b64_diverse(s: str) -> bool:
    """Real base64 mixes upper case, lower case and digits, and only ~22/64 (34%) of its alphabet is
    hex; hex dumps (even with stray lower-case letters) and identifiers are rejected."""
    if not (re.search(r"[A-Z]", s) and re.search(r"[a-z]", s) and re.search(r"[0-9]", s)):
        return False
    return sum(s.count(c) for c in HEX_CHARS) < 0.75 * len(s)


def scan_text(rel: str, text: str, findings: Findings) -> None:
    is_doc = os.path.splitext(rel)[1].lower() in DOC_EXTS
    lines = _Lines(text)
    low = text.lower()
    for rule in RULES:
        hay = text if rule.id in CASE_SENSITIVE_RULES else low
        if not any(t in hay for t in RULE_TRIGGERS[rule.id]):
            continue  # cheap literal prefilter: the regex cannot match without one of these
        n = 0
        for m in rule.regex.finditer(text):
            sev = _DOWNGRADE[rule.severity] if (is_doc and rule.doc_downgrade) else rule.severity
            findings.add(sev, rule.id, rel, rule.message, lines.line(m.start()), lines.excerpt(m.start(), m.end()))
            n += 1
            if n >= MAX_PER_RULE_PER_FILE:
                break
    if IP_URL_PREFILTER.search(text):
        n = 0
        for m in IP_URL_RE.finditer(text):
            try:
                ip = ipaddress.ip_address(m.group(1))
            except ValueError:
                continue
            local = ip.is_private or ip.is_loopback or ip.is_link_local or ip.is_unspecified or ip.is_reserved
            findings.add(LOW if local else MEDIUM, "ip_literal_url", rel,
                         "URL with a literal IP address" + (" (local/private)" if local else ""),
                         lines.line(m.start()), lines.excerpt(m.start(), m.end()))
            n += 1
            if n >= MAX_PER_RULE_PER_FILE:
                break
    n = 0
    for m in B64_RUN_RE.finditer(text):
        blob = m.group(0)
        if not _b64_diverse(blob):
            continue  # pure hex / single-case identifiers are not base64 payloads
        data_uri = bool(DATA_URI_TAIL_RE.search(text[max(0, m.start() - 120):m.start()]))
        findings.add(LOW if data_uri else MEDIUM, "base64_blob", rel,
                     f"base64 blob of {len(blob)} chars" + (" (data: URI)" if data_uri else " (possible embedded payload)"),
                     lines.line(m.start()), lines.excerpt(m.start(), m.start() + 60))
        n += 1
        if n >= MAX_PER_RULE_PER_FILE:
            break
    if re.search(r"[A-Za-z0-9+/]{40,}", text):  # multi-line base64 (PEM-style 64/76-column blocks)
        reported = 0

        def close_run(start: int, end: int, length: int, nlines: int) -> None:
            nonlocal reported
            if (nlines >= 2 and length >= 2048 and reported < MAX_PER_RULE_PER_FILE
                    and _b64_diverse(text[start:end])):
                findings.add(MEDIUM, "base64_blob", rel, f"multi-line base64 block of ~{length} chars",
                             lines.line(start), lines.excerpt(start, start + 60))
                reported += 1

        run_start = run_len = run_lines = offset = 0
        for ln in text.splitlines(keepends=True):
            if B64_LINE_RE.fullmatch(ln.rstrip("\r\n")):
                if run_len == 0:
                    run_start = offset
                run_len += len(ln.strip())
                run_lines += 1
            else:
                if run_len:
                    close_run(run_start, offset, run_len, run_lines)
                run_len = run_lines = 0
            offset += len(ln)
        if run_len:
            close_run(run_start, offset, run_len, run_lines)


# =============================================================================================
# Build-system hooks
# =============================================================================================
KNOWN_PY_BACKENDS = frozenset({"setuptools.build_meta", "setuptools.build_meta:__legacy__", "hatchling.build",
                               "flit_core.buildapi", "poetry.core.masonry.api", "pdm.backend", "pdm.pep517.api",
                               "maturin", "scikit_build_core.build", "mesonpy", "sipbuild.api", "uv_build"})
NPM_LIFECYCLE = frozenset({"preinstall", "install", "postinstall", "prepare", "prepublish", "prepack", "postpack",
                           "preuninstall", "uninstall", "postuninstall"})
RISKY_CMD = _ri(r"\b(?:curl|wget|powershell|pwsh|certutil|bitsadmin|iex|eval)\b|node\s+-e\b|\b(?:ba)?sh\s+-c\b"
                r"|https?://|base64")
MSBUILD_EXTS = frozenset({".vcxproj", ".csproj", ".vbproj", ".fsproj", ".props", ".targets", ".proj"})


def scan_build_file(rel: str, text: str, findings: Findings, hooks: list[dict[str, Any]],
                    submodules: list[dict[str, str]]) -> None:
    low = rel.lower()
    base = low.rsplit("/", 1)[-1]
    ext = os.path.splitext(base)[1]
    lines = _Lines(text)

    def add(sev: str, rule: str, msg: str, pos: int, **extra: Any) -> None:
        findings.add(sev, rule, rel, msg, lines.line(pos), lines.excerpt(pos, pos + 1), **extra)
        hooks.append({"file": rel, "line": lines.line(pos), "kind": rule, "severity": sev, **extra})

    def cmake_comment(pos: int) -> bool:
        # Only whole-line comments are skipped; a '#' later on a line (possibly inside a string) never
        # suppresses a finding, so a real call cannot be hidden behind it.
        return text[text.rfind("\n", 0, pos) + 1:pos].lstrip().startswith("#")

    if base == "cmakelists.txt" or ext == ".cmake":
        for m in re.finditer(r"\bfile\s*\(\s*DOWNLOAD\s+[\"']?([^\s)\"']+)", text, re.IGNORECASE):
            if cmake_comment(m.start()):
                continue
            add(MEDIUM, "cmake_file_download", "CMake file(DOWNLOAD) fetches at configure time", m.start(), url=m.group(1))
        for m in re.finditer(r"\b(ExternalProject_Add|FetchContent_Declare)\s*\(", text, re.IGNORECASE):
            if cmake_comment(m.start()):
                continue
            urls = re.findall(r"\b(?:URL|GIT_REPOSITORY|SVN_REPOSITORY|HG_REPOSITORY)\s+[\"']?([^\s)\"']+)",
                              text[m.end():m.end() + 2000], re.IGNORECASE)
            add(MEDIUM, "cmake_fetch", f"CMake {m.group(1)} downloads code at configure/build time", m.start(), urls=urls)
        for m in re.finditer(r"\bexecute_process\s*\(", text, re.IGNORECASE):
            if cmake_comment(m.start()):
                continue
            add(MEDIUM, "cmake_execute_process", "CMake execute_process runs a program at configure time", m.start(),
                command=" ".join(text[m.end():m.end() + 200].split())[:200])
    elif base == "setup.py":
        add(LOW, "python_setup_py", "setup.py executes arbitrary Python at build/install time", 0)
        for m in re.finditer(r"\bcmdclass\s*=", text):
            add(MEDIUM, "python_setup_cmdclass", "setup.py overrides setuptools commands (custom build/install hooks)",
                m.start())
    elif base == "pyproject.toml":
        try:
            bs = tomllib.loads(text).get("build-system", {})
        except tomllib.TOMLDecodeError as ex:
            add(LOW, "pyproject_unparseable", f"pyproject.toml does not parse: {ex}", 0)
            bs = {}
        backend = bs.get("build-backend")
        if isinstance(backend, str) and backend not in KNOWN_PY_BACKENDS:
            add(MEDIUM, "pyproject_custom_backend", f"custom PEP 517 build backend '{backend}' runs at build time",
                max(text.find("build-backend"), 0), backend=backend)
        if "backend-path" in bs:
            add(MEDIUM, "pyproject_in_tree_backend", "in-tree build backend (backend-path) executes repo code",
                max(text.find("backend-path"), 0))
    elif base == "package.json":
        try:
            pkg = json.loads(text)
        except ValueError:
            pkg = {}
        scripts = pkg.get("scripts") if isinstance(pkg, dict) else None
        if isinstance(scripts, dict):
            for key, cmd in scripts.items():
                if key in NPM_LIFECYCLE and isinstance(cmd, str):
                    risky = bool(RISKY_CMD.search(cmd))
                    add(HIGH if risky else MEDIUM, "npm_lifecycle_script",
                        f"npm '{key}' script runs automatically on install: {cmd[:160]}",
                        max(text.find(f'"{key}"'), 0), script=key, command=cmd[:500])
    elif "/.github/workflows/" in f"/{low}" and ext in (".yml", ".yaml"):
        if re.search(r"\bsecrets\.", text) and re.search(r"\b(?:curl|wget|Invoke-WebRequest|iwr)\b", text, re.IGNORECASE):
            add(MEDIUM, "workflow_secrets_network", "workflow uses secrets and performs network fetches (review for exfiltration)",
                text.find("secrets."))
        m = re.search(r"\bpull_request_target\b", text)
        if m:
            add(MEDIUM, "workflow_pull_request_target", "pull_request_target trigger runs with secrets on untrusted PR code",
                m.start())
    elif ext in MSBUILD_EXTS:
        for m in re.finditer(r"<Exec\b", text):
            add(MEDIUM, "msbuild_exec", "MSBuild Exec task runs a command during build", m.start())
        for m in re.finditer(r"<(PreBuildEvent|PostBuildEvent|PreLinkEvent)>\s*<Command>\s*([^<\s][^<]*)</Command>", text):
            add(MEDIUM, "msbuild_build_event", f"{m.group(1)} command runs during build", m.start(),
                command=m.group(2).strip()[:300])
        for m in re.finditer(r"<UsingTask\b[^>]*TaskFactory\s*=\s*\"(?:Code|Roslyn\w*)TaskFactory\"", text):
            add(HIGH, "msbuild_inline_task", "MSBuild inline task (arbitrary C# compiled and run during build)", m.start())
    elif low.endswith(".vscode/tasks.json"):
        m = re.search(r"\"runOn\"\s*:\s*\"folderOpen\"", text)
        if m:
            add(HIGH, "vscode_folder_open_task", "VS Code task runs automatically when the folder is opened", m.start())
    elif base == "build.rs":
        add(LOW, "cargo_build_script", "Cargo build script executes at build time", 0)
    elif base == ".gitmodules":
        for sm in parse_gitmodules(text):
            sm["declared_in"] = rel
            submodules.append(sm)
            url = sm.get("url", "")
            if not url.startswith("https://") and not url.startswith("../") and not url.startswith("./"):
                findings.add(LOW, "submodule_non_https", rel, f"submodule '{sm.get('name')}' uses a non-HTTPS URL: {url}")
            else:
                findings.add(INFO, "submodule", rel, f"submodule '{sm.get('name')}' -> {url}")


def parse_gitmodules(text: str) -> list[dict[str, str]]:
    subs: list[dict[str, str]] = []
    cur: dict[str, str] | None = None
    for raw in text.splitlines():
        line = raw.strip()
        m = re.match(r'^\[\s*submodule\s+"((?:[^"\\]|\\.)*)"\s*\]', line)
        if m:
            cur = {"name": m.group(1)}
            subs.append(cur)
            continue
        if line.startswith("["):
            cur = None
            continue
        m = re.match(r"^([A-Za-z][A-Za-z0-9-]*)\s*=\s*(.*?)\s*$", line)
        if m and cur is not None and m.group(1).lower() in ("path", "url", "branch"):
            cur[m.group(1).lower()] = m.group(2).strip('"')
    return subs


def agent_file_findings(rel: str, text: str | None, findings: Findings) -> None:
    low = rel.lower()
    findings.add(MEDIUM, "agent_instruction_file", rel,
                 "AI-agent instruction/configuration file: prompt-injection surface for coding agents "
                 "(neutralized on promote)")
    if text is not None and re.search(r"(?:^|/)\.claude/settings(?:\.local)?\.json$", low) and re.search(r"\"hooks\"\s*:", text):
        findings.add(HIGH, "agent_hooks", rel, "agent settings define hooks: shell commands that run automatically")


# =============================================================================================
# Git metadata (read from .git files directly; git itself only for rev-list --count)
# =============================================================================================
_GIT_SECTION = re.compile(r'^\s*\[\s*([A-Za-z0-9.-]+)(?:\s+"((?:[^"\\]|\\.)*)")?\s*\]\s*(.*)$')
_GIT_KV = re.compile(r"^\s*([A-Za-z][A-Za-z0-9-]*)\s*(?:=\s*(.*?))?\s*$")
DANGEROUS_GIT_KEYS = {("core", "fsmonitor"), ("core", "hookspath"), ("core", "sshcommand"), ("core", "pager"),
                      ("core", "editor"), ("core", "askpass"), ("core", "gitproxy"), ("core", "alternaterefscommand"),
                      ("sequence", "editor"), ("diff", "external"), ("credential", "helper"), ("gpg", "program"),
                      ("uploadpack", "packobjectshook"), ("include", "path")}
DANGEROUS_SUBSECTION_KEYS = {("filter", "clean"), ("filter", "smudge"), ("filter", "process"), ("diff", "textconv"),
                             ("diff", "command"), ("merge", "driver"), ("includeif", "path"), ("credential", "helper"),
                             ("remote", "uploadpack"), ("remote", "receivepack"), ("gpg", "program")}


def parse_git_config(text: str) -> list[tuple[str, str | None, str, str]]:
    out: list[tuple[str, str | None, str, str]] = []
    section, sub = "", None
    for raw in text.splitlines():
        line = raw.strip()
        if not line or line[0] in "#;":
            continue
        m = _GIT_SECTION.match(line)
        if m:
            section, sub = m.group(1).lower(), m.group(2)
            if "." in section and sub is None:  # legacy [section.subsection]
                section, sub = section.split(".", 1)
            line = m.group(3).strip()
            if not line:
                continue
        m = _GIT_KV.match(line)
        if m:
            out.append((section, sub, m.group(1).lower(), (m.group(2) or "true").strip().strip('"')))
    return out


def git_metadata(repo: Path, run_git: bool, findings: Findings) -> dict[str, Any]:
    gd = repo / ".git"
    meta: dict[str, Any] = {"present": False}
    if gd.is_file():
        meta = {"present": True, "gitdir_file": gd.read_text(encoding="utf-8", errors="replace")[:500].strip()}
        findings.add(LOW, "git_gitdir_file", ".git", "'.git' is a gitdir pointer file; repository data lives elsewhere")
        return meta
    if not gd.is_dir():
        return meta
    meta["present"] = True
    dangerous = False
    remotes: dict[str, str] = {}
    try:
        cfg = (gd / "config").read_text(encoding="utf-8", errors="replace")[:1024 * 1024]
    except OSError:
        cfg = ""
    for section, sub, key, value in parse_git_config(cfg):
        if section == "remote" and sub and key == "url":
            remotes[sub] = value
            if value.lower().startswith("ext::"):
                dangerous = True
                findings.add(HIGH, "git_config_exec", ".git/config", f"remote '{sub}' uses the ext:: transport (runs a command)")
        if section == "alias" and value.startswith("!"):
            dangerous = True
            findings.add(HIGH, "git_config_exec", ".git/config", f"git alias '{key}' runs a shell command: {value[:120]}")
        if ((section, key) in DANGEROUS_GIT_KEYS and sub is None) or (sub is not None and (section, key) in DANGEROUS_SUBSECTION_KEYS):
            if section == "core" and key == "fsmonitor" and value.lower() in ("false", "0", "no", "off", ""):
                continue
            dangerous = True
            findings.add(HIGH, "git_config_exec", ".git/config",
                         f"git config key {section}{'.' + sub if sub else ''}.{key} can execute programs: {value[:120]}")
    meta["remotes"] = remotes
    hooks_dir = gd / "hooks"
    active = sorted(p.name for p in hooks_dir.iterdir() if p.is_file() and not p.name.endswith(".sample")) \
        if hooks_dir.is_dir() else []
    meta["active_hooks"] = active
    for h in active:
        findings.add(HIGH, "git_active_hook", f".git/hooks/{h}", "active git hook (a fresh clone never contains one)")
    # HEAD
    try:
        head = (gd / "HEAD").read_text(encoding="utf-8", errors="replace").strip()
    except OSError:
        head = ""
    commit = None
    if head.startswith("ref:"):
        ref = head[4:].strip()
        meta["head_ref"] = ref
        if re.fullmatch(r"refs/[\w./-]+", ref) and ".." not in ref:
            rf = gd / Path(*ref.split("/"))
            if rf.is_file():
                commit = rf.read_text(encoding="ascii", errors="replace").strip()
            elif (gd / "packed-refs").is_file():
                for line in (gd / "packed-refs").read_text(encoding="ascii", errors="replace").splitlines():
                    parts = line.split()
                    if len(parts) == 2 and parts[1] == ref:
                        commit = parts[0]
                        break
    elif re.fullmatch(r"[0-9a-f]{40}|[0-9a-f]{64}", head):
        meta["head_ref"] = "(detached)"
        commit = head
    meta["head_commit"] = commit if commit and re.fullmatch(r"[0-9a-f]{40}|[0-9a-f]{64}", commit) else None
    # commit count (read-only git invocation; skipped when the repo config could execute programs)
    meta["commit_count"] = None
    git = shutil.which("git")
    if not run_git:
        meta["commit_count_note"] = "skipped (--no-git)"
    elif dangerous:
        meta["commit_count_note"] = "skipped: repository git config can execute programs"
    elif git is None:
        meta["commit_count_note"] = "git not found on PATH"
    else:
        # Inherited GIT_* variables (GIT_DIR, GIT_OBJECT_DIRECTORY, ...) could point git elsewhere: drop them.
        env = {k: v for k, v in os.environ.items() if not k.upper().startswith("GIT_")}
        env.update({"GIT_CONFIG_NOSYSTEM": "1", "GIT_CONFIG_GLOBAL": os.devnull, "GIT_TERMINAL_PROMPT": "0",
                    "GIT_OPTIONAL_LOCKS": "0"})
        # --git-dir pins git to the audited repository's own .git. With `-C <repo>` alone, a .git that git
        # does not accept as a repository makes it walk up to the enclosing repository (third_party/ lives
        # inside this project's checkout) and report *that* repository's commit count.
        cmd = [git, "--no-pager", f"--git-dir={gd}", "-c", "core.fsmonitor=false",
               "-c", f"core.hooksPath={os.devnull}", "rev-list", "--count", "HEAD"]
        try:
            p = subprocess.run(cmd, capture_output=True, text=True, timeout=120, env=env, check=False)
            if p.returncode == 0 and p.stdout.strip().isdigit():
                meta["commit_count"] = int(p.stdout.strip())
            else:
                meta["commit_count_note"] = (p.stderr.strip() or f"git exit code {p.returncode}")[:300]
        except (OSError, subprocess.TimeoutExpired) as ex:
            meta["commit_count_note"] = f"git failed: {ex}"
    return meta


# =============================================================================================
# Tree walk + digest (shared by audit and promote so the TOCTOU check compares like with like)
# =============================================================================================
def iter_tree(repo: Path) -> Iterator[tuple[str, Path, str]]:
    """Yields (relpath, path, kind) with kind in {file, symlink, nested-git, unlistable}. Never follows
    links. Skips .git internals except .git/config and .git/hooks/* (both can execute code)."""
    # os.walk silently skips directories it cannot list unless onerror is given: collect them, so content
    # the audit never saw is reported (and part of the digest) instead of being promoted unexamined.
    walk_errors: list[OSError] = []
    for dirpath, dirnames, filenames in os.walk(repo, followlinks=False, onerror=walk_errors.append):
        d = Path(dirpath)
        rel_dir = d.relative_to(repo).as_posix()
        rel_dir = "" if rel_dir == "." else rel_dir
        keep = []
        for name in sorted(dirnames):
            full = d / name
            rel = f"{rel_dir}/{name}" if rel_dir else name
            if full.is_symlink() or full.is_junction():
                yield rel, full, "symlink"
            elif name == ".git":
                if rel_dir:
                    yield rel, full, "nested-git"
                else:
                    if (full / "config").is_file():
                        yield ".git/config", full / "config", "file"
                    hooks = full / "hooks"
                    if hooks.is_dir():
                        for hp in sorted(hooks.iterdir()):
                            if hp.is_file() and not hp.is_symlink():
                                yield f".git/hooks/{hp.name}", hp, "file"
            else:
                keep.append(name)
        dirnames[:] = keep
        for name in sorted(filenames):
            full = d / name
            rel = f"{rel_dir}/{name}" if rel_dir else name
            yield rel, full, "symlink" if (full.is_symlink() or full.is_junction()) else "file"
    for ex in walk_errors:
        bad = Path(ex.filename) if ex.filename else repo
        try:
            rel = bad.relative_to(repo).as_posix()
        except ValueError:
            rel = str(bad)
        yield rel, bad, "unlistable"


def _digest(entries: list[tuple[str, str]]) -> str:
    h = hashlib.sha256()
    for rel, token in sorted(entries):
        h.update(f"{rel}\0{token}\n".encode("utf-8", errors="surrogatepass"))
    return h.hexdigest()


def _link_token(p: Path) -> str:
    try:
        return "L:" + os.readlink(p)
    except OSError:
        return "L:?"


_HASH_BUF = memoryview(bytearray(1024 * 1024))  # reused (single-threaded) so small files cost no allocation


def _hash_remaining(f: Any, h: Any) -> None:
    while n := f.readinto(_HASH_BUF):
        h.update(_HASH_BUF[:n])


def tree_digest(repo: Path) -> str:
    entries: list[tuple[str, str]] = []
    for rel, p, kind in iter_tree(repo):
        if kind == "file":
            try:
                size = p.stat().st_size
                with open(p, "rb") as f:
                    h = hashlib.file_digest(f, "sha256")
            except OSError:
                entries.append((rel, "E"))  # same token the audit records for unreadable files
                continue
            entries.append((rel, f"F:{size}:{h.hexdigest()}"))
        elif kind == "symlink":
            entries.append((rel, _link_token(p)))
        elif kind == "unlistable":
            entries.append((rel, "U"))  # same token the audit records
        else:
            entries.append((rel, "G"))
    return _digest(entries)


# =============================================================================================
# Defender
# =============================================================================================
def run_defender(exe: Path, target: Path, timeout: int = 3600) -> dict[str, Any]:
    """MpCmdRun custom scan, report only (-DisableRemediation). Exit 0 = no malware found; 2 = malware
    found or scan errors. The exit code does not tell the two apart, so both are recorded under the
    status "threat" (fails closed). Source: Microsoft Learn, "Configure and manage Microsoft Defender
    Antivirus with the MpCmdRun command-line tool". `.py` = test stand-in."""
    result: dict[str, Any] = {"exe": str(exe), "target": str(target), "exit_code": None}
    if not exe.exists():
        result["status"] = "unavailable"
        return result
    cmd = [str(exe), "-Scan", "-ScanType", "3", "-File", str(target), "-DisableRemediation"]
    if exe.suffix.lower() == ".py":
        cmd = [sys.executable, "-I", *cmd]
    try:
        p = subprocess.run(cmd, capture_output=True, timeout=timeout, check=False)
    except subprocess.TimeoutExpired:
        result["status"] = "timeout"
        return result
    except OSError as ex:
        result["status"] = "error"
        result["error"] = str(ex)
        return result
    result["exit_code"] = p.returncode
    result["status"] = {0: "clean", 2: "threat"}.get(p.returncode, "error")
    result["output_tail"] = (p.stdout + p.stderr).replace(b"\x00", b"").decode(
        "utf-8", errors="replace").strip().splitlines()[-10:]
    return result


# =============================================================================================
# Audit
# =============================================================================================
def audit_tree(repo: Path, name: str, run_git: bool, defender_exe: Path | None) -> dict[str, Any]:
    findings = Findings()
    stats: Counter[str] = Counter()
    executables: list[dict[str, Any]] = []
    archives: list[dict[str, Any]] = []
    agent_files: list[str] = []
    hooks: list[dict[str, Any]] = []
    submodules: list[dict[str, str]] = []
    digest_entries: list[tuple[str, str]] = []

    for rel, p, kind in iter_tree(repo):
        if kind == "symlink":
            target = _link_token(p)[2:]
            stats["symlinks"] += 1
            escapes = os.path.isabs(target) or ".." in Path(target).parts
            findings.add(MEDIUM if escapes else LOW, "symlink", rel,
                         f"symbolic link / junction -> {target}" + (" (points outside the tree)" if escapes else ""))
            digest_entries.append((rel, _link_token(p)))
            if is_agent_file(rel):  # a coding agent follows the link: just as live as a regular file
                agent_files.append(rel)
                agent_file_findings(rel, None, findings)
            continue
        if kind == "nested-git":
            findings.add(INFO, "nested_git_repo", rel, "nested .git directory (vendored repository) - internals not scanned")
            digest_entries.append((rel, "G"))
            continue
        if kind == "unlistable":
            # Fail closed: whatever is in there was never examined, and promote would move it anyway.
            findings.add(HIGH, "unauditable", rel, "directory could not be listed: its contents were NOT audited")
            digest_entries.append((rel, "U"))
            continue
        stats["files"] += 1
        h = hashlib.sha256()
        try:
            size = p.stat().st_size
            with open(p, "rb") as f:
                # Read sizes are bounded by the real file size: BufferedReader.read(n) allocates n bytes
                # up front, which for thousands of small files dominated the audit time.
                head = f.read(min(size, 8192))
                h.update(head)
                kind_bin = classify_binary(head, rel)
                text: str | None = None
                if kind_bin is None:
                    want = min(size, MAX_TEXT_SCAN) - len(head)
                    rest = f.read(want) if want > 0 else b""
                    h.update(rest)
                    text = decode_for_scan(head + rest)
                    if text is not None and size > MAX_TEXT_SCAN:
                        stats["truncated_scans"] += 1
                        findings.add(LOW, "scan_truncated", rel, f"text file larger than {MAX_TEXT_SCAN} bytes; "
                                     "only the first part was pattern-scanned")
                _hash_remaining(f, h)
        except OSError as ex:
            # HIGH, not LOW: an unread file is unaudited content (LOW is not even shown on the console).
            findings.add(HIGH, "unauditable", rel, f"could not read file, its content was NOT audited: {ex}")
            digest_entries.append((rel, "E"))
            continue
        sha = h.hexdigest()
        stats["bytes"] += size
        digest_entries.append((rel, f"F:{size}:{sha}"))

        if kind_bin is not None:
            cat, sev, desc = kind_bin
            stats[cat] += 1
            entry = {"file": rel, "size": size, "sha256": sha, "type": desc}
            (executables if cat == "executable" else archives).append(entry)
            rule = {"executable": "prebuilt_executable", "archive": "archive", "bytecode": "compiled_bytecode"}[cat]
            findings.add(sev, rule, rel, f"{desc} in the source tree (cannot be reviewed as source)", sha256=sha)
        elif text is None:
            stats["other_binary"] += 1
        else:
            stats["text_scanned"] += 1
            scan_text(rel, text, findings)
            scan_build_file(rel, text, findings, hooks, submodules)
        if is_agent_file(rel):
            agent_files.append(rel)
            agent_file_findings(rel, text, findings)

    git = git_metadata(repo, run_git, findings)

    defender: dict[str, Any] | None = None
    if defender_exe is not None:
        defender = run_defender(defender_exe, repo)
        if defender["status"] == "threat":
            findings.add(HIGH, "defender_threat", None,
                         "Microsoft Defender reported a threat or a scan error for the tree (MpCmdRun exit 2)")
        elif defender["status"] != "clean":
            # MEDIUM: an explicitly requested scan that did not run must be visible (LOW is not printed).
            findings.add(MEDIUM, "defender_incomplete", None,
                         f"Defender scan did not complete (status {defender['status']}, exit {defender.get('exit_code')})")

    counts = {s: findings.counts.get(s, 0) for s in SEVERITIES}
    verdict = "BLOCK" if counts[HIGH] else ("REVIEW" if counts[MEDIUM] else "PASS")
    return {
        "schema": REPORT_SCHEMA, "tool": "audit_repo", "tool_version": TOOL_VERSION, "name": name,
        "path": str(repo), "audited_at": utc_now(), "verdict": verdict,
        "summary": {"counts": counts, "files": stats["files"], "bytes": stats["bytes"],
                    "text_files_scanned": stats["text_scanned"], "executables": stats["executable"],
                    "archives": stats["archive"], "bytecode": stats["bytecode"], "other_binary": stats["other_binary"],
                    "symlinks": stats["symlinks"], "agent_instruction_files": len(agent_files),
                    "truncated_scans": stats["truncated_scans"]},
        "tree_sha256": _digest(digest_entries),
        "git": git, "submodules": submodules, "executables": executables, "archives": archives,
        "agent_instruction_files": agent_files, "build_hooks": hooks, "defender": defender,
        "findings": findings.sorted(), "findings_truncated": sum(counts.values()) > len(findings.items),
    }


def _display(p: Path) -> str:
    """p relative to the repository root, or redacted (see _redact_paths) when it lies outside."""
    try:
        return p.resolve().relative_to(ROOT).as_posix()
    except ValueError:
        return _redact_paths(str(p))


def append_log(log: Path, record: dict[str, Any], target: Path | None = None) -> None:
    log.parent.mkdir(parents=True, exist_ok=True)
    with open(log, "a", encoding="utf-8", newline="\n") as f:  # append-only
        f.write(_redact_paths(json.dumps(record, ensure_ascii=True, sort_keys=True), target) + "\n")


def write_report(path: Path, report: dict[str, Any], target: Path | None = None) -> str:
    path.parent.mkdir(parents=True, exist_ok=True)
    data = _redact_paths(json.dumps(report, indent=1, ensure_ascii=True), target)
    tmp = path.with_name(path.name + f".tmp{os.getpid()}")
    tmp.write_text(data, encoding="utf-8", newline="\n")
    os.replace(tmp, path)
    return hashlib.sha256(data.encode("utf-8")).hexdigest()


def print_summary(report: dict[str, Any], report_path: Path, target: Path | None = None) -> None:
    # The console shows the same redacted paths as the written report.
    report = json.loads(_redact_paths(json.dumps(report, ensure_ascii=True), target))
    s = report["summary"]
    c = s["counts"]
    g = report["git"]
    print(f"audit_repo: {report['name']}  ({report['path']})")
    print(f"  files {s['files']} ({s['bytes']} bytes): text scanned {s['text_files_scanned']}, executables "
          f"{s['executables']}, archives {s['archives']}, bytecode {s['bytecode']}, other binary {s['other_binary']}, "
          f"symlinks {s['symlinks']}, agent-instruction files {s['agent_instruction_files']}")
    if g.get("present"):
        print(f"  git: remotes {g.get('remotes')}  HEAD {g.get('head_ref')} {g.get('head_commit')}  "
              f"commits {g.get('commit_count') if g.get('commit_count') is not None else g.get('commit_count_note')}")
    for sm in report["submodules"]:
        print(f"  submodule {sm.get('name')}: {sm.get('url')}")
    print(f"  findings: HIGH {c[HIGH]}  MEDIUM {c[MEDIUM]}  LOW {c[LOW]}  INFO {c[INFO]}  ->  verdict {report['verdict']}")
    shown: Counter[str] = Counter()
    for f in report["findings"]:
        sev = f["severity"]
        if sev not in CONSOLE_LIMITS:
            continue
        shown[sev] += 1
        if shown[sev] > CONSOLE_LIMITS[sev]:
            continue
        loc = f"{f['file']}:{f['line']}" if f.get("line") else (f["file"] or "-")
        print(f"   [{sev}] {f['rule']}: {loc}  {f['message']}")
        if f.get("excerpt"):
            print(f"          | {f['excerpt'][:160]}")
    for sev, limit in CONSOLE_LIMITS.items():
        if shown[sev] > limit:
            print(f"   ... {shown[sev] - limit} more {sev} findings in the report")
    print(f"  report: {_display(report_path)}")


def cmd_audit(args: argparse.Namespace) -> int:
    name = args.name
    if not NAME_RE.match(name):
        print(f"audit_repo: invalid name {name!r}", file=sys.stderr)
        return 2
    quarantine_dir = Path(args.quarantine_root) / name
    repo = Path(args.path).resolve() if args.path else quarantine_dir.resolve()
    if not repo.is_dir():
        print(f"audit_repo: repository directory not found: {_display(repo)}", file=sys.stderr)
        return 2
    target = _redaction_target(repo, quarantine_dir)
    report = audit_tree(repo, name, not args.no_git, Path(args.defender_exe) if args.defender else None)
    report_path = Path(args.report_dir) / f"{name}.json"
    digest = write_report(report_path, report, target)
    append_log(Path(args.log), {
        "ts": report["audited_at"], "event": "audit", "name": name, "path": str(repo),
        "verdict": report["verdict"], "counts": report["summary"]["counts"], "tree_sha256": report["tree_sha256"],
        "git_head": report["git"].get("head_commit"), "remotes": report["git"].get("remotes"),
        "report": _display(report_path), "report_sha256": digest, "tool_version": TOOL_VERSION}, target)
    print_summary(report, report_path, target)
    return 1 if report["summary"]["counts"][HIGH] else 0


# =============================================================================================
# Promote
# =============================================================================================
def neutralize_agent_files(repo: Path) -> list[dict[str, str]]:
    done: list[dict[str, str]] = []
    for rel, p, kind in list(iter_tree(repo)):
        if kind not in ("file", "symlink") or not is_agent_file(rel):
            continue
        target = p.with_name(p.name + NEUTRALIZED_SUFFIX)
        n = 1
        while os.path.lexists(target):
            target = p.with_name(f"{p.name}{NEUTRALIZED_SUFFIX}.{n}")
            n += 1
        os.rename(p, target)  # for a symlink/junction this renames the link itself, never its target
        done.append({"from": rel, "to": rel.rsplit("/", 1)[0] + "/" + target.name if "/" in rel else target.name})
    return done


def cmd_promote(args: argparse.Namespace) -> int:
    name = args.name
    if not NAME_RE.match(name):
        print(f"audit_repo: invalid name {name!r}", file=sys.stderr)
        return 2
    src = (Path(args.quarantine_root) / name).resolve()
    dst = (Path(args.third_party_root) / name).resolve()
    report_path = Path(args.report_dir) / f"{name}.json"
    log = Path(args.log)

    def refuse(reason: str, code: int = 1) -> int:
        append_log(log, {"ts": utc_now(), "event": "promote-refused", "name": name, "path": str(src),
                         "reason": reason, "forced": bool(args.force), "tool_version": TOOL_VERSION})
        print(f"audit_repo: PROMOTION REFUSED for '{name}': {_redact_paths(reason)}", file=sys.stderr)
        return code

    if not src.is_dir():
        print(f"audit_repo: not in quarantine: {_display(src)}", file=sys.stderr)
        return 2
    if args.force and not (args.justification or "").strip():
        return refuse("--force requires a non-empty --justification \"...\"", 2)
    if dst.exists():
        return refuse(f"destination already exists: {_display(dst)}")
    if not report_path.is_file():
        return refuse(f"no audit report at {_display(report_path)} - run the audit first")
    try:
        report = json.loads(report_path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as ex:
        return refuse(f"audit report unreadable: {ex}")
    # write_report() redacts the repo root to "<repo>" and the user profile to "<home>", so a tree
    # audited inside the repository is recorded as "<repo>\third_party\_quarantine\<name>": compare
    # against the redacted form too.
    rep_path = str(report.get("path", ""))
    if report.get("schema") != REPORT_SCHEMA or (
            rep_path != _redact_paths(str(src)) and Path(rep_path).resolve() != src):
        return refuse("audit report does not describe this quarantine directory - re-run the audit")
    highs = [f for f in report.get("findings", []) if f.get("severity") == HIGH]
    n_high = report.get("summary", {}).get("counts", {}).get(HIGH, len(highs))
    # Check the recorded scan result itself, not only the finding: the findings list is capped at
    # MAX_REPORTED_FINDINGS and the Defender finding is added last, so it can be truncated away.
    if ((report.get("defender") or {}).get("status") == "threat"
            or any(f.get("rule") == "defender_threat" for f in highs)):
        return refuse("Microsoft Defender reported a threat or a scan error (MpCmdRun exit 2); "
                      "this can never be overridden")
    if n_high and not args.force:
        for f in highs[:20]:
            print(f"   [HIGH] {f.get('rule')}: {f.get('file')}:{f.get('line')}  {f.get('message')}", file=sys.stderr)
        return refuse(f"latest audit has {n_high} HIGH finding(s); review them, then either fix the source or "
                      "re-run with --force --justification \"...\"")
    current = tree_digest(src)
    if current != report.get("tree_sha256"):
        return refuse("the quarantined tree changed since it was audited (tree digest mismatch) - re-run the audit")

    # Neutralize agent-instruction files while still in quarantine, so they are never live under
    # third_party/, then move the whole tree with ONE atomic same-volume rename. Never fall back to
    # shutil.move's copy+delete: if any process holds a handle inside the tree (e.g. an editor's Git
    # integration watching a nested .git), Windows refuses the rename, and a copy+delete would leave
    # a half-deleted quarantine tree next to an unverified copy.
    neutralized = neutralize_agent_files(src)
    dst.parent.mkdir(parents=True, exist_ok=True)
    try:
        os.rename(src, dst)
    except OSError as ex:
        restored_ok = True
        for n in reversed(neutralized):
            try:
                os.rename(src / n["to"], src / n["from"])
            except OSError:
                restored_ok = False
        hint = (" (another process holds a handle inside the tree - e.g. an editor's Git integration "
                "watching its .git; close that repository there and retry)")
        # strerror/winerror only: str(ex) embeds both absolute paths (machine/user specific)
        err = f"[WinError {ex.winerror}] {ex.strerror}" if getattr(ex, "winerror", None) else f"[Errno {ex.errno}] {ex.strerror}"
        return refuse(f"atomic rename to {_display(dst)} failed: {err}{hint}"
                      + ("" if restored_ok else "; WARNING: some neutralized agent files could not be restored"))
    promotion = {"promoted_at": utc_now(), "destination": str(dst), "forced": bool(args.force and n_high),
                 "justification": (args.justification or "").strip() or None, "high_findings_at_promotion": n_high,
                 "tree_sha256_verified": current, "neutralized_agent_files": neutralized}
    report["promotion"] = promotion
    digest = write_report(report_path, report)
    append_log(log, {"ts": promotion["promoted_at"], "event": "promote", "name": name, "from": str(src), "to": str(dst),
                     "forced": promotion["forced"], "justification": promotion["justification"],
                     "high_findings": n_high, "tree_sha256": current, "neutralized": neutralized,
                     "report": _display(report_path), "report_sha256": digest, "tool_version": TOOL_VERSION})
    print(f"audit_repo: promoted '{name}' -> {_display(dst)}" + (" (FORCED)" if promotion["forced"] else ""))
    for n in neutralized:
        print(f"  neutralized agent-instruction file: {n['from']} -> {n['to']}")
    return 0


# =============================================================================================
# CLI
# =============================================================================================
def _common(ap: argparse.ArgumentParser) -> None:
    ap.add_argument("--quarantine-root", default=str(QUARANTINE_ROOT))
    ap.add_argument("--report-dir", default=str(REPORT_DIR))
    ap.add_argument("--log", default=str(AUDIT_LOG), help="append-only JSONL audit log")


def main(argv: list[str] | None = None) -> int:
    _configure_stdio()
    argv = list(sys.argv[1:] if argv is None else argv)
    if argv and argv[0] == "promote":
        ap = argparse.ArgumentParser(prog="audit_repo.py promote",
                                     description="Promote an audited repo from quarantine to third_party/.")
        ap.add_argument("name")
        _common(ap)
        ap.add_argument("--third-party-root", default=str(THIRD_PARTY_ROOT))
        ap.add_argument("--force", action="store_true", help="promote despite HIGH findings (needs --justification)")
        ap.add_argument("--justification", help="recorded reason for --force")
        return cmd_promote(ap.parse_args(argv[1:]))
    if argv and argv[0] == "audit":
        argv = argv[1:]
    ap = argparse.ArgumentParser(prog="audit_repo.py [audit]", description="Static pre-execution audit of a repo.")
    ap.add_argument("name", help="repository name (directory under the quarantine root)")
    _common(ap)
    ap.add_argument("--path", help="audit this directory instead of <quarantine-root>/<name>")
    ap.add_argument("--defender", action="store_true", help="also run a Microsoft Defender custom scan")
    ap.add_argument("--defender-exe", default=str(DEFAULT_DEFENDER))
    ap.add_argument("--no-git", action="store_true", help="do not invoke git (metadata is still read from .git files)")
    return cmd_audit(ap.parse_args(argv))


if __name__ == "__main__":
    sys.exit(main())
