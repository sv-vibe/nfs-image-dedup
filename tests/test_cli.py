import os
from pathlib import Path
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
                              text=True, timeout=60)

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
        self.assertIn("missing", result.stderr)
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
            self.assertIn("FICLONE", result.stderr)
            self.assertIn("duplicates=1 cloned=0", result.stderr)
            self.assertIn("duplicate\t", result.stdout)
        self.assertEqual(dest.read_bytes(), data)
        self.assertEqual(dest.stat().st_ino, before.st_ino)
        self.assertEqual(dest.stat().st_mode, before.st_mode)
        self.assertEqual(dest.stat().st_nlink, 2)
        dest.write_bytes(b"updated")
        self.assertEqual(source.read_bytes(), data)
        self.assertEqual((self.root / "linked.jpeg").read_bytes(), b"updated")


if __name__ == "__main__":
    unittest.main()
