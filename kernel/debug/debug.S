.intel_syntax noprefix
.text
.code64

.global _ZN4Muon6Kernel10BreakpointEv
_ZN4Muon6Kernel10BreakpointEv:
.cfi_startproc
    int 3
    ret
.cfi_endproc
