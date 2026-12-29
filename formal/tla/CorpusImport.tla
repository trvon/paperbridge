--------------------------- MODULE CorpusImport ---------------------------
EXTENDS FiniteSets
CONSTANTS NoLock, EarlyPublish, StaleRead, EarlyDrop, LateDrop, KeepLock
VARIABLES pc, holder, seen, blobs, manifest, done

\* Three imports into one corpus. "old" is already stored. w1 replaces it with a newer
\* copy, w2 imports the old file again, and w3 imports another paper.
Writers == {"w1", "w2", "w3"}
Paper(w) == IF w = "w2" THEN "old" ELSE w
Drops(w) == IF w = "w1" THEN {"old"} ELSE {}
Init == /\ pc = [w \in Writers |-> "start"]
        /\ seen = [w \in Writers |-> {}]
        /\ holder = "none"
        /\ blobs = {"old"}
        /\ manifest = {"old"}
        /\ done = {"old"}

\* The first read, before the lock, validates the manifest. C++ keeps its merge only if
\* Read then sees an equal manifest, which gives the same result as merging again.
Check(w) == /\ pc[w] = "start"
            /\ pc' = [pc EXCEPT ![w] = "lock"]
            /\ seen' = [seen EXCEPT ![w] = manifest]
            /\ UNCHANGED <<holder, blobs, manifest, done>>
Lock(w) == /\ pc[w] = "lock"
           /\ NoLock \/ holder = "none"
           /\ holder' = IF NoLock THEN holder ELSE w
           /\ pc' = [pc EXCEPT ![w] = IF EarlyPublish THEN "read" ELSE "blob"]
           /\ UNCHANGED <<seen, blobs, manifest, done>>
Blob(w) == /\ pc[w] = "blob"
           /\ blobs' = blobs \cup {Paper(w)}
           /\ pc' = [pc EXCEPT ![w] = IF EarlyPublish THEN "finish" ELSE "read"]
           /\ UNCHANGED <<holder, seen, manifest, done>>
Read(w) == /\ pc[w] = "read"
           /\ seen' = [seen EXCEPT ![w] = IF StaleRead THEN @ ELSE manifest]
           /\ pc' = [pc EXCEPT ![w] = IF EarlyDrop THEN "drop" ELSE "publish"]
           /\ UNCHANGED <<holder, blobs, manifest, done>>
Publish(w) == /\ pc[w] = "publish"
              /\ manifest' = (seen[w] \ Drops(w)) \cup {Paper(w)}
              /\ done' = done \ Drops(w)
              /\ pc' = [pc EXCEPT ![w] = IF EarlyPublish THEN "blob"
                                         ELSE IF EarlyDrop THEN "finish"
                                         ELSE IF LateDrop THEN "unlock" ELSE "drop"]
              /\ UNCHANGED <<holder, seen, blobs>>
Release(w) == holder' = IF holder = w THEN "none" ELSE holder
\* Remove the files of the replaced records.
Drop(w) == /\ pc[w] = "drop"
           /\ blobs' = blobs \ Drops(w)
           /\ pc' = [pc EXCEPT ![w] = IF EarlyDrop THEN "publish" ELSE "finish"]
           /\ UNCHANGED <<holder, seen, manifest, done>>
Unlock(w) == /\ pc[w] = "unlock"
             /\ Release(w)
             /\ pc' = [pc EXCEPT ![w] = "drop"]
             /\ UNCHANGED <<seen, blobs, manifest, done>>
Finish(w) == /\ pc[w] = "finish"
             /\ Release(w)
             /\ done' = done \cup {Paper(w)}
             /\ pc' = [pc EXCEPT ![w] = "stopped"]
             /\ UNCHANGED <<seen, blobs, manifest>>
\* A killed process keeps what it wrote. The kernel drops its lock.
Kill(w) == /\ pc[w] # "stopped"
           /\ IF KeepLock THEN UNCHANGED holder ELSE Release(w)
           /\ pc' = [pc EXCEPT ![w] = "stopped"]
           /\ UNCHANGED <<seen, blobs, manifest, done>>
Idle == /\ \A w \in Writers : pc[w] = "stopped"
        /\ UNCHANGED <<pc, holder, seen, blobs, manifest, done>>

Next == Idle \/ \E w \in Writers : \/ Check(w) \/ Lock(w) \/ Blob(w) \/ Read(w)
                                   \/ Publish(w) \/ Drop(w) \/ Unlock(w)
                                   \/ Finish(w) \/ Kill(w)
Step(w) == \/ Check(w) \/ Lock(w) \/ Blob(w) \/ Read(w) \/ Publish(w) \/ Drop(w)
           \/ Unlock(w) \/ Finish(w)
\* Kills may happen but need not.
Spec == Init /\ [][Next]_<<pc, holder, seen, blobs, manifest, done>>
        /\ \A w \in Writers : WF_<<pc, holder, seen, blobs, manifest, done>>(Step(w))
\* The merge that a writer publishes started from the manifest that it replaces.
MergeCurrent == \A w \in Writers : pc[w] = "publish" => seen[w] = manifest
\* One stopped import never blocks the others.
Ends == <>(\A w \in Writers : pc[w] = "stopped")
WellFormed == /\ holder \in Writers \cup {"none"}
              /\ (holder # "none" => pc[holder] \in {"blob", "read", "publish", "drop", "unlock", "finish"})
KeepImports == done \subseteq manifest
NoDangling == manifest \subseteq blobs
=============================================================================
