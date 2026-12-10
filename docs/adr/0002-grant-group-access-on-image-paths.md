# Repair group access on image paths during apply

People sharing an image collection need to traverse each directory and edit the file even when the image has no duplicate. Apply grants rights to the existing owning group along the path and preserves the effective permissions of named ACL entries when widening an ACL mask.

An image receives group read/write, its directories inside the scanned tree receive group read/search, and ancestors above each input receive search. This includes supported empty and unique images. A permission change follows inode identity, so aliases share it. The scanner can continue after a denied repair and report an error at exit. [Descriptor and ACL handling](../../src/permissions.cpp) · [Directory selection](../../src/dedup.cpp) · [Permission and ACL scenarios](../../tests/test_cli.py)

The tab-separated stdout report escapes unusual filenames. Progress and the final counts go to stderr, with terminal detection and explicit overrides. A run appends to the selected log. This lets a caller parse file pairs while an operator observes progress and partial failures. [CLI options](../../src/main.cpp) · [Reporting and parallel work](../../src/dedup.cpp) · [Output isolation tests](../../tests/test_cli.py)
