# Astra Linux and NFS validation, 2026-11-29

## Build and runtime

Tested the official x86-64 Astra Linux SE 1.8.5 standard image, `registry.astralinux.ru/library/astra/ubi18:1.8`, digest `sha256:97e5b5735f3bca6fc3e4308e65cc4595de1a4a8574d7f10009fc561f6ae9b65d`. A fresh container had no C++ compiler, GNU Make, C++ headers or Linux userspace headers. This observation applies to the standard container image. Workstation packages depend on the installation profile.

Using the image's original APT sources, `apt-get install --no-install-recommends g++ make` after `apt-get update` provided all build prerequisites. The project compiled with Astra G++ 12.2.0 and GNU Make 4.3. A copy of the dynamically linked executable found duplicates in another fresh standard container with no additional packages.

## Functional checks

All eight CLI integration tests passed with `DEDUP_TEST_DIR` on a writable NFSv4.2 mount and `DEDUP_REQUIRE_CLONE=1`. They include nested and overlapping roots, hard links, symbolic links, escaped filenames, empty files, same-size files differing only in the middle, parallel cloning from a common source and post-clone writes. The default local run also exercised the unsupported-filesystem error path.

The NFS server exported reflink-enabled XFS exclusively to loopback inside its network namespace. In a separate 128 KiB file-pair check, the server's NFS operation 71 counter increased by one. Server-side FIEMAP showed two disjoint extents before the operation and the same physical range on both files afterwards, with the shared flag on both.

A one-off native-kernel smoke test used Astra kernel `6.12.60-1-generic`, its NFS client modules, and Astra userspace tools in an initramfs. A probe and an in-place clone succeeded over NFSv4.2 on a 98,307-byte file. The destination retained its inode and matched the source. Truncating the destination left the source at its original length.

## Local NFS performance

The dry-run dataset had 768 files across 32 directories. It contained 256 files of unique sizes, 128 equal-size files with distinct data, 128 equal-size files with matching ends and different interiors, and 128 exact duplicate pairs. The client used Astra 1.8.5 userspace with the WSL2 6.18.58.1 kernel for these timings. Each run mounted the export afresh with a separate read-only NFS client cache. Server caches were warm. Each setting was measured three times.

| Workers | Median elapsed (s) | Images/s |
| ---: | ---: | ---: |
| 1 | 0.761 | 1,009 |
| 4 | 0.258 | 2,975 |
| 8 | 0.191 | 4,014 |
| 16 | 0.174 | 4,402 |
| 32 | 0.175 | 4,396 |

Every run found all 128 duplicate pairs and read 46,572,288 bytes at the application level. The mountstats server-read counter increased by 43,426,560 bytes per run. With kernel read-ahead enabled for the sparse probes, the same workload transferred 44,999,424 bytes. The measured plateau led to the default of 16 workers. Production performance depends on the network, server and file distribution.
