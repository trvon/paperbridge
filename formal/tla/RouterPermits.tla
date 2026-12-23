-------------------------- MODULE RouterPermits --------------------------
EXTENDS Naturals, FiniteSets
CONSTANTS SkipOrigin, SkipGlobal, Leak, Requeue, NoDeadline
VARIABLES waiting, running, active, slots
vars == <<waiting, running, active, slots>>
Origins == 1..3
Origin(i) == IF i = 4 THEN 1 ELSE i

Init == /\ waiting = 1..4 /\ running = {}
        /\ active = 0 /\ slots = [o \in Origins |-> 0]

Admit(i) ==
    /\ i \in waiting
    /\ SkipOrigin \/ slots[Origin(i)] < 1
    /\ SkipGlobal \/ active < 2
    /\ waiting' = IF Requeue THEN waiting ELSE waiting \ {i}
    /\ running' = running \cup {i}
    /\ active' = active + 1
    /\ slots' = [slots EXCEPT ![Origin(i)] = @ + 1]

Retire(i, cancelled) ==
    /\ i \in running
    /\ running' = running \ {i}
    /\ UNCHANGED waiting
    /\ active' = active - 1
    /\ slots' = IF cancelled /\ Leak THEN slots
                ELSE [slots EXCEPT ![Origin(i)] = @ - 1]

Expire(i) == /\ i \in waiting /\ ~NoDeadline
             /\ waiting' = waiting \ {i}
             /\ UNCHANGED <<running, active, slots>>
Next == \E i \in 1..4 : Admit(i) \/ Expire(i) \/ Retire(i, TRUE) \/ Retire(i, FALSE)
\* Admission itself is not fair: a caller can lose every race for a free slot. A running
\* call ends at its deadline, and so does a waiting one.
Spec == Init /\ [][Next]_vars
        /\ \A i \in 1..4 : WF_vars(Retire(i, TRUE)) /\ WF_vars(Expire(i))
GlobalBound == active <= 2
OriginBound == \A o \in Origins : slots[o] <= 1
\* A call that got a permit no longer waits for one.
WaitOnce == waiting \intersect running = {}
\* No call waits forever, and every permit comes back.
Drains == <>[](waiting = {} /\ running = {} /\ active = 0 /\ \A o \in Origins : slots[o] = 0)
Conserved == /\ active = Cardinality(running)
             /\ \A o \in Origins : slots[o] = Cardinality({i \in running : Origin(i) = o})
=============================================================================
