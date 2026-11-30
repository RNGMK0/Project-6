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
    mov qword ptr [rsp+00h], rax
    mov qword ptr [rsp+08h], rcx
    mov qword ptr [rsp+10h], rdx
    mov qword ptr [rsp+18h], r8
    mov qword ptr [rsp+20h], r9
    mov qword ptr [rsp+28h], r10
    mov qword ptr [rsp+30h], r11
    mov qword ptr [rsp+38h], rsi
    mov qword ptr [rsp+40h], rdi
    pushfq
    pop rax
    mov qword ptr [rsp+48h], rax
endm

P6_RESTORE macro
    mov rax, qword ptr [rsp+48h]
    push rax
    popfq
    mov rax, qword ptr [rsp+00h]
    mov rcx, qword ptr [rsp+08h]
    mov rdx, qword ptr [rsp+10h]
    mov r8,  qword ptr [rsp+18h]
    mov r9,  qword ptr [rsp+20h]
    mov r10, qword ptr [rsp+28h]
    mov r11, qword ptr [rsp+30h]
    mov rsi, qword ptr [rsp+38h]
    mov rdi, qword ptr [rsp+40h]
endm

; void p6_hook_create_stub()
p6_hook_create_stub proc
    sub rsp, 80h
    P6_SAVE
    lea rcx, [rsp]
    call p6_hook_create_pre
    P6_RESTORE
    add rsp, 80h

    call qword ptr [p6_hook_create_target]

    sub rsp, 80h
    P6_SAVE
    lea rcx, [rsp]
    call p6_hook_create_post
    P6_RESTORE
    add rsp, 80h
    jmp qword ptr [p6_hook_create_resume]
p6_hook_create_stub endp

; void p6_hook_release_stub_N()
P6_RELEASE_STUB macro name, site, resume
name proc
    sub rsp, 80h
    P6_SAVE
    lea rcx, [rsp]
    mov edx, site
    call p6_hook_release_pre
    P6_RESTORE
    add rsp, 80h

    call qword ptr [p6_hook_release_target]

    sub rsp, 80h
    P6_SAVE
    lea rcx, [rsp]
    call p6_hook_release_post
    P6_RESTORE
    add rsp, 80h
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
    sub rsp, 80h
    P6_SAVE
    lea rcx, [rsp]
    call p6_hook_root_pre
    P6_RESTORE
    add rsp, 80h

    call qword ptr [rax+160h]

    sub rsp, 80h
    P6_SAVE
    lea rcx, [rsp]
    call p6_hook_root_post
    P6_RESTORE
    add rsp, 80h
    jmp qword ptr [p6_hook_root_resume]
p6_hook_root_stub endp

end
