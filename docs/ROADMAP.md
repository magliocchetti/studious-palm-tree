# ROADMAP (title-agnostic)

## Phase 0 — Foundation (this session)
Toolchain without admin, pinned+verified deps, toolchain integrity check, hardware profile, D3D12/Xe2
backend core, platform extensions (XeSS / DirectStorage / DXCore / frame pacing), hybrid runtime,
x86-64 loaders + CFG + compat scanner + SSE4a trap-and-emulate + lifter with differential tests,
ingestion + security tooling, documentation. Status: see `STATE.md`.

## Phase 1 — Deepen the two irreducible problems
1. **ISA bridge, end to end.** Load a real PE (built in-tree with injected AMD-only instruction
   sites) at its preferred base via `guest_memory`, apply the compat-scanner patch plan (rel32
   trampolines into code caves; VEH trap for short sites), run, and differential-test against the
   reference model. Add CPUID virtualization and RDTSC rebasing shims.
2. **GPU ISA translation prototype (RDNA2 → DXIL).** Legitimate test corpus: compute kernels
   compiled by *official LLVM* for `gfx1030` (`clang -target amdgcn-amd-amdhsa -mcpu=gfx1030`).
   Decoder generated from AMD's MIT-licensed machine-readable ISA XML (`isa_spec_manager`),
   SSA IR, HLSL emitter → DXC → run on Arc 140V; differential-test outputs against a CPU
   reference. Measure wave32/SIMD16 divergence costs on Xe2.
3. **Reference native renderer for the 258V.** Procedural scene at 1920×1200: GPU upload heaps,
   enhanced barriers, PSO library warm-up, XeSS-SR + XeLL (+ FG experiment), DirectStorage
   streaming, LP-E/EcoQoS streaming threads; PresentMon-validated p99/p99.9 frame times on AC.

## Phase 2 — Generic HLE framework
Import-rebinding (PE IAT / ELF PLT) to native shims, syscall-dispatch interface, guest thread
model on the job system, guest-consistent CPUID/timebase. Validated only with in-tree or
openly-licensed test programs.

## Phase 3 — Performance engineering on the 258V
Power-envelope studies (AC vs battery, sustained vs boost), P/LP-E placement experiments, WC-memory
write patterns, PSO-compile throughput on P vs LP-E, XeSS preset/quality trade-offs.

## Explicit non-goals
Porting any specific commercial title; anything requiring leaked builds, decryption, or
confidential SDK material (`docs/SCOPE_AND_LEGAL.md`).
