#!/usr/bin/env python3
"""Machine-checked MUST-RUN gate for a Phase 1 wave.

Compares a CTest JUnit report against the per-wave MUST-RUN lists in config/must_run.json. Every listed
test of the requested wave(s) - plus the entries tied to the owner-approval gates given with --gate - must
be present in the report AND have passed. A test that was skipped (exit code 77 / SKIP_REGULAR_EXPRESSION),
not run (missing executable), disabled, failed, errored or is absent from the report is an offender, and
the gate fails: a wave cannot close on vacuous skips.

Usage (stdlib only, run isolated):
    ctest --test-dir build/release --output-junit <abs-path>/junit.xml
    python -I tools/ci/check_must_run.py --junit <abs-path>/junit.xml --wave W0 [--gate OA-1 ...]
            [--cumulative] [--config config/must_run.json] [--json]

    --wave may be repeated. --cumulative also checks every earlier wave's list (docs/PHASE1_DESIGN.md
    rule R4: the Phase 0 targets are the regression gate of every wave). Entries whose gate is not
    listed with --gate are reported as "not requested" and are not checked.

Exit codes: 0 every required test passed; 1 at least one offender; 2 usage, config or report error.

CTest JUnit as written by CTest 4.5 (verified on this machine): <testcase name=... status="run|fail|notrun|
disabled">, with a <failure> child for failures and a <skipped message="SKIP_RETURN_CODE=77"> child for
skips and for tests that could not run ("Unable to find executable").
"""
from __future__ import annotations

import argparse
import json
import re
import sys
import xml.etree.ElementTree as ET
from dataclasses import dataclass, field
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
DEFAULT_CONFIG = REPO / "config" / "must_run.json"
WAVE_RE = re.compile(r"^W(\d+)$")
GATE_RE = re.compile(r"^OA-(\d+)$")
MAX_REPORT_BYTES = 256 * 1024 * 1024


class GateError(Exception):
    """Configuration or report problem (exit code 2)."""


@dataclass(frozen=True)
class Requirement:
    test: str
    gate: str | None
    wave: str


@dataclass
class Outcome:
    """Aggregated result of every <testcase> with one name (all instances must pass)."""
    passed: bool = True
    reasons: list[str] = field(default_factory=list)


def load_config(path: Path) -> dict[str, list[dict]]:
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as e:
        raise GateError(f"cannot read {path}: {e}") from e
    waves = data.get("waves") if isinstance(data, dict) else None
    if not isinstance(waves, dict) or not waves:
        raise GateError(f"{path}: missing 'waves' object")
    for wave, entries in waves.items():
        if not WAVE_RE.match(wave):
            raise GateError(f"{path}: bad wave key {wave!r} (expected W<n>)")
        if not isinstance(entries, list):
            raise GateError(f"{path}: waves.{wave} must be a list")
        seen: set[tuple[str, str | None]] = set()
        for i, e in enumerate(entries):
            if not isinstance(e, dict) or set(e) != {"test", "gate"}:
                raise GateError(f"{path}: waves.{wave}[{i}] must be exactly {{test, gate}}")
            if not isinstance(e["test"], str) or not e["test"].strip():
                raise GateError(f"{path}: waves.{wave}[{i}].test must be a non-empty string")
            if e["gate"] is not None and not (isinstance(e["gate"], str) and GATE_RE.match(e["gate"])):
                raise GateError(f"{path}: waves.{wave}[{i}].gate must be null or OA-<n>")
            key = (e["test"], e["gate"])
            if key in seen:
                raise GateError(f"{path}: waves.{wave} lists {key} twice")
            seen.add(key)
    return waves


def wave_number(wave: str) -> int:
    m = WAVE_RE.match(wave)
    if not m:
        raise GateError(f"bad wave {wave!r} (expected W<n>)")
    return int(m.group(1))


def required_tests(waves: dict[str, list[dict]], selected: list[str], gates: list[str],
                   cumulative: bool) -> tuple[list[Requirement], list[Requirement]]:
    """Returns (checked, not_requested): entries gated on a gate that was not given are not checked."""
    for w in selected:
        if w not in waves:
            raise GateError(f"wave {w} is not in the config (known: {', '.join(sorted(waves))})")
    wanted = set(selected)
    if cumulative:
        top = max(wave_number(w) for w in selected)
        wanted |= {w for w in waves if wave_number(w) <= top}
    checked: list[Requirement] = []
    skipped: list[Requirement] = []
    seen: set[tuple[str, str | None]] = set()
    for w in sorted(wanted, key=wave_number):
        for e in waves[w]:
            key = (e["test"], e["gate"])
            if key in seen:
                continue
            seen.add(key)
            req = Requirement(e["test"], e["gate"], w)
            (checked if e["gate"] is None or e["gate"] in gates else skipped).append(req)
    return checked, skipped


def parse_junit(path: Path) -> dict[str, Outcome]:
    try:
        raw = path.read_bytes()
    except OSError as e:
        raise GateError(f"cannot read JUnit report {path}: {e}") from e
    if len(raw) > MAX_REPORT_BYTES:
        raise GateError(f"{path}: report larger than {MAX_REPORT_BYTES} bytes")
    # CTest never writes a DTD; refusing one keeps entity expansion out of the parser entirely.
    if b"<!DOCTYPE" in raw or b"<!ENTITY" in raw:
        raise GateError(f"{path}: DOCTYPE/ENTITY declarations are not allowed in a JUnit report")
    try:
        root = ET.fromstring(raw)
    except ET.ParseError as e:
        raise GateError(f"{path}: not well-formed XML: {e}") from e
    results: dict[str, Outcome] = {}
    for tc in root.iter("testcase"):
        name = tc.get("name")
        if not name:
            continue
        status = (tc.get("status") or "run").strip().lower()
        failure, error, skipped = tc.find("failure"), tc.find("error"), tc.find("skipped")
        reason: str | None = None
        if failure is not None or status == "fail":
            msg = failure.get("message") if failure is not None else None
            reason = f"failed ({msg})" if msg else "failed"
        elif error is not None:
            reason = f"error ({error.get('message') or 'no message'})"
        elif status == "disabled":
            reason = "disabled"
        elif skipped is not None or status == "notrun":
            msg = (skipped.get("message") if skipped is not None else None) or ""
            reason = f"skipped ({msg})" if msg.startswith("SKIP_") else f"not run ({msg or 'no message'})"
        elif status != "run":
            reason = f"unexpected status {status!r}"
        out = results.setdefault(name, Outcome())
        if reason is not None:
            out.passed = False
            out.reasons.append(reason)
    return results


def check(required: list[Requirement], results: dict[str, Outcome]) -> list[tuple[Requirement, str]]:
    offenders: list[tuple[Requirement, str]] = []
    for req in required:
        out = results.get(req.test)
        if out is None:
            offenders.append((req, "missing from the JUnit report"))
        elif not out.passed:
            offenders.append((req, "; ".join(out.reasons)))
    return offenders


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--junit", required=True, type=Path, help="ctest --output-junit report")
    ap.add_argument("--wave", required=True, action="append", help="W<n>; may be repeated")
    ap.add_argument("--gate", action="append", default=[], help="OA-<n> granted by the owner; may be repeated")
    ap.add_argument("--cumulative", action="store_true", help="also check every earlier wave")
    ap.add_argument("--config", type=Path, default=DEFAULT_CONFIG, help="must-run lists (default: %(default)s)")
    ap.add_argument("--json", action="store_true", help="print a machine-readable summary")
    args = ap.parse_args(argv)
    try:
        for g in args.gate:
            if not GATE_RE.match(g):
                raise GateError(f"bad gate {g!r} (expected OA-<n>)")
        for w in args.wave:
            wave_number(w)  # raises GateError for anything but W<n>
        waves = load_config(args.config)
        checked, not_requested = required_tests(waves, args.wave, args.gate, args.cumulative)
        results = parse_junit(args.junit)
    except GateError as e:
        print(f"check_must_run: ERROR {e}", file=sys.stderr)
        return 2
    offenders = check(checked, results)
    label = "+".join(args.wave) + (" (cumulative)" if args.cumulative else "")
    if args.json:
        print(json.dumps({
            "waves": args.wave, "cumulative": args.cumulative, "gates": args.gate,
            "required": len(checked), "passed": len(checked) - len(offenders),
            "offenders": [{"test": r.test, "gate": r.gate, "wave": r.wave, "reason": why} for r, why in offenders],
            "not_requested": [{"test": r.test, "gate": r.gate, "wave": r.wave} for r in not_requested],
        }, indent=2))
    else:
        print(f"MUST-RUN {label}: {len(checked)} required, {len(checked) - len(offenders)} passed, "
              f"{len(offenders)} offender(s)")
        for r, why in offenders:
            gate = f" [gate {r.gate}]" if r.gate else ""
            print(f"  OFFENDER {r.wave} {r.test}{gate}: {why}")
        if not_requested:
            print("  not requested (gate not given): "
                  + ", ".join(f"{r.test} [{r.gate}]" for r in not_requested))
    return 1 if offenders else 0


if __name__ == "__main__":
    sys.exit(main())
