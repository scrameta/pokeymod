;
; ram_to_bank.s - copy from PokeyMAX's sample RAM to any RAM of the Atari, also under the OS or in a bank
;
; void __fastcall__ ram_to_bank(uint8_t *dst, uint8_t n, uint8_t portb);
;
; n bytes (0 = 256) from the address in RAMADDR on, which moves along. portb = $FF is the normal memory.
; NMIs and IRQs are off meanwhile: 2 ms for 256 bytes. The code is below $4000, as the banks replace $4000-$7FFF.
; It needs a core whose RAMDATAINC steps for reads, too.
;
        .export _ram_to_bank
        .import popa, popax
        .importzp ptr1, tmp1, tmp2, tmp3

PORTB      = $D301
NMIEN      = $D40E
RAMDATAINC = $D287

        .segment "LOWCODE"

.proc   _ram_to_bank
        sta tmp1
        jsr popa
        sta tmp2
        jsr popax
        sta ptr1
        stx ptr1+1

        php
        sei
        ldy #0
        sty NMIEN
        lda PORTB
        sta tmp3
        lda tmp1
        cmp #$FF
        beq copy
        sta PORTB
copy:   lda RAMDATAINC
        sta (ptr1),y
        iny
        cpy tmp2
        bne copy
        lda tmp3
        sta PORTB
        lda #$40
        sta NMIEN
        plp
        rts
.endproc
