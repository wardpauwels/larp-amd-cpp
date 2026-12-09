; The thunk of after.cpp. No unwind data: like the Rust global_asm block, it is
; read by a stack walk as a leaf.

EXTERN larp_after_enter:PROC
EXTERN larp_after_leave:PROC

; Register-to-register MOVs written as bytes use the Rust assembler's encoding.
.code

larp_after_thunk PROC
    push rcx
    push rdx
    push r8
    push r9
    sub rsp, 68h
    movups xmmword ptr [rsp + 20h], xmm0
    movups xmmword ptr [rsp + 30h], xmm1
    movups xmmword ptr [rsp + 40h], xmm2
    movups xmmword ptr [rsp + 50h], xmm3
    mov [rsp + 60h], r10
    db 49h, 89h, 0C8h ; mov r8, rcx
    mov rdx, [rsp + 88h]
    db 4Ch, 89h, 0D9h ; mov rcx, r11
    call larp_after_enter
    movups xmm0, xmmword ptr [rsp + 20h]
    movups xmm1, xmmword ptr [rsp + 30h]
    movups xmm2, xmmword ptr [rsp + 40h]
    movups xmm3, xmmword ptr [rsp + 50h]
    mov r10, [rsp + 60h]
    add rsp, 68h
    pop r9
    pop r8
    pop rdx
    pop rcx
    lea r11, resume
    mov [rsp], r11
    jmp rax
resume:
    sub rsp, 40h
    mov [rsp + 20h], rax
    movups xmmword ptr [rsp + 28h], xmm0
    call larp_after_leave
    db 49h, 89h, 0C3h ; mov r11, rax
    mov rax, [rsp + 20h]
    movups xmm0, xmmword ptr [rsp + 28h]
    add rsp, 40h
    jmp r11
larp_after_thunk ENDP

END
