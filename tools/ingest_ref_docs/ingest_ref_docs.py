#!/usr/bin/env python3
"""ingest_ref_docs -- offline reference-documentation indexer (SQLite FTS5). Never executes anything.

Modes:
  --zip PATH [--name NAME]   Defender-scan the archive (fail closed), then extract ONLY allowlisted
                             text files into ref_docs_local/sources/<name>/ (zip-slip + zip-bomb
                             protection) and index them.
  --dir PATH --name NAME     index an existing directory of public docs in place (nothing is copied).
  --list                     list indexed sources.
  --remove NAME              drop a source from the index (and its extracted copy, if any).

Index: ref_docs_local/index.sqlite
  sources(name, provenance public|licensed-confidential|unknown, origin path, zip sha256, ingested_at,
          file count, ...)        files(source, relpath, sha256, size)
  chunks  FTS5(source, relpath, title, heading, content): Markdown-heading-aware ~2-4 KB chunks;
          HTML is reduced to text with html.parser (script/style dropped).
Query with tools/ingest_ref_docs/query.py.

PROVENANCE GATE: sources whose name, archive file name or top-level paths match confidential
console-SDK documentation patterns (GDKX, XDK, Scarlett, Prospero, Orbis, PS5 SDK, PS4 SDK, NDA;
case-insensitive; word/camel-case tokens, plus raw substrings for the distinctive codenames) are
REFUSED: such material is confidential licensee documentation, and putting it in a shared index would
break clean-room separation. Override only with --licensed-confidential --attest "<text>" (recorded;
hidden from default queries).

Exit codes: 0 ok, 2 usage/IO error, 3 refused by the provenance gate, 4 Defender threat or scan
            failure, 5 archive rejected by zip-bomb limits.
"""
from __future__ import annotations

import argparse
import contextlib
import datetime as _dt
import hashlib
import json
import os
import re
import shutil
import sqlite3
import stat
import struct
import subprocess
import sys
import zipfile
from dataclasses import dataclass, field
from html.parser import HTMLParser
from pathlib import Path, PurePosixPath
from typing import Any, Iterable

TOOL_VERSION = "1.0.0"
SCHEMA_VERSION = 1
ROOT = Path(__file__).resolve().parents[2]
DEFAULT_INDEX = ROOT / "ref_docs_local" / "index.sqlite"
DEFAULT_SOURCES = ROOT / "ref_docs_local" / "sources"
DEFAULT_DEFENDER = Path(r"C:\Program Files\Windows Defender\MpCmdRun.exe")

ALLOWED_EXTS = frozenset({".md", ".markdown", ".txt", ".rst", ".html", ".htm", ".json", ".yaml", ".yml", ".csv"})
MARKDOWN_EXTS = frozenset({".md", ".markdown", ".txt"})
RST_EXTS = frozenset({".rst"})
HTML_EXTS = frozenset({".html", ".htm"})

EXIT_OK, EXIT_USAGE, EXIT_REFUSED, EXIT_DEFENDER, EXIT_BOMB = 0, 2, 3, 4, 5

DEFAULT_MAX_FILES = 200_000
DEFAULT_MAX_TOTAL = 4 * 1024 ** 3
DEFAULT_MAX_FILE = 64 * 1024 ** 2
DEFAULT_MAX_RATIO = 200.0
# Small, highly repetitive text legitimately compresses past 200:1; the ratio limit only applies to
# members whose declared uncompressed size is at least this large.
RATIO_MIN_BYTES = 64 * 1024

CHUNK_TARGET = 3 * 1024   # aim for ~3 KB chunks...
CHUNK_MAX = 4 * 1024      # ...never above 4 KB (UTF-8 bytes)

NAME_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]{0,79}$")
WINDOWS_RESERVED = frozenset({"con", "prn", "aux", "nul", *(f"com{i}" for i in range(1, 10)),
                              *(f"lpt{i}" for i in range(1, 10))})

# ---- provenance gate --------------------------------------------------------------------------
CONFIDENTIAL_PATTERNS: list[tuple[str, tuple[str, ...]]] = [
    ("GDKX", ("gdkx",)), ("XDK", ("xdk",)), ("Scarlett", ("scarlett",)), ("Prospero", ("prospero",)),
    ("Orbis", ("orbis",)), ("PS5 SDK", ("ps", "5", "sdk")), ("PS4 SDK", ("ps", "4", "sdk")),
    ("NDA", ("nda",)),
]
# Tokens: upper-case runs ("SDK", "GDKX"), capitalised/lower words ("Prospero", "docs"), digit runs.
# Matching whole tokens avoids false hits like "agenda"/"standard" for NDA or "prosperous" for Prospero
# while still catching "ProsperoSDK", "PS5_SDK", "ps5-sdk", "GDKX-2024".
_TOKEN_RE = re.compile(r"[A-Z]+(?![a-z])|[A-Z]?[a-z]+|[0-9]+")
# The tokenizer cannot split all-lower-case concatenations ("prosperosdk", "xdkdocs", "orbissdk"), so the
# distinctive codenames are additionally matched as raw substrings of the lower-cased candidate, with
# guards for the ordinary words that contain them ("prosperous"; "orbis" only at a word start).
# NDA / PS4 SDK / PS5 SDK stay whole-token only: far too many ordinary words contain "nda".
_RAW_CODENAMES: dict[str, re.Pattern[str]] = {
    "GDKX": re.compile(r"gdkx"), "XDK": re.compile(r"xdk"), "Scarlett": re.compile(r"scarlett"),
    "Prospero": re.compile(r"prospero(?!us)"), "Orbis": re.compile(r"(?<![a-z])orbis"),
}

REFUSAL_TEXT = """\
REFUSED: source '{name}' matches confidential console-SDK documentation pattern(s): {hits}.
Material of this kind is confidential licensee documentation distributed under platform-holder
agreements (NDA). Putting it into the shared reference index would break clean-room separation:
anyone who queries the index could be contaminated, and nothing derived from it may flow into this
project's implementation. Nothing was extracted or indexed.
If you are personally licensed and must index it for your own licensed work, re-run with
    --licensed-confidential --attest "<who you are, which agreement covers it, why it is needed>"
It will then be recorded as provenance=licensed-confidential and hidden from default queries."""

CONFIDENTIAL_WARNING = """\
WARNING: source '{name}' recorded as provenance=licensed-confidential.
  attestation: {attest}
  Licensed-confidential sources must NEVER be consulted by clean-room implementers.
  query.py hides them unless --include-confidential is passed."""

SCHEMA_SQL = """
CREATE TABLE IF NOT EXISTS meta(key TEXT PRIMARY KEY, value TEXT NOT NULL);
CREATE TABLE IF NOT EXISTS sources(
  name         TEXT PRIMARY KEY,
  provenance   TEXT NOT NULL CHECK (provenance IN ('public', 'licensed-confidential', 'unknown')),
  origin_kind  TEXT NOT NULL CHECK (origin_kind IN ('zip', 'dir')),
  origin_path  TEXT NOT NULL,
  zip_sha256   TEXT,
  ingested_at  TEXT NOT NULL,
  file_count   INTEGER NOT NULL,
  chunk_count  INTEGER NOT NULL,
  attestation  TEXT,
  defender     TEXT,
  tool_version TEXT NOT NULL,
  report_json  TEXT
);
CREATE TABLE IF NOT EXISTS files(
  source TEXT NOT NULL,
  relpath TEXT NOT NULL,
  sha256 TEXT NOT NULL,
  size INTEGER NOT NULL,
  chunk_count INTEGER NOT NULL,
  PRIMARY KEY (source, relpath)
);
CREATE VIRTUAL TABLE IF NOT EXISTS chunks USING fts5(
  source UNINDEXED, relpath, title, heading, content,
  tokenize = 'unicode61 remove_diacritics 2'
);
"""


# =============================================================================================
# helpers
# =============================================================================================
def utc_now() -> str:
    return _dt.datetime.now(_dt.timezone.utc).replace(microsecond=0).isoformat().replace("+00:00", "Z")


def _configure_stdio() -> None:
    for s in (sys.stdout, sys.stderr):
        try:
            s.reconfigure(errors="backslashreplace")  # type: ignore[union-attr]
        except (AttributeError, ValueError):
            pass


def sha256_file(path: Path) -> str:
    with open(path, "rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def run_defender(exe: Path, target: Path, timeout: int = 3600) -> dict[str, Any]:
    """Defender custom scan. MpCmdRun exit code 0 = no malware found; 2 = malware found or scan errors;
    the exit code does not tell the two apart, so both are recorded under the status "threat". Source:
    Microsoft Learn, "Configure and manage Microsoft Defender Antivirus with the MpCmdRun command-line
    tool". `.py` exe = test stand-in."""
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


def _tokens(s: str) -> list[str]:
    return [t.lower() for t in _TOKEN_RE.findall(s)]


def _has_run(tokens: list[str], seq: tuple[str, ...]) -> bool:
    n = len(seq)
    return any(tuple(tokens[i:i + n]) == seq for i in range(len(tokens) - n + 1))


def confidential_hits(candidates: Iterable[str]) -> list[dict[str, str]]:
    """Which confidential-SDK patterns match which candidate strings (names / top-level paths)."""
    hits: list[dict[str, str]] = []
    seen: set[tuple[str, str]] = set()
    for cand in candidates:
        if not cand:
            continue
        toks = _tokens(cand)
        low = cand.lower()
        for label, seq in CONFIDENTIAL_PATTERNS:
            raw = _RAW_CODENAMES.get(label)
            if _has_run(toks, seq) or (raw is not None and raw.search(low)):
                if (label, cand) not in seen:
                    seen.add((label, cand))
                    hits.append({"pattern": label, "matched": cand})
    return hits


# =============================================================================================
# zip safety
# =============================================================================================
@dataclass
class Limits:
    max_files: int
    max_total: int
    max_file: int
    max_ratio: float


@dataclass
class ExtractReport:
    extracted: list[str] = field(default_factory=list)
    filtered: list[str] = field(default_factory=list)            # not on the extension allowlist
    rejected: list[dict[str, str]] = field(default_factory=list)  # unsafe or over a per-file limit


class BombLimitError(Exception):
    """Archive-level limit exceeded: the whole archive is rejected."""


def zip_declared_entries(path: Path) -> int | None:
    """Entry count from the End Of Central Directory record (ZIP64-aware), read before zipfile
    materialises the central directory in memory. Layout: PKWARE APPNOTE.TXT 4.3.14-4.3.16."""
    eocd_size, max_comment, z64_locator_size, z64_eocd_size = 22, 0xFFFF, 20, 56
    size = path.stat().st_size
    with open(path, "rb") as f:
        tail_len = min(size, eocd_size + max_comment)
        f.seek(size - tail_len)
        tail = f.read(tail_len)
        idx = tail.rfind(b"PK\x05\x06")
        if idx < 0 or len(tail) - idx < eocd_size:
            return None
        total = struct.unpack_from("<H", tail, idx + 10)[0]  # total number of entries
        if total != 0xFFFF:  # 0xFFFF: the real count is in the ZIP64 record
            return total
        loc = idx - z64_locator_size  # ZIP64 end of central directory locator precedes the EOCD record
        if loc >= 0 and tail[loc:loc + 4] == b"PK\x06\x07":
            z64 = struct.unpack_from("<Q", tail, loc + 8)[0]  # offset of the ZIP64 EOCD record
            if 0 <= z64 <= size - z64_eocd_size:
                f.seek(z64)
                rec = f.read(z64_eocd_size)
                if rec[:4] == b"PK\x06\x06":
                    return struct.unpack_from("<Q", rec, 32)[0]  # total number of entries
    return None


def check_member_name(raw: str) -> tuple[list[str] | None, str | None]:
    """Zip-slip defence: returns (safe path components, None) or (None, reason)."""
    if "\x00" in raw:
        return None, "NUL byte in name"
    name = raw.replace("\\", "/")
    if name.startswith("/"):
        return None, "absolute path"
    if re.match(r"^[A-Za-z]:", name):
        return None, "drive-letter path"
    parts = [p for p in name.split("/") if p not in ("", ".")]
    if not parts:
        return None, "empty name"
    for p in parts:
        if p == "..":
            return None, "'..' path component (zip-slip)"
        if ":" in p:
            return None, "':' in a path component (drive or NTFS alternate data stream)"
        if p != p.rstrip(" ."):
            return None, "path component ends with a dot or space (Windows path aliasing)"
        if p.split(".")[0].lower() in WINDOWS_RESERVED:
            return None, "reserved Windows device name"
        if any(ord(c) < 32 or c in '<>"|?*' for c in p):
            return None, "invalid character in name"
    return parts, None


FILE_ATTRIBUTE_REPARSE_POINT = 0x400  # winnt.h
ZIP_FLAG_ENCRYPTED = 0x1               # general purpose bit 0 (APPNOTE.TXT 4.4.4)


def _is_link(info: zipfile.ZipInfo) -> bool:
    # The Unix mode lives in the high 16 bits of external_attr.
    return stat.S_ISLNK(info.external_attr >> 16) or bool(info.external_attr & FILE_ATTRIBUTE_REPARSE_POINT)


def extract_members(zf: zipfile.ZipFile, infos: list[zipfile.ZipInfo], dest: Path,
                    limits: Limits) -> tuple[list[tuple[str, Path]], ExtractReport]:
    rep = ExtractReport()
    if len(infos) > limits.max_files:
        raise BombLimitError(f"{len(infos)} entries exceed --max-files {limits.max_files}")
    accepted: list[tuple[zipfile.ZipInfo, list[str]]] = []
    seen: set[str] = set()
    for info in infos:
        if info.is_dir():
            continue
        parts, why = check_member_name(info.filename)
        if parts is None:
            rep.rejected.append({"name": info.filename, "reason": why or "unsafe"})
            continue
        if _is_link(info):
            rep.rejected.append({"name": info.filename, "reason": "symbolic link / reparse point"})
            continue
        if info.flag_bits & ZIP_FLAG_ENCRYPTED:
            rep.rejected.append({"name": info.filename, "reason": "encrypted member"})
            continue
        if PurePosixPath(parts[-1]).suffix.lower() not in ALLOWED_EXTS:
            rep.filtered.append(info.filename)
            continue
        if info.file_size > limits.max_file:
            rep.rejected.append({"name": info.filename,
                                 "reason": f"uncompressed size {info.file_size} > --max-file-bytes {limits.max_file}"})
            continue
        ratio = info.file_size / max(info.compress_size, 1)
        if info.file_size >= RATIO_MIN_BYTES and ratio > limits.max_ratio:
            rep.rejected.append({"name": info.filename,
                                 "reason": f"compression ratio {ratio:.0f}:1 > --max-ratio {limits.max_ratio:g}:1"})
            continue
        key = "/".join(parts).casefold()  # NTFS is case-insensitive: never let two members alias
        if key in seen:
            rep.rejected.append({"name": info.filename, "reason": "duplicate (case-insensitive) name"})
            continue
        seen.add(key)
        accepted.append((info, parts))

    declared_total = sum(i.file_size for i, _ in accepted)
    if declared_total > limits.max_total:
        raise BombLimitError(f"declared uncompressed total {declared_total} bytes exceeds "
                             f"--max-total-bytes {limits.max_total}")

    dest.mkdir(parents=True, exist_ok=True)
    dest_res = dest.resolve()
    written_total = 0
    out: list[tuple[str, Path]] = []
    for info, parts in accepted:
        target = dest.joinpath(*parts)
        if not target.resolve().is_relative_to(dest_res):  # defence in depth
            rep.rejected.append({"name": info.filename, "reason": "resolves outside the destination"})
            continue
        n = 0
        try:
            target.parent.mkdir(parents=True, exist_ok=True)
            # Sizes are enforced while streaming: header values are attacker-controlled.
            with zf.open(info) as src, open(target, "xb") as dst:
                while chunk := src.read(1024 * 1024):
                    n += len(chunk)
                    written_total += len(chunk)
                    if n > info.file_size or n > limits.max_file:
                        raise BombLimitError(f"member {info.filename!r} inflates beyond its declared size")
                    if written_total > limits.max_total:
                        raise BombLimitError(f"extracted bytes exceed --max-total-bytes {limits.max_total}")
                    dst.write(chunk)
        except BombLimitError:
            raise
        except (OSError, zipfile.BadZipFile, NotImplementedError, EOFError) as ex:
            with contextlib.suppress(OSError):
                target.unlink()
            rep.rejected.append({"name": info.filename, "reason": f"extraction failed: {type(ex).__name__}: {ex}"})
            continue
        rel = "/".join(parts)
        rep.extracted.append(rel)
        out.append((rel, target))
    return out, rep


# =============================================================================================
# text extraction + chunking
# =============================================================================================
class _HTMLText(HTMLParser):
    """HTML -> Markdown-ish text: headings become '#' lines, <pre> becomes a fenced block."""
    SKIP = frozenset({"script", "style", "noscript", "template"})
    HEADINGS = frozenset({"h1", "h2", "h3", "h4", "h5", "h6"})
    BLOCK = frozenset({"p", "div", "section", "article", "header", "footer", "nav", "main", "aside", "ul",
                       "ol", "li", "table", "thead", "tbody", "tr", "td", "th", "dl", "dt", "dd", "blockquote",
                       "figure", "figcaption", "form", "br", "hr", "body", "caption"})

    def __init__(self) -> None:
        super().__init__(convert_charrefs=True)
        self.parts: list[str] = []
        self.title_parts: list[str] = []
        self.skip = 0
        self.in_title = False
        self.in_pre = 0

    def handle_starttag(self, tag: str, attrs: list[tuple[str, str | None]]) -> None:
        if tag in self.SKIP:
            self.skip += 1
        elif self.skip:
            return
        elif tag == "title":
            self.in_title = True
        elif tag in self.HEADINGS:
            self.parts.append("\n\n" + "#" * int(tag[1]) + " ")
        elif tag == "pre":
            self.parts.append("\n\n```\n")
            self.in_pre += 1
        elif tag in self.BLOCK:
            self.parts.append("\n- " if tag == "li" else "\n")

    def handle_startendtag(self, tag: str, attrs: list[tuple[str, str | None]]) -> None:
        if not self.skip and tag in ("br", "hr"):
            self.parts.append("\n")

    def handle_endtag(self, tag: str) -> None:
        if tag in self.SKIP:
            self.skip = max(0, self.skip - 1)
        elif self.skip:
            return
        elif tag == "title":
            self.in_title = False
        elif tag in self.HEADINGS:
            self.parts.append("\n\n")
        elif tag == "pre":
            self.parts.append("\n```\n\n")
            self.in_pre = max(0, self.in_pre - 1)
        elif tag in self.BLOCK:
            self.parts.append("\n")

    def handle_data(self, data: str) -> None:
        if self.skip:
            return
        if self.in_title:
            self.title_parts.append(data)
        elif self.in_pre:
            self.parts.append(data)
        else:
            self.parts.append(re.sub(r"\s+", " ", data))


def html_to_text(html: str) -> tuple[str | None, str]:
    p = _HTMLText()
    p.feed(html)
    p.close()
    text = "".join(p.parts)
    text = "\n".join(line.rstrip() for line in text.splitlines())
    text = re.sub(r"\n{3,}", "\n\n", text).strip()
    title = " ".join("".join(p.title_parts).split()) or None
    return title, text


def decode_text(raw: bytes) -> str | None:
    """Decode a text file; None if it looks binary."""
    if raw.startswith(b"\xef\xbb\xbf"):
        return raw[3:].decode("utf-8", errors="replace")
    if raw.startswith((b"\xff\xfe", b"\xfe\xff")):
        return raw.decode("utf-16", errors="replace")
    if b"\x00" in raw[:8192]:
        return None
    try:
        return raw.decode("utf-8")
    except UnicodeDecodeError:
        return raw.decode("cp1252", errors="replace")


@dataclass
class Chunk:
    heading: str
    content: str


_FENCE_OPEN = re.compile(r"^ {0,3}(`{3,}|~{3,})")
_FENCE_CLOSE = re.compile(r"^ {0,3}(`{3,}|~{3,})\s*$")
_ATX = re.compile(r"^ {0,3}(#{1,6})(?:[ \t]+(.*?))?[ \t]*$")
_SETEXT = re.compile(r"^ {0,3}(=+|-+)[ \t]*$")
_BLOCK_START = re.compile(r"^\s*(?:[-*+]\s|\d+[.)]\s|>|\||\t| {4})")
_RST_ADORN = re.compile(r"^([=\-~^\"'`#*+:.<>_])\1{2,}\s*$")


def _blen(s: str) -> int:
    return len(s.encode("utf-8"))


def _hard_split(s: str, limit: int) -> list[str]:
    bs = s.encode("utf-8")
    out = []
    while bs:
        cut = min(len(bs), limit)
        while 0 < cut < len(bs) and (bs[cut] & 0xC0) == 0x80:  # never cut inside a UTF-8 sequence
            cut -= 1
        out.append(bs[:cut].decode("utf-8"))
        bs = bs[cut:]
    return out


def _pack(units: list[str], sep: str, target: int, limit: int, finer: Any) -> list[str]:
    pieces: list[str] = []
    cur: list[str] = []
    cur_len = 0
    for u in units:
        ulen = _blen(u)
        if ulen > limit:
            if cur:
                pieces.append(sep.join(cur))
                cur, cur_len = [], 0
            pieces.extend(finer(u))
            continue
        if cur and cur_len + len(sep) + ulen > target:
            pieces.append(sep.join(cur))
            cur, cur_len = [], 0
        cur.append(u)
        cur_len += ulen + (len(sep) if len(cur) > 1 else 0)
    if cur:
        pieces.append(sep.join(cur))
    return [p for p in (x.strip("\n") for x in pieces) if p.strip()]


def split_long(text: str, target: int = CHUNK_TARGET, limit: int = CHUNK_MAX) -> list[str]:
    """Split a section into <= `limit`-byte pieces at paragraph, then line, then byte boundaries."""
    if _blen(text) <= limit:
        return [text]

    def by_lines(para: str) -> list[str]:
        return _pack(para.split("\n"), "\n", target, limit, lambda line: _hard_split(line, limit))

    return _pack(re.split(r"\n[ \t]*\n", text), "\n\n", target, limit, by_lines)


def split_sections(text: str, mode: str) -> tuple[str | None, list[tuple[str, str]]]:
    """Split into (heading path, body) sections. mode: markdown | rst | plain.
    Returns (first level-1 heading or front-matter title, sections)."""
    lines = text.splitlines()
    sections: list[tuple[str, str]] = []
    stack: list[str] = []
    body: list[str] = []
    title: str | None = None
    rst_levels: list[str] = []

    def heading_path() -> str:
        return " > ".join(h for h in stack if h)

    def flush() -> None:
        content = "\n".join(body).strip()
        if content:
            sections.append((heading_path(), content))
        body.clear()

    def set_heading(level: int, text_: str) -> None:
        nonlocal title
        flush()
        del stack[level - 1:]
        stack.extend([""] * (level - 1 - len(stack)))
        stack.append(text_)
        if level == 1 and title is None:
            title = text_

    i = 0
    if mode == "markdown" and lines and lines[0].strip() == "---":  # YAML front matter
        for j in range(1, min(len(lines), 200)):
            if lines[j].strip() in ("---", "..."):
                for fm in lines[1:j]:
                    m = re.match(r"^title:\s*(.+?)\s*$", fm)
                    if m:
                        title = m.group(1).strip("'\"")
                i = j + 1
                break
    fence: str | None = None
    while i < len(lines):
        line = lines[i]
        if mode == "plain":
            body.append(line)
            i += 1
            continue
        if mode == "markdown":
            if fence is not None:
                m = _FENCE_CLOSE.match(line)
                if m and m.group(1)[0] == fence[0] and len(m.group(1)) >= len(fence):
                    fence = None
                body.append(line)
                i += 1
                continue
            m = _FENCE_OPEN.match(line)
            if m:
                fence = m.group(1)
                body.append(line)
                i += 1
                continue
            m = _ATX.match(line)
            if m:
                text_ = re.sub(r"[ \t]+#+[ \t]*$", "", (m.group(2) or "")).strip()
                set_heading(len(m.group(1)), text_)
                i += 1
                continue
            if (i + 1 < len(lines) and line.strip() and _SETEXT.match(lines[i + 1])
                    and not _SETEXT.match(line) and not _BLOCK_START.match(line)):
                set_heading(1 if lines[i + 1].strip()[0] == "=" else 2, line.strip())
                i += 2
                continue
        elif mode == "rst":
            nxt = lines[i + 1] if i + 1 < len(lines) else ""
            if (line.strip() and not _RST_ADORN.match(line) and _RST_ADORN.match(nxt)
                    and len(nxt.strip()) >= len(line.strip())):
                over = bool(body) and body[-1].strip() == nxt.strip()
                if over:
                    body.pop()  # the overline was collected as body text
                key = nxt.strip()[0] + ("o" if over else "")
                if key not in rst_levels:
                    rst_levels.append(key)
                set_heading(min(rst_levels.index(key) + 1, 6), line.strip())
                i += 2
                continue
        body.append(line)
        i += 1
    flush()
    return title, sections


def chunk_document(relpath: str, raw: bytes) -> tuple[str, list[Chunk]] | None:
    """Returns (document title, chunks) or None for binary content."""
    text = decode_text(raw)
    if text is None:
        return None
    ext = PurePosixPath(relpath).suffix.lower()
    html_title = None
    if ext in HTML_EXTS:
        html_title, text = html_to_text(text)
        mode = "markdown"
    elif ext in MARKDOWN_EXTS:
        mode = "markdown"
    elif ext in RST_EXTS:
        mode = "rst"
    else:
        mode = "plain"   # JSON/YAML/CSV: '#' lines are comments, not headings
    first_h1, sections = split_sections(text, mode)
    title = html_title or first_h1 or PurePosixPath(relpath).stem
    chunks = [Chunk(h, piece) for h, body in sections for piece in split_long(body)]
    return title, chunks


# =============================================================================================
# index
# =============================================================================================
def open_index(path: Path) -> sqlite3.Connection:
    path.parent.mkdir(parents=True, exist_ok=True)
    conn = sqlite3.connect(path)
    conn.executescript(SCHEMA_SQL)
    with conn:
        conn.execute("INSERT OR IGNORE INTO meta(key, value) VALUES ('schema_version', ?)", (str(SCHEMA_VERSION),))
    return conn


def index_source(index: Path, name: str, provenance: str, origin_kind: str, origin_path: str,
                 zip_sha256: str | None, files: list[tuple[str, Path]], attestation: str | None,
                 defender: str | None, report: dict[str, Any]) -> tuple[int, int]:
    rows_files: list[tuple[str, str, str, int, int]] = []
    rows_chunks: list[tuple[str, str, str, str, str]] = []
    skipped_binary: list[str] = []
    unreadable: list[dict[str, str]] = []
    for rel, path in files:
        try:
            raw = path.read_bytes()
        except OSError as ex:  # one locked/denied file must not abort the whole source
            unreadable.append({"name": rel, "reason": f"{type(ex).__name__}: {ex}"[:300]})
            continue
        doc = chunk_document(rel, raw)
        if doc is None:
            skipped_binary.append(rel)
            continue
        title, chunks = doc
        rows_files.append((name, rel, hashlib.sha256(raw).hexdigest(), len(raw), len(chunks)))
        rows_chunks.extend((name, rel, title, c.heading, c.content) for c in chunks)
    report["skipped_binary"] = skipped_binary
    report["unreadable"] = unreadable
    for u in unreadable:
        print(f"  UNREADABLE {u['name']!r}: {u['reason']}", file=sys.stderr)
    with contextlib.closing(open_index(index)) as conn:
        with conn:  # one transaction: a source is replaced atomically
            conn.execute("DELETE FROM chunks WHERE source = ?", (name,))
            conn.execute("DELETE FROM files WHERE source = ?", (name,))
            conn.execute("DELETE FROM sources WHERE name = ?", (name,))
            conn.execute(
                "INSERT INTO sources(name, provenance, origin_kind, origin_path, zip_sha256, ingested_at, "
                "file_count, chunk_count, attestation, defender, tool_version, report_json) "
                "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
                (name, provenance, origin_kind, origin_path, zip_sha256, utc_now(), len(rows_files),
                 len(rows_chunks), attestation, defender, TOOL_VERSION, json.dumps(report, ensure_ascii=True)))
            conn.executemany("INSERT INTO files(source, relpath, sha256, size, chunk_count) VALUES (?, ?, ?, ?, ?)",
                             rows_files)
            conn.executemany("INSERT INTO chunks(source, relpath, title, heading, content) VALUES (?, ?, ?, ?, ?)",
                             rows_chunks)
    return len(rows_files), len(rows_chunks)


# =============================================================================================
# commands
# =============================================================================================
def _existing_provenance(index: Path, name: str) -> str | None:
    if not index.is_file():
        return None
    try:
        with contextlib.closing(sqlite3.connect(f"{index.resolve().as_uri()}?mode=ro", uri=True)) as conn:
            row = conn.execute("SELECT provenance FROM sources WHERE name = ?", (name,)).fetchone()
    except sqlite3.Error:
        return None
    return row[0] if row else None


def _gate(hits: list[dict[str, str]], args: argparse.Namespace, name: str) -> tuple[int, str]:
    if args.licensed_confidential:
        print(CONFIDENTIAL_WARNING.format(name=name, attest=args.attest.strip()), file=sys.stderr)
        return EXIT_OK, "licensed-confidential"
    # Re-ingesting (refreshing) a source must never silently downgrade it from licensed-confidential:
    # that would make it visible to default (clean-room) queries without a new attestation.
    if _existing_provenance(Path(args.index), name) == "licensed-confidential":
        print(f"REFUSED: source '{name}' is recorded as provenance=licensed-confidential; replacing it without "
              "--licensed-confidential --attest \"...\" would expose it to default queries. Pass the override "
              "again, or --remove the source first.", file=sys.stderr)
        return EXIT_REFUSED, ""
    if hits:
        desc = ", ".join(f"{h['pattern']} (in {h['matched']!r})" for h in hits[:10])
        print(REFUSAL_TEXT.format(name=name, hits=desc), file=sys.stderr)
        return EXIT_REFUSED, ""
    return EXIT_OK, args.provenance


def _safe_remove_tree(sources_root: Path, name: str) -> None:
    target = sources_root / name
    if not NAME_RE.match(name) or not target.exists():
        return
    if target.is_symlink() or target.is_junction() or target.resolve().parent != sources_root.resolve():
        raise OSError(f"refusing to delete unexpected path {target}")
    shutil.rmtree(target)


def _limits(args: argparse.Namespace) -> Limits:
    return Limits(args.max_files, args.max_total_bytes, args.max_file_bytes, args.max_ratio)


def _print_report(name: str, rep: ExtractReport, n_files: int, n_chunks: int) -> None:
    print(f"ingest_ref_docs: '{name}': indexed {n_files} files -> {n_chunks} chunks; "
          f"filtered (not allowlisted) {len(rep.filtered)}; rejected {len(rep.rejected)}")
    for r in rep.rejected[:50]:
        print(f"  REJECTED {r['name']!r}: {r['reason']}")
    if len(rep.rejected) > 50:
        print(f"  ... {len(rep.rejected) - 50} more rejected entries")


def cmd_zip(args: argparse.Namespace) -> int:
    zpath = Path(args.zip).resolve()
    if not zpath.is_file():
        print(f"ingest_ref_docs: zip not found: {zpath}", file=sys.stderr)
        return EXIT_USAGE
    name = args.name or (re.sub(r"[^A-Za-z0-9._-]+", "_", zpath.stem).strip("._-")[:80] or "source")
    if not NAME_RE.match(name):
        print(f"ingest_ref_docs: invalid --name {name!r} (allowed: [A-Za-z0-9._-], max 80)", file=sys.stderr)
        return EXIT_USAGE
    limits = _limits(args)
    sources_root = Path(args.sources_root).resolve()

    # 1. Defender first: the archive is untrusted until scanned. Fail closed on anything but "clean".
    if args.no_defender:
        defender = "skipped (--no-defender)"
    else:
        d = run_defender(Path(args.defender_exe), zpath)
        if d["status"] != "clean":
            why = ("Defender reported a THREAT or a scan error (MpCmdRun exit code 2)" if d["status"] == "threat"
                   else f"Defender scan did not complete (status {d['status']}, exit code {d.get('exit_code')})")
            print(f"ingest_ref_docs: ABORTED - {why} for {zpath}. Nothing was extracted. "
                  "(--no-defender skips the scan explicitly.)", file=sys.stderr)
            return EXIT_DEFENDER
        defender = "clean (MpCmdRun exit code 0)"

    # 2. Entry-count precheck from the EOCD record, before zipfile parses the central directory.
    try:
        declared = zip_declared_entries(zpath)
    except OSError as ex:
        print(f"ingest_ref_docs: cannot read {zpath}: {ex}", file=sys.stderr)
        return EXIT_USAGE
    if declared is not None and declared > limits.max_files:
        print(f"ingest_ref_docs: REJECTED archive - {declared} entries exceed --max-files {limits.max_files} "
              "(zip-bomb limit). Nothing was extracted.", file=sys.stderr)
        return EXIT_BOMB
    try:
        zf = zipfile.ZipFile(zpath)
    except (zipfile.BadZipFile, OSError) as ex:
        print(f"ingest_ref_docs: not a readable zip archive: {zpath}: {ex}", file=sys.stderr)
        return EXIT_USAGE
    with zf:
        infos = zf.infolist()
        # 3. Provenance gate: source name, archive file name and every top-level path.
        tops = sorted({i.filename.replace("\\", "/").lstrip("/").split("/", 1)[0] for i in infos})
        hits = confidential_hits([name, zpath.name, *tops])
        rc, provenance = _gate(hits, args, name)
        if rc:
            return rc
        # 4. Extract allowlisted text into a fresh staging dir, then swap it into place.
        sources_root.mkdir(parents=True, exist_ok=True)
        staging = sources_root / f".staging-{name}-{os.getpid()}"
        if staging.exists():
            shutil.rmtree(staging)
        try:
            files, rep = extract_members(zf, infos, staging, limits)
        except BombLimitError as ex:
            shutil.rmtree(staging, ignore_errors=True)
            print(f"ingest_ref_docs: REJECTED archive - {ex} (zip-bomb limit). Nothing was indexed.", file=sys.stderr)
            return EXIT_BOMB
        except BaseException:
            shutil.rmtree(staging, ignore_errors=True)
            raise
    final = sources_root / name
    try:
        _safe_remove_tree(sources_root, name)
        os.rename(staging, final)
    except OSError as ex:
        shutil.rmtree(staging, ignore_errors=True)
        print(f"ingest_ref_docs: cannot install extracted tree at {final}: {ex}", file=sys.stderr)
        return EXIT_USAGE
    files = [(rel, final / Path(*rel.split("/"))) for rel, _ in files]
    report = {"extracted": len(rep.extracted), "filtered": rep.filtered[:1000], "filtered_count": len(rep.filtered),
              "rejected": rep.rejected[:1000], "rejected_count": len(rep.rejected),
              "limits": vars(limits), "confidential_hits": hits}
    n_files, n_chunks = index_source(Path(args.index), name, provenance, "zip", str(zpath), sha256_file(zpath),
                                     files, args.attest.strip() if args.attest else None, defender, report)
    _print_report(name, rep, n_files, n_chunks)
    return EXIT_OK


def cmd_dir(args: argparse.Namespace) -> int:
    root = Path(args.dir).resolve()
    if not root.is_dir():
        print(f"ingest_ref_docs: directory not found: {root}", file=sys.stderr)
        return EXIT_USAGE
    name = args.name
    if not name or not NAME_RE.match(name):
        print("ingest_ref_docs: --dir requires a valid --name ([A-Za-z0-9._-], max 80)", file=sys.stderr)
        return EXIT_USAGE
    children = sorted(p.name for p in root.iterdir())
    hits = confidential_hits([name, root.name, *children])
    rc, provenance = _gate(hits, args, name)
    if rc:
        return rc
    limits = _limits(args)
    rep = ExtractReport()
    files: list[tuple[str, Path]] = []
    for dirpath, dirnames, filenames in os.walk(root, followlinks=False):
        dirnames[:] = sorted(d for d in dirnames if not d.startswith(".")
                             and not os.path.islink(os.path.join(dirpath, d))
                             and not os.path.isjunction(os.path.join(dirpath, d)))
        for fn in sorted(filenames):
            p = Path(dirpath) / fn
            rel = p.relative_to(root).as_posix()
            if p.is_symlink():
                rep.rejected.append({"name": rel, "reason": "symbolic link"})
                continue
            if p.suffix.lower() not in ALLOWED_EXTS:
                rep.filtered.append(rel)
                continue
            try:
                size = p.stat().st_size
            except OSError as ex:
                rep.rejected.append({"name": rel, "reason": f"cannot stat: {type(ex).__name__}: {ex}"[:300]})
                continue
            if size > limits.max_file:
                rep.rejected.append({"name": rel, "reason": f"size > --max-file-bytes {limits.max_file}"})
            else:
                files.append((rel, p))
                rep.extracted.append(rel)
                if len(files) > limits.max_files:
                    print(f"ingest_ref_docs: REJECTED - more than --max-files {limits.max_files} files", file=sys.stderr)
                    return EXIT_BOMB
    report = {"indexed_in_place": len(files), "filtered_count": len(rep.filtered),
              "rejected": rep.rejected[:1000], "rejected_count": len(rep.rejected), "confidential_hits": hits}
    n_files, n_chunks = index_source(Path(args.index), name, provenance, "dir", str(root), None, files,
                                     args.attest.strip() if args.attest else None, None, report)
    _print_report(name, rep, n_files, n_chunks)
    return EXIT_OK


def cmd_list(index: Path) -> int:
    if not index.exists():
        print(f"ingest_ref_docs: no index at {index}")
        return EXIT_OK
    with contextlib.closing(sqlite3.connect(index)) as conn:
        rows = conn.execute("SELECT name, provenance, origin_kind, file_count, chunk_count, ingested_at, origin_path "
                            "FROM sources ORDER BY name").fetchall()
    for name, prov, kind, nf, nc, at, origin in rows:
        print(f"{name:32} {prov:22} {kind:4} files={nf:<7} chunks={nc:<8} {at}  {origin}")
    return EXIT_OK


def cmd_remove(index: Path, sources_root: Path, name: str) -> int:
    if not NAME_RE.match(name):
        print(f"ingest_ref_docs: invalid name {name!r}", file=sys.stderr)
        return EXIT_USAGE
    if index.exists():
        with contextlib.closing(sqlite3.connect(index)) as conn, conn:
            row = conn.execute("SELECT origin_kind FROM sources WHERE name = ?", (name,)).fetchone()
            conn.execute("DELETE FROM chunks WHERE source = ?", (name,))
            conn.execute("DELETE FROM files WHERE source = ?", (name,))
            conn.execute("DELETE FROM sources WHERE name = ?", (name,))
        if row and row[0] == "zip":
            _safe_remove_tree(sources_root.resolve(), name)
    print(f"ingest_ref_docs: removed '{name}'")
    return EXIT_OK


def parse_args(argv: list[str] | None) -> argparse.Namespace:
    ap = argparse.ArgumentParser(description="Offline reference-doc indexer (SQLite FTS5).")
    mode = ap.add_mutually_exclusive_group(required=True)
    mode.add_argument("--zip", help="archive of docs to scan, extract (text only) and index")
    mode.add_argument("--dir", help="directory of public docs to index in place")
    mode.add_argument("--list", action="store_true", help="list indexed sources")
    mode.add_argument("--remove", metavar="NAME", help="remove a source")
    ap.add_argument("--name", help="source name ([A-Za-z0-9._-]); default for --zip: archive stem")
    ap.add_argument("--provenance", choices=["public", "unknown"], default="unknown",
                    help="provenance to record for non-confidential sources (default unknown)")
    ap.add_argument("--licensed-confidential", action="store_true",
                    help="override the provenance gate for material you are licensed to use (requires --attest)")
    ap.add_argument("--attest", help="free-text attestation recorded with a licensed-confidential source")
    ap.add_argument("--index", default=str(DEFAULT_INDEX))
    ap.add_argument("--sources-root", default=str(DEFAULT_SOURCES))
    ap.add_argument("--no-defender", action="store_true", help="explicitly skip the Defender scan of --zip")
    ap.add_argument("--defender-exe", default=str(DEFAULT_DEFENDER), help="MpCmdRun.exe (tests: .py stand-in)")
    ap.add_argument("--max-files", type=int, default=DEFAULT_MAX_FILES)
    ap.add_argument("--max-total-bytes", type=int, default=DEFAULT_MAX_TOTAL)
    ap.add_argument("--max-file-bytes", type=int, default=DEFAULT_MAX_FILE)
    ap.add_argument("--max-ratio", type=float, default=DEFAULT_MAX_RATIO)
    return ap.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    _configure_stdio()
    args = parse_args(argv)
    if args.list:
        return cmd_list(Path(args.index))
    if args.remove:
        return cmd_remove(Path(args.index), Path(args.sources_root), args.remove)
    if args.licensed_confidential and not (args.attest or "").strip():
        print("ingest_ref_docs: --licensed-confidential requires a non-empty --attest \"...\"", file=sys.stderr)
        return EXIT_USAGE
    if args.attest and not args.licensed_confidential:
        print("ingest_ref_docs: --attest is only meaningful together with --licensed-confidential", file=sys.stderr)
        return EXIT_USAGE
    if min(args.max_files, args.max_total_bytes, args.max_file_bytes) <= 0 or args.max_ratio <= 0:
        print("ingest_ref_docs: limits must be positive", file=sys.stderr)
        return EXIT_USAGE
    return cmd_zip(args) if args.zip else cmd_dir(args)


if __name__ == "__main__":
    sys.exit(main())
