; Cooperative Windows host detours for the pinned game_scarlett_master.exe.
; Each stub preserves the full integer context around its C callback, executes
; the original bytes, and resumes at the verified instruction boundary.

option casemap:none

extern p6_hook_create_pre:proc
extern p6_hook_create_post:proc
extern p6_hook_release_pre:proc
extern p6_hook_release_post:proc
extern p6_hook_root_pre:proc
extern p6_hook_root_post:proc

public p6_hook_create_target
public p6_hook_release_target
public p6_hook_create_resume
public p6_hook_release_resume_0
public p6_hook_release_resume_1
public p6_hook_release_resume_2
public p6_hook_release_resume_3
public p6_hook_root_resume
public p6_hook_create_stub
public p6_hook_release_stub_0
public p6_hook_release_stub_1
public p6_hook_release_stub_2
public p6_hook_release_stub_3
public p6_hook_root_stub

.data
p6_hook_create_target   dq 0
p6_hook_release_target  dq 0
p6_hook_create_resume   dq 0
p6_hook_release_resume_0 dq 0
p6_hook_release_resume_1 dq 0
p6_hook_release_resume_2 dq 0
p6_hook_release_resume_3 dq 0
p6_hook_root_resume     dq 0

.code

P6_SAVE macro
    movdqu xmmword ptr [rsp+70h], xmm0
    movdqu xmmword ptr [rsp+80h], xmm1
    movdqu xmmword ptr [rsp+90h], xmm2
    movdqu xmmword ptr [rsp+0A0h], xmm3
    movdqu xmmword ptr [rsp+0B0h], xmm4
    movdqu xmmword ptr [rsp+0C0h], xmm5
    mov qword ptr [rsp+20h], rax
    mov qword ptr [rsp+28h], rcx
    mov qword ptr [rsp+30h], rdx
    mov qword ptr [rsp+38h], r8
    mov qword ptr [rsp+40h], r9
    mov qword ptr [rsp+48h], r10
    mov qword ptr [rsp+50h], r11
    mov qword ptr [rsp+58h], rsi
    mov qword ptr [rsp+60h], rdi
    pushfq
    pop rax
    mov qword ptr [rsp+68h], rax
endm

P6_RESTORE macro
    movdqu xmm0, xmmword ptr [rsp+70h]
    movdqu xmm1, xmmword ptr [rsp+80h]
    movdqu xmm2, xmmword ptr [rsp+90h]
    movdqu xmm3, xmmword ptr [rsp+0A0h]
    movdqu xmm4, xmmword ptr [rsp+0B0h]
    movdqu xmm5, xmmword ptr [rsp+0C0h]
    mov rax, qword ptr [rsp+68h]
    push rax
    popfq
    mov rax, qword ptr [rsp+20h]
    mov rcx, qword ptr [rsp+28h]
    mov rdx, qword ptr [rsp+30h]
    mov r8,  qword ptr [rsp+38h]
    mov r9,  qword ptr [rsp+40h]
    mov r10, qword ptr [rsp+48h]
    mov r11, qword ptr [rsp+50h]
    mov rsi, qword ptr [rsp+58h]
    mov rdi, qword ptr [rsp+60h]
endm

; void p6_hook_create_stub()
p6_hook_create_stub proc
    lea rsp, [rsp-0D0h]
    P6_SAVE
    lea rcx, [rsp+20h]
    call p6_hook_create_pre
    P6_RESTORE
    lea rsp, [rsp+0D0h]

    call qword ptr [p6_hook_create_target]

    lea rsp, [rsp-0D0h]
    P6_SAVE
    lea rcx, [rsp+20h]
    call p6_hook_create_post
    P6_RESTORE
    lea rsp, [rsp+0D0h]
    jmp qword ptr [p6_hook_create_resume]
p6_hook_create_stub endp

; void p6_hook_release_stub_N()
P6_RELEASE_STUB macro name, site, resume
name proc
    lea rsp, [rsp-0D0h]
    P6_SAVE
    lea rcx, [rsp+20h]
    mov edx, site
    call p6_hook_release_pre
    P6_RESTORE
    lea rsp, [rsp+0D0h]

    call qword ptr [p6_hook_release_target]

    lea rsp, [rsp-0D0h]
    P6_SAVE
    lea rcx, [rsp+20h]
    call p6_hook_release_post
    P6_RESTORE
    lea rsp, [rsp+0D0h]
    jmp qword ptr [resume]
name endp
endm

P6_RELEASE_STUB p6_hook_release_stub_0, 0, p6_hook_release_resume_0
P6_RELEASE_STUB p6_hook_release_stub_1, 1, p6_hook_release_resume_1
P6_RELEASE_STUB p6_hook_release_stub_2, 2, p6_hook_release_resume_2
P6_RELEASE_STUB p6_hook_release_stub_3, 3, p6_hook_release_resume_3

; void p6_hook_root_stub()
; Original 6 bytes: call qword ptr [rax+160h]
p6_hook_root_stub proc
    lea rsp, [rsp-0D0h]
    P6_SAVE
    lea rcx, [rsp+20h]
    call p6_hook_root_pre
    P6_RESTORE
    lea rsp, [rsp+0D0h]

    call qword ptr [rax+160h]

    lea rsp, [rsp-0D0h]
    P6_SAVE
    lea rcx, [rsp+20h]
    call p6_hook_root_post
    P6_RESTORE
    lea rsp, [rsp+0D0h]
    jmp qword ptr [p6_hook_root_resume]
p6_hook_root_stub endp

end
