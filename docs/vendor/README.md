# docs/vendor — official vendor documents (not committed)

The PDFs this project cites live here locally but are **not committed** (size and licensing:
`.gitignore` excludes everything in this folder except this file). Download them from the official
URLs below and compare the SHA-256.

The hashes are those of the copies downloaded on 2026-12-09; they were recomputed from the local
files on 2026-12-11 (`sha256sum`) and still match. A vendor can re-publish a document under the same
URL, so a different hash means a different revision, not necessarily a corrupted download: check the
revision before relying on page numbers cited in `docs/KNOWLEDGE_INDEX.md`. A Microsoft Defender
custom scan of this folder on 2026-12-11 found no threats.

| File | Size (bytes) | SHA-256 | Source (official) |
|---|---|---|---|
| `amd_rdna2_isa.pdf` | 4,430,368 | `22aec03f2706dba2e148ffde1f3a25d5cdd42c71a96f95240aeb48d995d44795` | <https://gpuopen.com/download/rdna2-shader-instruction-set-architecture.pdf> |
| `intel_lunarlake_arch_techtour.pdf` | 8,650,915 | `2dffac02aa631042995b18ddb03e4f23969a6fe96eb6826408746d535ea6eaa5` | <https://cdrdv2-public.intel.com/824443/2024_Intel_Tech%20Tour%20TW_Lunar%20Lake%20Architecture%20Session%20Highlights-3.pdf> |
| `intel_lunarlake_power_threaddirector_techtour.pdf` | 5,761,471 | `2cea44d57202558062c27464cb0943d6f767fe8dbc2a89c20c56422173619455` | <https://cdrdv2-public.intel.com/824511/2024_Intel_Tech%20Tour%20TW_Lunar%20Lake%20Power%20Management%20and%20Thread%20Director%20Innovations.pdf> |
| `intel_xe2_lunarlake_gpu_techtour.pdf` | 10,183,103 | `ed84c662722413b792dd50711538ae3dfe01d6fa6eb5f1e62e5895b601ec3ff1` | <https://cdrdv2-public.intel.com/824434/2024_Intel_Tech%20Tour%20TW_Xe2%20and%20Lunar%20Lakes%20GPU.pdf> |

Check the local copies and scan them:

```bash
sha256sum docs/vendor/*.pdf
"/c/Program Files/Windows Defender/MpCmdRun.exe" -Scan -ScanType 3 -File "$(cygpath -w "$PWD/docs/vendor")" -DisableRemediation
```

Not stored here: Intel *Optimizing Software for x86 Hybrid Architecture* (document 348851),
<https://cdrdv2-public.intel.com/818776/348851-optimizing-x86-hybrid-cpus.pdf>. On 2026-12-09 the
server answered scripted downloads with HTTP 403, so it has to be downloaded in a browser.
