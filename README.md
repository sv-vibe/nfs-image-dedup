# nfs-image-dedup

**English** · [Русский](./README.ru.md) · [Latviešu](./README.lv.md)

Find byte-identical images on Debian 13.8 (Trixie). The default scan only reports matches. With `--apply`, the tool uses `FICLONE` to share data while preserving names, inodes and hard links. Files can still be edited independently.

## Build

C++11 · GNU Make · Linux headers

```sh
git clone https://github.com/sv-vibe/nfs-image-dedup.git
cd nfs-image-dedup
make
./build/nfs-image-dedup --help
```

## Check the volume and scan

`--probe` creates two temporary files. Use a writable directory on a local reflink volume or an NFSv4.2 server supporting `CLONE`. The dry run leaves permissions unchanged.

```sh
./build/nfs-image-dedup --probe /mnt/photos
./build/nfs-image-dedup --dry-run /mnt/photos/2024 /mnt/photos/2025
```

## Apply changes

**Stop all writers, including other NFS clients, before running this command.** Comparison and cloning are separate operations. Both files must be readable and the destination writable. Its timestamps may change.

```sh
./build/nfs-image-dedup --apply --jobs 16 /mnt/photos/2024 /mnt/photos/2025
```

`--apply` grants the owning group `g+rw` on images (including unique and empty images), `g+rx` on directories leading to them under the selected roots and `g+x` on ancestors up to the filesystem root. Permissions affect every hard link. Failed clones never fall back to copies or hard links.

Check `nfs-image-dedup.log` or set `--log-file PATH`. Exit codes are 0 for success, 1 for a processing error and 2 for invalid arguments. `cloned` counts operations, not saved bytes. Use `--jobs 1` through `--jobs 128` to tune concurrency.

## Optional build dependencies on a separate Debian 13.8 (Trixie) build host with administrator access

```sh
sudo apt-get update
sudo apt-get install --no-install-recommends g++ make
```
