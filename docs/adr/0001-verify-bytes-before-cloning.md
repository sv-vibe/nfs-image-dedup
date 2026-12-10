# Prove equality before cloning an existing inode

On a shared image tree, several directory entries can already refer to one file. Group candidates on the same device, compare their bytes, and issue `FICLONE` on the existing destination so aliases keep their inode and subsequent writes can diverge.

The parallel scanner handles multiple and overlapping roots, filters image extensions without case sensitivity, skips symlinks, and counts nonempty images once per inode. Size, end samples and a full fingerprint for large groups narrow the search. An exact comparison resolves collisions. A lexical path order gives equal files a repeatable source. [Candidate grouping and comparison](../../src/dedup.cpp) · [Overlap, same-sample and zero-read cases](../../tests/test_cli.py)

The default dry run reports pairs. `--apply` checks snapshots before cloning and reports errors for inaccessible or changed files. Comparison and cloning are separate operations, so writers must quiesce the tree. `--probe` tests the target filesystem using temporary files. Clone support and a writable destination are prerequisites. Each successful ioctl counts as one clone even on a repeated run. [Probe and CLI dispatch](../../src/main.cpp) · [Clone and snapshot checks](../../src/dedup.cpp) · [Recorded NFS validation](../validation-2026-11-29.md)
