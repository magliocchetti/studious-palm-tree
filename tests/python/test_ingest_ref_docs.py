"""Tests for tools/ingest_ref_docs (zip safety, provenance gate, FTS5 index, query.py)."""
from __future__ import annotations

import contextlib
import hashlib
import json
import sqlite3
import stat
import zipfile
from pathlib import Path

import pytest

import ingest_ref_docs as ird
import query as rq
from binfixtures import build_pe64
from conftest import REPO, run_script

QUERY_SCRIPT = REPO / "tools" / "ingest_ref_docs" / "query.py"
INGEST_SCRIPT = REPO / "tools" / "ingest_ref_docs" / "ingest_ref_docs.py"

GUIDE_MD = """# Widget Guide

Intro text about widgets.

## Installing the Widget

Run the frobnicator calibration before first use.

```sh
# this line is a shell comment, not a heading
make install
```

## Troubleshooting

If the gizmo stalls, reset the whirligig.
"""

PAGE_HTML = """<!DOCTYPE html><html><head><title>Page Title</title>
<style>.x { color: red }</style></head><body>
<h1>Main</h1><p>Overview paragraph.</p>
<h2>Quantum <em>Flux</em> Capacitor</h2><p>The zorblax value &amp; its range must be set.</p>
<script>var hidden = "secretscriptword";</script>
</body></html>"""

NOTES_RST = """Release Notes
=============

Version One
-----------

The quuxinator was added.
"""


def _info(name: str, mode: int | None = None) -> zipfile.ZipInfo:
    zi = zipfile.ZipInfo(name, date_time=(2024, 1, 1, 0, 0, 0))
    zi.compress_type = zipfile.ZIP_DEFLATED
    if mode is not None:
        zi.create_system = 3  # Unix: mode lives in the high 16 bits of external_attr
        zi.external_attr = mode << 16
    return zi


def make_docs_zip(path: Path, top: str = "docs", extra: list[tuple[zipfile.ZipInfo, bytes]] | None = None) -> Path:
    entries: list[tuple[zipfile.ZipInfo, bytes]] = [
        (_info(f"{top}/guide.md"), GUIDE_MD.encode()),
        (_info(f"{top}/page.html"), PAGE_HTML.encode()),
        (_info(f"{top}/notes.rst"), NOTES_RST.encode()),
        (_info("tools/setup.exe"), build_pe64()),                                   # filtered (not allowlisted)
        (_info("../evil.md"), b"# Evil\nzip slip payload\n"),                     # rejected: '..'
        (_info("/abs.md"), b"# Abs\n"),                                            # rejected: absolute
        (_info("C:/drive.md"), b"# Drive\n"),                                      # rejected: drive letter
        (_info(f"{top}/link.md", stat.S_IFLNK | 0o777), b"../../outside.md"),      # rejected: symlink
        (_info(f"{top}/bomb.txt"), b"\0" * (2 * 1024 * 1024)),                     # rejected: ratio > 200:1
    ]
    with zipfile.ZipFile(path, "w") as zf:
        for zi, data in entries + (extra or []):
            zf.writestr(zi, data)
    return path


@pytest.fixture
def env(tmp_path: Path) -> dict[str, Path]:
    return {"index": tmp_path / "ref" / "index.sqlite", "sources": tmp_path / "ref" / "sources", "tmp": tmp_path}


def ingest(env: dict[str, Path], *args: str) -> int:
    return ird.main([*args, "--index", str(env["index"]), "--sources-root", str(env["sources"])])


def query(env: dict[str, Path], capsys: pytest.CaptureFixture[str], *args: str) -> tuple[int, str]:
    capsys.readouterr()
    rc = rq.main([*args, "--index", str(env["index"])])
    return rc, capsys.readouterr().out


def sources(env: dict[str, Path]) -> dict[str, dict]:
    if not env["index"].exists():
        return {}
    with contextlib.closing(sqlite3.connect(env["index"])) as conn:
        conn.row_factory = sqlite3.Row
        return {r["name"]: dict(r) for r in conn.execute("SELECT * FROM sources")}


def test_zip_extracts_only_safe_allowlisted_text(env, capsys) -> None:
    z = make_docs_zip(env["tmp"] / "widget-docs.zip")
    with zipfile.ZipFile(z) as zf:  # the hostile names really are in the archive
        assert {"../evil.md", "/abs.md", "C:/drive.md", "tools/setup.exe"} <= set(zf.namelist())
    assert ingest(env, "--zip", str(z), "--name", "testdocs", "--no-defender", "--provenance", "public") == 0
    root = env["sources"] / "testdocs"
    extracted = sorted(p.relative_to(root).as_posix() for p in root.rglob("*") if p.is_file())
    assert extracted == ["docs/guide.md", "docs/notes.rst", "docs/page.html"]
    # nothing escaped the destination, the .exe was never written anywhere
    assert not (env["sources"] / "evil.md").exists() and not (env["tmp"] / "evil.md").exists()
    assert not list(env["tmp"].rglob("setup.exe")) and not list(env["tmp"].rglob("*drive.md"))
    src = sources(env)["testdocs"]
    assert src["provenance"] == "public" and src["origin_kind"] == "zip" and src["file_count"] == 3
    assert src["zip_sha256"] == hashlib.sha256(z.read_bytes()).hexdigest()
    rep = json.loads(src["report_json"])
    reasons = {r["name"]: r["reason"] for r in rep["rejected"]}
    assert "zip-slip" in reasons["../evil.md"]
    assert reasons["/abs.md"] == "absolute path"
    assert reasons["C:/drive.md"] == "drive-letter path"
    assert "symbolic link" in reasons["docs/link.md"]
    assert "compression ratio" in reasons["docs/bomb.txt"]
    assert rep["filtered"] == ["tools/setup.exe"]
    out = capsys.readouterr().out
    assert "REJECTED '../evil.md'" in out


def test_index_and_query_return_heading_paths(env, capsys) -> None:
    z = make_docs_zip(env["tmp"] / "widget-docs.zip")
    assert ingest(env, "--zip", str(z), "--name", "testdocs", "--no-defender") == 0
    rc, out = query(env, capsys, "frobnicator")
    assert rc == 0
    assert "testdocs:docs/guide.md#Widget Guide > Installing the Widget" in out
    assert "[frobnicator]" in out  # FTS5 snippet() highlight
    rc, out = query(env, capsys, "zorblax")
    assert rc == 0 and "testdocs:docs/page.html#Main > Quantum Flux Capacitor" in out
    rc, out = query(env, capsys, "quuxinator")
    assert rc == 0 and "testdocs:docs/notes.rst#Release Notes > Version One" in out
    # the '#' line inside the fenced code block did not start a new section
    rc, out = query(env, capsys, "make install", "--json")
    hits = json.loads(out)
    assert hits[0]["heading"] == "Widget Guide > Installing the Widget"
    assert hits[0]["title"] == "Widget Guide"
    # <script> content is never indexed; unknown terms -> exit 1
    rc, out = query(env, capsys, "secretscriptword")
    assert rc == 1 and "no results" in out
    # invalid FTS5 syntax falls back to quoted terms
    rc, out = query(env, capsys, "whirligig AND (")
    assert rc == 0 and "Troubleshooting" in out
    # --source filter
    rc, _ = query(env, capsys, "frobnicator", "--source", "othersource")
    assert rc == 1


def test_reingest_replaces_chunks(env) -> None:
    z = make_docs_zip(env["tmp"] / "widget-docs.zip")
    assert ingest(env, "--zip", str(z), "--name", "testdocs", "--no-defender") == 0
    first = sources(env)["testdocs"]["chunk_count"]
    assert ingest(env, "--zip", str(z), "--name", "testdocs", "--no-defender") == 0
    with contextlib.closing(sqlite3.connect(env["index"])) as conn:
        n = conn.execute("SELECT count(*) FROM chunks WHERE source = 'testdocs'").fetchone()[0]
    assert n == first == sources(env)["testdocs"]["chunk_count"]
    assert not [p for p in env["sources"].iterdir() if p.name.startswith(".staging")]


def test_bomb_limits_reject_whole_archive(env) -> None:
    z = make_docs_zip(env["tmp"] / "widget-docs.zip")
    assert ingest(env, "--zip", str(z), "--name", "a", "--no-defender", "--max-total-bytes", "100") == ird.EXIT_BOMB
    assert ingest(env, "--zip", str(z), "--name", "b", "--no-defender", "--max-files", "3") == ird.EXIT_BOMB
    assert sources(env) == {}
    assert not (env["sources"] / "a").exists() and not (env["sources"] / "b").exists()
    # per-file limit only drops the offending member
    assert ingest(env, "--zip", str(z), "--name", "c", "--no-defender", "--max-file-bytes", "300") == 0
    rep = json.loads(sources(env)["c"]["report_json"])
    assert any("--max-file-bytes" in r["reason"] for r in rep["rejected"])


def test_declared_entry_count_precheck(env) -> None:
    z = make_docs_zip(env["tmp"] / "widget-docs.zip")
    assert ird.zip_declared_entries(z) == 9


def test_defender_gate_fails_closed(env, fake_defender, capsys: pytest.CaptureFixture[str]) -> None:
    z = make_docs_zip(env["tmp"] / "widget-docs.zip")
    threat = fake_defender(2)
    assert ingest(env, "--zip", str(z), "--name", "t", "--defender-exe", str(threat)) == ird.EXIT_DEFENDER
    # MpCmdRun exit 2 means "malware found" OR "scan errors": the message must not claim a threat outright.
    assert "THREAT or a scan error (MpCmdRun exit code 2)" in capsys.readouterr().err
    assert threat.with_suffix(".args").read_text(encoding="utf-8").splitlines() == [
        "-Scan", "-ScanType", "3", "-File", str(z.resolve()), "-DisableRemediation"]
    assert ingest(env, "--zip", str(z), "--name", "t", "--defender-exe", str(env["tmp"] / "missing.exe")) == ird.EXIT_DEFENDER
    assert sources(env) == {} and not (env["sources"] / "t").exists()
    clean = fake_defender(0)
    assert ingest(env, "--zip", str(z), "--name", "t", "--defender-exe", str(clean)) == 0
    assert sources(env)["t"]["defender"].startswith("clean")


def test_confidential_archive_refused_by_default(env, capsys) -> None:
    z = make_docs_zip(env["tmp"] / "GDKX_docs_2024.zip")
    assert ingest(env, "--zip", str(z), "--no-defender") == ird.EXIT_REFUSED
    err = capsys.readouterr().err
    assert "REFUSED" in err and "GDKX" in err and "clean-room" in err
    assert sources(env) == {}
    assert not env["sources"].exists() or not any(env["sources"].iterdir())  # nothing extracted
    # top-level path match inside an innocuous archive name
    z2 = make_docs_zip(env["tmp"] / "docs.zip", top="ProsperoSDK")
    assert ingest(env, "--zip", str(z2), "--no-defender") == ird.EXIT_REFUSED
    # override needs a non-empty attestation
    assert ingest(env, "--zip", str(z), "--no-defender", "--licensed-confidential") == ird.EXIT_USAGE
    assert ingest(env, "--zip", str(z), "--no-defender", "--licensed-confidential", "--attest", "  ") == ird.EXIT_USAGE


def test_confidential_override_is_recorded_and_hidden(env, capsys) -> None:
    pub = make_docs_zip(env["tmp"] / "public-docs.zip")
    assert ingest(env, "--zip", str(pub), "--name", "publicdocs", "--no-defender", "--provenance", "public") == 0
    conf = make_docs_zip(env["tmp"] / "GDKX_docs_2024.zip")
    attest = "Licensed developer; agreement #123; needed for my own licensed port only"
    capsys.readouterr()
    assert ingest(env, "--zip", str(conf), "--no-defender", "--licensed-confidential", "--attest", attest) == 0
    err = capsys.readouterr().err
    assert "must NEVER be consulted by clean-room implementers" in err
    src = sources(env)["GDKX_docs_2024"]
    assert src["provenance"] == "licensed-confidential" and src["attestation"] == attest
    rc, out = query(env, capsys, "frobnicator")
    assert rc == 0 and "publicdocs:docs/guide.md" in out and "GDKX_docs_2024" not in out
    rc, out = query(env, capsys, "frobnicator", "--source", "GDKX_docs_2024")
    assert rc == 1
    rc, out = query(env, capsys, "frobnicator", "--include-confidential")
    assert rc == 0 and "[LICENSED-CONFIDENTIAL] GDKX_docs_2024:docs/guide.md" in out
    assert "WARNING: results include LICENSED-CONFIDENTIAL" in out
    rc, out = query(env, capsys, "--list-sources", "x")
    assert "publicdocs" in out and "GDKX_docs_2024" not in out


def test_reingest_never_silently_downgrades_confidential(env, capsys) -> None:
    z = make_docs_zip(env["tmp"] / "internal.zip")  # innocuous name: only the earlier override marks it
    assert ingest(env, "--zip", str(z), "--name", "internal", "--no-defender", "--licensed-confidential",
                  "--attest", "Licensed developer; agreement #123") == 0
    assert sources(env)["internal"]["provenance"] == "licensed-confidential"
    capsys.readouterr()
    # refreshing it without the override would make it visible to default (clean-room) queries
    assert ingest(env, "--zip", str(z), "--name", "internal", "--no-defender", "--provenance", "public") == ird.EXIT_REFUSED
    assert "licensed-confidential" in capsys.readouterr().err
    assert sources(env)["internal"]["provenance"] == "licensed-confidential"
    rc, _ = query(env, capsys, "frobnicator")
    assert rc == 1  # still hidden
    # an explicit --remove first is the documented way to re-classify it
    assert ingest(env, "--remove", "internal") == 0
    assert ingest(env, "--zip", str(z), "--name", "internal", "--no-defender", "--provenance", "public") == 0
    assert sources(env)["internal"]["provenance"] == "public"


@pytest.mark.parametrize("cand, expected", [
    ("GDKX_docs_2024", {"GDKX"}), ("gdkxdocs", {"GDKX"}), ("XboxOne_XDK", {"XDK"}), ("ProsperoSDK", {"Prospero"}),
    ("ps5_sdk-manuals", {"PS5 SDK"}), ("PS4SDK", {"PS4 SDK"}), ("Orbis-OS", {"Orbis"}), ("Scarlett notes", {"Scarlett"}),
    ("NDA_material", {"NDA"}), ("agenda-standard", set()), ("prosperous-docs", set()), ("orbital", set()),
    ("DirectX-Specs", set()), ("ps5 controller", set()),
    # all-lower-case concatenations the camel-case tokenizer cannot split
    ("prosperosdk-docs", {"Prospero"}), ("xdkdocs", {"XDK"}), ("orbissdk", {"Orbis"}), ("scarlettdocs", {"Scarlett"}),
    ("corbis-images", set()),
])
def test_confidential_pattern_matching(cand: str, expected: set[str]) -> None:
    assert {h["pattern"] for h in ird.confidential_hits([cand])} == expected


def test_dir_mode_indexes_in_place(env, capsys) -> None:
    d = env["tmp"] / "PublicSpecs"
    (d / "sub").mkdir(parents=True)
    (d / "sub" / "spec.md").write_text("# Spec\n\n## Barrier Rules\n\nThe snorkelwhacker must wait.\n", encoding="utf-8")
    (d / "index.htm").write_text("<h1>Top</h1><h3>Deep Part</h3><p>blorptastic content</p>", encoding="utf-8")
    (d / "binary.bin").write_bytes(b"\0\1\2")
    (d / ".git").mkdir()
    (d / ".git" / "notes.md").write_text("# hidden\nshouldnotappear\n", encoding="utf-8")
    assert ingest(env, "--dir", str(d), "--name", "specs", "--provenance", "public") == 0
    src = sources(env)["specs"]
    assert src["origin_kind"] == "dir" and src["origin_path"] == str(d.resolve()) and src["file_count"] == 2
    assert not (env["sources"] / "specs").exists()  # in place: nothing copied
    rc, out = query(env, capsys, "snorkelwhacker")
    assert rc == 0 and "specs:sub/spec.md#Spec > Barrier Rules" in out
    rc, out = query(env, capsys, "blorptastic")
    assert rc == 0 and "specs:index.htm#Top > Deep Part" in out
    rc, _ = query(env, capsys, "shouldnotappear")
    assert rc == 1
    xdk = env["tmp"] / "XDK-docs"
    xdk.mkdir()
    (xdk / "a.md").write_text("# a\n", encoding="utf-8")
    assert ingest(env, "--dir", str(xdk), "--name", "plain") == ird.EXIT_REFUSED
    assert ingest(env, "--remove", "specs") == 0
    assert "specs" not in sources(env)


def test_dir_mode_skips_unreadable_files(env, capsys, monkeypatch: pytest.MonkeyPatch) -> None:
    d = env["tmp"] / "docs"
    d.mkdir()
    (d / "ok.md").write_text("# Ok\n\nwombatronic\n", encoding="utf-8")
    (d / "locked.md").write_text("# Locked\n\nunseen\n", encoding="utf-8")
    real = Path.read_bytes

    def read_bytes(self: Path) -> bytes:
        if self.name == "locked.md":
            raise PermissionError(13, "Access is denied", str(self))
        return real(self)

    monkeypatch.setattr(Path, "read_bytes", read_bytes)
    assert ingest(env, "--dir", str(d), "--name", "partial", "--provenance", "public") == 0
    src = sources(env)["partial"]
    assert src["file_count"] == 1
    assert [u["name"] for u in json.loads(src["report_json"])["unreadable"]] == ["locked.md"]
    monkeypatch.undo()
    rc, out = query(env, capsys, "wombatronic")
    assert rc == 0 and "partial:ok.md#Ok" in out


def test_query_on_empty_or_foreign_index_exits_2(env, capsys) -> None:
    env["index"].parent.mkdir(parents=True)
    for content in (b"", b"not an SQLite database " * 8):
        env["index"].write_bytes(content)
        capsys.readouterr()
        assert rq.main(["anything", "--index", str(env["index"])]) == 2  # documented code, no traceback
        assert "cannot search" in capsys.readouterr().err


def test_chunking_limits_and_structure() -> None:
    para = ("Lorem ipsum dolor sit amet, consectetur adipiscing elit. " * 6).strip()
    body = "\n\n".join(f"{i}: {para}" for i in range(60))  # ~20 KB section
    text = "# Big\n\n" + body + "\n\n## Tiny\n\nsmall\n\nSetext Title\n------------\n\nunder setext\n"
    title, chunks = ird.chunk_document("doc.md", text.encode())
    assert title == "Big"
    big = [c for c in chunks if c.heading == "Big"]
    assert len(big) >= 5
    assert all(len(c.content.encode()) <= ird.CHUNK_MAX for c in chunks)
    assert all(f"{i}: " in "\n".join(c.content for c in big) for i in range(60))
    assert [c.heading for c in chunks if c.heading != "Big"] == ["Big > Tiny", "Big > Setext Title"]
    # one enormous line with multi-byte characters is hard-split on UTF-8 boundaries
    _, chunks = ird.chunk_document("x.txt", ("\u00e9\u4e2d" * 5000).encode())
    assert len(chunks) >= 3 and all(len(c.content.encode()) <= ird.CHUNK_MAX for c in chunks)
    assert "".join(c.content for c in chunks) == "\u00e9\u4e2d" * 5000
    # YAML '#' comments are not headings
    _, chunks = ird.chunk_document("cfg.yaml", b"# comment\nkey: value\n")
    assert [c.heading for c in chunks] == [""]


def test_member_name_validation() -> None:
    ok = ird.check_member_name("docs/sub/file.md")
    assert ok == (["docs", "sub", "file.md"], None)
    for bad in ["../x.md", "a/../../x.md", "/etc/x.md", "\\\\server\\share\\x.md", "C:\\x.md", "c:x.md",
                "a/b:stream.md", "a/CON.md", "a/nul", "a/trailing. /x.md", "a/x.md.", "a/\x01.md"]:
        assert ird.check_member_name(bad)[0] is None, bad


def test_cli_scripts_run_isolated(env) -> None:
    z = make_docs_zip(env["tmp"] / "widget-docs.zip")
    p = run_script(INGEST_SCRIPT, "--zip", str(z), "--name", "clidocs", "--no-defender",
                   "--index", str(env["index"]), "--sources-root", str(env["sources"]))
    assert p.returncode == 0, p.stderr
    q = run_script(QUERY_SCRIPT, "frobnicator", "--index", str(env["index"]), "-n", "3")
    assert q.returncode == 0, q.stderr
    assert q.stdout.splitlines()[0] == "clidocs:docs/guide.md#Widget Guide > Installing the Widget"
