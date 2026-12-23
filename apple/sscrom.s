; sscrom.s: a bespoke 2K firmware ROM replacement for the Super Serial Card
; built around the 65C02 specifically for aiie.
;
; Assemble with ca65 with `make firmware` or:
;     ca65 --cpu 65C02 -l apple/sscrom.lst -o apple/sscrom.o apple/sscrom.s
;     ld65 -C apple/sscrom.cfg -o sscrom.rom apple/sscrom.o
;
; The image is 2048 bytes. The first $700 are at $C800-$CEFF once the
; card's $C800 space is selected (any access to its $Cn page selects $C800,
; while $CFFF deselects it). The last $100 are the $Cn00 page.
;
; These are the fixed entrypoint addresses from the original ROM that I've 
; identified as important enough to preserve:
;
;   $Cn00  BASIC's first call after PR#n or IN#n
;   $Cn05  BASIC input; also the Pascal ID byte $38 (a SEC)
;   $Cn07  BASIC output; also the Pascal ID byte $18 (a CLC)
;   $Cn0B  $01, the Pascal 1.1 generic signature
;   $Cn0C  $31, the Pascal 1.1 device signature (a serial card)
;   $Cn0D-$Cn10  the Pascal 1.1 init, read, write, and status offsets
;   $Cn11  nonzero: no Pascal control or interrupt routines
;   $CnFF  the firmware revision
;   $C800  Pascal 1.0 init
;   $C84D  Pascal 1.0 read
;   $C93D  block move: receive (the old serial card's P8 ROM)
;   $C941  block move: send
;   $C9AA  Pascal 1.0 write
;
; The Monitor's screen code on an enhanced //e can run the //e's
; native $C3xx firmware, which puts the //e's internal ROM at $C800. A
; chained card obviously uses its own $C800 ROM. If either one
; returned straight into our $C800 code, it would return to the wrong
; ROM. So every call out that could do that must go through a small
; routine in the $Cn page. It makes the call, writes $CFFF, and then
; the next fetch from our $Cn page selects our $C800 space again
; before the RTS.
;
; REGISTERS AND ZERO PAGE
;
; Inside the $C800 code X is always $Cn so the slot's screen holes are
; hole-$C0,X. Y is scratch, and the 6551 is $C088,Y with Y loaded from
; $26. Zero page use follows the manual's Table A-5: $24 (CH), $26 ($n0),
; $27 (the character), $28/$29 (BASL), $2A and $2B (scratch), $35 (the
; caller's X), $36-$39 (the hooks), $3C-$3F (the block moves), and $4E/$4F
; (counted while we wait for a keypress).
;
; There's a lot of room for this to go wrong; we've got a footprint
; across a wide swath of the machine. This implementation is targeted
; specifically at ImageWriter II support and is not guaranteed to work
; for any other purpose.

        .setcpu "65C02"

; Zero page
CH      = $24           ; the cursor's column
SLOT16  = $26           ; $n0
CHAR    = $27           ; the character being sent or received
BASL    = $28           ; the cursor's line on the screen
TEMP    = $2A           ; scratch
CMDCH   = $2B           ; the command processor's character (7 bits)
SAVEX   = $35           ; the caller's X, for the lowercase fix
CSWL    = $36
CSWH    = $37
KSWL    = $38
KSWH    = $39
A1      = $3C           ; the block move first address
A2      = $3E           ; the block move last address
RNDL    = $4E
RNDH    = $4F

INBUF   = $0200
MSLOT   = $07F8         ; $Cn while our firmware runs

; Screen holes, indexed by X = $Cn (manual Table A-6)
DELAYFLG = $0478-$C0    ; delays (bits 0-5) and the translate option (6-7)
HANDSHKE = $04F8-$C0    ; P8A: the handshake counter
PARAM    = HANDSHKE     ; the other modes: the command processor's number
STATEFLG = $0578-$C0    ; the command state, the chained slot, and more
CMDBYTE  = $05F8-$C0    ; the command character; bit 7 set means zapped
STSBYTE  = $0678-$C0    ; error byte (Pascal's IORESULT)
CHNBYTE  = $06F8-$C0    ; comms: any chained card's entry
PWDBYTE  = CHNBYTE      ; other modes: the printer's width
BUFBYTE  = $0778-$C0    ; comms: a one-character input buffer
COLBYTE  = BUFBYTE      ; other modes: the printer's column
MISCFLG  = $07F8-$C0    ; option bits

; MISCFLG bits
M_LF     = $01          ; add LF after CR
M_COMM   = $02          ; comms mode
M_KBD    = $04          ; allow input from the keyboard
M_XOFF   = $08          ; XOFF checking (w/ Ctrl-T, Ctrl-R in comms)
M_PASCAL = $10          ; as set up by Pascal
M_LFIN   = $20          ; discard received LFs
M_SPEC   = $40          ; comms: special characters; printer: tabbing
M_ECHO   = $80          ; echo output to the screen

; The card, indexed by Y = $n0
SW1      = $C081        ; bits 7-4: SW1-1 to SW1-4; bit 1: SW1-5; bit 0: SW1-6
SW2      = $C082        ; bit 7: SW2-1; bit 5: SW2-2; bits 3-1: SW2-3 to SW2-5
ADATA    = $C088        ; the 6551's registers
ASTAT    = $C089
ACMD     = $C08A
ACTL     = $C08B

KBD      = $C000
KBDSTRB  = $C010
CLRROM   = $CFFF

; The Monitor
NXTA1    = $FCBA
WAIT     = $FCA8
COUT     = $FDED
VIDOUT   = $FDF6
SETKBD   = $FE89
SETVID   = $FE93
IORTS    = $FF58        ; well-known location of an RTS in ROM

; The command tables' flags: where a command isn't allowed and its type
C_NOTPRN  = $01         ; not in printer mode
C_NOTCOMM = $02         ; not in communications mode (the same bit as M_COMM)
C_NOTPAS  = $10         ; not under Pascal (the same bit as M_PASCAL)
C_ACMD    = $20         ; nP: the 6551's command register, not control
L_ED      = $00         ; letters: Enable or Disable the MISCFLG bits
L_NOW     = $40         ; letters: act immediately with no return
L_ATCR    = $80         ; letters: act when the return arrives
N_DELAY   = $00         ; numbers: a DELAYFLG field
N_ACIA    = $40         ; numbers: a 6551 register field
N_WIDTH   = $80         ; numbers: nN
N_CHAIN   = $C0         ; numbers: nS

.macro  hiascii str
        .repeat .strlen(str), i
        .byte   .strat(str, i) | $80
        .endrepeat
.endmacro

; ======================================================================
; $C800: Pascal 1.0 init and utilities that fit before $C84D

        .segment "C800"

e800:   jmp     p10init         ; $C800

; getkey: if keyboard input is on and a key is waiting, C is set and A is
; the key. rawkey skips the MISCFLG check so that we don't hang while
; processing a F D command (keyboard input is off there before we return, 
; but the prompt still has to read it to return).

getkey: lda     MISCFLG,x
        and     #M_KBD
        beq     nokey
rawkey: lda     KBD
        bpl     nokey
        bit     KBDSTRB
        sec
        rts
nokey:  clc
        rts

; Count up $4E/$4F while we wait, as the Monitor's RDKEY does
tick:   inc     RNDL
        bne     :+
        inc     RNDH
:       rts

; Wrapper to safely call one of the $Cn page's routines.
; Y: address-1 (low byte)
; A: could be anything (not modified)
; X: saved/restored, available as scratch in the callee
callcn: phx
        jsr     tocn
        plx
        rts
tocn:   phx                     ; $Cn
        phy
        rts                     ; into the $Cn page

; Z is clear in communications mode
iscomm: lda     MISCFLG,x
        and     #M_COMM
        rts

; STATEFLG bit 7: terminal mode, or (printer) return at the width.
; The ASL/ROR trickiness puts C in bit 7.
st7off: clc
        .byte   $B0             ; BCS, never taken: skips the SEC
st7on:  sec
        php
        asl     STATEFLG,x
        plp
        ror     STATEFLG,x
        rts

; Delay units lookup for the delay codes (see delay)
units:  .byte   1, 8, 64

; MISCFLG: set the bits in A (miscset), or clear them (miscclr)
miscclr:
        eor     #$FF
        and     MISCFLG,x
        bra     :+
miscset:
        ora     MISCFLG,x
:       sta     MISCFLG,x
        rts

; $55 times n puts n in every 2-bit field (see numcmd)
rep55:  .byte   $00, $55, $AA, $FF

; ======================================================================
; $C84D: Pascal handling: 1.0 read, entries, and input

        .segment "C84D"

e84d:   jmp     p10read         ; $C84D

; Every Pascal entry is called with X = $Cn and Y = $n0, and clears the
; error byte. A is not touched.
pentry: sta     CHAR
        stx     MSLOT
        sty     SLOT16
        stz     STSBYTE,x
        rts

; The Pascal 1.1 exit: X = the error byte and Y = $Cn. A and C not touched.
pexit:  pha
        txa
        tay
        lda     STSBYTE,x
        tax
        pla
        rts

; Pascal 1.1 init returns X = 0, and 1.0 returns X and Y as returned
; from the caller
pinit:  jsr     p10init
        ldx     #0
        rts
p10init:
        jsr     pentry
        lda     #M_COMM|M_KBD|M_PASCAL
        jsr     doinit
        ldy     SLOT16
        rts

; Pascal 1.1 read: A = the character, bit 7 clear. No prompt and no
; commands.
pread:  jsr     pentry
        jsr     readany
        and     #$7F
        jmp     pexit

; Pascal 1.0 read: the character goes in A and in the error byte, and X
; is $Cn
p10read:
        jsr     pentry
        jsr     readany
        and     #$7F
        sta     STSBYTE,x
        rts

; Pascal 1.1 status. A = 0 asks whether we can send (sets C), and A =
; 1 asks whether a character is waiting (also sets C). Returns A = X =
; the error byte.
pstatus:
        jsr     pentry
        lsr     a
        lda     ASTAT,y
        bcs     @in
        and     #$70            ; DSR and DCD asserted, and TDRE
        cmp     #$10
        beq     @out            ; (with C set)
        clc
        bra     @out
@in:    jsr     errupd
        and     #$08            ; RDRF
        cmp     #$08
@out:   lda     STSBYTE,x
        jmp     pexit

; Wait for a character from the 6551. Or from the keyboard if F is on.
readany:
        jsr     tick
        jsr     getacia
        bcs     :+
        jsr     getkey
        bcc     readany
:       rts

; If the 6551 has a character to receive, C is set and A is the
; character with bit 7 set. Received line feeds are dropped if M is
; on. In communications mode with X on, Ctrl-T turns terminal mode on
; and Ctrl-R turns it off.
getacia:
        ldy     SLOT16
        lda     ASTAT,y
        jsr     errupd
        and     #$08            ; RDRF
        beq     @none
        lda     ADATA,y
        ora     #$80
        tay
        cpy     #$8A
        bne     @notlf
        lda     MISCFLG,x
        and     #M_LFIN
        bne     @none
@notlf: lda     MISCFLG,x
        and     #M_COMM|M_XOFF
        cmp     #M_COMM|M_XOFF
        bne     @ok
        cpy     #$94
        bne     @notT
        jsr     st7on
@notT:  cpy     #$92
        bne     @ok
        jsr     st7off
@ok:    tya
        sec
@r:     rts
@none:  clc
        rts

; Put back what was under the cursor (CHAR). Y is CH. A is unmodified.
uncur:  pha
        lda     CHAR
        ldy     CH
        sta     (BASL),y
        pla
        rts

; A is the 6551's status. If it has a parity, framing, or overrun error
; or DCD isn't asserted, STSBYTE gets $20 plus those error bits (and $08
; for DCD). A is unmodified.
errupd: pha
        and     #$27
        beq     :+
        bit     #$20
        beq     @nodcd
        eor     #$28            ; DCD's $20 becomes $08
@nodcd: ora     #$20
        sta     STSBYTE,x
:       pla
        rts

; Send A once the 6551 can receive it: TDRE set, and DCD and DSR
; asserted. It waits forever, as Appendix B warns. putraw notes A is
; the last byte sent (CHAR); putenq doesn't.
putraw: sta     CHAR
putenq: ldy     SLOT16
        pha
@wait:  lda     ASTAT,y
        and     #$70
        cmp     #$10
        bne     @wait
        pla
        sta     ADATA,y
        rts

; Delay code A: 0 is none, 1 is 32ms, 2 is 256ms, and 3 is 2.048s.
; dunits waits A times 32ms: the Monitor's WAIT with 111 is 32,314
; cycles, and the //e runs 1,020,484 a second.
delay:  tay
        beq     dret
        lda     units-1,y
dunits: pha
        lda     #111
        jsr     WAIT
        pla
        dec     a
        bne     dunits
dret:   rts

; STATEFLG to start with, by mode: P8 gets a return at the width, and
; P8A gets ETX as its enquire character
stinit: .byte   $00, $80, $00, $03
; SW2-3 and SW2-4: 40 (stored as 41), 72, 80, and 132 columns
widths: .byte   41, 72, 80, 132
; the MISCFLG bits preserved for different printer modes: only 40
; columns keeps the echo
wmask:  .byte   M_ECHO|M_PASCAL|M_KBD|M_LF, M_PASCAL|M_KBD|M_LF
        .byte   M_PASCAL|M_KBD|M_LF, M_PASCAL|M_KBD|M_LF

; ======================================================================
; $C93D and $C941: block moves

        .segment "C93D"

p8recv: clc                     ; $C93D: receive
        bcc     blkmove
        nop
p8send: sec                     ; $C941: send

; The block moves are for software written for the old Serial
; Interface Card's P8 ROM. The caller has our $C800 space selected and
; MSLOT set. Both run from A1 to A2 inclusive, stepping with the
; Monitor's NXTA1; this never times out. C is set to send.
blkmove:
        php
        jsr     blkslot
@wait:  lda     ASTAT,x
        plp
        php
        bcs     @send
        and     #$08            ; RDRF
        beq     @wait
        lda     ADATA,x
        sta     (A1)
        bra     @next
@send:  and     #$70
        cmp     #$10
        bne     @wait
        lda     (A1)
        sta     ADATA,x
@next:  jsr     NXTA1
        bcc     @wait
        plp
        rts

; X = $26 = $n0, from MSLOT
blkslot:
        lda     MSLOT
        asl     a
        asl     a
        asl     a
        asl     a
        sta     SLOT16
        tax
        rts

; A = the key. C returns set if it's the command character and SW1-6
; is ON (which opens the command prompt). A is unmodified.
iscmd:  pha
        and     #$7F
        cmp     CMDBYTE,x       ; (a zapped CMDBYTE never matches)
        clc
        bne     :+
        jsr     swmode
        eor     #$01
        lsr     a               ; C = SW1-6 ON
:       pla
        rts

; SW1-5 and SW1-6 in A: 0 is communications, 1 is P8, 2 is printer, and 3
; is P8A. Z is set for P8A. Y is $n0.
swmode: ldy     SLOT16
        lda     SW1,y
        and     #$03
        cmp     #$03
        rts

; "APPLE SSC:" after a return. Backward for convenience (saves a byte of code)
pmsg:   hiascii ":CSS ELPPA"
        .byte   $8D
pmsgend:

; A = the digit's value. C clear if A (CMDCH) is a digit
isdigit:
        sec
        sbc     #'0'
        cmp     #10
        rts

; Echo A if the echo is on. A is unchanged; Y is not saved.
echoif: bit     MISCFLG,x
        bpl     :+
        jmp     echo
:       rts

; ======================================================================
; $C9AA: Pascal 1.0 write, and everything else that didn't fit above

        .segment "C9AA"

; Pascal 1.0 and 1.1 write: A goes through the command check, XOFF, the
; echo, and out, with no columns or terminal mode. Returns X = the error
; byte and Y = $Cn.
pwrite: jsr     pentry          ; $C9AA
        jsr     cmdcheck
        bcs     :+
        lda     CHAR
        jsr     echoif
        jsr     sendch
:       jmp     pexit

; ----------------------------------------------------------------------
; BASIC handler

; We get here from the $Cn page with MSLOT, $26, $27, and $35 set, and the
; caller's X and Y on the stack. V is set for a call at $Cn00. Otherwise
; C is set for input ($Cn05) and clear for output ($Cn07).
basic:  ldx     MSLOT
        bvs     @first
        bcs     bin
        jmp     bout

; The first call: a Z (zap) only lasts until here. Then we set the card up
; if the 6551 has been reset (command bits 0-4 are all 0, which only
; happens after a Ctrl-Reset, a power on, or the R command), so a second
; PR#n does not reset everything already modified.
@first: asl     CMDBYTE,x
        lsr     CMDBYTE,x
        ldy     SLOT16
        lda     ACMD,y
        and     #$1F
        bne     @hooks
        lda     #$FF & ~M_PASCAL
        jsr     doinit

; Move the hook that brought us here to its proper entry. (Under DOS 3.3,
; which keeps its own copy of the hooks, we're called at $Cn00 every
; time.)
@hooks: cpx     CSWH
        bne     @kbd
        lda     #$07
        cmp     CSWL
        beq     @kbd
        sta     CSWL
        jmp     bout
@kbd:   cpx     KSWH
        bne     bout
        lda     #$05
        sta     KSWL

; BASIC input. On entry CHAR is what was under the cursor, since RDKEY
; put a cursor there before it called us. We check the buffer
; (communications mode only), then the keyboard, then the 6551.
bin:    jsr     tick
        jsr     iscomm
        beq     @key
        lda     BUFBYTE,x
        bpl     @key
        asl     BUFBYTE,x       ; bit 7 clear: taken
        lsr     BUFBYTE,x
        bra     @got
@key:   jsr     getkey
        bcc     @acia
        jsr     iscmd
        bcc     @got
; The command character: put back what was under the cursor (before the
; prompt moves it), and return a return when the command is done
        jsr     uncur
        jsr     prompt
        lda     #$8D
        bra     @fin
@acia:  jsr     getacia
        bcc     bin

; We have a character! Put back what was under the cursor.
@got:   jsr     uncur
; Right arrow copies the character on the screen at the cursor as
; GETLN expects. Screen bytes $00-$1F are inverse letters, which the
; translate options use to show case: option 2 shows lowercase letters
; in inverse, and option 3 shows uppercase letters in inverse. So we
; turn an inverse byte back into the letter it stands for. Lowercase
; for option 2, and uppercase for every other option.
        cmp     #$95
        bne     @lc
        lda     (BASL),y
        cmp     #$20
        bcs     @lc
        ora     #$C0
        bit     DELAYFLG,x      ; option 2 is N set, V clear
        bpl     @lc
        bvs     @lc
        ora     #$20
; GETLN will make a lowercase letter uppercase, so if the screen can show
; lowercase (any translate option but 0), note it for the lowercase fix
; when the echo comes back.
@lc:    cmp     #$E0
        bcc     @fin
        bit     DELAYFLG,x
        bmi     @mark
        bvc     @fin
@mark:  tay
        lda     #$40
        ora     STATEFLG,x
        sta     STATEFLG,x
        tya
@fin:   sta     CHAR

; After communications input or output, if terminal mode is on (from the
; T command or a received Ctrl-T), run it now. The call then returns a
; return.
tchk:   jsr     iscomm
        beq     bexit
        bit     STATEFLG,x
        bpl     bexit
        lda     #M_ECHO         ; terminal mode assumes echo off by default
        jsr     miscclr
        ldy     #<(terminal-1)
        jsr     callcn
        lda     #$8D
        sta     CHAR

; Every BASIC call's exit path. X and Y are restored, A is the
; character read, or for output the last byte sent.
bexit:  ply
        plx
        lda     CHAR
        rts

; BASIC output. Fix lowercase first: if the last character read was
; lowercase, the Monitor's GETLN has made it uppercase, and it's
; echoing it to us now. So put it back the way it was typed, both here
; and in GETLN's buffer ($0200 plus the caller's X).
bout:   lda     #$40
        and     STATEFLG,x
        beq     @cmd
        eor     STATEFLG,x
        sta     STATEFLG,x
        lda     #$20
        tsb     CHAR
        lda     CHAR
        ldy     SAVEX
        sta     INBUF,y
@cmd:   jsr     cmdcheck
        bcs     tchk            ; (a command can turn on terminal mode)
        jsr     iscomm
        beq     prnout
        lda     CHAR
        jsr     echoif
        jsr     sendch
        bra     tchk

; Printer output (also P8 and P8A): the printer's column is in
; COLBYTE, BASIC's idea of the column (CH) is kept in sync.
;
; With the echo and tabbing both off, BASIC's comma looks like CH jumping
; to 8 (Integer BASIC) or 16 (Applesoft), so we take that to mean the next
; tab stop after the printer's column.
prnout: bit     MISCFLG,x
        bmi     @tabs
        bvs     @tabs
        lda     CH
        cmp     #8
        beq     @comma
        cmp     #16
        bne     @tabs
@comma: dec     a
        ora     COLBYTE,x
        inc     a
        sta     CH
; Bring the printer to CH: spaces forward, and backspaces back if
; tabbing is on. These only go to the printer. If a return for the
; column overflow goes out, we stop (or we could chase CH forever).
@tabs:  lda     CHAR
        pha
@fill:  lda     COLBYTE,x
        cmp     CH
        beq     @send
        lda     #' '|$80
        bcc     @pad
        bit     MISCFLG,x
        bvc     @send
        lda     #$88
@pad:   jsr     sendcol
        bcc     @fill
@send:  pla
        jsr     echoif
        jsr     sendcol

; With the echo off, nothing else moves CH. With tabbing on, it's the
; printer's column. Otherwise it stays at 0, except in the last 8 columns,
; where it's 40 minus the columns left so BASIC's own end-of-line
; handling (made for a 40-column screen) comes into play there.
        bit     MISCFLG,x
        bmi     bexit
        lda     COLBYTE,x
        bvs     @setch
        lda     PWDBYTE,x
        beq     @setch
        sec
        sbc     COLBYTE,x
        cmp     #9
        bcs     @zero           ; (or past the edge)
        eor     #$FF            ; (C is clear)
        adc     #41
        .byte   $2C             ; BIT abs: skips the LDA
@zero:  lda     #0
@setch: sta     CH
        jmp     bexit

; Send A to the printer and count it into the column: printable
; characters +1, backspace and delete -1, and a return starts over at
; 0. Then, if the C command (or P8 mode) asked for it, end the line at
; the printer's width. C is set if we did.
sendcol:
        pha
        jsr     sendch
        pla
        and     #$7F
        cmp     #$0D
        bne     @notcr
        stz     COLBYTE,x
@notcr: cmp     #$08
        beq     @dec
        cmp     #$7F
        beq     @dec
        cmp     #' '
        bcc     @ovf
        inc     COLBYTE,x
        bra     @ovf
@dec:   lda     COLBYTE,x
        beq     @ovf
        dec     COLBYTE,x
@ovf:   bit     STATEFLG,x
        bpl     @no
        lda     PWDBYTE,x
        beq     @no
        clc
        sbc     COLBYTE,x       ; C clear: the column has reached its width
        bcs     @no
        lda     #$8D
        jsr     sendch
        stz     COLBYTE,x
        sec
        rts
@no:    clc
        rts

; The keyboard command prompt: a return and "APPLE SSC:" on the screen,
; then keys straight from the keyboard go to the command processor as if
; they'd been printed, until the command is done.
prompt: ldy     #pmsgend-pmsg
@msg:   lda     pmsg-1,y
        phy
        jsr     echo
        ply
        dey
        bne     @msg
        jsr     st1z            ; the command character has been seen
                                ; (again, after a left arrow)
@key:   jsr     tick
        jsr     rawkey
        bcc     @key
        cmp     #$88
        beq     prompt
        jsr     echo
        jsr     cmdproc
        lda     STATEFLG,x
        and     #$07
        bne     @key
        rts

; ESC 0 to 9 and ESC : in terminal mode (manual Table 3-10)
spectbl:
        .byte   $9B, $9C, $9F, $DB, $DC, $DF   ; ESC, FS, US, [, \, and _
        .byte   $FB, $FC, $FD, $FE, $FF        ; {, |, }, ~, and DEL

; ----------------------------------------------------------------------
; The screen echo

; Echo A to the screen through the Monitor's VIDOUT, translated by the
; translate option. In communications mode with a chained slot, it goes
; to that card instead. A is preserved; Y isn't.
echo:   pha
        jsr     iscomm
        beq     @vid
        lda     STATEFLG,x
        and     #$38
        bne     @chain
@vid:   pla
        pha
        ldy     #<(t_vid-1)
        jsr     callcn
        pla
        rts

; Chaining: point CSW at the other card's entry, print through COUT, and
; note where the card left CSW, since an 80-column card moves its own
; hook after the first call. Then put everything back. The other card
; can use the same zero page and MSLOT that we do.
@chain: lsr     a
        lsr     a
        lsr     a
        ora     #$C0
        sta     TEMP
        ldy     #3
@save:  lda     CSWL,y
        pha
        dey
        bpl     @save
        lda     TEMP
        sta     CSWH
        lda     CHNBYTE,x
        sta     CSWL
        phx
        tsx
        lda     $0106,x         ; the character
        plx
        ora     #$80
        ldy     #<(t_cout-1)
        jsr     callcn
        lda     CSWL
        sta     CHNBYTE,x
        ldy     #0
@rest:  pla
        sta     CSWL,y
        iny
        cpy     #4
        bne     @rest
        stx     MSLOT
        jsr     blkslot
        ldx     MSLOT
        pla
        rts

; ----------------------------------------------------------------------
; Sending

; Send A with everything it gets: the P8A handshake, or the delay after a
; form feed, line feed, or return. Then a line feed after a return if L
; is on. CHAR is the last byte sent.
sendch: sta     CHAR
        jsr     swmode
        php                     ; Z: P8A
        bne     @nohs
        jsr     p8ahs
@nohs:  lda     CHAR
        jsr     putenq
        plp
        php
        beq     @lf             ; P8A has no delays
        and     #$7F
        tay
        lda     DELAYFLG,x
        cpy     #$0C            ; form feed: bits 0-1
        beq     @dly
        cpy     #$0D            ; return: bits 4-5
        bne     @notcr
        lsr     a
        lsr     a
        ldy     #$0A
@notcr: cpy     #$0A            ; line feed: bits 2-3
        bne     @lf
        lsr     a
        lsr     a
@dly:   and     #$03
        jsr     delay
@lf:    lda     CHAR
        asl     a               ; (without bit 7)
        cmp     #$0D*2
        bne     @r
; In P8A, a CR delay means "handshake after each return" instead, and
; that comes before the line feed
        plp
        php
        bne     @nohs2
        lda     DELAYFLG,x
        and     #$30
        beq     @nohs2
        sta     HANDSHKE,x
@nohs2: lda     MISCFLG,x
        lsr     a               ; C = M_LF
        lda     CHAR
        eor     #$07            ; $8D becomes $8A ($0D becomes $0A)
        bcc     @r
        jsr     sendch
@r:     plp
        rts

; The P8A handshake, before sending CHAR. HANDSHKE counts down a
; character at a time, and below $67 we send the enquire character
; (STATEFLG bits 0-4) until the printer answers with ACK. That's every
; 154 characters. We also keep an ESC from landing in the last few
; characters before a handshake, so an escape sequence isn't split up.
p8ahs:  lda     CHAR
        asl     a               ; (without bit 7)
        tay
        lda     HANDSHKE,x
        cmp     #$67
        bcc     @hs
        cpy     #$1B*2
        bne     @dec
        cmp     #$6B
        bcc     @hs
        beq     @r
@dec:   dec     HANDSHKE,x
@r:     rts
@hs:    lda     STATEFLG,x
        and     #$1F
        ora     #$80
        jsr     putenq
        jsr     readany
        cmp     #$86            ; ACK
        bne     @hs
        lda     #$FF
        sta     HANDSHKE,x
        rts

; ----------------------------------------------------------------------
; Setting up the card

; A is the MISCFLG: everything but Pascal for BASIC, and
; communications, keyboard, and Pascal for Pascal. The switches do the
; rest (manual chapters 2 and 3, and Figure 4-7).
doinit: pha
        stz     DELAYFLG,x
        stz     HANDSHKE,x
        stz     STSBYTE,x
        stz     CHNBYTE,x
        stz     BUFBYTE,x
        jsr     swmode
        tay
        lda     stinit,y
        sta     STATEFLG,x
        tya
        beq     @comm
; Printer, P8, and P8A: SW2-2 ON is a 256ms delay after a return and
; SW2-3 and SW2-4 are the width. Any width but 40 turns the echo off.
        ldy     SLOT16
        lda     SW2,y
        and     #$20
        eor     #$20
        sta     DELAYFLG,x
        lda     SW2,y
        lsr     a
        lsr     a
        and     #$03
        tay
        lda     widths,y
        sta     PWDBYTE,x
        pla
        and     wmask,y
        pha
        lda     #$09            ; Ctrl-I
        .byte   $2C             ; BIT abs: skips the LDA
@comm:  lda     #$01            ; Ctrl-A
        sta     CMDBYTE,x
        pla
        sta     MISCFLG,x

; The 6551. Control: the baud rate from SW1-1 to SW1-4, the internal
; baud generator, and two stop bits if SW2-1 is OFF; in communications
; mode, 7 data bits if SW2-2 is OFF. Command: DTR and RTS on, no
; interrupts; in communications mode, SW2-3 and SW2-4 pick the parity.
        jsr     iscomm
        beq     @p
        lda     #$2C            ; SW2-2, SW2-3, and SW2-4 count too
@p:     ora     #$80            ; SW2-1
        ldy     SLOT16
        and     SW2,y
        pha
        and     #$A0
        sta     TEMP
        lda     SW1,y
        lsr     a
        lsr     a
        lsr     a
        lsr     a
        ora     #$10
        ora     TEMP
        sta     ACTL,y
        pla
        and     #$0C
        asl     a
        asl     a
        asl     a
        ora     #$0B
        sta     ACMD,y
        lda     ADATA,y         ; throw away anything waiting
        lda     SW2,y
        and     #$02            ; SW2-5 OFF: no line feed after a return
        beq     :+
        lda     #M_LF
        jsr     miscclr
:       rts

; ----------------------------------------------------------------------
; Commands (manual chapters 2 and 3)

; The command check, for every character printed in printer and
; communications modes. P8 and P8A (SW1-6 OFF) have no commands and no
; XOFF. C comes back set if the character was part of a command.
cmdcheck:
        jsr     swmode
        lsr     a               ; C = SW1-6 OFF
        bcs     cmdno
; XOFF: if the other end has sent Ctrl-S, wait for Ctrl-Q. Anything else
; it sent is kept for the next read in communications mode, and dropped
; in printer mode.
        lda     MISCFLG,x
        and     #M_XOFF
        beq     @cmd
        jsr     getacia
        bcc     @cmd
        cmp     #$93
        bne     @keep
@wait:  jsr     readany
        cmp     #$91
        bne     @wait
        bra     @cmd
@keep:  tay
        jsr     iscomm
        beq     @cmd
        tya
        sta     BUFBYTE,x
@cmd:   lda     CHAR

; The command processor. A is the character, and C comes back set if it 
; was picked up. The state is STATEFLG bits 0-2:
;   0: not in a command
;   1: the command character has been seen
;   2: reading a number (in PARAM)
;   3: a letter that Enables or Disables something, before the space
;   4: after the space, waiting for E or D
;   6: waiting for the return
;   7: waiting for the return, and then acting (PARAM says how)
; Only the first letter of a word counts, so "XOFF ENABLE" is "X E".
cmdproc:
        sta     CHAR
        and     #$7F
        sta     CMDCH
        lda     STATEFLG,x
        and     #$07
        tay
        lda     CMDCH
        cpy     #0
        bne     cpin
        cmp     CMDBYTE,x
        beq     st1z
cmdno:  clc
        rts

cpin:   cmp     #$0D
        bne     @notcr
        cpy     #7              ; a return always ends the command
        bne     st0
        jsr     atcr
        bra     st0
@notcr: cmp     #' '
        bne     @notsp
        cpy     #3
        beq     st4             ; spaces only matter in state 3
@taken: sec
        rts
@notsp: cpy     #3
        bcc     cp_st12
        cpy     #4
        beq     cp_st4
        bra     @taken

; State 4: E sets PARAM's bits in MISCFLG, and D clears them
cp_st4: cmp     #'E'
        beq     @en
        cmp     #'D'
        bne     cmderr
        lda     PARAM,x
        jsr     miscclr
        bra     st6
@en:    lda     PARAM,x
        jsr     miscset
        bra     st6

; The command character starts a command, and a number starts at 0
st1z:   stz     PARAM,x
        bra     st1

; An unknown command, or one we can't do in this mode or under Pascal:
; note the error and wait for the return
cmderr: lda     #$20
        sta     STSBYTE,x
; Set the command state, and return C set (the character was taken)
st6:    lda     #6
        .byte   $2C             ; BIT abs: skips the next LDA
st7:    lda     #7
        .byte   $2C
st4:    lda     #4
        .byte   $2C
st3:    lda     #3
        .byte   $2C
st2:    lda     #2
        .byte   $2C
st1:    lda     #1
        .byte   $2C
st0:    lda     #0
        eor     STATEFLG,x
        and     #$07
        eor     STATEFLG,x
        sta     STATEFLG,x
        sec
        rts

; States 1 and 2: digits make PARAM times 10 plus the digit, in 8
; bits.  After the number, a letter is a number command. Without one,
; the command character repeats, another control character becomes the
; command character, and a letter is a letter command.
cp_st12:
        jsr     isdigit
        bcs     @nond
        sta     TEMP
        lda     PARAM,x
        asl     a
        asl     a
        clc
        adc     PARAM,x
        asl     a
        clc
        adc     TEMP
        sta     PARAM,x
        bra     st2
@nond:  cpy     #2
        beq     @num
        lda     CMDCH
        cmp     CMDBYTE,x
        bne     @ctl
        lda     CHAR
        jsr     putraw
        bra     st0
@ctl:   cmp     #' '
        bcs     @letter
        sta     CMDBYTE,x
        bra     st0
@letter:
        ldy     #<(lettbl-cmdtbl-3)
        .byte   $2C             ; BIT abs: skips the LDY
@num:   ldy     #<(numtbl-cmdtbl-3)

; Find CMDCH in one of the command tables (Y is its start minus 3). An
; entry's flags say where it isn't allowed, so the current mode and
; Pascal give us the flags that rule an entry out.
lookup: lda     MISCFLG,x
        and     #M_COMM|M_PASCAL
        bit     #M_COMM
        bne     :+
        ora     #C_NOTPRN
:       sta     TEMP
@skip:  iny
        iny
        iny
        lda     cmdtbl,y
        beq     cmderr
        cmp     CMDCH
        bne     @skip
        lda     cmdtbl+1,y
        and     TEMP
        bne     @skip
        lda     cmdtbl+2,y
        sta     TEMP            ; the argument
        cpy     #<(numtbl-cmdtbl)
        lda     cmdtbl+1,y
        bcs     numcmd
        asl     a               ; C = L_ATCR, N = L_NOW
        bmi     nowcmd
        lda     TEMP            ; the bits for Enable or Disable, or
        sta     PARAM,x         ; what to do at the return
        bcs     :+
        jmp     st3
:       jmp     st7

; I and K act immediately (no return required): I is 40 columns with
; the echo on, and K turns off the line feed after a return. TEMP is
; the bit.
nowcmd: lda     TEMP
        bmi     @i
        jsr     miscclr
        bra     @0
@i:     jsr     miscset
        lda     #40
        sta     PWDBYTE,x
@0:     jmp     st0

; Commands after a number act at once and then wait for the return,
; except N. PARAM is the number, and TEMP is the field the command
; changes, from the table. A is the flags.
numcmd: ldy     SLOT16
        asl     a               ; C = type bit 7, N = type bit 6
        bcs     @ns
        bmi     @acia
; nF, nL, nC, and nT: $55 times n puts n in every 2-bit field of DELAYFLG,
; and we keep the one we want
        lda     PARAM,x
        and     #$03
        tay
        lda     rep55,y
        eor     DELAYFLG,x
        and     TEMP
        eor     DELAYFLG,x
        sta     DELAYFLG,x
        bra     @st6
; nB, nD, and nP: the 6551's control register, or for P its command
; register
@acia:  asl     a               ; N = C_ACMD
        bpl     :+
        dey
:       lda     PARAM,x
        bit     TEMP
        bpl     @baud
; nD and nP: data and stop bits, or parity, in bits 5-7
        asl     a
        asl     a
        asl     a
        asl     a
        asl     a
        bra     @merge
; nB: the baud rate. 0B goes back to the switches.
@baud:  and     #$0F
        bne     :+
        lda     SW1,y
        lsr     a
        lsr     a
        lsr     a
        lsr     a
:       ora     #$10
@merge: eor     ACTL,y
        and     TEMP
        eor     ACTL,y
        sta     ACTL,y
@st6:   jmp     st6
; nN: the width, if it's 40 or more, with the echo and tabbing off
@ns:    bmi     @chain
        lda     PARAM,x
        cmp     #40
        bcc     :+
        sta     PWDBYTE,x
        lda     #M_ECHO|M_SPEC
        jsr     miscclr
:       jmp     st0
; nS: chain the screen to slot n (0 is the Apple's own screen). Our own
; slot is ignored.
@chain: txa
        eor     PARAM,x
        and     #$07
        beq     @st6
        lda     PARAM,x
        asl     a
        asl     a
        asl     a
        eor     STATEFLG,x
        and     #$38
        eor     STATEFLG,x
        sta     STATEFLG,x
        stz     CHNBYTE,x
        bra     @st6

; The commands that act when their return arrives. PARAM is the action
; from the table: 0 (T or C), 1 (Q), 2 (R), 3 (Z), and 4 (B).
atcr:   lda     PARAM,x
        beq     @t
        dec     a
        beq     @quit
        dec     a
        beq     @reset
        dec     a
        beq     @zap
; B: a break of about 233ms (7 units of 32ms), and then the transmitter
; as it was
        ldy     SLOT16
        lda     ACMD,y
        pha
        ora     #$0C
        sta     ACMD,y
        lda     #7              ; 224ms
        jsr     dunits
        pla
        sta     ACMD,y
        rts
; T (communications: terminal mode) and C (printer: a return at the
; width) are both STATEFLG bit 7
@t:     jmp     st7on
; Z: no more commands until the next call at $Cn00
@zap:   asl     CMDBYTE,x
        sec
        ror     CMDBYTE,x
        rts
; R: reset the 6551 (so the next PR#n sets the card up again), and
; unhook the card with PR#0 and IN#0
@reset: ldy     SLOT16
        sta     ASTAT,y         ; a programmed reset
        ldy     #<(t_reset-1)
        jsr     callcn
; Q: leave terminal mode
@quit:  jmp     st7off

; The commands: the letter, the flags, and an argument (the bits for
; Enable and Disable, what to do at the return, or the field a number
; goes in). T means terminal mode in communications mode and tabbing
; in printer mode.
cmdtbl:
lettbl: .byte   'B', C_NOTPRN|L_ATCR, 4
        .byte   'T', C_NOTPRN|C_NOTPAS|L_ATCR, 0
        .byte   'C', C_NOTCOMM|C_NOTPAS|L_ATCR, 0
        .byte   'Q', C_NOTPRN|C_NOTPAS|L_ATCR, 1
        .byte   'R', C_NOTPAS|L_ATCR, 2
        .byte   'Z', L_ATCR, 3
        .byte   'I', C_NOTCOMM|C_NOTPAS|L_NOW, M_ECHO
        .byte   'K', C_NOTCOMM|C_NOTPAS|L_NOW, M_LF
        .byte   'E', C_NOTPRN|C_NOTPAS|L_ED, M_ECHO
        .byte   'F', L_ED, M_KBD
        .byte   'L', L_ED, M_LF
        .byte   'X', L_ED, M_XOFF
        .byte   'T', C_NOTCOMM|C_NOTPAS|L_ED, M_SPEC
        .byte   'S', C_NOTPRN|C_NOTPAS|L_ED, M_SPEC
        .byte   'M', L_ED, M_LFIN
        .byte   0
numtbl: .byte   'B', N_ACIA, $1F
        .byte   'D', N_ACIA, $E0
        .byte   'P', N_ACIA|C_ACMD, $E0
        .byte   'F', N_DELAY, $03
        .byte   'L', N_DELAY, $0C
        .byte   'C', N_DELAY, $30
        .byte   'T', C_NOTPAS|N_DELAY, $C0
        .byte   'N', C_NOTCOMM|C_NOTPAS|N_WIDTH, 0
        .byte   'S', C_NOTPRN|C_NOTPAS|N_CHAIN, 0
        .byte   0

; ======================================================================
; The $Cn page - must be fully relocatable.

        .segment "CNPAGE"

cnpage:
; $Cn00 sets V (the byte at IORTS is $60), and the other two entries
; clear it. $Cn05 is a SEC, and its BCC is never taken, so the CLC at
; $Cn07 is just the branch's operand on that path.
        bit     IORTS           ; $Cn00
        bvs     common
cn05:   sec                     ; $Cn05: input
        .byte   $90             ; BCC, over the CLC
cn07:   clc                     ; $Cn07: output
        clv
        bra     common
cn0b:   .byte   $01, $31        ; the Pascal 1.1 signature: a serial card
cn0d:   .byte   <p11init, <p11read, <p11write, <p11status

; Every BASIC entry: save A and X (Y and X on the stack too), find our
; slot, and go on in the $C800 space. The JSR to an RTS leaves its return
; address just below the stack pointer, and its high byte is $Cn. An
; interrupt in between would write over it, so they're off for a moment.
; (The STA here is $85, the nonzero $Cn11.)
common: sta     CHAR            ; $Cn11
        stx     SAVEX
        phx
        phy
        php
        sei
        jsr     IORTS
        tsx
        lda     $0100,x
        sta     MSLOT
        asl     a
        asl     a
        asl     a
        asl     a
        sta     SLOT16
        plp
        sta     CLRROM          ; deselect any other card's $C800 ROM
        jmp     basic           ; (and this fetch selects ours)

; The Pascal 1.1 entries
p11init:
        sta     CLRROM
        jmp     pinit
p11read:
        sta     CLRROM
        jmp     pread
p11write:
        sta     CLRROM
        jmp     pwrite
p11status:
        sta     CLRROM
        jmp     pstatus

; Calls out of the ROM (see CALLING OUT, above). The $C800 code gets here
; with an RTS from callcn, so its return address is on the stack.
; The echo goes to VIDOUT translated by the translate option (DELAYFLG
; bits 6-7), which changes only what's shown:
;   0: lowercase shows as uppercase
;   1: everything shows as itself
;   2: lowercase shows as inverse uppercase
;   3: lowercase shows as uppercase, and A to Z as inverse
t_vid:  bit     DELAYFLG,x
        bvc     @02
        bpl     @go             ; 1
        cmp     #$E0            ; 3: lowercase goes to uppercase, and
        bcs     @up             ; A to Z to inverse
        cmp     #$C1
        bcc     @go
        cmp     #$DB
        bcc     @inv            ; (and $DB to $DF go on, to VIDOUT)
@02:    cmp     #$E0            ; 0 and 2: lowercase
        bcc     @go
@up:    and     #$DF
        bit     DELAYFLG,x
        bpl     @go             ; 0
        bvs     @go             ; 3
@inv:   and     #$1F            ; 2, and letters under 3
@go:    jsr     VIDOUT
        bra     t_ret
t_cout: jsr     COUT
        bra     t_ret
t_reset:
        jsr     SETVID
        jsr     SETKBD
t_ret:  sta     CLRROM
t_rts:  rts                     ; (this fetch selects our $C800 space again)

; Terminal mode (communications only), called through callcn. Received
; characters go to the screen, and keys go out, until Q, R, or a received
; Ctrl-R. It starts with the echo off; E E at the prompt turns it back
; on. PARAM holds the special-character state: 0 is uppercase, 1 is
; lowercase, and 2 is escape. It returns to uppercase after the prompt,
; since the prompt's commands use PARAM too. CHAR holds what's under the
; cursor while we wait.
terminal:
@upper: stz     PARAM,x

@loop:  bit     STATEFLG,x
        bpl     t_rts
        ldy     CH
        lda     (BASL),y
        sta     CHAR
; The cursor is an underscore, blinking from $4F
@poll:  jsr     tick
        lda     RNDH
        and     #$10
        beq     @show
        lda     #$DF
        .byte   $2C             ; BIT abs: skips the LDA
@show:  lda     CHAR
        ldy     CH
        sta     (BASL),y
        jsr     getacia
        bcs     @rcv
        jsr     getkey
        bcc     @poll
        jsr     uncur
        jsr     iscmd
        bcc     @key
        jsr     prompt
        bra     @upper
@rcv:   jsr     uncur
        jsr     echo
        bra     @loop

; A key. With special characters on, ESC moves from uppercase to
; lowercase to escape and back around, and isn't sent. In escape, a digit
; or colon sends one of the characters the keyboard can't type.
@key:   bit     MISCFLG,x
        bvc     @out
        ldy     PARAM,x
        cmp     #$9B
        bne     @notesc
        iny
        tya
        cmp     #3
        bcc     :+
        lda     #0
:       sta     PARAM,x
        bra     @loop
@notesc:
        dey
        bmi     @out            ; uppercase: as typed
        beq     @lower
        dec     PARAM,x         ; escape: back to lowercase after this
        cmp     #'0'|$80
        bcc     @out
        cmp     #$BB            ; past the colon
        bcs     @out
        tay
        lda     spectbl-('0'|$80),y
        bra     @out
@lower: cmp     #'A'|$80
        bcc     @out
        cmp     #$DB            ; past Z
        bcs     @out
        ora     #$20
@out:   jsr     echoif
        jsr     sendch
        bra     @loop


        .res    cnpage+$FF-*, $FF
        .byte   $08             ; $CnFF: the firmware revision

; The fixed addresses
        .assert cn05 = cnpage+$05, error, "the input entry must be at $Cn05"
        .assert cn07 = cnpage+$07, error, "the output entry must be at $Cn07"
        .assert cn0b = cnpage+$0B, error, "the signature must be at $Cn0B"
        .assert cn0d = cnpage+$0D, error, "the Pascal offsets must be at $Cn0D"
        .assert common = cnpage+$11, error, "$Cn11 must be the STA"
        .assert * = cnpage+$100, error, "the $Cn page must be 256 bytes"
        .assert pwrite = $C9AA, error, "Pascal 1.0 write must be at $C9AA"
        .assert e800 = $C800, error, "Pascal 1.0 init must be at $C800"
        .assert e84d = $C84D, error, "Pascal 1.0 read must be at $C84D"
        .assert p8recv = $C93D, error, "the block receive must be at $C93D"
        .assert p8send = $C941, error, "the block send must be at $C941"

