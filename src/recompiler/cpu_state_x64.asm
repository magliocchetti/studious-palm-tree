; cpu_state_x64.asm - CPU-state harness for the vi_recomp patch tests (MASM, ml64).
; Original code written for this project. Contract and rationale: include/vi/recomp/cpu_state.h.
;
;   extern "C" void vi_recomp_run_with_state(const CpuState* in, CpuState* out, const void* code);
;                                             rcx                 rdx            r8   (Win64 ABI)
;
; Frame (after the prolog, RSP 16-byte aligned):
;   [rsp+0   .. rsp+32)   home area of the code we CALL (Win64: the callee may spill its args there)
;   [rsp+32  .. rsp+36)   host MXCSR
;   [rsp+48  .. rsp+208)  host XMM6-XMM15 (callee-saved, 128 bits each)
; Below the frame: the 64 KiB harness stack (pre-committed here); the code is entered with RSP = top - 8 where
; top = the post-prolog RSP, so a virtual unwind from the code (a leaf without unwind info: RIP = [RSP],
; RSP += 8) lands exactly on this frame's post-prolog RSP and continues through the unwind codes below.

CS_GPR      EQU 0
CS_RFLAGS   EQU 128
CS_MXCSR    EQU 136
CS_YMM      EQU 160

FRAME_ALLOC EQU 216          ; 8 pushes + 216 keeps RSP 16-byte aligned (entry RSP = 16n + 8)
HOST_MXCSR  EQU 32
XMM_SAVE    EQU 48
PROBE_PAGES EQU 16           ; 16 x 4 KiB = 64 KiB harness stack

.data
ALIGN 8
g_in        QWORD 0
g_out       QWORD 0
g_code      QWORD 0
g_host_rsp  QWORD 0
g_top       QWORD 0
g_save_rax  QWORD 0
g_save_rfl  QWORD 0

.code
vi_recomp_run_with_state PROC FRAME
    push    rbp
    .pushreg rbp
    push    rbx
    .pushreg rbx
    push    rsi
    .pushreg rsi
    push    rdi
    .pushreg rdi
    push    r12
    .pushreg r12
    push    r13
    .pushreg r13
    push    r14
    .pushreg r14
    push    r15
    .pushreg r15
    sub     rsp, FRAME_ALLOC
    .allocstack FRAME_ALLOC
    movdqa  xmmword ptr [rsp+XMM_SAVE+0*16], xmm6
    .savexmm128 xmm6, XMM_SAVE+0*16
    movdqa  xmmword ptr [rsp+XMM_SAVE+1*16], xmm7
    .savexmm128 xmm7, XMM_SAVE+1*16
    movdqa  xmmword ptr [rsp+XMM_SAVE+2*16], xmm8
    .savexmm128 xmm8, XMM_SAVE+2*16
    movdqa  xmmword ptr [rsp+XMM_SAVE+3*16], xmm9
    .savexmm128 xmm9, XMM_SAVE+3*16
    movdqa  xmmword ptr [rsp+XMM_SAVE+4*16], xmm10
    .savexmm128 xmm10, XMM_SAVE+4*16
    movdqa  xmmword ptr [rsp+XMM_SAVE+5*16], xmm11
    .savexmm128 xmm11, XMM_SAVE+5*16
    movdqa  xmmword ptr [rsp+XMM_SAVE+6*16], xmm12
    .savexmm128 xmm12, XMM_SAVE+6*16
    movdqa  xmmword ptr [rsp+XMM_SAVE+7*16], xmm13
    .savexmm128 xmm13, XMM_SAVE+7*16
    movdqa  xmmword ptr [rsp+XMM_SAVE+8*16], xmm14
    .savexmm128 xmm14, XMM_SAVE+8*16
    movdqa  xmmword ptr [rsp+XMM_SAVE+9*16], xmm15
    .savexmm128 xmm15, XMM_SAVE+9*16
    .endprolog

    mov     g_in, rcx
    mov     g_out, rdx
    mov     g_code, r8
    stmxcsr dword ptr [rsp+HOST_MXCSR]

    ; Pre-commit the harness stack: touch one byte per page, top-down, so each access lands in the current
    ; guard page (the order __chkstk uses). Nothing is written below RSP.
    mov     rax, rsp
    mov     ecx, PROBE_PAGES
probe_loop:
    sub     rax, 4096
    test    dword ptr [rax], eax
    dec     ecx
    jnz     probe_loop

    mov     g_host_rsp, rsp
    mov     g_top, rsp

    ; ---- load the input state (RSP excluded) ----
    mov     rax, g_in
    ldmxcsr dword ptr [rax+CS_MXCSR]
    vmovdqu ymm0,  ymmword ptr [rax+CS_YMM+0*32]
    vmovdqu ymm1,  ymmword ptr [rax+CS_YMM+1*32]
    vmovdqu ymm2,  ymmword ptr [rax+CS_YMM+2*32]
    vmovdqu ymm3,  ymmword ptr [rax+CS_YMM+3*32]
    vmovdqu ymm4,  ymmword ptr [rax+CS_YMM+4*32]
    vmovdqu ymm5,  ymmword ptr [rax+CS_YMM+5*32]
    vmovdqu ymm6,  ymmword ptr [rax+CS_YMM+6*32]
    vmovdqu ymm7,  ymmword ptr [rax+CS_YMM+7*32]
    vmovdqu ymm8,  ymmword ptr [rax+CS_YMM+8*32]
    vmovdqu ymm9,  ymmword ptr [rax+CS_YMM+9*32]
    vmovdqu ymm10, ymmword ptr [rax+CS_YMM+10*32]
    vmovdqu ymm11, ymmword ptr [rax+CS_YMM+11*32]
    vmovdqu ymm12, ymmword ptr [rax+CS_YMM+12*32]
    vmovdqu ymm13, ymmword ptr [rax+CS_YMM+13*32]
    vmovdqu ymm14, ymmword ptr [rax+CS_YMM+14*32]
    vmovdqu ymm15, ymmword ptr [rax+CS_YMM+15*32]
    push    qword ptr [rax+CS_RFLAGS]
    popfq
    mov     rcx, qword ptr [rax+CS_GPR+1*8]
    mov     rdx, qword ptr [rax+CS_GPR+2*8]
    mov     rbx, qword ptr [rax+CS_GPR+3*8]
    mov     rbp, qword ptr [rax+CS_GPR+5*8]
    mov     rsi, qword ptr [rax+CS_GPR+6*8]
    mov     rdi, qword ptr [rax+CS_GPR+7*8]
    mov     r8,  qword ptr [rax+CS_GPR+8*8]
    mov     r9,  qword ptr [rax+CS_GPR+9*8]
    mov     r10, qword ptr [rax+CS_GPR+10*8]
    mov     r11, qword ptr [rax+CS_GPR+11*8]
    mov     r12, qword ptr [rax+CS_GPR+12*8]
    mov     r13, qword ptr [rax+CS_GPR+13*8]
    mov     r14, qword ptr [rax+CS_GPR+14*8]
    mov     r15, qword ptr [rax+CS_GPR+15*8]
    mov     rax, qword ptr [rax+CS_GPR+0*8]

    call    qword ptr g_code        ; RSP = top - 8 at the code's entry

    ; ---- capture the output state (RFLAGS before anything can modify it) ----
    mov     g_save_rax, rax
    pushfq
    pop     qword ptr g_save_rfl
    mov     rax, g_out
    mov     qword ptr [rax+CS_GPR+1*8], rcx
    mov     qword ptr [rax+CS_GPR+2*8], rdx
    mov     qword ptr [rax+CS_GPR+3*8], rbx
    mov     qword ptr [rax+CS_GPR+4*8], rsp
    mov     qword ptr [rax+CS_GPR+5*8], rbp
    mov     qword ptr [rax+CS_GPR+6*8], rsi
    mov     qword ptr [rax+CS_GPR+7*8], rdi
    mov     qword ptr [rax+CS_GPR+8*8], r8
    mov     qword ptr [rax+CS_GPR+9*8], r9
    mov     qword ptr [rax+CS_GPR+10*8], r10
    mov     qword ptr [rax+CS_GPR+11*8], r11
    mov     qword ptr [rax+CS_GPR+12*8], r12
    mov     qword ptr [rax+CS_GPR+13*8], r13
    mov     qword ptr [rax+CS_GPR+14*8], r14
    mov     qword ptr [rax+CS_GPR+15*8], r15
    mov     rcx, g_save_rax
    mov     qword ptr [rax+CS_GPR+0*8], rcx
    mov     rcx, g_save_rfl
    mov     qword ptr [rax+CS_RFLAGS], rcx
    stmxcsr dword ptr [rax+CS_MXCSR]
    vmovdqu ymmword ptr [rax+CS_YMM+0*32], ymm0
    vmovdqu ymmword ptr [rax+CS_YMM+1*32], ymm1
    vmovdqu ymmword ptr [rax+CS_YMM+2*32], ymm2
    vmovdqu ymmword ptr [rax+CS_YMM+3*32], ymm3
    vmovdqu ymmword ptr [rax+CS_YMM+4*32], ymm4
    vmovdqu ymmword ptr [rax+CS_YMM+5*32], ymm5
    vmovdqu ymmword ptr [rax+CS_YMM+6*32], ymm6
    vmovdqu ymmword ptr [rax+CS_YMM+7*32], ymm7
    vmovdqu ymmword ptr [rax+CS_YMM+8*32], ymm8
    vmovdqu ymmword ptr [rax+CS_YMM+9*32], ymm9
    vmovdqu ymmword ptr [rax+CS_YMM+10*32], ymm10
    vmovdqu ymmword ptr [rax+CS_YMM+11*32], ymm11
    vmovdqu ymmword ptr [rax+CS_YMM+12*32], ymm12
    vmovdqu ymmword ptr [rax+CS_YMM+13*32], ymm13
    vmovdqu ymmword ptr [rax+CS_YMM+14*32], ymm14
    vmovdqu ymmword ptr [rax+CS_YMM+15*32], ymm15
    mov     rcx, qword ptr [rax+CS_GPR+4*8]
    sub     rcx, g_top
    mov     qword ptr [rax+CS_GPR+4*8], rcx      ; RSP relative to the harness stack top

    ; ---- restore the host ----
    mov     rsp, g_host_rsp
    cld
    ldmxcsr dword ptr [rsp+HOST_MXCSR]
    vzeroupper
    movdqa  xmm6,  xmmword ptr [rsp+XMM_SAVE+0*16]
    movdqa  xmm7,  xmmword ptr [rsp+XMM_SAVE+1*16]
    movdqa  xmm8,  xmmword ptr [rsp+XMM_SAVE+2*16]
    movdqa  xmm9,  xmmword ptr [rsp+XMM_SAVE+3*16]
    movdqa  xmm10, xmmword ptr [rsp+XMM_SAVE+4*16]
    movdqa  xmm11, xmmword ptr [rsp+XMM_SAVE+5*16]
    movdqa  xmm12, xmmword ptr [rsp+XMM_SAVE+6*16]
    movdqa  xmm13, xmmword ptr [rsp+XMM_SAVE+7*16]
    movdqa  xmm14, xmmword ptr [rsp+XMM_SAVE+8*16]
    movdqa  xmm15, xmmword ptr [rsp+XMM_SAVE+9*16]
    add     rsp, FRAME_ALLOC
    pop     r15
    pop     r14
    pop     r13
    pop     r12
    pop     rdi
    pop     rsi
    pop     rbx
    pop     rbp
    ret
vi_recomp_run_with_state ENDP

END
