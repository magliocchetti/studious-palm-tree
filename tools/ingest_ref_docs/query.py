#!/usr/bin/env python3
"""query -- full-text search over the offline reference-doc index built by ingest_ref_docs.py.

Usage:
  .venv/Scripts/python.exe -I tools/ingest_ref_docs/query.py "<fts5 query>" [--source NAME] [-n 10]
      [--include-confidential] [--index PATH] [--json]
  .venv/Scripts/python.exe -I tools/ingest_ref_docs/query.py --list-sources

The query uses SQLite FTS5 syntax (e.g. 'barrier AND "enhanced"', 'resource*', 'NEAR(a b, 5)'); if
it is not valid FTS5 syntax it is retried as plain quoted terms. Output per hit:
  source:relpath#heading path
      snippet
Sources recorded as provenance=licensed-confidential are HIDDEN unless --include-confidential is
given: clean-room implementers must never consult them. The index is opened read-only.
Exit codes: 0 hits found, 1 no hits, 2 usage error / missing index.
"""
from __future__ import annotations

import argparse
import contextlib
import json
import re
import sqlite3
import sys
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_INDEX = ROOT / "ref_docs_local" / "index.sqlite"
CONFIDENTIAL = "licensed-confidential"
# bm25 column weights: source (unindexed), relpath, title, heading, content
BM25_WEIGHTS = (0.0, 0.5, 4.0, 3.0, 1.0)


def _configure_stdio() -> None:
    for s in (sys.stdout, sys.stderr):
        try:
            s.reconfigure(errors="backslashreplace")  # type: ignore[union-attr]
        except (AttributeError, ValueError):
            pass


def _connect_ro(index: Path) -> sqlite3.Connection:
    return sqlite3.connect(f"{index.resolve().as_uri()}?mode=ro", uri=True)


FTS5_OPERATORS = frozenset({"AND", "OR", "NOT", "NEAR"})


def _quote_terms(q: str) -> str:
    """Fallback for invalid FTS5 syntax: every word becomes a quoted term (implicit AND); bare
    upper-case FTS5 operators were meant as operators, not search words, so they are dropped."""
    return " ".join('"' + t.replace('"', '""') + '"' for t in re.findall(r"\w+", q) if t not in FTS5_OPERATORS)


def search(index: Path, query: str, source: str | None = None, limit: int = 10,
           include_confidential: bool = False) -> list[dict[str, Any]]:
    sql = ("SELECT chunks.source, chunks.relpath, chunks.title, chunks.heading, "
           "snippet(chunks, -1, '[', ']', ' ... ', 24) AS snip, "
           f"bm25(chunks, {', '.join(str(w) for w in BM25_WEIGHTS)}) AS score, s.provenance "
           "FROM chunks JOIN sources AS s ON s.name = chunks.source "
           "WHERE chunks MATCH ?")
    params: list[Any] = [query]
    if source:
        sql += " AND chunks.source = ?"
        params.append(source)
    if not include_confidential:
        sql += " AND s.provenance != ?"
        params.append(CONFIDENTIAL)
    sql += " ORDER BY score LIMIT ?"
    params.append(limit)
    with contextlib.closing(_connect_ro(index)) as conn:
        rows = conn.execute(sql, params).fetchall()
    return [{"source": r[0], "relpath": r[1], "title": r[2], "heading": r[3],
             "snippet": " ".join(r[4].split()), "score": r[5], "provenance": r[6]} for r in rows]


def hidden_confidential_sources(index: Path) -> list[str]:
    with contextlib.closing(_connect_ro(index)) as conn:
        return [r[0] for r in conn.execute("SELECT name FROM sources WHERE provenance = ? ORDER BY name",
                                           (CONFIDENTIAL,))]


def main(argv: list[str] | None = None) -> int:
    _configure_stdio()
    ap = argparse.ArgumentParser(description="Search the offline reference-doc FTS5 index.")
    ap.add_argument("query", nargs="?", help="FTS5 query")
    ap.add_argument("--source", help="restrict to one source name")
    ap.add_argument("-n", "--limit", type=int, default=10)
    ap.add_argument("--include-confidential", action="store_true",
                    help="also search licensed-confidential sources (never for clean-room implementers)")
    ap.add_argument("--index", default=str(DEFAULT_INDEX))
    ap.add_argument("--json", action="store_true", help="machine-readable output")
    ap.add_argument("--list-sources", action="store_true")
    args = ap.parse_args(argv)

    index = Path(args.index)
    if not index.is_file():
        print(f"query: index not found: {index} (build it with ingest_ref_docs.py)", file=sys.stderr)
        return 2
    try:
        return _run(args, index)
    except sqlite3.DatabaseError as ex:  # empty / corrupt / foreign file: documented exit 2, no traceback
        print(f"query: cannot search {index}: {ex} (rebuild it with ingest_ref_docs.py)", file=sys.stderr)
        return 2


def _run(args: argparse.Namespace, index: Path) -> int:
    if args.list_sources:
        with contextlib.closing(_connect_ro(index)) as conn:
            for name, prov, nf, nc in conn.execute(
                    "SELECT name, provenance, file_count, chunk_count FROM sources ORDER BY name"):
                if prov == CONFIDENTIAL and not args.include_confidential:
                    continue
                print(f"{name:32} {prov:22} files={nf} chunks={nc}")
        return 0
    if not args.query or not args.query.strip():
        print("query: a query string is required", file=sys.stderr)
        return 2
    if args.limit <= 0:
        print("query: -n must be positive", file=sys.stderr)
        return 2

    try:
        hits = search(index, args.query, args.source, args.limit, args.include_confidential)
    except sqlite3.OperationalError as ex:
        fallback = _quote_terms(args.query)
        if not fallback:
            print(f"query: invalid FTS5 query: {ex}", file=sys.stderr)
            return 2
        print(f"query: not valid FTS5 syntax ({ex}); searching for terms {fallback}", file=sys.stderr)
        hits = search(index, fallback, args.source, args.limit, args.include_confidential)

    if not args.include_confidential:
        hidden = hidden_confidential_sources(index)
        if args.source and args.source in hidden:
            print(f"query: source '{args.source}' is licensed-confidential and hidden "
                  "(--include-confidential to search it; never for clean-room work)", file=sys.stderr)

    if args.json:
        print(json.dumps(hits, indent=1, ensure_ascii=True))
        return 0 if hits else 1
    if not hits:
        print("no results")
        return 1
    if any(h["provenance"] == CONFIDENTIAL for h in hits):
        print("WARNING: results include LICENSED-CONFIDENTIAL sources - never use them for clean-room work.")
    for h in hits:
        tag = "[LICENSED-CONFIDENTIAL] " if h["provenance"] == CONFIDENTIAL else ""
        loc = f"{h['source']}:{h['relpath']}" + (f"#{h['heading']}" if h["heading"] else "")
        print(f"{tag}{loc}")
        print(f"    {h['snippet']}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
