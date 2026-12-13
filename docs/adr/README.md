# Image deduplication decisions

These decisions describe `main` at `361f65527007916880982946b03a30fdcfbb3526`. The two records cover discovery, reporting, filesystem mutation and permissions. The [dated validation report](../validation-2026-11-29.md) preserves the results from the Debian and NFS test environments. The baseline contains no earlier ADR or plan document.

- [0001 · Prove equality before cloning an existing inode](0001-verify-bytes-before-cloning.md)
- [0002 · Repair group access on image paths during apply](0002-grant-group-access-on-image-paths.md)

[Current verification plan](../current-plan.md)
