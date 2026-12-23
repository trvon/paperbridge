---------------------------- MODULE CacheIndex ----------------------------
EXTENDS FiniteSets
CONSTANTS LeakPartial, SkipHash
VARIABLES live, published, staged, writing, lastCommit, snapshot

\* One cached ID has two possible hashes; a second ID has one.
Valid == {{}, {"a1"}, {"a2"}, {"b"}, {"a1","b"}, {"a2","b"}}
Init == /\ live = {"a1","b"}
        /\ published = live
        /\ lastCommit = published
        /\ staged = {}
        /\ writing = FALSE
        /\ snapshot = {}

ChangeManifest == /\ live' \in Valid
                  /\ UNCHANGED <<published, staged, writing, lastCommit, snapshot>>
Begin == /\ ~writing
         /\ writing' = TRUE
         /\ snapshot' = live
         /\ UNCHANGED <<live, published, staged, lastCommit>>
Insert == /\ writing
          /\ \E h \in snapshot \ staged :
               /\ staged' = staged \cup {h}
               /\ staged' \in Valid
          /\ UNCHANGED <<live, published, writing, lastCommit, snapshot>>
Commit == /\ writing
          /\ staged = snapshot
          /\ snapshot' = {}
          /\ published' = staged
          /\ lastCommit' = staged
          /\ staged' = {}
          /\ writing' = FALSE
          /\ UNCHANGED live
Abort == /\ writing
         /\ snapshot' = {}
         /\ published' = IF LeakPartial THEN staged ELSE published
         /\ staged' = {}
         /\ writing' = FALSE
         /\ UNCHANGED <<live, lastCommit>>

Next == ChangeManifest \/ Begin \/ Insert \/ Commit \/ Abort
SameId(h) == IF h = "b" THEN {"b"} ELSE {"a1", "a2"}
Visible == IF SkipHash THEN {h \in published : SameId(h) \cap live # {}}
           ELSE published \cap live
WellFormed == /\ live \in Valid /\ published \in Valid /\ lastCommit \in Valid
              /\ staged \in Valid /\ writing \in BOOLEAN
              /\ snapshot \in Valid /\ staged \subseteq snapshot
              /\ (~writing => snapshot = {})
Rollback == published = lastCommit
LiveOnly == Visible \subseteq live
=============================================================================
