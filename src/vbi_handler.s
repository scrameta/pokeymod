; vbi_handler.s - Deferred VBI and IRQ hooks for PokeyMAX MOD player
;
; KEY ISSUES FIXED vs previous version:
;
; 1. cc65 C functions use zero page temporaries $05-$0C (ptr1/ptr2/tmp1 etc.)
;    The deferred VBI must save/restore these, or C code called from the
;    VBI will corrupt the main program's zero page state.
;
; 2. The IRQ handler chains correctly via JMP (indirect) but needs the
;    vector stored in a proper zero-page-indirect-safe location.
;
; 3. Register saves: the Atari OS deferred VBI saves A/X/Y before calling
;    us, but we still save them ourselves since we call C (which clobbers
;    everything) and then jump to XITVBV which expects clean state.

        .export _vbi_install
        .export _vbi_remove
        .export _vbi_timer_enabled
        .import _mod_vbi_tick
        .import _mod_timer_tick
        .import _pokeymax_loop_irq_fast
        .importzp c_sp

; OS equates
VVBLKD      = $0224     ; deferred VBI vector (lo/hi)
VIMIRQ      = $0216     ; IRQ vector (lo/hi)
SETVBV      = $E45C     ; OS: set VBI vector. A=type(6=deferred), X=lo, Y=hi
XITVBV      = $E462     ; OS: exit deferred VBI

SAM_IRQACT  = $D292     ; PokeyMAX sample end IRQ active/clear
COLBK       = $D01A     ; GTIA background color

AUDF1       = $D200
AUDF2       = $D202
AUDCTL      = $D208
STIMER      = $D209
IRQST       = $D20E     ; POKEY IRQ status, active low
IRQEN_POKEY = $D20E
POKMSK      = $0010

TIMER2_BIT  = $02
AUDCTL_TIMER_BITS = $50 ; channel 1+2 as 16-bit timer, 1.79MHz clock

BUSY_COLOR_VBI = $38    ; red green pulse while VBI music tick runs
BUSY_COLOR_IRQ = $68    ; blue pulse while sample IRQ loop handler runs
BUSY_COLOR_TIM = $48    ; purple pulse while timer music tick runs

; cc65's zero page is 26 bytes ($1A): c_sp, sreg, regsave, ptr1-4, tmp1-4, regbank.
; It comes after the program's own zero page variables, so its start isn't always $82.
; Save/restore all of these when calling C from ISR.
ZP_SAVE_START = c_sp
ZP_SAVE_LEN   = 26

;--------------------------------------------------------------
; Saved vectors
;--------------------------------------------------------------
.bss
old_vbi:    .res 2      ; lo, hi — must be contiguous for JMP indirect
old_irq:    .res 2      ; lo, hi — must be contiguous for JMP indirect
zp_save_vbi:  .res ZP_SAVE_LEN   ; VBI zero page save area
saved_sp:     .res 2
_vbi_timer_enabled: .res 1
old_audctl:  .res 1
old_pokmsk:  .res 1

; Dedicated C stack while running the deferred VBI C tick.
; This prevents re-entrant use of the foreground's cc65 software stack,
; which otherwise causes memory corruption when NMI interrupts C code.
VBI_CSTACK_SIZE = 96
vbi_cstack:    .res VBI_CSTACK_SIZE

.code

;--------------------------------------------------------------
; vbi_install()
;--------------------------------------------------------------
.proc _vbi_install
        ; Save current deferred VBI vector
        lda VVBLKD
        sta old_vbi
        lda VVBLKD+1
        sta old_vbi+1

        ; Save current IRQ vector
        lda VIMIRQ
        sta old_irq
        lda VIMIRQ+1
        sta old_irq+1

        lda _vbi_timer_enabled
        bne @skip_vbi_install

        ; Install deferred VBI via OS SETVBV (A=7, X=hi, Y=lo)
        ldy #<our_vbi          ; Y = low byte
        ldx #>our_vbi          ; X = high byte
        lda #7                 ; deferred VBI (VVBLKD)
        jsr SETVBV
@skip_vbi_install:

        ; Install IRQ handler
        sei
        lda #<our_irq
        sta VIMIRQ
        lda #>our_irq
        sta VIMIRQ+1

        lda _vbi_timer_enabled
        beq @no_timer_start
        lda AUDCTL
        sta old_audctl
        ora #AUDCTL_TIMER_BITS
        sta AUDCTL
        lda POKMSK
        sta old_pokmsk
        ora #TIMER2_BIT
        sta POKMSK
        sta IRQEN_POKEY
        lda #0
        sta STIMER
@no_timer_start:
        cli

        rts
.endproc

;--------------------------------------------------------------
; vbi_remove()
;--------------------------------------------------------------
.proc _vbi_remove
        lda _vbi_timer_enabled
        bne @skip_vbi_restore

        ; Restore deferred VBI
        ldy old_vbi         ; Y = low byte
        ldx old_vbi+1         ; X = high byte
        lda #7                 ; deferred VBI
        jsr SETVBV
@skip_vbi_restore:

        ; Restore IRQ
        sei
        lda old_irq
        sta VIMIRQ
        lda old_irq+1
        sta VIMIRQ+1

        lda _vbi_timer_enabled
        beq @no_timer_stop
        lda old_pokmsk
        sta POKMSK
        sta IRQEN_POKEY
        lda old_audctl
        sta AUDCTL
@no_timer_stop:
        cli

        rts
.endproc

;--------------------------------------------------------------
; our_vbi - deferred VBI routine
;
; The OS has already saved A/X/Y before calling us.
; We save/restore cc65 zero page temporaries so that
; calling C from the VBI doesn't corrupt the main program.
;--------------------------------------------------------------
.proc our_vbi
        ; Mark CPU busy in visible way: pulse background color while tick runs.
        lda #BUSY_COLOR_VBI
        sta COLBK

        ; Save registers
        pha
        txa
        pha
        tya
        pha

        ; Save cc65 zero page temporaries
        ldx #ZP_SAVE_LEN-1
@save:  lda ZP_SAVE_START,x
        sta zp_save_vbi,x
        dex
        bpl @save

        ; Prevent IRQ re-entering cc65 while deferred VBI is inside C.
        ; Atari VBI is NMI, so IRQs can otherwise interrupt this routine.
        ; cc65 runtime/C stack is not reentrant.
        sei

        ; Switch cc65 software stack to a private VBI stack before calling C.
        ; Even though we restore zero-page state, sharing the same software
        ; stack with interrupted foreground C code can overwrite active frames.
        lda c_sp
        sta saved_sp
        lda c_sp+1
        sta saved_sp+1
        lda #<(vbi_cstack + VBI_CSTACK_SIZE)
        sta c_sp
        lda #>(vbi_cstack + VBI_CSTACK_SIZE)
        sta c_sp+1

        ; Call C tick function
        jsr _mod_vbi_tick

        ; Restore foreground cc65 software stack.
        lda saved_sp
        sta c_sp
        lda saved_sp+1
        sta c_sp+1

        lda #0
        sta COLBK

        ; Restore cc65 zero page temporaries
        ldx #ZP_SAVE_LEN-1
@rest:  lda zp_save_vbi,x
        sta ZP_SAVE_START,x
        dex
        bpl @rest

        cli

        ; Restore registers
        pla
        tay
        pla
        tax
        pla

        jmp XITVBV
.endproc

;--------------------------------------------------------------
; our_irq - IRQ handler
;
; Check if PokeyMAX sample-end IRQ fired. If so, call the
; loop handler. Then chain to original IRQ handler.
;
; We check IRQACT *first* before saving registers to be fast
; on the common case (not our IRQ).
;--------------------------------------------------------------
.proc our_irq
        ; Quick check: is this a PokeyMAX sample IRQ?
        pha                     ; save A first (needed for RTI path)
        lda SAM_IRQACT
        bne @sample_irq

@check_timer:
        lda _vbi_timer_enabled
        beq @chain
        lda IRQST               ; active-low POKEY IRQ status
        and #TIMER2_BIT
        bne @chain              ; bit set means no timer-2 IRQ
        jmp @timer_irq

@sample_irq:
        ; Mark CPU busy while loop IRQ work is executing.
        lda #BUSY_COLOR_IRQ
        sta COLBK

        ; It's ours - save remaining regs only (fast asm path does not call C)
        txa
        pha
        tya
        pha

        jsr _pokeymax_loop_irq_fast

        lda #0
        sta COLBK

        ; loop handler clears IRQACT internally

        pla
        tay
        pla
        tax
        jmp @check_timer

@timer_irq:
        lda #BUSY_COLOR_TIM
        sta COLBK

        txa
        pha
        tya
        pha

        ; Save cc65 zero page temporaries before calling C from IRQ.
        ldx #ZP_SAVE_LEN-1
@tsave: lda ZP_SAVE_START,x
        sta zp_save_vbi,x
        dex
        bpl @tsave

        ; Switch to private interrupt C stack. IRQs are already disabled.
        lda c_sp
        sta saved_sp
        lda c_sp+1
        sta saved_sp+1
        lda #<(vbi_cstack + VBI_CSTACK_SIZE)
        sta c_sp
        lda #>(vbi_cstack + VBI_CSTACK_SIZE)
        sta c_sp+1

        jsr _mod_timer_tick

        lda saved_sp
        sta c_sp
        lda saved_sp+1
        sta c_sp+1

        ldx #ZP_SAVE_LEN-1
@trest: lda zp_save_vbi,x
        sta ZP_SAVE_START,x
        dex
        bpl @trest

        lda #0
        sta COLBK

        pla
        tay
        pla
        tax

@chain:
        pla                     ; restore A saved at entry
        jmp (old_irq)        ; chain to previous handler
.endproc
