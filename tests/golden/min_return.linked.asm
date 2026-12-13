; @FORMAT | ICC_LINKED_ASM | v1.0
; @SOURCE | min_return.citu
; @TOTAL_RECORDS | 15
; @MEM_FUNC | main | 0
section .text                  ; @DIR | 0 | SECTION | .text | merged code section
extern _ExitProcess@4          ; @DIR | 1 | EXTERN | _ExitProcess@4 | Win32 kernel32 process exit API
global _start                  ; @DIR | 2 | GLOBAL | _start | PE32 entry point symbol
global main                    ; @DIR | 3 | GLOBAL | main | Citu main function
main:                          ; @LBL | 4 | main | FUNC_ENTRY | main | 1 | main entry point
push ebp                       ; @INS | 5 | push | ebp | @NONE | @NONE | 1 | save ebp
mov ebp, esp                   ; @INS | 6 | mov | ebp | esp | @NONE | 1 | set frame pointer
xor eax, eax                   ; @INS | 7 | xor | eax | eax | int32 | 5 | zero eax via xor (return literal 0)
mov esp, ebp                   ; @INS | 8 | mov | esp | ebp | @NONE | 5 | restore esp
pop ebp                        ; @INS | 9 | pop | ebp | @NONE | @NONE | 5 | restore ebp
ret                            ; @INS | 10 | ret | @NONE | @NONE | int32 | 5 | return to _start
_start:                        ; @LBL | 11 | _start | FUNC_ENTRY | _start | -1 | Windows PE32 entry point
call main                      ; @INS | 12 | call | main | @NONE | int32 | -1 | invoke Citu main
push eax                       ; @INS | 13 | push | eax | @NONE | int32 | -1 | pass eax as uExitCode
call _ExitProcess@4            ; @INS | 14 | call | _ExitProcess@4 | @NONE | khali | -1 | terminate the Win32 process
; @END_FILE
