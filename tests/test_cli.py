import os
import pty
import sys
from pathlib import Path
import stat
import struct
import subprocess
import tempfile
import unittest

EXE = Path(__file__).resolve().parents[1] / "build" / "nfs-image-dedup"


class ImageDedup(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(dir=os.environ.get("DEDUP_TEST_DIR"))
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def cli(self, *args):
        return subprocess.run([str(EXE), *map(str, args)], capture_output=True,
                              text=True, timeout=60, cwd=self.root)

    def test_exact_matches_across_nested_and_overlapping_roots(self):
        sub = self.root / "sub"
        sub.mkdir()
        data = b"A" * 300001
        (self.root / "a.PNG").write_bytes(data)
        (sub / "b.jpg").write_bytes(data)
        (sub / "different.png").write_bytes(data[:80000] + b"B" + data[80001:])
        (sub / "ignored.txt").write_bytes(data)
        os.link(sub / "b.jpg", sub / "y.jpg")
        (sub / "cycle").symlink_to(self.root)
        (sub / "link.png").symlink_to(self.root / "a.PNG")
        result = self.cli("--jobs", "4", sub, self.root, sub)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout.splitlines(), [
            f"duplicate\t{self.root}/a.PNG\t{sub}/b.jpg"])
        self.assertIn("cloned=0", result.stderr)

    def test_equivalent_root_spellings_keep_resolved_source(self):
        for directory in ("a", "m", "z"):
            (self.root / directory).mkdir()
        for directory in ("m", "z"):
            (self.root / directory / "photo.jpg").write_bytes(b"same")
        expected = f"duplicate\t{self.root}/m/photo.jpg\t{self.root}/z/photo.jpg\n"
        for jobs in ("1", "4"):
            for roots in (("z", "m"), ("a/../z", "m", "z"), ("m", "z", "a/../z")):
                with self.subTest(jobs=jobs, roots=roots):
                    result = self.cli("--jobs", jobs, *roots)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertEqual(result.stdout, expected)

    def test_progress_goes_to_stderr_only(self):
        for name in ("a.jpg", "b.jpg"):
            (self.root / name).write_bytes(b"same")
        quiet = self.cli(self.root)
        progress = self.cli("--progress", self.root)
        self.assertEqual(progress.returncode, 0, progress.stderr)
        self.assertEqual(progress.stdout, quiet.stdout)
        self.assertIn("Scan [", progress.stderr)
        self.assertRegex(progress.stderr, r"Verify \[#+\] 1/1")
        self.assertNotIn("Scan [", quiet.stderr)

    def test_terminal_progress_defaults_on_and_can_be_disabled(self):
        def capture(*args):
            master, slave = pty.openpty()
            try:
                result = subprocess.run([str(EXE), *args, str(self.root)], stdout=subprocess.PIPE,
                                        stderr=slave, timeout=10, cwd=self.root)
                self.assertEqual(result.returncode, 0)
                return os.read(master, 4096)
            finally:
                os.close(slave)
                os.close(master)
        self.assertIn(b"Scan [", capture())
        self.assertNotIn(b"Scan [", capture("--no-progress"))

    def test_apply_repairs_only_image_paths_and_is_idempotent(self):
        ancestor = self.root / "outer"
        root = ancestor / "input"
        first, second, unrelated = (root / name for name in ("first", "second", "other"))
        for d in (first, second, unrelated):
            d.mkdir(parents=True)
        for d in (ancestor, root, first, second, unrelated):
            d.chmod(0o701)
        image = first / "photo.JpG"
        image.write_bytes(b"unique")
        image.chmod(0o604)
        os.link(image, second / "alias.PNG")
        (second / "empty.webp").touch(mode=0o600)
        plain = unrelated / "photo.jpg.txt"
        plain.write_bytes(b"unique")
        plain.chmod(0o600)
        (root / "link.png").symlink_to(plain)
        (root / "symdir").symlink_to(unrelated)
        paths = [ancestor, root, first, second, unrelated, image, plain, second / "empty.webp"]
        before = [p.stat() for p in paths]
        dry = self.cli("--dry-run", root)
        self.assertEqual(dry.returncode, 0, dry.stderr)
        self.assertEqual([p.stat().st_ctime_ns for p in paths], [st.st_ctime_ns for st in before])
        applied = self.cli("--apply", root)
        self.assertEqual(applied.returncode, 0, applied.stderr)
        self.assertEqual([stat.S_IMODE(p.stat().st_mode) for p in paths],
                         [0o711, 0o751, 0o751, 0o751, 0o701, 0o664, 0o600, 0o660])
        self.assertEqual([p.stat().st_gid for p in paths], [st.st_gid for st in before])
        self.assertEqual(plain.stat().st_ctime_ns, before[6].st_ctime_ns)
        repaired = [p.stat().st_ctime_ns for p in paths]
        self.assertEqual(self.cli("--apply", root).returncode, 0)
        self.assertEqual([p.stat().st_ctime_ns for p in paths], repaired)

    def test_each_input_spelling_gets_traversable_ancestors(self):
        real = self.root / "real"
        images = real / "input"
        images.mkdir(parents=True)
        (images / "only.jpg").write_bytes(b"unique")
        alias_parent = self.root / "shortcut"
        alias_parent.mkdir(mode=0o700)
        (alias_parent / "link").symlink_to(real)
        result = self.cli("--jobs", "1", "--apply", images, alias_parent / "link" / "input")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(stat.S_IMODE(alias_parent.stat().st_mode), 0o710)

    def test_excluded_copies_never_become_clone_targets(self):
        paths = [self.root / name for name in ("a.jpg", "b.PNG", "c.txt", "d.jpg.bak", "noext")]
        data = b"same bytes" * 2000
        for path in paths:
            path.write_bytes(data)
            path.chmod(0o600)
        before = [p.stat() for p in paths]
        near = self.root / "similar.jpg"
        different = data[:10000] + b"!" + data[10001:]
        near.write_bytes(different)
        near.chmod(0o660)
        near_ctime = near.stat().st_ctime_ns
        supported = self.cli("--probe", self.root).returncode == 0
        result = self.cli("--apply", self.root)
        self.assertEqual(result.returncode, 0 if supported else 1, result.stderr)
        self.assertEqual(result.stdout.splitlines(), [
            f"{'cloned' if supported else 'duplicate'}\t{paths[0]}\t{paths[1]}"])
        self.assertEqual(near.read_bytes(), different)
        self.assertEqual(near.stat().st_ctime_ns, near_ctime)
        for p, original in zip(paths, before):
            self.assertEqual(p.stat().st_ino, original.st_ino)
            self.assertEqual(p.read_bytes(), data)
        for p, original in zip(paths[2:], before[2:]):
            self.assertEqual(p.stat().st_ctime_ns, original.st_ctime_ns)

    @unittest.skipUnless(os.geteuid() == 0, "requires two unprivileged test identities")
    def test_second_group_member_can_update_images_after_repair(self):
        owner_uid, reader_uid, shared_gid = 10001, 10002, 11002

        def identity(uid, gid, supplementary):
            def switch():
                os.setgroups(supplementary)
                os.setgid(gid)
                os.setuid(uid)
            return switch

        root = self.root / "outer" / "input"
        sub = root / "nested"
        sub.mkdir(parents=True)
        image = sub / "only.jpg"
        image.write_bytes(b"pic")
        self.root.chmod(0o755)
        for p in (root.parent, root, sub, image):
            os.chown(p, owner_uid, shared_gid)
            p.chmod(0o600 if p == image else 0o700)
        owner = identity(owner_uid, shared_gid, [])
        member = identity(reader_uid, 11003, [shared_gid])
        check = [sys.executable, "-c",
                 "import sys; f=open(sys.argv[1], 'r+b'); assert f.read()==b'pic'; f.write(b'!')",
                 str(image)]
        self.assertNotEqual(subprocess.run(check, preexec_fn=member, capture_output=True).returncode, 0)
        applied = subprocess.run([str(EXE), "--apply", "--log-file", str(root / "run.log"), str(root)], preexec_fn=owner,
                                 capture_output=True, text=True)
        self.assertEqual(applied.returncode, 0, applied.stderr)
        subprocess.run(check, preexec_fn=member, check=True)
        self.assertEqual(image.read_bytes(), b"pic!")

        # The operator can traverse via "other" but cannot chmod this ancestor.
        os.chown(root.parent, 0, 11004)
        root.parent.chmod(0o701)
        image.chmod(0o600)
        partial = subprocess.run([str(EXE), "--apply", "--log-file", str(root / "run.log"), str(root)], preexec_fn=owner,
                                 capture_output=True, text=True)
        self.assertEqual(partial.returncode, 1)
        self.assertIn(str(root.parent), (root / "run.log").read_text())
        self.assertEqual(stat.S_IMODE(root.parent.stat().st_mode), 0o701)
        self.assertEqual(stat.S_IMODE(image.stat().st_mode), 0o660)

    def test_posix_acl_grants_owning_group_without_unmasking_named_user(self):
        import errno
        image = self.root / "acl.jpg"
        image.write_bytes(b"unique")
        acl_name = "system.posix_acl_access"
        # Owner rw, named user rw masked to r, owning group empty, mask r.
        entries = [(1, 6, 0xffffffff), (2, 6, 12345), (4, 0, 0xffffffff),
                   (16, 4, 0xffffffff), (32, 0, 0xffffffff)]
        acl = struct.pack("<I", 2) + b"".join(struct.pack("<HHI", *e) for e in entries)
        try:
            os.setxattr(image, acl_name, acl)
        except OSError as e:
            if e.errno == errno.EOPNOTSUPP:
                self.skipTest("filesystem does not expose POSIX access ACLs")
            raise
        result = self.cli("--apply", self.root)
        self.assertEqual(result.returncode, 0, result.stderr)
        actual = {tag: perm for tag, perm, uid in
                  struct.iter_unpack("<HHI", os.getxattr(image, acl_name)[4:])}
        self.assertEqual(actual[4] & actual[16], 6)
        self.assertEqual(actual[2] & actual[16], 4)

    def test_unique_sizes_require_no_data_reads(self):
        for i in range(10):
            (self.root / f"{i}.webp").write_bytes(b"x" * i)
        result = self.cli("--dry-run", self.root)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, "")
        self.assertIn("bytes_read=0 ", result.stderr)

    def test_large_same_sample_group(self):
        for i in range(24):
            data = bytearray(32769)
            data[10000] = i % 8
            (self.root / f"{i:02}.tif").write_bytes(data)
        result = self.cli("--jobs", "4", self.root)
        self.assertEqual(result.returncode, 0, result.stderr)
        pairs = set(result.stdout.splitlines())
        self.assertEqual(pairs, {
            f"duplicate\t{self.root}/{i % 8:02}.tif\t{self.root}/{i:02}.tif"
            for i in range(8, 24)})

    def test_invalid_root_is_reported_while_valid_roots_are_scanned(self):
        for name in ("a.png", "b.jpg"):
            (self.root / name).write_bytes(b"same")
        result = self.cli(self.root / "missing", self.root)
        self.assertEqual(result.returncode, 1)
        log = (self.root / "nfs-image-dedup.log").read_text()
        self.assertNotIn("missing", result.stderr)
        self.assertIn("missing", log.splitlines()[1])
        self.assertIn(result.stdout, log)
        self.assertIn(result.stderr, log)
        self.assertIn("b.jpg", result.stdout)

    def test_empty_files_and_symlink_roots(self):
        (self.root / "empty.png").touch()
        (self.root / "empty.jpg").touch()
        link = self.root / "link"
        link.symlink_to(self.root)
        result = self.cli("--apply", self.root)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, "")
        self.assertEqual(self.cli(str(link) + "/").returncode, 1)

    def test_escaped_paths_and_explicit_end_of_options(self):
        (self.root / "a.png").write_bytes(b"img")
        (self.root / "b\twith\nlines.png").write_bytes(b"img")
        result = self.cli("--", self.root)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout.splitlines(), [
            f"duplicate\t{self.root}/a.png\t{self.root}/b\\twith\\nlines.png"])

    def test_parallel_clones_share_one_source(self):
        if not os.environ.get("DEDUP_REQUIRE_CLONE"):
            self.skipTest("needs a clone-capable integration volume")
        data = b"hello world!" * 12000
        paths = [self.root / f"{i:02}.png" for i in range(16)]
        for path in paths:
            path.write_bytes(data)
        result = self.cli("--apply", "--jobs", "8", self.root)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("duplicates=15 cloned=15", result.stderr)
        self.assertEqual(len({path.stat().st_ino for path in paths}), 16)
        with paths[-1].open("r+b") as changed:
            changed.seek(1000)
            changed.write(b"X")
        for path in paths[:-1]:
            self.assertEqual(path.read_bytes(), data)

    def test_apply_keeps_inodes_and_independent_contents(self):
        data = b"01234" * 20003
        source = self.root / "a.jpeg"
        dest = self.root / "b.jpeg"
        source.write_bytes(data)
        dest.write_bytes(data)
        dest.chmod(0o640)
        os.link(dest, self.root / "linked.jpeg")
        before = dest.stat()
        supported = self.cli("--probe", self.root).returncode == 0
        result = self.cli("--apply", self.root)
        if supported or os.environ.get("DEDUP_REQUIRE_CLONE"):
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("cloned=1", result.stderr)
        else:
            self.assertEqual(result.returncode, 1)
            self.assertIn("FICLONE", (self.root / "nfs-image-dedup.log").read_text())
            self.assertIn("duplicates=1 cloned=0", result.stderr)
            self.assertIn("duplicate\t", result.stdout)
        self.assertEqual(dest.read_bytes(), data)
        self.assertEqual(dest.stat().st_ino, before.st_ino)
        self.assertEqual(dest.stat().st_mode, before.st_mode | stat.S_IWGRP)
        self.assertEqual(dest.stat().st_nlink, 2)
        dest.write_bytes(b"updated")
        self.assertEqual(source.read_bytes(), data)
        self.assertEqual((self.root / "linked.jpeg").read_bytes(), b"updated")


if __name__ == "__main__":
    unittest.main()
