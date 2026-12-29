--------------------------- MODULE LibraryPages ---------------------------
EXTENDS Naturals
CONSTANT Bug
\* One slot and one serial reader. Scope includes principal, library and URL.
Scopes == {1,2,3}
Versions == {1,2}
VARIABLES cache, pending, request, served, validated
vars == <<cache,pending,request,served,validated>>
Empty == [scope |-> 0, version |-> 0]
Page(s,v) == [scope |-> s, version |-> v]
Init == /\ cache = Empty /\ pending = Empty /\ request = Empty
        /\ served = Empty /\ validated = Empty

Begin(s) == /\ request = Empty
            /\ request' = Page(s,0)
            /\ served' = Empty
            /\ UNCHANGED <<cache,pending,validated>>

Receive200(v) == /\ request # Empty /\ pending = Empty
                 /\ pending' = Page(request.scope,v)
                 /\ UNCHANGED <<cache,request,served,validated>>

Commit == /\ pending # Empty
          /\ cache' = pending /\ validated' = pending
          /\ pending' = Empty /\ request' = Empty
          /\ UNCHANGED served

\* Cancellation, a failed projection or an upstream error invalidates the slot.
Abort == /\ request # Empty /\ Bug # "hang"
         /\ cache' = IF Bug = "abort" THEN pending ELSE Empty
         /\ validated' = Empty /\ request' = Empty
         /\ pending' = IF Bug = "late" THEN pending ELSE Empty
         /\ UNCHANGED served

Receive304(v) ==
    /\ request # Empty /\ pending = Empty /\ cache # Empty
    /\ Bug = "scope" \/ cache.scope = request.scope
    /\ Bug = "version" \/ v = cache.version
    /\ served' = Page(request.scope,v)
    /\ request' = Empty
    /\ UNCHANGED <<cache,pending,validated>>

Next == \/ \E s \in Scopes : Begin(s)
        \/ \E v \in Versions : Receive200(v) \/ Receive304(v)
        \/ Commit \/ Abort

SameScope == served = Empty \/ served.scope = cache.scope
SameVersion == served = Empty \/ served.version = cache.version
CommittedOnly == cache = validated
\* A received page belongs to the open request. It never outlives it.
OwnPage == pending = Empty \/ (request # Empty /\ pending.scope = request.scope)
\* The deadline aborts a request that the server never answers.
Ends == request # Empty ~> request = Empty
Spec == Init /\ [][Next]_vars /\ WF_vars(Abort)
===========================================================================
