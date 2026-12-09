# gfx1030 wave32 test corpus (Track B2)

Original OpenCL C kernels, compiled for RDNA2 `gfx1030` (wave32, code object v5), with the compiled
objects committed so every B2 test is hermetic. All of it is our own code.

| Path | What |
|---|---|
| `kernels/kNN_*.cl` | 15 kernels, one per file, kernel name = file stem |
| `vi_amdgcn.h` | the only functions kernels may call; each maps to a compiler builtin (no device libs under `-nogpulib`) |
| `corpus_spec.json` | launch configuration, argument kinds/values, input generators, expected instructions |
| `ref/<k>.h` | header-only C++23 references `ref_<k>(const Args&, spans..., const Grid&)`; `ref/vi_corpus_ref.h` has the grid, the splitmix64 input generators, binary16 and ulp helpers |
| `ref/ref_selftest.cpp` | standalone self-test of the references (known answers + independent properties) |
| `out/` | `<k>.o` (ET_REL; `<k>.hsaco` ET_DYN only if `ld.lld-18` exists), `<k>.s` (llvm-objdump-18), `<k>.notes.txt` (llvm-readobj-18 --notes --symbols --sections), `manifest.json` |

## Contract (out/manifest.json)

- Per kernel: source/object/listing/notes paths and sha256 (text files hashed after CRLF->LF), `e_type`,
  `kd_symbol`, kernel descriptor facts, metadata facts, `args` (name, kind buffer|scalar|struct, size,
  offset from the code-object metadata, plus element type, count, init generator or scalar value),
  `workgroup_size`, `grid` (work-groups per dimension), `seeds` [1, 2, 3], `ref`, `ulp_budget` (0 for
  integer kernels), `expect_mnemonics`.
- Scalar value `"wg.x"`/`"wg.y"`: the dispatch's work-group size (kernels take it explicitly, so none
  depends on the dispatch packet).
- Guarantees checked by `tests/python/test_gpu_corpus.py`: zero undefined symbols, no
  `s_swappc_b64`/`s_setpc_b64`/`s_getpc_b64`, `s_endpgm` in every kernel, wave32 in both the kernel
  descriptor (ENABLE_WAVEFRONT_SIZE32) and the metadata, no 64-bit LDS atomics, no dispatch-pointer
  use (ENABLE_SGPR_DISPATCH_PTR 0) and no hidden kernel arguments, >= 12 kernels.
- `ref/ref_selftest.cpp` is not yet registered with ctest (b2_corpus owns no build files): build it
  with the project flags (`/W4 /WX /permissive- /std:c++latest /arch:AVX2`) and run it; it prints
  `ref_selftest: PASS`.

## Regenerate (needs the existing WSL Ubuntu with clang-18 / llvm-18; installs nothing)

```bash
.venv/Scripts/python.exe -I tools/gpu_corpus/build_corpus.py --probe   # builtin + flag probes only
.venv/Scripts/python.exe -I tools/gpu_corpus/build_corpus.py --build   # probe, compile twice, compare, validate, write out/
.venv/Scripts/python.exe -I tools/gpu_corpus/build_corpus.py           # --check: hashes only, no WSL
```

The WSL VM keeps running afterwards and is benchmark noise: run `wsl --shutdown` when no other WSL
session needs it.
