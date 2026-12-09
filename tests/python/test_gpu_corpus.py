"""Tests for the committed gfx1030 corpus (tests/gpu_corpus) and tools/gpu_corpus/build_corpus.py.

Hermetic: nothing here needs WSL. The ELF reading below is deliberately independent of the tool's
own reader, so a bug in one is caught by the other. ELF constants: llvm-18
llvm/BinaryFormat/ELF.h (ET_REL 1, EM_AMDGPU 224, ELFOSABI_AMDGPU_HSA 64, ELFABIVERSION_AMDGPU_HSA_V5 3,
EF_AMDGPU_MACH_AMDGCN_GFX1030 0x36, SHT_SYMTAB 2, SHT_DYNSYM 11); kernel descriptor:
llvm/Support/AMDHSAKernelDescriptor.h (kernel_code_properties at byte 56, ENABLE_WAVEFRONT_SIZE32 bit 10).
"""
from __future__ import annotations

import hashlib
import importlib.util
import json
import re
import shutil
import struct
import sys
from pathlib import Path

import pytest

from conftest import REPO, run_script

CORPUS = REPO / "tests" / "gpu_corpus"
OUT = CORPUS / "out"
TOOL = REPO / "tools" / "gpu_corpus" / "build_corpus.py"
MANIFEST = json.loads((OUT / "manifest.json").read_text(encoding="utf-8"))
KERNELS = MANIFEST["kernels"]
KERNEL_IDS = [k["name"] for k in KERNELS]
FORBIDDEN = ("s_swappc_b64", "s_setpc_b64", "s_getpc_b64")

EM_AMDGPU = 224
ELFOSABI_AMDGPU_HSA = 64
ELFABIVERSION_AMDGPU_HSA_V5 = 3
EF_AMDGPU_MACH_AMDGCN_GFX1030 = 0x36
ET_BY_NAME = {"ET_REL": 1, "ET_DYN": 3}


def _load_tool():
    spec = importlib.util.spec_from_file_location("vi_build_corpus_under_test", TOOL)
    mod = importlib.util.module_from_spec(spec)
    assert spec.loader is not None
    sys.modules[spec.name] = mod  # dataclasses resolve annotations through sys.modules
    spec.loader.exec_module(mod)
    return mod


bc = _load_tool()


# ------------------------------------------------------------------ independent helpers
def sha(path: Path, text: bool) -> str:
    data = path.read_bytes()
    if text:
        data = data.replace(b"\r\n", b"\n").replace(b"\r", b"\n")
    return hashlib.sha256(data).hexdigest()


def elf_sections(data: bytes) -> list[tuple[int, int, int, int, int, int]]:
    """[(sh_type, sh_addr, sh_offset, sh_size, sh_link, sh_entsize)] from the ELF64 section table."""
    shoff = struct.unpack_from("<Q", data, 0x28)[0]
    shentsize, shnum = struct.unpack_from("<HH", data, 0x3A)
    assert shentsize == 64 and shoff + shnum * 64 <= len(data)
    out = []
    for i in range(shnum):
        f = struct.unpack_from("<IIQQQQIIQQ", data, shoff + i * 64)
        out.append((f[1], f[3], f[4], f[5], f[6], f[9]))
    return out


def elf_symbols(data: bytes) -> list[tuple[int, str, int, int, int]]:
    """[(index, name, st_shndx, st_value, st_size)] for every SHT_SYMTAB/SHT_DYNSYM entry."""
    secs = elf_sections(data)
    syms = []
    for typ, _addr, off, size, link, ent in secs:
        if typ not in (2, 11):
            continue
        assert ent == 24
        _t, _a, str_off, str_size, _l, _e = secs[link]
        strtab = data[str_off:str_off + str_size]
        for i in range(size // 24):
            name_off, _info, _other, shndx, value, ssize = struct.unpack_from("<IBBHQQ", data, off + i * 24)
            name = strtab[name_off:strtab.index(b"\x00", name_off)].decode()
            syms.append((i, name, shndx, value, ssize))
    return syms


def mnemonics(listing: str) -> list[str]:
    return [m.group(1) for line in listing.splitlines() if (m := re.match(r"^\t([a-z][a-z0-9_]*)\b", line))]


def kernel_block(listing: str, name: str) -> list[str]:
    lines = listing.splitlines()
    start = next(i for i, ln in enumerate(lines) if re.fullmatch(rf"[0-9a-f]+ <{re.escape(name)}>:", ln))
    block = []
    for ln in lines[start + 1:]:
        if re.fullmatch(r"[0-9a-f]+ <[^>]+>:", ln):
            break
        block.append(ln)
    return mnemonics("\n".join(block))


def metadata_args(notes: str) -> list[dict[str, str]]:
    """The `.args:` list of the AMDGPU metadata note, as printed by llvm-readobj (raw strings)."""
    lines = notes.splitlines()
    i = next(n for n, ln in enumerate(lines) if ln.strip() == "- .args:")
    args: list[dict[str, str]] = []
    for ln in lines[i + 1:]:
        m = re.match(r"^      - (\.[a-z_]+):\s+(.*)$", ln)
        if m:
            args.append({m.group(1): m.group(2)})
            continue
        m = re.match(r"^        (\.[a-z_]+):\s+(.*)$", ln)
        if m:
            args[-1][m.group(1)] = m.group(2)
            continue
        break
    return args


def by_name(name: str) -> dict:
    return next(k for k in KERNELS if k["name"] == name)


# ------------------------------------------------------------------ manifest-level tests
def test_manifest_schema_and_target():
    assert MANIFEST["schema"] == "vi.gpu_corpus.manifest/1"
    t = MANIFEST["target"]
    assert (t["triple"], t["mcpu"], t["wave_size"], t["code_object_version"]) == ("amdgcn-amd-amdhsa", "gfx1030", 32, 5)
    assert MANIFEST["determinism"] == {"passes": 2, "identical": True}
    assert MANIFEST["flags"]["base"] == ["-x", "cl", "-cl-std=CL2.0", "-target", "amdgcn-amd-amdhsa",
                                         "-mcpu=gfx1030", "-nogpulib", "-O3"]


def test_every_manifest_file_exists_and_hash_matches():
    for ent in (MANIFEST["inputs"]["shim"], MANIFEST["inputs"]["spec"]):
        assert sha(CORPUS / ent["path"], text=True) == ent["sha256"], ent["path"]
    for k in KERNELS:
        for key, text in (("cl", True), ("object", False), ("disasm", True), ("notes", True)):
            p = CORPUS / k[key]["path"]
            assert p.is_file(), p
            assert sha(p, text) == k[key]["sha256"], p
    for d in MANIFEST["dropped"]:
        assert sha(CORPUS / d["cl"], text=True) == d["cl_sha256"]


def test_kernel_set_equals_sources_minus_drops():
    sources = {p.stem for p in (CORPUS / "kernels").glob("*.cl")}
    built = set(KERNEL_IDS)
    dropped = {d["name"] for d in MANIFEST["dropped"]}
    assert not built & dropped
    assert built == sources - dropped
    assert all(d["reasons"] for d in MANIFEST["dropped"]), "every drop carries its reason"
    assert len(sources) >= 15


def test_at_least_12_kernels_survive():
    assert len(KERNELS) >= 12


def test_check_mode_exits_zero():
    r = run_script(TOOL, "--check")
    assert r.returncode == 0, r.stdout + r.stderr
    assert "OK" in r.stdout


def test_check_mode_needs_no_wsl():
    r = run_script(TOOL, "--check", "--wsl", "Z:/definitely/not/wsl.exe")
    assert r.returncode == 0, r.stdout + r.stderr


def _copy_corpus(tmp_path: Path) -> Path:
    dst = tmp_path / "gpu_corpus"
    shutil.copytree(CORPUS, dst)
    return dst


def test_check_detects_tampered_object(tmp_path):
    c = _copy_corpus(tmp_path)
    obj = c / KERNELS[0]["object"]["path"]
    data = bytearray(obj.read_bytes())
    data[-1] ^= 0xFF
    obj.write_bytes(bytes(data))
    r = run_script(TOOL, "--check", "--corpus-dir", str(c))
    assert r.returncode == 1
    assert "hash mismatch" in r.stdout


def test_check_tolerates_crlf_checkout_of_text_files(tmp_path):
    c = _copy_corpus(tmp_path)
    for p in [c / "vi_amdgcn.h", c / "corpus_spec.json", *(c / "kernels").glob("*.cl"), *(c / "out").glob("*.s"),
              *(c / "out").glob("*.notes.txt")]:
        p.write_bytes(p.read_bytes().replace(b"\n", b"\r\n"))
    r = run_script(TOOL, "--check", "--corpus-dir", str(c))
    assert r.returncode == 0, r.stdout + r.stderr


def test_check_detects_edited_source_stale_file_and_new_kernel(tmp_path):
    c = _copy_corpus(tmp_path)
    cl = c / KERNELS[0]["cl"]["path"]
    cl.write_text(cl.read_text(encoding="utf-8") + "\n/* edited */\n", encoding="utf-8")
    (c / "out" / "leftover.o").write_bytes(b"\x7fELF")
    (c / "kernels" / "k99_new.cl").write_text("kernel void k99_new(global uint* o) { }\n", encoding="utf-8")
    r = run_script(TOOL, "--check", "--corpus-dir", str(c))
    assert r.returncode == 1
    assert "hash mismatch" in r.stdout and "stale files" in r.stdout and "kernel set mismatch" in r.stdout


# ------------------------------------------------------------------ per-kernel object tests
@pytest.mark.parametrize("name", KERNEL_IDS)
def test_object_is_elf64_amdgpu_gfx1030_v5(name):
    k = by_name(name)
    data = (CORPUS / k["object"]["path"]).read_bytes()
    assert data[:4] == b"\x7fELF"
    assert data[4] == 2, "EI_CLASS must be ELFCLASS64"
    assert data[5] == 1, "EI_DATA must be little-endian"
    assert data[7] == ELFOSABI_AMDGPU_HSA and data[8] == ELFABIVERSION_AMDGPU_HSA_V5
    e_type, e_machine = struct.unpack_from("<HH", data, 16)
    e_flags = struct.unpack_from("<I", data, 48)[0]
    assert e_machine == EM_AMDGPU
    assert e_type == ET_BY_NAME[k["e_type"]] == k["e_type_value"]
    assert e_flags & 0xFF == EF_AMDGPU_MACH_AMDGCN_GFX1030


@pytest.mark.parametrize("name", KERNEL_IDS)
def test_zero_undefined_symbols(name):
    k = by_name(name)
    data = (CORPUS / k["object"]["path"]).read_bytes()
    syms = elf_symbols(data)
    assert syms, "object has a symbol table"
    undefined = [(i, n) for i, n, shndx, _v, _s in syms if shndx == 0 and i != 0]
    assert undefined == []
    # the same fact from llvm-readobj's view: the only Undefined entry is the unnamed null symbol
    notes = (CORPUS / k["notes"]["path"]).read_text(encoding="utf-8")
    blocks = re.findall(r"Symbol \{(.*?)\n\s*\}", notes, flags=re.S)
    undef_names = [re.search(r"Name: (.*)", b).group(1).strip() for b in blocks if "Section: Undefined" in b]
    assert undef_names == ["(0)"], undef_names


@pytest.mark.parametrize("name", KERNEL_IDS)
def test_kernel_symbol_has_s_endpgm_and_no_pc_transfers(name):
    k = by_name(name)
    listing = (CORPUS / k["disasm"]["path"]).read_text(encoding="utf-8")
    block = kernel_block(listing, name)
    assert "s_endpgm" in block
    assert not set(mnemonics(listing)) & set(FORBIDDEN)


def test_no_pc_relative_instruction_anywhere():
    for s in OUT.glob("*.s"):
        text = s.read_text(encoding="utf-8")
        for bad in FORBIDDEN:
            assert bad not in text, f"{bad} in {s.name}"


# Every 64-bit DS operation except plain loads/stores is an LDS atomic. Mnemonics checked with
# WSL llvm-mc-18 -mcpu=gfx1030: ds_add_u64, ds_max_rtn_f64, ds_wrxchg2_rtn_b64 and
# ds_condxchg32_rtn_b64 are atomics; ds_write_b64 is a plain store.
LDS_ATOMIC64_RE = re.compile(r"\bds_(?!read|write)\w*_[uibf]64\b")


def test_lds_atomic64_regex_catches_every_family():
    for m in ("ds_add_u64", "ds_add_rtn_u64", "ds_max_rtn_f64", "ds_min_i64", "ds_cmpst_rtn_b64",
              "ds_wrxchg2_rtn_b64", "ds_condxchg32_rtn_b64", "ds_mskor_b64"):
        assert LDS_ATOMIC64_RE.search(m), m
    for m in ("ds_write_b64", "ds_read_b64", "ds_read2_b64", "ds_write2st64_b64", "ds_add_u32", "ds_bpermute_b32"):
        assert not LDS_ATOMIC64_RE.search(m), m


def test_no_64bit_lds_atomics():
    # AtomicInt64OnGroupSharedSupported is false on the target D3D12 device (config/hardware_profile.json)
    for s in OUT.glob("*.s"):
        assert not LDS_ATOMIC64_RE.search(s.read_text(encoding="utf-8")), s.name


@pytest.mark.parametrize("name", KERNEL_IDS)
def test_no_dispatch_pointer_and_no_hidden_args(name):
    # The spec passes the work-group size as an explicit argument, so no kernel may read the dispatch
    # packet (kernel_code_properties bit 1, KERNEL_CODE_PROPERTY(ENABLE_SGPR_DISPATCH_PTR, 1, 1) in
    # llvm-18 AMDHSAKernelDescriptor.h) or any implicit (hidden_*) kernel argument.
    k = by_name(name)
    data = (CORPUS / k["object"]["path"]).read_bytes()
    secs = elf_sections(data)
    _i, _n, shndx, value, _size = next(s for s in elf_symbols(data) if s[1] == k["kd_symbol"])
    _t, addr, off, _sz, _l, _e = secs[shndx]
    props = struct.unpack_from("<H", data, off + value - addr + 56)[0]
    assert (props >> 1) & 1 == 0, "ENABLE_SGPR_DISPATCH_PTR"
    notes = (CORPUS / k["notes"]["path"]).read_text(encoding="utf-8")
    assert not re.search(r"\.value_kind:\s+hidden_", notes)
    assert k["hidden_args"] == []


@pytest.mark.parametrize("name", KERNEL_IDS)
def test_wave32_from_descriptor_and_metadata(name):
    k = by_name(name)
    data = (CORPUS / k["object"]["path"]).read_bytes()
    secs = elf_sections(data)
    kd = [s for s in elf_symbols(data) if s[1] == k["kd_symbol"]]
    assert len(kd) == 1 and kd[0][4] == 64
    _i, _n, shndx, value, _size = kd[0]
    _t, addr, off, _sz, _l, _e = secs[shndx]
    props = struct.unpack_from("<H", data, off + value - addr + 56)[0]
    assert (props >> 10) & 1 == 1, "ENABLE_WAVEFRONT_SIZE32"
    assert props == k["kernel_descriptor"]["kernel_code_properties"]
    notes = (CORPUS / k["notes"]["path"]).read_text(encoding="utf-8")
    assert re.search(r"^\s+\.wavefront_size:\s+32$", notes, flags=re.M)
    assert k["wave32"] == {"kd_enable_wavefront_size32": 1, "metadata_wavefront_size": 32}


@pytest.mark.parametrize("name", KERNEL_IDS)
def test_args_match_metadata_offsets_and_sizes(name):
    k = by_name(name)
    notes = (CORPUS / k["notes"]["path"]).read_text(encoding="utf-8")
    meta = [a for a in metadata_args(notes) if not a.get(".value_kind", "").startswith("hidden_")]
    assert len(meta) == len(k["args"])
    for m, a in zip(meta, k["args"]):
        assert int(m[".offset"]) == a["offset"] and int(m[".size"]) == a["size"], a["name"]
        assert m[".value_kind"] == ("global_buffer" if a["kind"] == "buffer" else "by_value")
        assert a["kind"] in ("buffer", "scalar", "struct")
    offsets = [a["offset"] for a in k["args"]]
    assert offsets == sorted(offsets)
    assert k["metadata"]["kernarg_segment_size"] >= offsets[-1] + k["args"][-1]["size"]


@pytest.mark.parametrize("name", KERNEL_IDS)
def test_expected_instructions_present(name):
    k = by_name(name)
    mn = set(mnemonics((CORPUS / k["disasm"]["path"]).read_text(encoding="utf-8")))
    for rx in k["expect_mnemonics"]:
        assert any(re.fullmatch(rx, m) for m in mn), f"{name}: nothing matches {rx}"
    for rx in k.get("forbid_mnemonics", []):
        assert not any(re.fullmatch(rx, m) for m in mn), f"{name}: {rx} present"


@pytest.mark.parametrize("name", KERNEL_IDS)
def test_launch_configuration_is_consistent(name):
    k = by_name(name)
    assert k["seeds"] == [1, 2, 3]
    assert isinstance(k["ulp_budget"], int) and k["ulp_budget"] >= 0
    floats = any(a.get("elem") in ("f32", "f16") for a in k["args"] if a["kind"] == "buffer")
    if not floats:
        assert k["ulp_budget"] == 0, "integer kernels are bit-exact"
    launches = [(k["workgroup_size"], k["grid"])] + [(x["workgroup_size"], x["grid"]) for x in k.get("alt_launches", [])]
    args = {a["name"]: a for a in k["args"]}
    for wg, grid in launches:
        assert wg[0] * wg[1] * wg[2] <= k["metadata"]["max_flat_workgroup_size"]
        if "n" in args:
            assert grid[0] * wg[0] >= args["n"]["value"], "the grid covers n"
        if "launch_constraints" in k:  # wave kernels: full waves, exact cover
            assert wg[0] % 32 == 0 and grid[0] * wg[0] == args["in"]["count"]
    for a in k["args"]:
        if a.get("value") in ("wg.x", "wg.y"):
            assert a["name"] in ("lsx", "lsy")


def test_k08_lds_and_alt_launches_cover_1_to_4_waves():
    k = by_name("k08_lds_reduce")
    assert k["metadata"]["group_segment_fixed_size"] == 512 == k["kernel_descriptor"]["group_segment_fixed_size"]
    waves = sorted(x["workgroup_size"][0] // 32 for x in [k, *k["alt_launches"]])
    assert waves == [1, 2, 3, 4]


def test_probes_recorded_for_every_used_builtin():
    probes = {p["id"]: p for p in MANIFEST["probes"]["builtins"]}
    flags = {f["flag"]: f for f in MANIFEST["probes"]["flags"]}
    assert flags["-mcode-object-version=5"]["ok"] is True
    assert flags["(base command)"]["ok"] is True
    accepted = MANIFEST["flags"]["extra_accepted"]
    assert "-mcode-object-version=5" in accepted
    for f in MANIFEST["flags"]["extra_dropped"]:
        assert f["reason"] and f["flag"] not in accepted
    assert probes["pragma_fp_contract_off"]["ok"] is True
    for k in KERNELS:
        for pid in k["builtins_used"]:
            assert probes[pid]["ok"] is True, (k["name"], pid)
    for p in probes.values():
        if p["ok"] and p["macro"]:
            assert f"-D{p['macro']}=1" in MANIFEST["flags"]["defines"]


def test_ld_lld_absence_is_recorded_as_et_rel():
    link = MANIFEST["link"]
    if not link["available"]:
        assert link["e_type"] == "ET_REL" and all(k["e_type"] == "ET_REL" for k in KERNELS)
        assert all(k["object"]["path"].endswith(".o") for k in KERNELS)
    else:
        assert all(k["e_type"] == "ET_DYN" and k["object"]["path"].endswith(".hsaco") for k in KERNELS)


# ------------------------------------------------------------------ source rules
def _code(path: Path) -> str:
    src = path.read_text(encoding="utf-8")
    src = re.sub(r"/\*.*?\*/", " ", src, flags=re.S)
    return re.sub(r"//[^\n]*", " ", src)


@pytest.mark.parametrize("path", sorted((CORPUS / "kernels").glob("*.cl")), ids=lambda p: p.stem)
def test_kernels_call_only_the_shim(path):
    code = _code(path)
    assert "__builtin_" not in code
    assert "#include" not in code
    libcalls = re.findall(r"\b(get_\w+|barrier|atomic_\w+|atom_\w+|fma|fmin|fmax|min|max|floor|fabs|copysign|mul_hi|"
                          r"popcount|clz|vload\w*|vstore\w*|convert_\w+|as_\w+|sub_group_\w+|work_group_\w+)\s*\(", code)
    assert libcalls == []
    assert re.findall(r"\bkernel\s+void\s+(\w+)", code) == [path.stem]
    assert bc.lint_kernel(path.stem, path.read_text(encoding="utf-8")) == []


def test_shim_wrappers_match_the_tool_table():
    shim = (CORPUS / "vi_amdgcn.h").read_text(encoding="utf-8")
    assert bc.shim_wrappers(shim) == set(bc.WRAPPERS)
    for macro in {p.macro for p in bc.BUILTIN_PROBES if p.macro}:
        assert f"defined({macro})" in shim, macro
    used = set()
    for p in (CORPUS / "kernels").glob("*.cl"):
        used |= bc.kernel_wrappers(p.read_text(encoding="utf-8"))
    assert used <= set(bc.WRAPPERS)


def test_lint_rejects_library_calls_and_direct_builtins():
    bad = "kernel void k(global uint* o) { o[get_global_id(0)] = __builtin_amdgcn_workitem_id_x(); barrier(1); }"
    problems = " ".join(bc.lint_kernel("k", bad))
    assert "get_global_id" in problems and "barrier" in problems and "__builtin_" in problems
    assert bc.lint_kernel("k", "kernel void other(global uint* o) { }")  # name must match the file


@pytest.mark.parametrize("call", ["__atomic_fetch_add(&o[0], 1u, __ATOMIC_RELAXED)",
                                  "__c11_atomic_fetch_add((volatile atomic_uint*)o, 1u, __ATOMIC_RELAXED)",
                                  "__opencl_atomic_fetch_add((volatile atomic_uint*)o, 1u, memory_order_relaxed, "
                                  "memory_scope_device)"])
def test_lint_rejects_direct_atomic_builtins(call):
    # these are builtins that do not start with __builtin_; calling them bypasses the shim's probes
    problems = " ".join(bc.lint_kernel("k", f"kernel void k(global uint* o) {{ (void){call}; }}"))
    assert call.split("(")[0] in problems


def test_lint_allows_attributes():
    src = ("typedef struct __attribute__((packed)) { uint a; } vi_t;\n"
           "kernel void k(global uint* o, uint lsx) { o[vi_global_id_x(lsx)] = 1u; }\n")
    assert bc.lint_kernel("k", src) == []


def test_plan_kernels_drops_exactly_the_users_of_failed_probes():
    sources = bc.corpus_sources(CORPUS)
    all_ok = {p.pid for p in bc.BUILTIN_PROBES}
    records = [{"id": p.pid, "reason": "ok" if p.pid in all_ok - {"ds_bpermute", "f16"} else "compile failed (test)"}
               for p in bc.BUILTIN_PROBES]
    survivors, drops = bc.plan_kernels(sources, all_ok - {"ds_bpermute", "f16"}, records)
    assert [d["name"] for d in drops] == ["k11_bpermute", "k14_f16_convert"]
    assert drops[0]["reasons"] == ["probe ds_bpermute failed: compile failed (test)"]
    assert any("probe f16 failed" in r for r in drops[1]["reasons"])
    assert drops[0]["cl"] == "kernels/k11_bpermute.cl" and drops[0]["cl_sha256"] == sha(sources["k11_bpermute"], True)
    assert sorted(survivors + [d["name"] for d in drops]) == sorted(sources)
    survivors, drops = bc.plan_kernels(sources, all_ok, records)
    assert drops == [] and survivors == sorted(sources)


def test_check_accepts_a_recorded_drop_and_rejects_one_without_reason(tmp_path):
    c = _copy_corpus(tmp_path)
    mpath = c / "out" / "manifest.json"
    m = json.loads(mpath.read_text(encoding="utf-8"))
    k = next(x for x in m["kernels"] if x["name"] == "k11_bpermute")
    m["kernels"].remove(k)
    for key in ("object", "disasm", "notes"):
        (c / k[key]["path"]).unlink()
    m["dropped"] = [{"name": k["name"], "cl": k["cl"]["path"], "cl_sha256": k["cl"]["sha256"],
                     "reasons": ["probe ds_bpermute failed: test"]}]
    mpath.write_text(json.dumps(m), encoding="utf-8")
    r = run_script(TOOL, "--check", "--corpus-dir", str(c))
    assert r.returncode == 0, r.stdout + r.stderr
    assert "14 kernels, 1 dropped" in r.stdout
    m["dropped"][0]["reasons"] = []
    mpath.write_text(json.dumps(m), encoding="utf-8")
    r = run_script(TOOL, "--check", "--corpus-dir", str(c))
    assert r.returncode == 1 and "has no reason" in r.stdout


def test_build_refuses_a_thin_corpus_before_compiling_or_writing(tmp_path, monkeypatch):
    c = _copy_corpus(tmp_path)
    before = {p.name: p.read_bytes() for p in (c / "out").iterdir()}

    class FakeWsl:  # no WSL needed: the probes are replaced below and nothing may be compiled
        def which(self, tool):
            return tool != bc.LLD

        def first_line(self, argv, contains=""):
            return "PRETTY_NAME=fake"

        def wslpath(self, win):
            return "/fake/" + win.name

    ok = {p.pid for p in bc.BUILTIN_PROBES} - {"workitem_id_x"}  # every kernel needs this one

    def fake_probes(_wsl, _st, _red):
        recs = [{"id": p.pid, "ok": p.pid in ok, "reason": "ok" if p.pid in ok else "compile failed (test)",
                 "evidence": []} for p in bc.BUILTIN_PROBES]
        return bc.ProbeOutcome([], [], [], recs, ok, [])

    def no_compile(*_a, **_k):
        raise AssertionError("a thin corpus must be refused before any compile pass")

    monkeypatch.setattr(bc, "run_probes", fake_probes)
    monkeypatch.setattr(bc, "compile_kernel_pass", no_compile)
    with pytest.raises(bc.CorpusError, match="too thin"):
        bc.build(c, FakeWsl(), probe_only=False)
    assert {p.name: p.read_bytes() for p in (c / "out").iterdir()} == before


def test_check_rejects_manifest_paths_outside_the_corpus(tmp_path):
    c = _copy_corpus(tmp_path)
    (tmp_path / "outside.cl").write_text("kernel void x(global uint* o) { }\n", encoding="utf-8")
    mpath = c / "out" / "manifest.json"
    m = json.loads(mpath.read_text(encoding="utf-8"))
    m["kernels"][0]["cl"]["path"] = "../outside.cl"
    m["kernels"][0]["cl"]["sha256"] = sha(tmp_path / "outside.cl", True)
    mpath.write_text(json.dumps(m), encoding="utf-8")
    r = run_script(TOOL, "--check", "--corpus-dir", str(c))
    assert r.returncode == 1 and "outside the corpus directory: ../outside.cl" in r.stdout


def test_wsl_retries_only_the_silent_launcher_failure(monkeypatch):
    calls = []

    def fake_run(cmd, **_kw):
        calls.append(cmd)
        return fake_run.result

    monkeypatch.setattr(bc.subprocess, "run", fake_run)
    monkeypatch.setattr(bc.time, "sleep", lambda _s: None)
    w = bc.Wsl("wsl.exe", None)
    fake_run.result = bc.subprocess.CompletedProcess([], 1, b"", b"")  # `which` on an absent tool
    assert w.which("ld.lld-18") is False and len(calls) == 1
    calls.clear()
    fake_run.result = bc.subprocess.CompletedProcess([], 0xFFFFFFFF, b"", b"")  # wsl.exe died silently
    assert w.run(["true"]).returncode == 0xFFFFFFFF and len(calls) == bc.Wsl.RETRIES + 1
    calls.clear()
    fake_run.result = bc.subprocess.CompletedProcess([], 0xFFFFFFFF, b"", b"E\x00r\x00r\x00")  # explained
    w.run(["true"])
    assert len(calls) == 1


@pytest.mark.parametrize("name", KERNEL_IDS)
def test_reference_header_declares_the_function(name):
    k = by_name(name)
    header = CORPUS / k["ref"]["header"]
    text = header.read_text(encoding="utf-8")
    fn = k["ref"]["function"].split("::")[-1]
    st = k["ref"]["args_struct"].split("::")[-1]
    assert re.search(rf"\binline void {fn}\(const {st}& a,", text), header.name
    assert re.search(rf"\bstruct {st}\b", text)
    assert '#include "vi_corpus_ref.h"' in text


# ------------------------------------------------------------------ privacy / hygiene
def test_no_personal_paths_in_corpus_or_tool():
    home = str(Path.home())
    needles = [home.lower(), home.replace("\\", "/").lower()]
    pattern = re.compile(rb"(/mnt/[a-z]/users/|[a-z]:[\\/]users[\\/]|/home/[^/\s]+/)", re.I)
    this_file = Path(__file__).resolve()
    files = [p for root in (CORPUS, TOOL.parent) for p in root.rglob("*")] + [this_file]
    for p in files:
        if not p.is_file() or "__pycache__" in p.parts:
            continue
        data = p.read_bytes()
        low = data.lower()
        for n in needles:
            assert n.encode() not in low, f"home path in {p.relative_to(REPO)}"
        if p not in (TOOL, this_file):  # these two hold the patterns themselves
            assert not pattern.search(data), f"local path in {p.relative_to(REPO)}"
        assert not re.search(rb"[\w.+-]+@[\w-]+\.[\w.]+", data), f"e-mail address in {p.relative_to(REPO)}"


def test_gitattributes_protect_hashed_files():
    out_attr = (OUT / ".gitattributes").read_text(encoding="utf-8")
    assert re.search(r"^\*\.o binary$", out_attr, flags=re.M)
    assert re.search(r"^\*\.hsaco binary$", out_attr, flags=re.M)
    for ext in ("s", "txt", "json"):
        assert re.search(rf"^\*\.{ext} text eol=lf$", out_attr, flags=re.M)
    src_attr = (CORPUS / ".gitattributes").read_text(encoding="utf-8")
    for ext in ("cl", "h", "json"):
        assert re.search(rf"^\*\.{ext} text eol=lf$", src_attr, flags=re.M)


# ------------------------------------------------------------------ tool unit tests
READOBJ_SNIPPET = """\
      AMDGPU Metadata: ---
amdhsa.kernels:
  - .args:
      - .address_space:  global
        .offset:         0
        .size:           8
        .type_name:      'uint*'
        .value_kind:     global_buffer
      - .offset:         8
        .size:           4
        .value_kind:     by_value
    .group_segment_fixed_size: 512
    .language_version:
      - 2
      - 0
    .name:           kx
    .uses_dynamic_stack: false
    .wavefront_size: 32
amdhsa.target:   amdgcn-amd-amdhsa--gfx1030
amdhsa.version:
  - 1
  - 2
...
"""


def test_metadata_parser_on_readobj_text():
    meta = bc.metadata_from_notes(READOBJ_SNIPPET)
    k = meta["amdhsa.kernels"][0]
    assert meta["amdhsa.version"] == [1, 2]
    assert meta["amdhsa.target"] == "amdgcn-amd-amdhsa--gfx1030"
    assert k[".args"] == [
        {".address_space": "global", ".offset": 0, ".size": 8, ".type_name": "uint*", ".value_kind": "global_buffer"},
        {".offset": 8, ".size": 4, ".value_kind": "by_value"},
    ]
    assert k[".language_version"] == [2, 0] and k[".uses_dynamic_stack"] is False and k[".wavefront_size"] == 32


def test_tool_elf_reader_agrees_with_independent_reader():
    for k in KERNELS:
        data = (CORPUS / k["object"]["path"]).read_bytes()
        info = bc.parse_elf(data)
        mine = sorted((s.index, s.name, s.shndx, s.value, s.size) for s in info.symbols)
        assert mine == sorted(elf_symbols(data))
        assert bc.undefined_symbols(info) == []


def test_tool_elf_reader_rejects_truncation():
    data = (CORPUS / KERNELS[0]["object"]["path"]).read_bytes()
    with pytest.raises(bc.CorpusError):
        bc.parse_elf(data[:200])
    with pytest.raises(bc.CorpusError):
        bc.parse_elf(b"\x7fELF" + bytes(60))
