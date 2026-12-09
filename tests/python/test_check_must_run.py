"""Tests for tools/ci/check_must_run.py (the per-wave MUST-RUN gate) and config/must_run.json.

The synthetic reports mirror what CTest 4.5 writes with --output-junit (status="run|fail|notrun|disabled",
<failure>/<skipped message="SKIP_RETURN_CODE=77"> children).
"""
from __future__ import annotations

import importlib.util
import json
import sys
from pathlib import Path

import pytest

from conftest import REPO, run_script

SCRIPT = REPO / "tools" / "ci" / "check_must_run.py"
CONFIG = REPO / "config" / "must_run.json"


def _load_module():
    spec = importlib.util.spec_from_file_location("check_must_run", SCRIPT)
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    sys.modules["check_must_run"] = mod  # dataclasses resolve annotations through sys.modules
    spec.loader.exec_module(mod)
    return mod


cmr = _load_module()


def _case(name: str, status: str = "run", child: str = "") -> str:
    return (f'\t<testcase name="{name}" classname="{name}" time="0.01" status="{status}">\n'
            f"\t\t{child}<properties/>\n\t\t<system-out></system-out>\n\t</testcase>\n")


def _junit(tmp_path: Path, cases: list[str], name: str = "junit.xml") -> Path:
    p = tmp_path / name
    p.write_text('<?xml version="1.0" encoding="UTF-8"?>\n<testsuite name="(empty)" tests="%d">\n%s</testsuite>\n'
                 % (len(cases), "".join(cases)), encoding="utf-8")
    return p


def _config(tmp_path: Path, waves: dict) -> Path:
    p = tmp_path / "must_run.json"
    p.write_text(json.dumps({"schema": 1, "waves": waves}), encoding="utf-8")
    return p


WAVES = {
    "W0": [{"test": "a_pass", "gate": None}, {"test": "b_pass", "gate": None}],
    "W1": [{"test": "c_pass", "gate": None}, {"test": "d_gated", "gate": "OA-3"}],
}

PASS = _case("a_pass") + _case("b_pass") + _case("c_pass")
SKIPPED = _case("d_gated", "notrun", '<skipped message="SKIP_RETURN_CODE=77"/>')


def test_all_passed_exits_0(tmp_path: Path) -> None:
    junit = _junit(tmp_path, [PASS])
    assert cmr.main(["--junit", str(junit), "--wave", "W0", "--config", str(_config(tmp_path, WAVES))]) == 0


def test_skipped_and_missing_are_offenders(tmp_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    cfg = _config(tmp_path, {"W0": [{"test": "a_pass", "gate": None}, {"test": "s_skip", "gate": None},
                                    {"test": "m_missing", "gate": None}, {"test": "f_fail", "gate": None},
                                    {"test": "n_notrun", "gate": None}, {"test": "x_disabled", "gate": None}]})
    junit = _junit(tmp_path, [
        _case("a_pass"),
        _case("s_skip", "notrun", '<skipped message="SKIP_RETURN_CODE=77"/>'),
        _case("f_fail", "fail", '<failure message="Failed"/>'),
        _case("n_notrun", "notrun", '<skipped message="Unable to find executable"/>'),
        _case("x_disabled", "disabled"),
    ])
    assert cmr.main(["--junit", str(junit), "--wave", "W0", "--config", str(cfg)]) == 1
    out = capsys.readouterr().out
    assert "6 required, 1 passed, 5 offender(s)" in out
    assert "s_skip: skipped (SKIP_RETURN_CODE=77)" in out
    assert "m_missing: missing from the JUnit report" in out
    assert "f_fail: failed (Failed)" in out
    assert "n_notrun: not run (Unable to find executable)" in out
    assert "x_disabled: disabled" in out
    assert "a_pass" not in out.split("offender(s)")[1]


def test_gates_select_entries(tmp_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    cfg = _config(tmp_path, WAVES)
    junit = _junit(tmp_path, [PASS, SKIPPED])
    # Gate not given: the gated entry is reported as not requested and does not fail the wave.
    assert cmr.main(["--junit", str(junit), "--wave", "W1", "--config", str(cfg)]) == 0
    assert "d_gated [OA-3]" in capsys.readouterr().out
    # Gate given: the skipped gated test is now an offender.
    assert cmr.main(["--junit", str(junit), "--wave", "W1", "--gate", "OA-3", "--config", str(cfg)]) == 1
    assert "OFFENDER W1 d_gated [gate OA-3]: skipped" in capsys.readouterr().out
    passed = _junit(tmp_path, [PASS, _case("d_gated")], "passed.xml")
    assert cmr.main(["--junit", str(passed), "--wave", "W1", "--gate", "OA-3", "--config", str(cfg)]) == 0


def test_cumulative_includes_earlier_waves(tmp_path: Path) -> None:
    cfg = _config(tmp_path, WAVES)
    junit = _junit(tmp_path, [_case("c_pass")])  # W0 tests absent
    assert cmr.main(["--junit", str(junit), "--wave", "W1", "--config", str(cfg)]) == 0
    assert cmr.main(["--junit", str(junit), "--wave", "W1", "--cumulative", "--config", str(cfg)]) == 1
    checked, _ = cmr.required_tests(WAVES, ["W1"], [], cumulative=True)
    assert [r.test for r in checked] == ["a_pass", "b_pass", "c_pass"]


def test_any_failing_instance_fails_a_duplicated_name(tmp_path: Path) -> None:
    junit = _junit(tmp_path, [PASS, _case("a_pass", "fail", '<failure message="Failed"/>')])
    results = cmr.parse_junit(junit)
    assert not results["a_pass"].passed and results["b_pass"].passed


def test_json_summary(tmp_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    cfg = _config(tmp_path, WAVES)
    junit = _junit(tmp_path, [_case("a_pass")])
    assert cmr.main(["--junit", str(junit), "--wave", "W0", "--config", str(cfg), "--json"]) == 1
    summary = json.loads(capsys.readouterr().out)
    assert summary["required"] == 2 and summary["passed"] == 1
    assert summary["offenders"] == [{"test": "b_pass", "gate": None, "wave": "W0",
                                     "reason": "missing from the JUnit report"}]


@pytest.mark.parametrize("bad", [
    {"waves": {}},
    {"waves": {"X0": []}},
    {"waves": {"W0": [{"test": "a"}]}},
    {"waves": {"W0": [{"test": "a", "gate": "gate-1"}]}},
    {"waves": {"W0": [{"test": "", "gate": None}]}},
    {"waves": {"W0": [{"test": "a", "gate": None}, {"test": "a", "gate": None}]}},
])
def test_bad_config_exits_2(tmp_path: Path, bad: dict) -> None:
    cfg = tmp_path / "bad.json"
    cfg.write_text(json.dumps(bad), encoding="utf-8")
    junit = _junit(tmp_path, [PASS])
    assert cmr.main(["--junit", str(junit), "--wave", "W0", "--config", str(cfg)]) == 2


def test_bad_report_and_arguments_exit_2(tmp_path: Path) -> None:
    cfg = _config(tmp_path, WAVES)
    good = _junit(tmp_path, [PASS])
    not_xml = tmp_path / "broken.xml"
    not_xml.write_text("<testsuite><testcase name='a'>", encoding="utf-8")
    dtd = tmp_path / "dtd.xml"
    dtd.write_text('<?xml version="1.0"?><!DOCTYPE t [<!ENTITY x "y">]><testsuite/>', encoding="utf-8")
    for junit in (not_xml, dtd, tmp_path / "absent.xml"):
        assert cmr.main(["--junit", str(junit), "--wave", "W0", "--config", str(cfg)]) == 2
    assert cmr.main(["--junit", str(good), "--wave", "W9", "--config", str(cfg)]) == 2
    assert cmr.main(["--junit", str(good), "--wave", "wave0", "--config", str(cfg)]) == 2
    assert cmr.main(["--junit", str(good), "--wave", "W0", "--gate", "OA3", "--config", str(cfg)]) == 2


def test_script_runs_isolated(tmp_path: Path) -> None:
    cfg = _config(tmp_path, WAVES)
    junit = _junit(tmp_path, [PASS])
    r = run_script(SCRIPT, "--junit", str(junit), "--wave", "W0", "--config", str(cfg))
    assert r.returncode == 0, r.stdout + r.stderr
    assert "MUST-RUN W0: 2 required, 2 passed, 0 offender(s)" in r.stdout


def test_repo_config_is_valid_and_covers_phase0() -> None:
    waves = cmr.load_config(CONFIG)
    assert sorted(waves) == ["W0", "W1", "W2", "W3", "W4", "W5"]
    w0 = {e["test"] for e in waves["W0"] if e["gate"] is None}
    # The 35 Phase 0 ctest targets (ctest -N on the Phase 0 build) and the wave 0 core tests.
    for t in ("test_core", "test_runtime_thread_policy", "test_gpu_device", "test_gpu_ext_frame_pacing",
              "test_recomp_lift_diff", "recomp_cli_bad_usage", "python_tools", "test_core_json_read",
              "test_core_csv", "test_core_sha256", "test_core_fs", "test_core_undo_journal", "test_core_stats",
              "test_gpu_corpus_refs"):
        assert t in w0
    assert len(waves["W0"]) == 42  # 35 Phase 0 + 6 core + the corpus reference self-test
    gates = {e["gate"] for entries in waves.values() for e in entries} - {None}
    assert gates <= {"OA-1", "OA-3", "OA-4", "OA-5"}
