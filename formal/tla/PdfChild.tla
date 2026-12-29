--------------------------- MODULE PdfChild ---------------------------
EXTENDS Naturals
CONSTANTS Leak, Early
VARIABLES phase, sent, received, exitOk, published, reaped
vars == <<phase, sent, received, exitOk, published, reaped>>

Init == /\ phase = "run" /\ sent = 0 /\ received = 0
        /\ exitOk = FALSE /\ published = FALSE /\ reaped = FALSE

Send == /\ phase = "run" /\ sent < 2 /\ sent' = sent + 1
        /\ UNCHANGED <<phase, received, exitOk, published, reaped>>
Read == /\ phase = "run" /\ received < 2 /\ received' = received + 1
        /\ published' = Early
        /\ UNCHANGED <<phase, sent, exitOk, reaped>>
Eof == /\ phase = "run" /\ phase' = "wait"
       /\ UNCHANGED <<sent, received, exitOk, published, reaped>>
Abort == /\ phase \in {"run","wait"} /\ phase' = "done" /\ reaped' = ~Leak
         /\ UNCHANGED <<sent, received, exitOk, published>>
Wait == /\ phase = "wait" /\ exitOk' \in BOOLEAN
        /\ phase' = "done" /\ reaped' = TRUE
        /\ published' = (exitOk' /\ sent = 2 /\ received > 0)
        /\ UNCHANGED <<sent, received>>
Spec == Init /\ [][Send \/ Read \/ Eof \/ Abort \/ Wait]_vars
NoOrphan == phase = "done" => reaped
ValidOutput == published => (reaped /\ exitOk /\ sent = 2 /\ received \in 1..2)
=======================================================================
