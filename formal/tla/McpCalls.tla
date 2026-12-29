---------------------------- MODULE McpCalls ----------------------------
EXTENDS Naturals, FiniteSets
CONSTANTS LateReply, RetireById, ReuseGen, DropAtClose, IgnoreStop
VARIABLES live, active, cancelled, replies, issued, closed, lost
vars == <<live, active, cancelled, replies, issued, closed, lost>>

\* Three generation numbers, two wire IDs. A detached cancelled worker may
\* still complete after its wire ID has been reused.
Jobs == [gen: 1..3, id: 1..2]
Same(S, j) == {k \in S : k.id = j.id}
Idle == [gen |-> 0, id |-> 0]
Init == /\ live = {} /\ active = Idle /\ issued = 0
        /\ cancelled = {} /\ replies = {} /\ closed = FALSE /\ lost = FALSE

Submit(j) == /\ ~closed /\ j.gen = issued + 1
             /\ Same(live, j) = {} /\ Cardinality(live) < 2
             /\ live' = live \cup {j} /\ issued' = IF ReuseGen THEN issued ELSE issued + 1
             /\ UNCHANGED <<active, cancelled, replies, closed, lost>>

Start(j) == /\ active = Idle /\ j \in live
            /\ \A k \in live : j.gen <= k.gen
            /\ active' = j
            /\ UNCHANGED <<live, cancelled, replies, issued, closed, lost>>

Cancel(j) == /\ j \in live
             /\ live' = live \ {j} /\ cancelled' = cancelled \cup {j}
             /\ UNCHANGED <<active, replies, issued, closed, lost>>

Finish(j) == /\ active = j /\ (IgnoreStop => j \notin cancelled)
             /\ active' = Idle
             /\ replies' = IF j \in live \/ LateReply THEN replies \cup {j} ELSE replies
             /\ live' = IF RetireById THEN live \ Same(live, j) ELSE live \ {j}
             /\ lost' = (lost \/ ((live \ {j}) # live'))
             /\ UNCHANGED <<cancelled, issued, closed>>

Shutdown == /\ ~closed /\ closed' = TRUE /\ live' = {}
            /\ cancelled' = IF DropAtClose THEN cancelled ELSE cancelled \cup live
            /\ UNCHANGED <<active, replies, issued, lost>>

Next == Shutdown \/ (\E j \in Jobs : Submit(j) \/ Start(j) \/ Cancel(j) \/ Finish(j))
\* A worker that was told to stop returns, and so does one that reaches its deadline.
Spec == Init /\ [][Next]_vars /\ \A j \in Jobs : WF_vars(Start(j)) /\ WF_vars(Finish(j))
NoLateReply == replies \intersect cancelled = {}
KeepReplacement == ~lost
\* The worker holds a call that is still owed a reply, or one that was told to stop. The
\* destructor joins the worker, so any other call could hold up the exit.
Tracked == active = Idle \/ active \in live \cup cancelled
\* Every submission has its own generation, whatever its wire ID.
Known == live \cup cancelled \cup replies
Fresh == /\ \A j \in Known : j.gen <= issued
         /\ \A j, k \in Known : j.gen = k.gen => j = k
Answered == \A j \in Jobs : j \in live ~> j \in replies \cup cancelled
Drains == closed ~> [](active = Idle /\ live = {})
Bounded == /\ Cardinality(live) <= 2 /\ (closed => live = {})
           /\ \A j \in live : Same(live, j) = {j}
=========================================================================
