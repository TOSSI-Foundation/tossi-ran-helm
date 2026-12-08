# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0

"""dApp images come from their registry like every image: a host without docker deploys them (2026-12-06, four)."""
import os
import tempfile

os.environ.setdefault("RAN_AGENT_STATE", tempfile.mkdtemp())
import ran_agent as r  # noqa: E402


class J:
    cancelled = False

    def __init__(self):
        self.lines = []

    def log(self, s):
        self.lines.append(s)


def test_a_dapp_image_is_pulled_and_docker_is_never_run(monkeypatch):
    pulled = []
    monkeypatch.setattr(r.shutil, "which", lambda name: None)          # no docker on this host
    real = r.subprocess.run

    def run(argv, *a, **k):
        assert "docker" not in (argv if isinstance(argv, str) else " ".join(argv)), argv
        return real(argv, *a, **k)
    monkeypatch.setattr(r.subprocess, "run", run)
    monkeypatch.setattr(r, "fetch_image", lambda j, node, img: pulled.append(img) or True)
    j = J()
    img = "docker.io/tossifoundation/tossi-ran-rfsim-du-dapp:910c70d"
    assert r.pull(j, {"images": [img]}, "node1") is True
    assert pulled == [img]


def test_a_local_image_without_docker_says_why(monkeypatch):
    monkeypatch.setattr(r.shutil, "which", lambda name: None)
    j = J()
    assert r.pull(j, {"images": ["localhost/my-dapp:dev"]}, "node1") is False
    assert any("no docker" in x for x in j.lines)
