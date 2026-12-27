; cop_row.s - hands the rows to the copper (see cop_player.h)
;
; The copper's thread for channel 1 signals when it begins a row: signal 0 for row buffer 0, 1 for buffer 1. The
; IRQ fills the other buffer with the row after it. It has the time of a whole row for that.
;
; Most rows take only cop_row_send's few instructions. For those that change the song's position or the tempo,
; and for a pattern's last row, it calls cop_row_done() in C.

        .export _cop_irq_install, _cop_irq_remove, _cop_row_send
        .export _cop_buffer, _cop_row_ptr, _cop_portb, _cop_row, _cop_order, _cop_speed
        .export _cop_held, _cop_holds, _cop_tempo, _cop_ctick
        .export _cop_now_row, _cop_now_order
        .export _cop_effects, _cop_effect, _cop_param, _cop_channel
        .import _cop_row_done
        .importzp c_sp

VIMIRQ      = $0216
COLBK       = $D01A
PORTB       = $D301
NMIEN       = $D40E

RAMADDRL    = $D284
RAMADDRH    = $D285
RAMDATAINC  = $D287
SAM_IRQACT  = $D292
CSIG        = $D29A
CTICKL      = $D29B
CTICKH      = $D29C

ROWS        = $0200             ; modplay.cop: two row buffers of FRAME bytes
FRAME       = 18
LAST_ROW    = 63
BUSY_COLOR  = $68               ; the background while this runs

ZP_SAVE_LEN = 26                ; cc65's zero page, which begins with c_sp
CSTACK_SIZE = 64

        .zeropage
row_ptr:        .res 2
_cop_row_ptr    = row_ptr

        .segment "LOWBSS"       ; below the RAM banks at $4000. Not cleared at the start
_cop_buffer:    .res 1
_cop_portb:     .res 1
_cop_row:       .res 1
_cop_order:     .res 1
_cop_speed:     .res 1
sent_row:       .res 1
sent_order:     .res 1
_cop_now_row:   .res 1
_cop_now_order: .res 1
_cop_held:      .res 1
_cop_holds:     .res 1
_cop_tempo:     .res 1
_cop_ctick:     .res 2
_cop_effects:   .res 1
_cop_effect:    .res 4
_cop_param:     .res 4
_cop_channel:   .res 4
old_irq:        .res 2
old_portb:      .res 1
zp_save:        .res ZP_SAVE_LEN
cstack:         .res CSTACK_SIZE

        .code
.proc   _cop_irq_install
        php
        sei
        lda     VIMIRQ
        sta     old_irq
        lda     VIMIRQ+1
        sta     old_irq+1
        lda     #<irq
        sta     VIMIRQ
        lda     #>irq
        sta     VIMIRQ+1
        plp
        rts
.endproc

.proc   _cop_irq_remove
        php
        sei
        lda     old_irq
        sta     VIMIRQ
        lda     old_irq+1
        sta     VIMIRQ+1
        plp
        rts
.endproc

.proc   irq
        pha
        lda     SAM_IRQACT
        and     #$10            ; the copper's signals
        bne     ours
        pla
        jmp     (old_irq)
ours:   lda     #BUSY_COLOR
        sta     COLBK
        cld
        txa
        pha
        tya
        pha

        lda     CSIG
        sta     CSIG            ; this ends the IRQ
        and     #3
        cmp     #3
        beq     behind
        and     #1              ; buffer 0 is in use: fill 1
        bpl     fill            ; always
behind: lda     _cop_buffer     ; both: IRQs were off for a whole row. The next signal puts it right
        eor     #1
fill:   sta     _cop_buffer

        lda     sent_row        ; the row that has just begun, for the screen
        sta     _cop_now_row
        lda     sent_order
        sta     _cop_now_order
        lda     _cop_tempo      ; it has a new tempo
        beq     same
        lda     #0
        sta     _cop_tempo
        lda     _cop_ctick
        sta     CTICKL
        lda     _cop_ctick+1
        sta     CTICKH          ; the next tick comes one new period from now
same:   jsr     _cop_row_send

        lda     #0
        sta     COLBK
        pla
        tay
        pla
        tax
        pla
        rti                     ; if there is another IRQ, it comes at once
.endproc

.segment        "LOWCODE"       ; below $4000, too

.proc   _cop_row_send
        lda     #<ROWS
        ldx     _cop_buffer
        beq     first
        lda     #<ROWS + FRAME
first:  sta     RAMADDRL
        lda     #>ROWS
        sta     RAMADDRH
        lda     _cop_row
        sta     sent_row
        lda     _cop_order
        sta     sent_order
        ldx     #0
        stx     _cop_effects
        stx     _cop_held

        lda     _cop_portb
        and     #$11
        cmp     #$11
        beq     main_ram
        lda     #0              ; the OS or the VBI's code may be out of sight
        sta     NMIEN
        lda     PORTB
        sta     old_portb
        lda     _cop_portb
        sta     PORTB
        jsr     copy
        lda     old_portb
        sta     PORTB
        lda     #$40
        sta     NMIEN
        bne     copied          ; always
main_ram:
        jsr     copy
copied:
        lda     _cop_effects
        ora     _cop_holds
        bne     special
        lda     _cop_row
        cmp     #LAST_ROW
        beq     special
        inc     _cop_row
        clc
        lda     row_ptr
        adc     #16
        sta     row_ptr
        bcc     header
        inc     row_ptr+1
header: lda     _cop_speed
        sta     RAMDATAINC
        lda     _cop_held
        sta     RAMDATAINC
        rts

; cop_row_done() in C, with its zero page saved and a stack of its own
special:
        ldx     #ZP_SAVE_LEN-1
save:   lda     c_sp,x
        sta     zp_save,x
        dex
        bpl     save
        lda     #<(cstack + CSTACK_SIZE)
        sta     c_sp
        lda     #>(cstack + CSTACK_SIZE)
        sta     c_sp+1
        jsr     _cop_row_done
        ldx     #ZP_SAVE_LEN-1
restore:
        lda     zp_save,x
        sta     c_sp,x
        dex
        bpl     restore
        bmi     header          ; always

; The 16 bytes as they are. Notes the effects that are the 6502's work: B, D, F, E6 and EE.
copy:   ldy     #0
channel:
        lda     (row_ptr),y
        sta     RAMDATAINC
        iny
        lda     (row_ptr),y
        sta     RAMDATAINC
        iny
        lda     (row_ptr),y
        sta     RAMDATAINC
        iny
        and     #$0F
        cmp     #$0B
        bcs     maybe
        lda     (row_ptr),y
        sta     RAMDATAINC
        iny
        cpy     #16
        bne     channel
        rts

maybe:  tax
        lda     (row_ptr),y
        sta     RAMDATAINC
        cpx     #$0C
        beq     next
        cpx     #$0E
        bne     note
        and     #$F0
        cmp     #$60
        beq     note
        cmp     #$E0
        bne     next
note:   txa
        ldx     _cop_effects
        sta     _cop_effect,x
        lda     (row_ptr),y
        sta     _cop_param,x
        tya
        lsr     a
        lsr     a
        sta     _cop_channel,x
        inc     _cop_effects
next:   iny
        cpy     #16
        bne     channel
        rts
.endproc
