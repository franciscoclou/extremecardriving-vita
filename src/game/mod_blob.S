/* mod/ecds_mod.dll, built by scripts/build_mod.sh */
    .section .rodata
    .balign 16
    .global ecd_mod_dll, ecd_mod_dll_end
ecd_mod_dll:
    .incbin "mod/ecds_mod.dll"
ecd_mod_dll_end:
    .byte 0
