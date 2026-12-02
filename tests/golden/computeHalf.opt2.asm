; @FORMAT | ICC_OPT2_ASM | v1.0
; @SOURCE | computeHalf.citu
; @TOTAL_RECORDS | 12
; @MEM_FUNC | computeHalf | 4
; @MEM_SYM | 0 | base | computeHalf | 4 | +8
; @MEM_SYM | 1 | res | computeHalf | 4 | -4
section .text                  ; @DIR | 0 | SECTION | .text | code section
global computeHalf             ; @DIR | 1 | GLOBAL | computeHalf | export symbol
computeHalf:                   ; @LBL | 2 | computeHalf | FUNC_ENTRY | computeHalf | 1 | entry label
push ebp                       ; @INS | 3 | push | ebp | @NONE | @NONE | 1 | save ebp
mov ebp, esp                   ; @INS | 4 | mov | ebp | esp | @NONE | 1 | set frame pointer
sub esp, 4                     ; @INS | 5 | sub | esp | 4 | @NONE | 1 | allocate res
mov eax, dword [ebp + 8]       ; @INS | 6 | mov | eax | dword [ebp + 8] | uint32 | 9 | load base
shr eax, 1                     ; @INS | 7 | shr | eax | 1 | uint32 | 9 | unsigned divide by 2 via shift
mov dword [ebp - 4], eax       ; @INS | 8 | mov | dword [ebp - 4] | eax | uint32 | 7 | store into res; eax already holds the return value
mov esp, ebp                   ; @INS | 9 | mov | esp | ebp | @NONE | 12 | restore esp
pop ebp                        ; @INS | 10 | pop | ebp | @NONE | @NONE | 12 | restore ebp
ret                            ; @INS | 11 | ret | @NONE | @NONE | uint32 | 12 | return to caller
; @END_FILE
