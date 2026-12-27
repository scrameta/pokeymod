; The FIFO loader and the progress display live in the 12K above the stack that later
; hold the patterns: they are only needed before the patterns are loaded.
; This is the header of that XEX segment (cfg/load.cfg).
        .import __HIGH_START__, __HIGHCODE_LOAD__, __HIGHRO_LOAD__, __HIGHRO_SIZE__
        .segment "HIGHHDR"
        .word __HIGH_START__
        .word __HIGHRO_LOAD__ + __HIGHRO_SIZE__ - 1
