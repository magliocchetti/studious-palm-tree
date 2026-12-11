"""Tests for the hw_probe phase1 section's Python side (docs/PHASE1_DESIGN.md "hw_probe_p1").

render_profile.py renders a SYNTHETIC phase1 fixture deterministically and validates the phase1 schema keys;
host_inventory.py only reads phase1 keys (cross-check) and keeps redacting <repo>/<home> paths. Hermetic: no
GPU, no hw_probe.exe, no PowerShell (host_inventory's main() is never run here). The real probe output is
checked by the ctest hw_probe_phase1_smoke against the same schema.
"""
from __future__ import annotations

import copy
import importlib.util
import json
import re
import sys
from pathlib import Path

import pytest

from conftest import REPO, run_script

TOOLS = REPO / "tools" / "hw_probe"
RENDER = TOOLS / "render_profile.py"


def _load(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    mod = importlib.util.module_from_spec(spec)
    assert spec.loader is not None
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod


rp = _load("vi_render_profile_under_test", RENDER)
hi = _load("vi_host_inventory_under_test", TOOLS / "host_inventory.py")


# ------------------------------------------------------------------ synthetic fixture
def _kernel(executed: bool = True) -> dict:
    return {"pso_hresult": "0x00000000 (S_OK)" if executed else "0x80070057", "pso_created": executed,
            "executed": executed}


def _wave(attribute: str, lanes: int) -> dict:
    return {"profile": "cs_6_6", "attribute": attribute, "threads": 256, **_kernel(),
            "observed_lane_counts": [lanes], "lane_count_histogram": {str(lanes): 256}, "unwritten_threads": 0,
            "lane_indices_valid": True}


def _denorm(mode: str, cls: str) -> dict:
    bits = {"preserved": "0x00400000", "flushed": "0x00000000"}[cls]
    return {"dxc_option": f"-denorm {mode}", **_kernel(),
            "results": {"flt_min_times_half": {"bits": bits, "class": cls}}, "verdict": cls}


def make_phase1() -> dict:
    """A complete phase1 object shaped like tools/hw_probe/phase1*.cpp output (values are synthetic)."""
    displays = [{"device": "\\\\.\\DISPLAY1", "primary": True, "width": 1920, "height": 1200, "bits_per_pixel": 32,
                 "refresh_hz": 60},
                {"device": "\\\\.\\DISPLAY2", "primary": False, "width": 2560, "height": 1440, "bits_per_pixel": 32,
                 "refresh_hz": 100},
                {"device": "\\\\.\\DISPLAY3", "primary": False, "width": 2560, "height": 1440, "bits_per_pixel": 32,
                 "refresh_hz": 100}]
    variants = [
        {"shader": "gs_64k_cs", "profile": "cs_6_10", "group_shared_limit": 65536,
         "pso_hresult": "0x80070057", "pso_created": False, "executed": False,
         "result": "pso_rejected_exceeds_device_limit"},
        {"shader": "gs_48k_cs", "profile": "cs_6_10", "group_shared_limit": 49152, **_kernel(),
         "mismatched_words": 0, "first_mismatch_word": None, "result": "executed_ok"},
        {"shader": "gs_40k_cs", "profile": "cs_6_10", "group_shared_limit": 40960, **_kernel(),
         "mismatched_words": 0, "first_mismatch_word": None, "result": "executed_ok"},
    ]
    p1 = {
        "schema": "studious-palm-tree/hw_probe_phase1/1",
        "components_linked": {"capture": True, "telemetry": True, "procctl": True},
        "capture": {"status": "ok",
                    "privilege": {"level": "none", "elevated": False, "perf_log_users_member": False,
                                  "admin_deny_only": False, "query_error": 0, "owner_action": "join the group"},
                    "presentmon_available": True, "presentmon_commit": "95d0312a", "etw_session_started": False},
        "telemetry": {"adapter": {"luid": "0x00000000_0x0000ABCD", "description": "Test GPU"},
                      "sources": [{"kind": "igcl", "available": True, "reason": "", "version": "1.2", "hz": 20.0,
                                   "channels": 27, "meta": {"temperature_sensors": 0, "power_domains": 0}}],
                      "igcl": {"available": True, "temperature_sensors": 0, "power_domains": 0, "version": "1.2"},
                      "environment": {"adapter_luid": "0x00000000_0x0000ABCD", "adapter_description": "Test GPU",
                                      "umd_version": "32.0.101.1234",
                                      "hags": {"supported": True, "enabled": True},
                                      "os": {"version": "10.0.26340.1000"}, "displays": displays},
                      "status": "ok"},
        "procctl": {"process": {"pid": 1234, "image": "hw_probe.exe", "create_time": 1},
                    "state": {"priority_class": 32}, "game_mode": {"allocated_cpu_sets": []},
                    "cpu_sets": {"total": 8, "allocated": 0, "allocated_to_this_process": 0}, "status": "ok"},
        "d3d12_wave": {"adapter": "Test GPU", "wave_ops": True, "wave_lane_count_min": 16, "wave_lane_count_max": 32,
                       "shaders": {"wave_lanes_cs": _wave("", 16), "wave32_cs": _wave("[WaveSize(32)]", 32)},
                       "wave32_accepted": True, "wave32_honoured": True, "status": "ok"},
        "groupshared": {"variable_groupshared_limits": {"supported": True, "MaxGroupSharedMemoryPerGroupCS": 49152},
                        "max_groupshared_cs_bytes": 49152, "highest_shader_model": "6.10", "sm_6_10_reported": True,
                        "attempt_condition_met": True, "variants": variants,
                        "round_trip_64k": "pso_rejected_exceeds_device_limit", "largest_verified_bytes": 49152,
                        "status": "ok"},
        "float_probes": {"f32_denormals": {"preserve": _denorm("preserve", "preserved"),
                                           "ftz": _denorm("ftz", "flushed")},
                         "f16_nan": {"dxc_option": "-enable-16bit-types", "native_16bit_shader_ops": True,
                                     **_kernel(), "result": "executed",
                                     "results": {"qnan_plus_one": "0x7E00", "qnan_ne_qnan": 1},
                                     "observations": {"nan_add_propagates": True}},
                         "status": "ok"},
        "graphics_tools": {"d3d12_debug_interface_hresult": "0x887A002D", "sdk_component_missing": True,
                           "dxgi_debug_factory_hresult": "0x887A0001 Invalid call.\r\nEnable the debug layer.", "present": False,
                           "method": "D3D12GetDebugInterface", "status": "ok"},
    }
    p1["summary"] = {k: None for k in rp.PHASE1_SUMMARY_KEYS}
    p1["summary"].update({"capture_privilege": "none", "perf_log_users_member": False, "displays_attached": 3,
                          "primary_refresh_hz": 60, "other_display_refresh_hz": [100, 100], "hags_supported": True,
                          "hags_enabled": True, "igcl_temperature_sensors": 0, "igcl_power_domains": 0,
                          "graphics_tools_present": False, "wave32_attribute_accepted": True,
                          "wave32_attribute_honoured": True, "groupshared_largest_verified_bytes": 49152})
    return p1


def make_profile() -> dict:
    return {"schema": "studious-palm-tree/hardware_profile/1", "generated_by": "tools/hw_probe",
            "generated_utc": "2026-12-10T00:00:00Z", "benchmarks_run": False, "phase1": make_phase1()}


def _delete(d: dict, dotted: str) -> None:
    *parents, leaf = dotted.split(".")
    for p in parents:
        d = d[p]
    del d[leaf]


ALL_PATHS = [(sec, path) for sec, (_comp, paths) in rp.PHASE1_SECTIONS.items() for path in paths]


# ------------------------------------------------------------------ schema validation
def test_complete_fixture_validates():
    assert rp.validate_phase1(make_phase1()) == []


@pytest.mark.parametrize("section,path", ALL_PATHS, ids=[f"{s}.{p}" for s, p in ALL_PATHS])
def test_every_required_key_is_enforced(section, path):
    p1 = make_phase1()
    _delete(p1[section], path)
    assert rp.validate_phase1(p1) == [f"phase1.{section}.{path}: missing"]


@pytest.mark.parametrize("key", rp.PHASE1_SUMMARY_KEYS)
def test_every_summary_key_is_enforced(key):
    p1 = make_phase1()
    del p1["summary"][key]
    assert rp.validate_phase1(p1) == [f"phase1.summary.{key}: missing"]


@pytest.mark.parametrize("section", list(rp.PHASE1_SECTIONS) + ["summary", "schema", "components_linked"])
def test_missing_top_level_key_is_reported(section):
    p1 = make_phase1()
    del p1[section]
    probs = rp.validate_phase1(p1)
    assert probs and all(section in p for p in probs)


def test_component_absent_is_accepted_only_when_not_linked():
    p1 = make_phase1()
    p1["components_linked"]["capture"] = False
    p1["capture"] = {"status": "component absent", "component": "vi_capture"}
    assert rp.validate_phase1(p1) == []
    p1["components_linked"]["capture"] = True  # linked but reports absent: the build is inconsistent
    assert rp.validate_phase1(p1) == ["phase1.capture.status: expected 'ok', got 'component absent'"]
    p2 = make_phase1()
    p2["components_linked"]["procctl"] = False  # not linked but claims ok
    assert rp.validate_phase1(p2) == [
        "phase1.procctl.status: vi_procctl not linked, expected 'component absent', got 'ok'"]


def test_error_section_fails_the_smoke_but_not_lenient_validation():
    p1 = make_phase1()
    p1["d3d12_wave"] = {"status": "error", "error": "no hardware adapter: test"}
    assert rp.validate_phase1(p1) == ["phase1.d3d12_wave: status 'error': 'no hardware adapter: test'"]
    assert rp.validate_phase1(p1, require_ok=False) == []
    p1["d3d12_wave"] = {"status": "error"}  # an error without a message is never acceptable
    assert rp.validate_phase1(p1, require_ok=False)


def test_schema_and_variant_order_are_checked():
    p1 = make_phase1()
    p1["schema"] = "studious-palm-tree/hw_probe_phase1/0"
    assert any("phase1.schema" in p for p in rp.validate_phase1(p1))
    p2 = make_phase1()
    p2["groupshared"]["variants"].reverse()
    assert any("phase1.groupshared.variants" in p for p in rp.validate_phase1(p2))
    p3 = make_phase1()
    del p3["groupshared"]["variants"][1]["result"]
    assert rp.validate_phase1(p3) == ["phase1.groupshared.variants.1.result: missing"]
    assert rp.validate_phase1("nope") == ["phase1: not an object"]


def _string_literals(*paths: Path) -> set[str]:
    lits: set[str] = set()
    for p in paths:
        lits.update(re.findall(r'"([A-Za-z0-9_]+)"', p.read_text(encoding="utf-8")))
    return lits


def test_schema_keys_exist_in_the_cpp_producers():
    """Every schema path component is a string literal of the C++ code that emits it (drift guard)."""
    lits = _string_literals(TOOLS / "phase1.cpp", TOOLS / "phase1_gpu.cpp",
                            REPO / "src" / "telemetry" / "environment.cpp", REPO / "src" / "procctl" / "procctl.cpp")
    missing = sorted({part for _s, path in ALL_PATHS for part in path.split(".")} - lits)
    assert missing == []
    assert sorted(set(rp.PHASE1_VARIANT_KEYS) - lits) == []
    assert sorted(set(rp.PHASE1_SECTIONS) - lits) == []


def test_summary_keys_match_build_summary():
    src = (TOOLS / "phase1.cpp").read_text(encoding="utf-8")
    body = src[src.index("Value build_summary("):src.index("Value probe_phase1()")]
    emitted = re.findall(r's\["([a-z0-9_]+)"\]', body)
    assert sorted(emitted) == sorted(rp.PHASE1_SUMMARY_KEYS)
    assert len(emitted) == len(set(emitted))


# ------------------------------------------------------------------ rendering
def test_render_is_deterministic_and_shows_the_phase1_facts():
    prof = make_profile()
    first = rp.render(prof)
    assert first == rp.render(copy.deepcopy(prof))
    for line in ("## Phase 1 probe",
                 "| Displays attached | 3 |",
                 "| Primary display refresh (Hz, EnumDisplaySettingsW) | 60 |",
                 "| Other displays refresh (Hz) | [100,100] |",
                 "| HAGS supported / enabled | yes / yes |",
                 "| Performance Log Users member | no |",
                 "| Graphics Tools (D3D12 debug layer) installed | no |",
                 "| IGCL temperature sensors / power domains | 0 / 0 |",
                 "| Displays attached (phase1) | 3 |",
                 "| `gs_64k_cs` | 65536 | pso_rejected_exceeds_device_limit | 0x80070057 |",
                 "| `wave32_cs` | [WaveSize(32)] | 0x00000000 (S_OK) | [32] | {\"32\":256} |",
                 "| `flt_min_times_half` | 0x00400000 preserved | 0x00000000 flushed |",
                 "### phase1.summary"):
        assert line in first.splitlines(), line
    # HRESULT messages carry CR LF (FormatMessage): never a raw line break inside a table cell.
    assert "\r" not in first
    assert "| `dxgi_debug_factory_hresult` | 0x887A0001 Invalid call. Enable the debug layer. |" in first.splitlines()
    # The generic dump comes after the curated section and before host_environment.
    assert first.index("## Phase 1 probe") < first.index("## Full measured profile") < first.index("\n## phase1\n")


def test_render_cli_is_byte_deterministic(tmp_path: Path):
    prof = tmp_path / "profile.json"
    prof.write_text(json.dumps(make_profile(), indent=2), encoding="utf-8")
    outs = []
    for name in ("a.md", "b.md"):
        r = run_script(RENDER, "--profile", str(prof), "--out", str(tmp_path / name))
        assert r.returncode == 0, r.stderr
        outs.append((tmp_path / name).read_bytes())
    assert outs[0] == outs[1]
    assert b"## Phase 1 probe" in outs[0]


def test_check_phase1_cli(tmp_path: Path):
    good = tmp_path / "good.json"
    good.write_text(json.dumps(make_profile()), encoding="utf-8")
    r = run_script(RENDER, "--profile", str(good), "--check-phase1", "--out", str(tmp_path / "unused.md"))
    assert r.returncode == 0, r.stdout + r.stderr
    assert not (tmp_path / "unused.md").exists()  # --check-phase1 writes nothing
    bad_prof = make_profile()
    del bad_prof["phase1"]["telemetry"]["igcl"]
    bad = tmp_path / "bad.json"
    bad.write_text(json.dumps(bad_prof), encoding="utf-8")
    r = run_script(RENDER, "--profile", str(bad), "--check-phase1")
    assert r.returncode == 1
    assert "phase1.telemetry.igcl.available: missing" in r.stderr


def test_profile_without_phase1_renders_as_before():
    prof = make_profile()
    del prof["phase1"]
    text = rp.render(prof)
    assert "Phase 1" not in text and "phase1" not in text


def test_committed_doc_is_the_rendering_of_the_committed_profile():
    """render_profile must not change the committed output (regenerated only in wave 5, on a quiet machine)."""
    prof = json.loads((REPO / "config" / "hardware_profile.json").read_text(encoding="utf-8"))
    doc = (REPO / "docs" / "HARDWARE_PROFILE.md").read_text(encoding="utf-8")
    assert rp.render(prof).replace("\r\n", "\n") == doc.replace("\r\n", "\n")


def test_partial_update_note():
    prof = make_profile()
    assert "re-probed" not in rp.render(prof)
    prof["partial_updates"] = {"phase1": {"generated_utc": "2026-12-11T00:00:00Z", "benchmarks_run": False}}
    lines = rp.render(prof).splitlines()
    assert "Sections re-probed later with `hw_probe --only`: `phase1` (2026-12-11T00:00:00Z)." in lines
    assert lines.index("## Key facts") > next(i for i, line in enumerate(lines) if "re-probed" in line)


# ------------------------------------------------------------------ host_inventory (read-only phase1 use)
def test_crosscheck_reads_phase1_without_writing_it():
    prof = make_profile()
    before = copy.deepcopy(prof)
    inv = {"os": {"BuildNumber": "26340"},
           "gpu": [{"Name": "Other", "DriverVersion": "1.0"}, {"Name": "Test GPU", "DriverVersion": "32.0.101.1234"}]}
    prof["phase1"]["summary"]["umd_version"] = "32.0.101.1234"
    before["phase1"]["summary"]["umd_version"] = "32.0.101.1234"
    r = hi.phase1_crosscheck(prof, inv)
    assert prof == before
    assert r["phase1_present"] is True and r["mismatches"] == []
    assert [(c["name"], c["match"]) for c in r["checks"]] == [("os_build", True), ("gpu_driver_version", True)]


def test_crosscheck_reports_mismatches_and_unknowns():
    prof = make_profile()
    prof["phase1"]["summary"]["umd_version"] = "32.0.101.9999"
    r = hi.phase1_crosscheck(prof, {"os": {"BuildNumber": "26100"}, "gpu": {"Name": "Test GPU", "DriverVersion": "1"}})
    assert r["mismatches"] == ["os_build", "gpu_driver_version"]
    r = hi.phase1_crosscheck(prof, {"os": {"error": "no output"}, "gpu": {"error": "no output"}})
    assert [c["match"] for c in r["checks"]] == [None, None] and r["mismatches"] == []
    assert hi.phase1_crosscheck({"schema": "x"}, {}) == {"phase1_present": False, "checks": [], "mismatches": []}


def test_redact_paths_keeps_repo_and_home_out_of_the_profile():
    repo = Path("C:/Users/Example/projects/repo")
    home = Path("C:/Users/Example")
    data = {"a": "C:\\Users\\Example\\projects\\repo\\build\\x.exe", "b": "c:/users/example/projects/repo/y",
            "c": "C:\\Users\\Example\\AppData\\z", "d": "C:/Users/Example/w", "e": "C:\\Windows\\System32\\k.dll"}
    text = hi.redact_paths(json.dumps(data), ((repo, "<repo>"), (home, "<home>")))
    out = json.loads(text)
    assert out == {"a": "<repo>\\build\\x.exe", "b": "<repo>/y", "c": "<home>\\AppData\\z", "d": "<home>/w",
                   "e": "C:\\Windows\\System32\\k.dll"}
    assert "example" not in text.lower()
