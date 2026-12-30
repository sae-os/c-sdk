/* Every shared object has its own handle. libc finds the destructors of the
 * object with it. The value tells libc that finalize below runs them, so
 * that the object can be unloaded. */
.section .data.__dso_handle,"aw",@progbits
.globl __dso_handle
.hidden __dso_handle
.type __dso_handle,@object
.p2align 3
__dso_handle:
    .quad 1
.size __dso_handle, .-__dso_handle

.text
.type finalize,@function
finalize:
    .cfi_startproc
    movq __cxa_finalize@GOTPCREL(%rip), %rax
    testq %rax, %rax
    jz 1f
    leaq __dso_handle(%rip), %rdi
    jmp *%rax
1:  ret
    .cfi_endproc
.size finalize, .-finalize
/* An old libc does not have it, but also never unloads such an object. */
.weak __cxa_finalize

/* These run last to first, so this comes after those of the object. */
.section .fini_array,"aw",@fini_array
.p2align 3
    .quad finalize
.section .note.GNU-stack,"",@progbits
