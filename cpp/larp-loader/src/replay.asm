; The thunk of replay.cpp.
;
; In: r11 = the function's `Entry`; everything else as the function's caller
; left it. rax and r11 carry nothing between functions in the title's calling
; convention.

EXTERN larp_replay_tls_slot:QWORD
EXTERN larp_replay_flag_at:QWORD
EXTERN larp_replay_begin:PROC
EXTERN larp_replay_pass:PROC
EXTERN larp_replay_restore:PROC
EXTERN larp_replay_end:PROC

; One run of the function at [rbx] with the arguments the thunk saved.
RUN MACRO
    lea rsi, [rbp + 30h]
    lea rdi, [rsp + 20h]
    mov ecx, 8
    rep movsq
    mov rcx, [rsp + 80h]
    mov rdx, [rsp + 88h]
    mov r8, [rsp + 90h]
    mov r9, [rsp + 98h]
    mov r10, [rsp + 0A0h]
    movaps xmm0, xmmword ptr [rsp + 0B0h]
    movaps xmm1, xmmword ptr [rsp + 0C0h]
    movaps xmm2, xmmword ptr [rsp + 0D0h]
    movaps xmm3, xmmword ptr [rsp + 0E0h]
    call qword ptr [rbx]
ENDM

; Register-to-register MOVs written as bytes use the Rust assembler's encoding.
.code

larp_replay_thunk PROC FRAME
    mov rax, gs:[58h]
    add rax, [larp_replay_tls_slot]
    mov rax, [rax]
    add rax, [larp_replay_flag_at]
    cmp byte ptr [rax], 0
    je again
    jmp qword ptr [r11]
again:
    push rbp
    .pushreg rbp
    db 48h, 89h, 0E5h ; mov rbp, rsp
    .setframe rbp, 0
    push rbx
    .pushreg rbx
    push rsi
    .pushreg rsi
    push rdi
    .pushreg rdi
    push r12
    .pushreg r12
    sub rsp, 100h
    .allocstack 100h
    .endprolog
    mov [rsp + 80h], rcx
    mov [rsp + 88h], rdx
    mov [rsp + 90h], r8
    mov [rsp + 98h], r9
    mov [rsp + 0A0h], r10
    movaps xmmword ptr [rsp + 0B0h], xmm0
    movaps xmmword ptr [rsp + 0C0h], xmm1
    movaps xmmword ptr [rsp + 0D0h], xmm2
    movaps xmmword ptr [rsp + 0E0h], xmm3
    db 4Ch, 89h, 0DBh ; mov rbx, r11
    db 48h, 89h, 0D9h ; mov rcx, rbx
    call larp_replay_begin
    db 41h, 89h, 0C4h ; mov r12d, eax
added:
    test r12d, r12d
    jz last
    db 48h, 89h, 0D9h ; mov rcx, rbx
    db 44h, 89h, 0E2h ; mov edx, r12d
    call larp_replay_pass
    RUN
    dec r12d
    jmp added
last:
    db 48h, 89h, 0D9h ; mov rcx, rbx
    call larp_replay_restore
    RUN
    mov [rsp + 0A8h], rax
    movaps xmmword ptr [rsp + 0F0h], xmm0
    db 48h, 89h, 0D9h ; mov rcx, rbx
    call larp_replay_end
    mov rax, [rsp + 0A8h]
    movaps xmm0, xmmword ptr [rsp + 0F0h]
    add rsp, 100h
    pop r12
    pop rdi
    pop rsi
    pop rbx
    pop rbp
    ret
larp_replay_thunk ENDP

END
