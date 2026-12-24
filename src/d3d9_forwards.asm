OPTION CASEMAP:NONE

EXTERN EnsureRealD3D9Loaded : PROC

EXTERN g_Real_ord_16 : QWORD
EXTERN g_Real_ord_17 : QWORD
EXTERN g_Real_ord_18 : QWORD
EXTERN g_Real_ord_19 : QWORD
EXTERN g_Real_ord_22 : QWORD
EXTERN g_Real_ord_23 : QWORD
EXTERN g_Real_Direct3DShaderValidatorCreate9 : QWORD
EXTERN g_Real_PSGPError : QWORD
EXTERN g_Real_PSGPSampleTexture : QWORD
EXTERN g_Real_D3DPERF_BeginEvent : QWORD
EXTERN g_Real_D3DPERF_EndEvent : QWORD
EXTERN g_Real_D3DPERF_GetStatus : QWORD
EXTERN g_Real_D3DPERF_QueryRepeatFrame : QWORD
EXTERN g_Real_D3DPERF_SetMarker : QWORD
EXTERN g_Real_D3DPERF_SetOptions : QWORD
EXTERN g_Real_D3DPERF_SetRegion : QWORD
EXTERN g_Real_DebugSetLevel : QWORD
EXTERN g_Real_DebugSetMute : QWORD
EXTERN g_Real_Direct3D9EnableMaximizedWindowedModeShim : QWORD

.CODE

; Saves volatile GP + XMM registers, invokes EnsureRealD3D9Loaded(), restores, and jumps to [r10]
EnsureAndJump MACRO ptrSym
    LOCAL ready
    mov rax, QWORD PTR [ptrSym]
    test rax, rax
    jnz ready
    push rcx
    push rdx
    push r8
    push r9
    sub rsp, 68h
    movdqu XMMWORD PTR [rsp+20h], xmm0
    movdqu XMMWORD PTR [rsp+30h], xmm1
    movdqu XMMWORD PTR [rsp+40h], xmm2
    movdqu XMMWORD PTR [rsp+50h], xmm3
    call EnsureRealD3D9Loaded
    movdqu xmm0, XMMWORD PTR [rsp+20h]
    movdqu xmm1, XMMWORD PTR [rsp+30h]
    movdqu xmm2, XMMWORD PTR [rsp+40h]
    movdqu xmm3, XMMWORD PTR [rsp+50h]
    add rsp, 68h
    pop r9
    pop r8
    pop rdx
    pop rcx
    mov rax, QWORD PTR [ptrSym]
    test rax, rax
    jnz ready
    xor eax, eax
    ret
ready:
    jmp rax
ENDM

DEFINE_FWD MACRO exportName, ptrSym
exportName PROC
    EnsureAndJump ptrSym
exportName ENDP
ENDM

DEFINE_FWD Proxy_ord_16, g_Real_ord_16
DEFINE_FWD Proxy_ord_17, g_Real_ord_17
DEFINE_FWD Proxy_ord_18, g_Real_ord_18
DEFINE_FWD Proxy_ord_19, g_Real_ord_19
DEFINE_FWD Proxy_ord_22, g_Real_ord_22
DEFINE_FWD Proxy_ord_23, g_Real_ord_23
DEFINE_FWD Proxy_Direct3DShaderValidatorCreate9, g_Real_Direct3DShaderValidatorCreate9
DEFINE_FWD Proxy_PSGPError, g_Real_PSGPError
DEFINE_FWD Proxy_PSGPSampleTexture, g_Real_PSGPSampleTexture
DEFINE_FWD Proxy_D3DPERF_BeginEvent, g_Real_D3DPERF_BeginEvent
DEFINE_FWD Proxy_D3DPERF_EndEvent, g_Real_D3DPERF_EndEvent
DEFINE_FWD Proxy_D3DPERF_GetStatus, g_Real_D3DPERF_GetStatus
DEFINE_FWD Proxy_D3DPERF_QueryRepeatFrame, g_Real_D3DPERF_QueryRepeatFrame
DEFINE_FWD Proxy_D3DPERF_SetMarker, g_Real_D3DPERF_SetMarker
DEFINE_FWD Proxy_D3DPERF_SetOptions, g_Real_D3DPERF_SetOptions
DEFINE_FWD Proxy_D3DPERF_SetRegion, g_Real_D3DPERF_SetRegion
DEFINE_FWD Proxy_DebugSetLevel, g_Real_DebugSetLevel
DEFINE_FWD Proxy_DebugSetMute, g_Real_DebugSetMute
DEFINE_FWD Proxy_Direct3D9EnableMaximizedWindowedModeShim, g_Real_Direct3D9EnableMaximizedWindowedModeShim

END
