---------------------------- MODULE BrowserTab ----------------------------
\* One fetch_paper tab in the user's Chrome. Opening it takes two replies: createTarget
\* names the tab, attachToTarget gives a session. Any step can fail or be cancelled.
CONSTANTS CancelCreate, ForgetAttach, NoLimit
VARIABLES pc, tab, known, keep, chrome
vars == <<pc, tab, known, keep, chrome>>
Init == /\ pc = "create" /\ tab = "none" /\ known = FALSE
        /\ keep = FALSE /\ chrome = "ok"

Create == /\ pc = "create" /\ chrome = "ok"
          /\ tab' = "open" /\ pc' = "reply"
          /\ UNCHANGED <<known, keep, chrome>>
Reply == /\ pc = "reply" /\ chrome = "ok"
         /\ known' = TRUE /\ pc' = "attach"
         /\ UNCHANGED <<tab, keep, chrome>>
Attach == /\ pc = "attach" /\ chrome = "ok"
          /\ pc' = "work" /\ UNCHANGED <<tab, known, keep, chrome>>
\* A page that needs the user stays open. Every other page is closed.
Work(k) == /\ pc = "work" /\ chrome = "ok"
           /\ keep' = k /\ pc' = "clean" /\ UNCHANGED <<tab, known, chrome>>
\* Cancellation, an error or the deadline.
Fail == /\ pc \in {"create", "attach", "work"}
        /\ pc' = IF pc = "attach" /\ ForgetAttach THEN "done" ELSE "clean"
        /\ UNCHANGED <<tab, known, keep, chrome>>
CancelReply == /\ CancelCreate /\ pc = "reply" /\ pc' = "clean"
               /\ UNCHANGED <<tab, known, keep, chrome>>
Clean == /\ pc = "clean" /\ chrome = "ok"
         /\ tab' = IF ~known THEN tab ELSE IF keep THEN "kept" ELSE "closed"
         /\ pc' = "done" /\ UNCHANGED <<known, keep, chrome>>
\* Chrome can stop answering. The client then waits only for its own limit.
Hang == /\ chrome = "ok" /\ pc # "done" /\ chrome' = "hung"
        /\ UNCHANGED <<pc, tab, known, keep>>
GiveUp == /\ chrome = "hung" /\ pc # "done" /\ ~NoLimit
          /\ pc' = "done" /\ UNCHANGED <<tab, known, keep, chrome>>

Next == \/ Create \/ Reply \/ Attach \/ (\E k \in BOOLEAN : Work(k)) \/ Fail
        \/ CancelReply \/ Clean \/ Hang \/ GiveUp
Spec == Init /\ [][Next]_vars /\ WF_vars(Reply) /\ WF_vars(Fail)
        /\ WF_vars(Clean) /\ WF_vars(GiveUp) /\ WF_vars(Create)
\* A fetch leaves no tab behind unless it kept it for the user or Chrome hung.
NoOrphan == (pc = "done" /\ chrome = "ok") => tab # "open"
\* Only a tab that the client can name is kept or closed.
Named == tab \in {"kept", "closed"} => known
KeptOnPurpose == tab = "kept" => keep
Ends == <>(pc = "done")
=============================================================================
