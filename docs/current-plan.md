# Verification plan for deduplication and access repair

Use a disposable image tree on the filesystem being qualified. The [decision index](adr/README.md) records the source baseline `361f65527007916880982946b03a30fdcfbb3526`.

1. Build and run `make test`. Include overlapping roots, existing hard links, mid-file differences despite matching ends, and files with unique sizes. Check escaped stdout records, stderr progress and the append-only run log. [CLI cases](../tests/test_cli.py)
2. Run `--probe` on the disposable target. On a writable reflink-capable NFS mount, set `DEDUP_TEST_DIR` to that directory and `DEDUP_REQUIRE_CLONE=1` for `make test`. Check that the copied inode survives, hard links still point to it, and changing the cloned file leaves the source contents intact. Record skips due to filesystem support or required identities.
3. Compare modes on a quiescent tree containing an empty image, a unique image, an unrelated file and named ACL entries. Check the owning group’s access, ancestor traversal and named entries after apply. Check that a denied repair yields exit 1 while other accessible paths are scanned. Use the [prior mount observations](validation-2026-11-29.md) when comparing environments.
