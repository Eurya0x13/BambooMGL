#!/usr/bin/env python3
# BambooMGL - scripts/ci/test_release.py
# Copyright (c) 2026 Eurya0x13
# Licensed under the GNU Lesser General Public License v3.0:
#   https://www.gnu.org/licenses/gpl-3.0.txt
#   https://www.gnu.org/licenses/lgpl-3.0.txt
# SPDX-License-Identifier: LGPL-3.0-only
# End of Source File Header

import hashlib
import io
from pathlib import Path
import tarfile
import tempfile
import unittest
from unittest.mock import Mock

import release


class ReleaseTest(unittest.TestCase):
    def test_version_tags(self):
        for tag in ("v0.1.0", "v1.2.3-rc.1", "v26.11", "v26.11-alpha.1"):
            self.assertIsNotNone(release.VERSION.fullmatch(tag), tag)
        for tag in ("0.1.0", "v0.1.", "v0.1.0.0", "v0.1.0-rc.0"):
            self.assertIsNone(release.VERSION.fullmatch(tag), tag)

    def setUp(self):
        self.commit = "a" * 40
        self.github = Mock(repo="owner/repo")
        self.run = dict(id=1, event="push", head_branch="main", head_sha=self.commit,
                        head_repository={"full_name": self.github.repo}, conclusion="success")

    def test_only_same_repository_main_push_or_release_dispatch(self):
        def eligible(**changes):
            return release.eligible_run(self.run | changes, self.github.repo, self.commit, "v1.0")

        self.assertTrue(eligible())
        self.assertTrue(eligible(event="workflow_dispatch", display_title="Release validation (refs/tags/v1.0)"))
        self.assertFalse(eligible(head_branch="dev"))
        self.assertFalse(eligible(head_sha="b" * 40))
        self.assertFalse(eligible(head_repository={"full_name": "someone/repo"}))
        self.assertFalse(eligible(event="pull_request"))

    def test_rebuild_when_any_package_has_expired(self):
        artifacts = [{"name": name, "expired": False} for name in release.PACKAGES]

        def latest():
            self.github.pages.side_effect = [[self.run], artifacts]
            return release.latest_run(self.github, "test.yml", self.commit, "v1.0", 100)

        self.assertEqual(latest(), self.run)
        artifacts[0]["expired"] = True
        self.assertIsNone(latest())
        artifacts.pop(0)
        self.assertIsNone(latest())

    def test_verify_all_libraries_before_publishing(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            def write(name, library=None, corrupt=False):
                data = library or name.encode()
                digest = hashlib.sha256(data).hexdigest()
                files = {"libMobileGL.so": b"corrupt" if corrupt else data,
                         "REVISION": self.commit.encode(),
                         "SHA256SUMS": f"{digest}  libMobileGL.so\n".encode()}
                if name.startswith("BambooMGL-android-"):
                    files["AndroidWindowSwap.h"] = b"header"
                with tarfile.open(root / f"{name}.tar.gz", "w:gz") as package:
                    for filename, content in files.items():
                        info = tarfile.TarInfo("./" + filename)
                        info.size = len(content)
                        package.addfile(info, io.BytesIO(content))

            for name in release.PACKAGES:
                write(name)
            assets = release.verified_packages(root, self.commit)
            self.assertEqual(len(assets), 6)
            for name in release.PACKAGES:
                archive = root / f"{name}.tar.gz"
                digest = hashlib.sha256(archive.read_bytes()).hexdigest()
                checksum = root / f"{archive.name}.sha256"
                self.assertIn(str(checksum), assets)
                self.assertEqual(checksum.read_text(), f"{digest}  {archive.name}\n")
            with self.assertRaisesRegex(release.ReleaseError, "Wrong commit"):
                release.verified_packages(root, "b" * 40)
            write(release.PACKAGES[-1], release.PACKAGES[-2].encode())
            with self.assertRaisesRegex(release.ReleaseError, "must differ"):
                release.verified_packages(root, self.commit)
            write(release.PACKAGES[-1], corrupt=True)
            with self.assertRaisesRegex(release.ReleaseError, "checksum"):
                release.verified_packages(root, self.commit)


if __name__ == "__main__":
    unittest.main()
