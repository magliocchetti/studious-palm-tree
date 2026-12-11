; B1 bridge guest, hand-written part: functions with full prologs, so the trampoline unwind data is exercised
; against every kind of guest unwind code (UWOP_PUSH_NONVOL, UWOP_ALLOC_SMALL/LARGE, UWOP_SET_FPREG,
; UWOP_SAVE_NONVOL, UWOP_SAVE_XMM128) and against a language handler other than __C_specific_handler.
; Prolog/epilog forms and the PROC FRAME directives: Microsoft Learn, "x64 prolog and epilog" and
; "x64 exception handling" (Unwind helpers for MASM). Win64 ABI: RCX, RDX, R8, R9 = arguments.

.code

; void gf_frame_rcp(const float* in /* 16-byte aligned */, float* out)
; RBP frame pointer, two pushes, a fixed allocation, XMM6 saved; RCPPS with a memory operand.
gf_frame_rcp PROC FRAME
    push    rbp
    .pushreg rbp
    push    rbx
    .pushreg rbx
    sub     rsp, 48h
    .allocstack 48h
    lea     rbp, [rsp+20h]
    .setframe rbp, 20h
    movdqa  xmmword ptr [rbp+10h], xmm6
    .savexmm128 xmm6, 30h
    .endprolog
    mov     rbx, rdx
    rcpps   xmm6, xmmword ptr [rcx]
    movups  xmmword ptr [rbx], xmm6
    movdqa  xmm6, xmmword ptr [rbp+10h]
    lea     rsp, [rbp+28h]
    pop     rbx
    pop     rbp
    ret
gf_frame_rcp ENDP

; void gf_save_cpuid(uint32_t leaf, uint32_t* out4, uint64_t* tsc)
; No frame pointer: a large allocation (UWOP_ALLOC_LARGE), RBX/RSI saved with MOV (UWOP_SAVE_NONVOL), XMM7 saved
; (UWOP_SAVE_XMM128); CPUID and RDTSC sites.
gf_save_cpuid PROC FRAME
    sub     rsp, 108h
    .allocstack 108h
    mov     [rsp+110h], rbx
    .savereg rbx, 110h
    mov     [rsp+118h], rsi
    .savereg rsi, 118h
    movdqa  xmmword ptr [rsp+20h], xmm7
    .savexmm128 xmm7, 20h
    .endprolog
    mov     rsi, rdx
    mov     r9, r8
    mov     eax, ecx
    xor     ecx, ecx
    cpuid
    mov     [rsi], eax
    mov     [rsi+4], ebx
    mov     [rsi+8], ecx
    mov     [rsi+12], edx
    rdtsc
    shl     rdx, 32
    or      rax, rdx
    mov     [r9], rax
    movdqa  xmm7, xmmword ptr [rsp+20h]
    mov     rsi, [rsp+118h]
    mov     rbx, [rsp+110h]
    add     rsp, 108h
    ret
gf_save_cpuid ENDP

gf_leaf_inc PROC
    lea     rax, [rcx+1]
    ret
gf_leaf_inc ENDP

; uint64_t gf_frame_extrq(uint64_t x) = 2 * extrq(x, len 16, idx 8) + 1
; Non-leaf: RBX pushed, small allocation, EXTRQ immediate form, then a call.
gf_frame_extrq PROC FRAME
    push    rbx
    .pushreg rbx
    sub     rsp, 20h
    .allocstack 20h
    .endprolog
    movq    xmm0, rcx
    extrq   xmm0, 16, 8
    movq    rbx, xmm0
    mov     rcx, rbx
    call    gf_leaf_inc
    add     rax, rbx
    add     rsp, 20h
    pop     rbx
    ret
gf_frame_extrq ENDP

; Language handler that never handles anything (returns ExceptionContinueSearch = 1, winnt.h EXCEPTION_DISPOSITION).
gf_dummy_handler PROC
    mov     eax, 1
    ret
gf_dummy_handler ENDP

; uint64_t gf_other_handler(void): RDTSC inside a function whose handler is not __C_specific_handler, so the bridge
; must refuse its span (rule 3 of include/vi/isa_bridge/eh_guard.h).
gf_other_handler PROC FRAME:gf_dummy_handler
    sub     rsp, 28h
    .allocstack 28h
    .endprolog
    rdtsc
    shl     rdx, 32
    or      rax, rdx
    add     rsp, 28h
    ret
gf_other_handler ENDP

END
