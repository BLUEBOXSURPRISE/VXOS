# The first instructions of every VXOS program. The kernel leaves argc,
# argv, envp and the aux vector on the stack, exactly like Linux does.
    .text
    .globl _start
_start:
    xor %rbp, %rbp          # the outermost frame
    mov %rsp, %rdi          # -> argc, argv...
    and $-16, %rsp
    call __vx_start
    hlt                     # never reached: __vx_start exits
