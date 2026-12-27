;
; ram_check.s - what RAM there is under the OS and in banks, and a checksum of each part (see ram_check.h)
;
; The code and its data are below $4000, as the banks replace $4000-$7FFF. NMIs and IRQs are off
; while something else than the normal memory is selected.
;
        .export _ram_scan, _ram_find, _ram_portb, _ram_sums, _ram_there
        .importzp ptr1, tmp1, tmp2

PORTB   = $D301
NMIEN   = $D40E
PARTS   = 17

        .segment "LOWBSS"
_ram_sums:      .res PARTS * 2
_ram_there:     .res PARTS
old_portb:      .res 1
saved:          .res PARTS
saved_main:     .res 1

        .segment "LOWCODE"

; 0: OS ROM off; then banks 0-15: PORTB bits 2, 3, 5 and 6
_ram_portb:
        .byte $72
        .byte $83, $87, $8B, $8F, $A3, $A7, $AB, $AF, $C3, $C7, $CB, $CF, $E3, $E7, $EB, $EF

; Between these two the caller's I flag is on the stack.
.macro  memory_begin
        php
        sei
        lda #0
        sta NMIEN
        lda PORTB
        sta old_portb
.endmacro

.macro  memory_end
        lda old_portb
        sta PORTB
        lda #$40
        sta NMIEN
        plp
.endmacro

; Every 32nd byte of each part, as a Fletcher checksum: tmp1 = sum of the bytes, tmp2 = sum of tmp1
.proc   _ram_scan
        memory_begin
        ldx #PARTS - 1
part:   lda _ram_portb,x
        sta PORTB
        ldy #0
        sty ptr1
        sty tmp1
        sty tmp2
        lda #$40
        cpx #0
        bne :+
        lda #$C0
:       sta ptr1+1
page:   ldy #0
byte:   clc
        lda (ptr1),y
        adc tmp1
        sta tmp1
        clc
        adc tmp2
        sta tmp2
        tya
        clc
        adc #32
        tay
        bne byte
        inc ptr1+1
        lda ptr1+1
        cmp #$80
        beq done
        cmp #$F8
        beq done
        cmp #$D0                        ; over the hardware registers
        bne page
        lda #$D8
        sta ptr1+1
        bne page
done:   txa
        asl a
        tay
        lda tmp1
        sta _ram_sums,y
        lda tmp2
        sta _ram_sums+1,y
        dex
        bpl part
        memory_end
        rts
.endproc

; Each bank gets its number, from the last to the first, and then the main RAM gets another. A bank that
; still has its number is there. Those that are the same RAM as a lower bank, or the main RAM, are not.
.proc   _ram_find
        memory_begin
        lda $4000
        sta saved_main
        ldx #PARTS - 1
mark:   lda _ram_portb,x
        sta PORTB
        lda $4000
        sta saved,x
        stx $4000
        dex
        bne mark
        lda old_portb
        sta PORTB
        lda #$FF
        sta $4000

        ldx #PARTS - 1
check:  ldy #0
        lda _ram_portb,x
        sta PORTB
        cpx $4000
        bne :+
        iny
:       tya
        sta _ram_there,x
        dex
        bne check

        ; back in the opposite order
        inx
back:   lda _ram_portb,x
        sta PORTB
        lda saved,x
        sta $4000
        inx
        cpx #PARTS
        bne back
        lda old_portb
        sta PORTB
        lda saved_main
        sta $4000

        ; the RAM under the OS. If the OS is off already, something else has replaced it there.
        ldy #0
        lda old_portb
        lsr a
        bcc os
        lda _ram_portb
        sta PORTB
        ldx $F700
        txa
        eor #$FF
        sta $F700
        cmp $F700
        bne :+
        iny
:       stx $F700
os:     sty _ram_there
        memory_end
        rts
.endproc
