/* Tell gcc we want 16-bit code */
asm(".code16gcc");

        # Clear BSS area
        xor     %eax, %eax
        mov     $__bss_start__, %di
1:      mov     %eax, (%di)
        add     $4, %di
        cmp     $__bss_end__, %di
        jb      1b

print_loc:
        pushal
        mov     dap_lba, %edx
        call    print_hex

        mov     $0x7, %bx
        mov     $0xe, %ah
        mov     $0x2c, %al
        int     $0x10

        movzwl  dap_sec, %edx
        call    print_hex

        mov     $0x2c, %al
        int     $0x10

        mov     %edi, %edx
        call    print_hex

        mov     $0x2c, %al
        int     $0x10

        movzwl  sectors, %edx
        call    print_hex

        mov     $0x0d, %al
        int     $0x10
        mov     $0x0a, %al
        int     $0x10

        popal
        ret

# %edx = Value.
print_hex:
        pushal
        mov     $0x7, %bx
        mov     $0xe, %ah
        mov     $0x8, %cl
        mov     %edx, %edi
1:      shr     $28, %edx
        mov     %dl, %al
        and     $0xf, %al
        add     $0x30, %al
        cmp     $0x3a, %al
        jb      2f
        add     $7, %al
2:      int     $0x10
        shl     $4, %edi
        mov     %edi, %edx
        dec     %cl
        jnz     1b
        popal
        ret

