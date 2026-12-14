# Unit-isolating kernels for the BC-250 core 3 diagnosis. SysV ABI.
        .intel_syntax noprefix
        .text

.macro SAVE
        push rbp
        push rbx
        push r12
        push r13
        push r14
        push r15
.endm
.macro RESTORE
        pop r15
        pop r14
        pop r13
        pop r12
        pop rbx
        pop rbp
.endm
# rdi = u64[14] image of: rax rbx rcx rdx rsi rdi rbp r8..r14 ; r15 = loop counter
.macro LOAD14
        push rdi
        mov r15, rsi
        mov rax, [rdi+0]
        mov rbx, [rdi+8]
        mov rcx, [rdi+16]
        mov rdx, [rdi+24]
        mov rsi, [rdi+32]
        mov rbp, [rdi+48]
        mov r8,  [rdi+56]
        mov r9,  [rdi+64]
        mov r10, [rdi+72]
        mov r11, [rdi+80]
        mov r12, [rdi+88]
        mov r13, [rdi+96]
        mov r14, [rdi+104]
        mov rdi, [rdi+40]
.endm
.macro STORE14
        mov r15, [rsp]
        mov [r15+0], rax
        mov [r15+8], rbx
        mov [r15+16], rcx
        mov [r15+24], rdx
        mov [r15+32], rsi
        mov [r15+40], rdi
        mov [r15+48], rbp
        mov [r15+56], r8
        mov [r15+64], r9
        mov [r15+72], r10
        mov [r15+80], r11
        mov [r15+88], r12
        mov [r15+96], r13
        mov [r15+104], r14
        pop rdi
.endm

# u64 k_spin(u64 n): dependent add + fused dec/jnz, nothing else
        .globl k_spin
        .balign 64
k_spin: xor eax, eax
        .balign 32
1:      lea rax, [rax+1]
        dec rdi
        jnz 1b
        ret

# void k_prfhold(u64 regs[14], u64 n)
# Values never change, but every pass reallocates all of them into new physical
# registers (14 regs x 13 = 182 allocations, the Zen 2 integer PRF has 180).
        .globl k_prfhold
        .balign 64
k_prfhold:
        SAVE
        LOAD14
        .balign 32
1:      .rept 13
        .irp r, rax,rbx,rcx,rdx,rsi,rdi,rbp,r8,r9,r10,r11,r12,r13,r14
        add \r, 0
        .endr
        .endr
        dec r15
        jnz 1b
        STORE14
        RESTORE
        ret

# void k_movelim(u64 regs[14], u64 n): 13-register rotation via mov (renamer
# move elimination). n must be a multiple of 13 for the identity to hold.
        .globl k_movelim
        .balign 64
k_movelim:
        SAVE
        LOAD14
        .balign 32
1:      mov r14, rax
        mov rax, rbx
        mov rbx, rcx
        mov rcx, rdx
        mov rdx, rsi
        mov rsi, rdi
        mov rdi, rbp
        mov rbp, r8
        mov r8, r9
        mov r9, r10
        mov r10, r11
        mov r11, r12
        mov r12, r13
        mov r13, r14
        dec r15
        jnz 1b
        STORE14
        RESTORE
        ret

# void k_alu(u64 regs[14], u64 n): carry chains, logic, rotates, cmov/setcc
        .globl k_alu
        .balign 64
k_alu:  SAVE
        LOAD14
        .balign 32
1:      add rax, rbx
        adc rcx, rdx
        sbb rsi, rdi
        xor rbp, r8
        rol r9, 13
        sub r10, r11
        ror r12, 7
        and r13, rax
        or  r14, rcx
        xor rbx, r14
        add rdx, r13
        not rdi
        neg r8
        xor r11, r9
        cmp rax, rcx
        cmovb rdx, rbx
        add r8, r12
        lea rsi, [rsi+rax*4+0x1234567]
        xor rdi, rsi
        add rbp, r10
        bswap rcx
        xor r13, rbp
        add r14, rdx
        dec r15
        jnz 1b
        STORE14
        RESTORE
        ret

# u64 k_agu(u64 *tbl, u64 mask, u64 n, u64 err[4])
# tbl[i] holds its own address. Each load is checked against an LEA of the same
# operand, through rbp-, rbx- and r13-based addressing with index and disp.
        .globl k_agu
        .balign 64
k_agu:  SAVE
        mov rbp, rdi
        mov rbx, rdi
        mov r13, rdi
        mov r12, rcx
        mov r14, rdx
        xor r15d, r15d
        xor ecx, ecx
        .balign 32
1:      lea r8,  [rbp+rcx*8+0x10]
        mov r9,  [rbp+rcx*8+0x10]
        lea r10, [rbx+rcx*8+0x180]
        mov r11, [rbx+rcx*8+0x180]
        cmp r8, r9
        jne 3f
        cmp r10, r11
        jne 4f
        lea r8,  [r13+rcx*8]
        mov r9,  [r13+rcx*8]
        cmp r8, r9
        jne 3f
        lea r10, [rbp+0x18]
        mov r11, [rbp+0x18]
        cmp r10, r11
        jne 4f
2:      imul rcx, rcx, 5
        add rcx, 0x2f
        and rcx, rsi
        dec r14
        jnz 1b
        mov rax, r15
        RESTORE
        ret
3:      inc r15
        mov [r12], r8
        mov [r12+8], r9
        mov [r12+16], rcx
        mov qword ptr [r12+24], 1
        jmp 2b
4:      inc r15
        mov [r12], r10
        mov [r12+8], r11
        mov [r12+16], rcx
        mov qword ptr [r12+24], 2
        jmp 2b

# u64 k_frame(u64 a, u64 b, u64 n): same frame shape as the code that faulted
# on core 3 (push rbp / mov rbp,rsp / sub rsp,16 / push [rbp+18] / push [rbp+10]).
        .globl k_frame
        .balign 64
k_frame:
        push rbx
        push r12
        push r13
        mov rbx, rdi
        mov r12, rsi
        mov r13, rdx
1:      push r12
        push rbx
        call k_frame_mid
        add rsp, 16
        add rbx, rax
        rol r12, 9
        xor r12, rdx
        dec r13
        jnz 1b
        lea rax, [rbx+r12]
        pop r13
        pop r12
        pop rbx
        ret
        .balign 16
k_frame_mid:
        push rbp
        mov rbp, rsp
        sub rsp, 0x10
        push qword ptr [rbp+0x18]
        .globl k_frame_fault
k_frame_fault:
        push qword ptr [rbp+0x10]
        call k_frame_leaf
        mov [rbp-0x10], rax
        mov [rbp-8], rdx
        mov rdx, [rbp-8]
        mov rax, [rbp-0x10]
        leave
        ret
        .balign 16
k_frame_leaf:
        mov rax, [rsp+8]
        mov rdx, [rsp+16]
        lea rax, [rax+rdx*2+0x55]
        xor rdx, rax
        ret

# u64 k_stfwd(u8 *buf, u64 seed, u64 n): store-to-load forwarding, all sizes
        .globl k_stfwd
        .balign 64
k_stfwd:
        mov rax, rsi
        xor ecx, ecx
1:      mov [rdi+rcx], rax
        mov r8, [rdi+rcx]
        mov [rdi+rcx+64], r8
        mov r9d, [rdi+rcx+64]
        movzx r10d, word ptr [rdi+rcx+70]
        movzx r11d, byte ptr [rdi+rcx+68]
        mov [rdi+rcx+133], r9d
        mov r9d, [rdi+rcx+133]
        add rax, r9
        rol rax, 11
        xor rax, r10
        add rax, r11
        add rcx, 24
        and ecx, 0x7f8
        dec rdx
        jnz 1b
        ret

# void k_vprfhold(u64 v[64], u64 n): 16 ymm values recycled through the FP PRF
        .globl k_vprfhold
        .balign 64
k_vprfhold:
        .irp i, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15
        vmovdqu ymm\i, [rdi+\i*32]
        .endr
        .balign 32
1:      .rept 11
        .irp i, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15
        vpermq ymm\i, ymm\i, 0xE4
        .endr
        .endr
        dec rsi
        jnz 1b
        .irp i, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15
        vmovdqu [rdi+\i*32], ymm\i
        .endr
        vzeroupper
        ret

# void k_sysc(u64 regs[14], u64 n): registers held across getppid()
        .globl k_sysc
        .balign 64
k_sysc: SAVE
        LOAD14
1:      mov eax, 110
        syscall
        dec r15
        jnz 1b
        STORE14
        RESTORE
        ret

        .section .note.GNU-stack,"",@progbits
