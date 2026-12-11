"""Tests for tools/ingest_dump/ingest_dump.py on a synthetic dump tree (no real game data)."""
from __future__ import annotations

import hashlib
import io
import json
import random
import shutil
import struct
from pathlib import Path

import pytest

import ingest_dump as idump
from binfixtures import (ELF64_ENTRY, PE_IMAGE_BASE, build_elf32_be_os_specific, build_elf64_dyn,
                         build_pe64)
from conftest import REPO, run_script

SCRIPT = REPO / "tools" / "ingest_dump" / "ingest_dump.py"
RNG = random.Random(0xC0FFEE)  # deterministic "random" content: no accidental magic matches
TEXT = ("The quick brown fox jumps over the lazy dog. " * 40 + "\n") * 25


@pytest.fixture
def dump_root(tmp_path: Path) -> Path:
    root = tmp_path / "raw"
    RNG.seed(0xC0FFEE)  # identical bytes in every test
    files: dict[str, bytes] = {
        "bin/app.elf": build_elf64_dyn(),
        "bin/os_specific.elf": build_elf32_be_os_specific(),
        "bin/app.exe": build_pe64(),
        "bin/plugin.dll": build_pe64(dll=True),
        "eboot.bin": b"\x4f\x15\x3d\x1d" + RNG.randbytes(64 * 1024),
        "data/blob.zst": b"\x28\xb5\x2f\xfd" + RNG.randbytes(32 * 1024),
        "data/random.bin": RNG.randbytes(256 * 1024),
        "data/disk.xvd": RNG.randbytes(0x200) + b"msft-xvd" + RNG.randbytes(4096),
        "data/archive.rpf": b"RPF7" + bytes(256),
        "docs/readme.txt": TEXT.encode(),
        "docs/readme_copy.txt": TEXT.encode(),
        "docs/config.json": b'{"name": "demo", "values": [1, 2, 3]}',
        "docs/layout.xml": b'<?xml version="1.0"?><root><a/></root>',
        "mixed.bin": TEXT.encode()[:1] * (1024 * 1024) + RNG.randbytes(2 * 1024 * 1024),
        "broken/truncated.elf": build_elf64_dyn()[:20],
        "broken/bad_lfanew.exe": b"MZ" + bytes(0x3A) + (0x7FFFFFF0).to_bytes(4, "little") + bytes(64),
        "empty.dat": b"",
    }
    for rel, data in files.items():
        p = root / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data)
    return root


def run(root: Path, out: Path, *extra: str) -> int:
    return idump.main(["--root", str(root), "--out", str(out), "--no-defender", "--workers", "1",
                       "--progress-every", "0", *extra])


def load(out: Path) -> tuple[dict, dict[str, dict]]:
    manifest = json.loads((out / "manifest.json").read_text(encoding="utf-8"))
    return manifest, {r["relpath"]: r for r in manifest["files"]}


def snapshot(root: Path) -> dict[str, tuple[int, int, str]]:
    return {p.relative_to(root).as_posix(): (p.stat().st_size, p.stat().st_mtime_ns,
                                             hashlib.sha256(p.read_bytes()).hexdigest())
            for p in sorted(root.rglob("*")) if p.is_file()}


def test_classification_and_entropy(dump_root: Path, tmp_path: Path) -> None:
    out = tmp_path / "analysis"
    assert run(dump_root, out) == 0
    manifest, by = load(out)
    expect = {"bin/app.elf": "elf", "bin/os_specific.elf": "elf", "bin/app.exe": "pe", "bin/plugin.dll": "pe",
              "eboot.bin": "self", "data/blob.zst": "zstd", "data/random.bin": "unknown", "data/disk.xvd": "xvd",
              "data/archive.rpf": "rpf", "docs/readme.txt": "text", "docs/config.json": "json",
              "docs/layout.xml": "xml", "empty.dat": "empty", "broken/bad_lfanew.exe": "mz"}
    for rel, fmt in expect.items():
        assert by[rel]["format"] == fmt, (rel, by[rel]["format"], by[rel].get("detail"))
    assert by["data/archive.rpf"]["rpf_version"] == "7"
    # entropy labels: random data / compressed frames vs. plain text
    assert by["data/random.bin"]["entropy"]["label"] == "compressed-or-encrypted"
    assert by["data/random.bin"]["entropy"]["head"] > 7.9
    assert by["data/blob.zst"]["entropy"]["label"] == "compressed-or-encrypted"
    assert by["docs/readme.txt"]["entropy"]["label"] == "plaintext"
    assert by["docs/readme.txt"]["entropy"]["mid"] is None
    # > 2 MiB: plain head, random middle sample -> flagged through the middle sample
    mixed = by["mixed.bin"]["entropy"]
    assert mixed["head"] < 1.0 and mixed["mid"] is not None and mixed["mid"] > 7.9
    assert mixed["label"] == "compressed-or-encrypted"
    assert "high-entropy data of unknown format (compressed or encrypted)" in by["data/random.bin"]["notes"]
    assert manifest["stats"]["files"] == len(expect) + 3  # + readme_copy, mixed.bin, truncated.elf
    assert manifest["defender"]["status"] == "skipped"


def test_hashes_are_streaming_sha256(dump_root: Path, tmp_path: Path) -> None:
    out = tmp_path / "analysis"
    assert run(dump_root, out) == 0
    _, by = load(out)
    for rel, rec in by.items():
        assert rec["sha256"] == hashlib.sha256((dump_root / rel).read_bytes()).hexdigest(), rel
    assert list(by) == sorted(by)  # deterministic ordering


def test_elf_dt_needed_and_program_headers(dump_root: Path, tmp_path: Path) -> None:
    out = tmp_path / "analysis"
    assert run(dump_root, out) == 0
    _, by = load(out)
    elf = by["bin/app.elf"]["elf"]
    assert elf["class"] == "ELF64" and elf["endianness"] == "little"
    assert elf["machine"] == "x86-64" and elf["type"] == "DYN"
    assert elf["entry"] == ELF64_ENTRY
    assert elf["needed"] == ["libc.so.6", "libm.so.6"]
    assert elf["soname"] == "libdemo.so.1"
    assert elf["interp"] == "/lib64/ld-linux-x86-64.so.2"
    assert [p["type"] for p in elf["program_headers"]] == ["LOAD", "DYNAMIC", "INTERP"]
    assert elf["program_headers"][0]["flags"] == "R-X"
    assert elf["errors"] == []
    modules = json.loads((out / "modules.json").read_text(encoding="utf-8"))
    mod = {m["relpath"]: m for m in modules["modules"]}
    assert set(mod) == {"bin/app.elf", "bin/os_specific.elf", "bin/app.exe", "bin/plugin.dll", "broken/truncated.elf"}
    assert mod["bin/app.elf"]["elf"]["needed"] == ["libc.so.6", "libm.so.6"]
    assert mod["bin/app.elf"]["sha256"] == hashlib.sha256(build_elf64_dyn()).hexdigest()


def test_elf_os_specific_type_and_section_fallback(dump_root: Path, tmp_path: Path) -> None:
    out = tmp_path / "analysis"
    assert run(dump_root, out) == 0
    _, by = load(out)
    elf = by["bin/os_specific.elf"]["elf"]
    assert elf["class"] == "ELF32" and elf["endianness"] == "big" and elf["machine"] == "PowerPC"
    assert elf["type_value"] == 0xFE10 and elf["type"] == "OS-specific(0xfe10)"  # numeric, never named
    assert elf["program_headers"] == []
    assert elf["dynamic"]["origin"] == "SHT_DYNAMIC"
    assert elf["needed"] == ["libfoo.so.1"]
    assert [s["name"] for s in elf["sections"]] == ["", ".dynstr", ".dynamic", ".shstrtab"]


def test_pe_headers_sections_and_imports(dump_root: Path, tmp_path: Path) -> None:
    out = tmp_path / "analysis"
    assert run(dump_root, out) == 0
    _, by = load(out)
    pe = by["bin/app.exe"]["pe"]
    assert pe["kind"] == "PE32+" and pe["machine"] == "AMD64" and pe["machine_value"] == 0x8664
    assert pe["is_dll"] is False
    assert pe["entry_rva"] == 0x1000 and pe["image_base"] == PE_IMAGE_BASE
    assert pe["subsystem"] == "WINDOWS_CUI"
    assert {"EXECUTABLE_IMAGE", "LARGE_ADDRESS_AWARE"} <= set(pe["characteristics_flags"])
    assert {"HIGH_ENTROPY_VA", "DYNAMIC_BASE", "NX_COMPAT", "TERMINAL_SERVER_AWARE"} <= set(pe["dll_characteristics_flags"])
    assert [s["name"] for s in pe["sections"]] == [".text", ".rdata"]
    assert pe["imports"] == ["KERNEL32.dll", "USER32.dll"]
    assert pe["errors"] == []
    assert by["bin/plugin.dll"]["pe"]["is_dll"] is True
    assert "DLL" in by["bin/plugin.dll"]["detail"]


def test_encrypted_container_flag_and_reports(dump_root: Path, tmp_path: Path) -> None:
    out = tmp_path / "analysis"
    assert run(dump_root, out) == 0
    _, by = load(out)
    self_rec = by["eboot.bin"]
    assert self_rec["encrypted_container"] is True
    assert idump.SELF_NOTE in self_rec["notes"]
    assert "does not decrypt" in idump.SELF_NOTE
    assert by["data/disk.xvd"]["encrypted_container"] is True
    assert by["data/random.bin"]["encrypted_container"] is False
    modules = json.loads((out / "modules.json").read_text(encoding="utf-8"))
    enc = {e["relpath"]: e for e in modules["encrypted_containers_not_analyzed"]}
    assert set(enc) == {"eboot.bin", "data/disk.xvd"}
    assert enc["eboot.bin"]["note"] == idump.SELF_NOTE
    summary = (out / "SUMMARY.md").read_text(encoding="utf-8")
    assert "## Encrypted / protected containers detected: 2" in summary
    assert "## Duplicates by hash: 1 groups" in summary
    assert "`docs/readme.txt`" in summary and "`docs/readme_copy.txt`" in summary
    assert "## Largest files" in summary and "`mixed.bin`" in summary
    assert "## Executable modules (ELF/PE): 5" in summary


def test_malformed_executables_are_reported_not_fatal(dump_root: Path, tmp_path: Path) -> None:
    out = tmp_path / "analysis"
    assert run(dump_root, out) == 0
    _, by = load(out)
    assert by["broken/truncated.elf"]["format"] == "elf"
    assert "outside the file" in by["broken/truncated.elf"]["parse_error"]
    assert by["broken/bad_lfanew.exe"]["format"] == "mz"
    assert "outside the file" in by["broken/bad_lfanew.exe"]["mz"]["note"]


def _identify(data: bytes) -> dict:
    return idump.identify(data[: idump.ENTROPY_SAMPLE], len(data), idump.Blob(io.BytesIO(data), len(data)))


def test_hostile_header_fields_degrade_gracefully() -> None:
    """A NULL import-name RVA must not resolve to the DOS header ("MZ"), a dynamic table cut short by
    EOF keeps the entries read before the cut, and over-deep JSON never aborts."""
    pe = bytearray(build_pe64())
    struct.pack_into("<I", pe, 0x400 + 12, 0)  # descriptor 0 (file offset 0x400): Name = 0
    info = _identify(bytes(pe))["pe"]
    assert info["imports"] == ["USER32.dll"]
    assert any("NULL name RVA" in e for e in info["errors"])

    elf = _identify(build_elf64_dyn()[:-16])["elf"]  # DT_NULL terminator cut off by truncation
    assert elf["needed"] == ["libc.so.6", "libm.so.6"] and elf["soname"] == "libdemo.so.1"
    assert elf["dynamic"]["entries"] == 5 and "truncated" in elf["dynamic"]
    assert any("truncated" in e for e in elf["errors"])

    deep = _identify(b"[" * 200_000 + b"]" * 200_000)  # deeper than the json decoder's recursion limit
    assert deep["format"] == "json" and deep["category"] == "text"


def test_hash_cache_is_reused_and_invalidated(dump_root: Path, tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    out = tmp_path / "analysis"
    assert run(dump_root, out) == 0
    m1, by1 = load(out)
    n = m1["stats"]["files"]
    assert m1["stats"]["hashed_files"] == n and m1["stats"]["cache_hits"] == 0
    assert (out / "hashcache.json").is_file()

    def must_not_run(job):  # second run: every file must come from the cache
        raise AssertionError(f"file re-read despite valid cache entry: {job[0]}")

    monkeypatch.setattr(idump, "process_file", must_not_run)
    assert run(dump_root, out) == 0
    m2, by2 = load(out)
    assert m2["stats"]["cache_hits"] == n and m2["stats"]["hashed_files"] == 0
    assert {k: v["sha256"] for k, v in by1.items()} == {k: v["sha256"] for k, v in by2.items()}
    monkeypatch.undo()

    # changing size+mtime of one file invalidates exactly that entry
    target = dump_root / "docs" / "config.json"
    target.write_bytes(b'{"name": "demo", "values": [1, 2, 3, 4]}')
    assert run(dump_root, out) == 0
    m3, by3 = load(out)
    assert m3["stats"]["hashed_files"] == 1 and m3["stats"]["cache_hits"] == n - 1
    assert by3["docs/config.json"]["sha256"] == hashlib.sha256(target.read_bytes()).hexdigest()

    # --rehash ignores the cache entirely
    assert run(dump_root, out, "--rehash") == 0
    assert load(out)[0]["stats"]["hashed_files"] == n


def test_verify_ok_mismatch_missing(dump_root: Path, tmp_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    out = tmp_path / "analysis"
    good = hashlib.sha256((dump_root / "docs/readme.txt").read_bytes()).hexdigest()
    sums = tmp_path / "SHA256SUMS"
    sums.write_text(f"{good}  docs/readme.txt\n"
                    f"{'0' * 64}  bin/app.exe\n"
                    f"{good}  does/not/exist.bin\n", encoding="utf-8")
    assert run(dump_root, out, "--verify", str(sums)) == 1
    stdout = capsys.readouterr().out
    assert "MISMATCH bin/app.exe" in stdout and "MISSING  does/not/exist.bin" in stdout
    manifest, _ = load(out)
    v = manifest["verify"]
    assert v["counts"] == {"ok": 1, "mismatch": 1, "missing": 1, "malformed": 0}
    assert v["ok"] == ["docs/readme.txt"]
    assert "MISMATCH `bin/app.exe`" in (out / "SUMMARY.md").read_text(encoding="utf-8")

    sums.write_text(f"{good} *docs\\readme.txt\n", encoding="utf-8")  # binary marker + backslashes
    assert run(dump_root, out, "--verify", str(sums)) == 0
    assert load(out)[0]["verify"]["counts"]["ok"] == 1


def test_defender_threat_aborts_and_clean_is_recorded(dump_root: Path, tmp_path: Path, fake_defender,
                                                      capsys: pytest.CaptureFixture[str]) -> None:
    out = tmp_path / "analysis"
    threat = fake_defender(2)
    rc = idump.main(["--root", str(dump_root), "--out", str(out), "--defender-exe", str(threat), "--workers", "1"])
    assert rc == 2
    assert not (out / "manifest.json").exists()
    # MpCmdRun exit 2 means "malware found" OR "scan errors": the message must not claim a threat outright.
    assert "reported a threat or a scan error" in capsys.readouterr().err
    args = threat.with_suffix(".args").read_text(encoding="utf-8").splitlines()
    assert args == ["-Scan", "-ScanType", "3", "-File", str(dump_root.resolve()), "-DisableRemediation"]

    clean = fake_defender(0)
    rc = idump.main(["--root", str(dump_root), "--out", str(out), "--defender-exe", str(clean), "--workers", "1",
                     "--progress-every", "0"])
    assert rc == 0
    manifest, _ = load(out)
    assert manifest["defender"]["status"] == "clean" and manifest["defender"]["exit_code"] == 0


def test_input_tree_is_never_modified(dump_root: Path, tmp_path: Path) -> None:
    before = snapshot(dump_root)
    assert run(dump_root, tmp_path / "analysis") == 0
    assert snapshot(dump_root) == before
    # outputs inside the input root are refused outright
    assert run(dump_root, dump_root / "analysis") == 2
    assert not (dump_root / "analysis").exists()
    assert snapshot(dump_root) == before


def test_parallel_workers_match_serial(dump_root: Path, tmp_path: Path) -> None:
    serial = tmp_path / "serial"
    assert run(dump_root, serial) == 0
    par = tmp_path / "parallel"
    assert idump.main(["--root", str(dump_root), "--out", str(par), "--no-defender", "--workers", "2",
                       "--progress-every", "5"]) == 0
    _, a = load(serial)
    m, b = load(par)
    assert m["stats"]["workers"] == 2
    assert {k: (v["sha256"], v["format"]) for k, v in a.items()} == {k: (v["sha256"], v["format"]) for k, v in b.items()}


def test_cli_as_documented(dump_root: Path, tmp_path: Path) -> None:
    """Run the script with an isolated interpreter (no sys.path help) and a process pool."""
    out = tmp_path / "cli_out"
    p = run_script(SCRIPT, "--root", str(dump_root), "--out", str(out), "--no-defender", "--workers", "2")
    assert p.returncode == 0, p.stderr
    assert "[ingest_dump] done:" in p.stderr
    manifest, by = load(out)
    assert manifest["stats"]["workers"] == 2
    assert by["bin/app.exe"]["pe"]["imports"] == ["KERNEL32.dll", "USER32.dll"]
    for name in ("manifest.json", "modules.json", "SUMMARY.md", "hashcache.json"):
        assert (out / name).is_file()
    shutil.rmtree(out)
