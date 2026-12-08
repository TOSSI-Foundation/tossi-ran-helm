# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0

"""Every packaged sub-chart (charts/*/charts/*.tgz) is rebuilt from its source: an old package once kept pulling a
personal Docker Hub account after the sources moved to tossifoundation (operator 2026-12-07). Rebuild with
`helm dependency update charts/<chart>`."""
import pathlib
import tarfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parent.parent
OLD = (b"adityagairola23",)


class Packages(unittest.TestCase):
    def test_no_package_names_an_old_image_account(self):
        bad = []
        for t in sorted(ROOT.glob("charts/*/charts/*.tgz")):
            with tarfile.open(t) as tf:
                for m in tf.getmembers():
                    f = tf.extractfile(m) if m.isfile() else None
                    if f and any(o in f.read() for o in OLD):
                        bad.append(f"{t.relative_to(ROOT)}:{m.name}")
        self.assertEqual(bad, [], "rebuild with helm dependency update: " + ", ".join(bad))


if __name__ == "__main__":
    unittest.main()
