# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0

"""The agent's own image download: image names, platform choice, progress lines."""
import os
import subprocess

import tempfile
os.environ["TOSSI_RAN_VAR"] = tempfile.mkdtemp()
import ran_agent as r  # noqa: E402


def test_image_names_resolve_to_their_registry():
    assert r.image_ref("docker.io/tossifoundation/tossi-isac-sim:2.2-20261124") == (
        "https://registry-1.docker.io", "tossifoundation/tossi-isac-sim", "2.2-20261124")
    assert r.image_ref("busybox") == ("https://registry-1.docker.io", "library/busybox", "latest")
    assert r.image_ref("curlimages/curl:8.11.1") == ("https://registry-1.docker.io", "curlimages/curl", "8.11.1")
    assert r.image_ref("ghcr.io/org/app@sha256:ab") == ("https://ghcr.io", "org/app", "sha256:ab")
    assert r.image_ref("registry.local:5000/x/y:2") == ("https://registry.local:5000", "x/y", "2")


def test_the_linux_image_of_the_node_arch_is_picked():
    idx = {"manifests": [{"digest": "a", "platform": {"os": "unknown", "architecture": "unknown"}},
                         {"digest": "b", "platform": {"os": "linux", "architecture": "arm64"}},
                         {"digest": "c", "platform": {"os": "linux", "architecture": "amd64"}}]}
    assert r.pick_manifest(idx)["digest"] == "c"
    assert r.pick_manifest(idx, "arm64")["digest"] == "b"
    assert r.pick_manifest(idx, "s390x") is None


def test_progress_says_how_much_how_fast_and_how_long():
    assert r.fetch_progress(1_240_000_000, 4_010_000_000, 310_000) == \
        "1.24 GB of 4.01 GB (30%), 0.31 MB/s, about 2 h 28 min left"
    assert r.fetch_progress(50_000_000, 4_010_000_000, 0) == "50 MB of 4.01 GB (1%)"
    assert r.fetch_progress(3_900_000_000, 4_000_000_000, 1_000_000).endswith("about 1 min left")


def test_the_download_script_is_valid_sh():
    assert subprocess.run(["sh", "-n"], input=r.FETCH_SH, text=True).returncode == 0


def test_layers_spread_over_lanes_of_about_equal_size():
    got = r.lanes([("a", 100), ("b", 60), ("c", 50), ("d", 30), ("e", 10)], 2)
    assert got == "a:100,d:30;b:60,c:50,e:10"
    assert r.lanes([("a", 5)]) == "a:5"
    assert r.lanes([("a", 5), ("b", 4)], 4) == "a:5;b:4"


def _pod(phase, reason=""):
    return {"status": {"phase": phase, "containerStatuses": [{"state": {"waiting": {"reason": reason}} if reason else {"running": {}}}]}}


def test_only_an_isac_pod_stuck_on_its_image_is_paused():
    assert r.isac_pull_stuck([_pod("Pending", "ImagePullBackOff")])
    assert r.isac_pull_stuck([_pod("Pending", "ErrImagePull")])
    assert not r.isac_pull_stuck([_pod("Running")])                     # the service running a live run: untouched
    assert not r.isac_pull_stuck([_pod("Pending", "ContainerCreating")])
    assert not r.isac_pull_stuck([])                                    # nothing deployed



def _svc(image, gpu=False, privileged=None):
    c = {"image": image, "resources": {"limits": {"nvidia.com/gpu": 1}} if gpu else {}}
    if privileged is not None:
        c["securityContext"] = {"privileged": privileged}
    return {"spec": {"containers": [c]}}


def test_an_old_or_unprivileged_gpu_isac_service_is_stale():
    assert r.isac_service_stale([_svc(r.ISAC_SIM_IMAGE, gpu=True, privileged=True)]) == ""
    assert r.isac_service_stale([_svc(r.ISAC_SIM_IMAGE)]) == ""                       # CPU only: no privilege needed
    assert "runs docker.io/x/tossi-isac-sim:2.3" in r.isac_service_stale([_svc("docker.io/x/tossi-isac-sim:2.3")])
    assert "not privileged" in r.isac_service_stale([_svc(r.ISAC_SIM_IMAGE, gpu=True)])
    assert r.isac_service_stale([]) == ""                                              # none runs: nothing to upgrade


def test_the_running_list_reads_every_cluster_and_names_the_address():
    import json
    view = {"clusters": [{"name": "a", "cluster": {"server": "https://192.0.2.11:6443"}}],
            "contexts": [{"name": "192-0-2-11", "context": {"cluster": "a"}}]}
    rel = r.releases(next(s for s in r.STACKS.values() if s["group"] == "ISAC"))[0]
    nodes = {"items": [{"status": {"addresses": [{"type": "InternalIP", "address": "192.0.2.11"}]}}]}
    answers = {"config": json.dumps(view), "list": json.dumps([{"name": rel, "status": "deployed"}]), "nodes": json.dumps(nodes)}
    real = r.run
    r.run = lambda argv, *a, **kw: (0, next(v for k_, v in answers.items() if k_ in argv), "")
    r._run_cache.update(t=0)
    try:
        got = r.running_everywhere()
    finally:
        r.run = real
    assert got and all(x["server"] == "192-0-2-11" and x["address"] == "192.0.2.11" and x["state"] == "deployed" for x in got)
    assert any(x["group"] == "ISAC" for x in got)

def test_images_built_for_avx512_are_found_unless_their_avx2_build_is_used():
    imgs = ["docker.io/tossifoundation/tossi-ran-cu:avx2", "docker.io/tossifoundation/tossi-ran-rfsim-du-sionna:ba333-rfsimfix-avx2",
            "docker.io/tossifoundation/isac-node:7e46491146", "docker.io/library/busybox:1.36",
            "docker.io/tossifoundation/tossi-ran-commercial-du:latest", "docker.io/tossifoundation/tossi-isac-sim:2.3-20261125"]
    assert r.avx512_only(imgs) == ["docker.io/tossifoundation/isac-node:7e46491146",
                                   "docker.io/tossifoundation/tossi-ran-commercial-du:latest"]


def test_the_post_renderer_swaps_only_images_with_an_avx2_build():
    src = ('- image: "docker.io/tossifoundation/tossi-ran-cu:latest"\n'
           '- image: docker.io/tossifoundation/isac-node:7e46491146\n'
           '- image: docker.io/tossifoundation/tossi-ran-commercial-du:latest\n'
           '- image: docker.io/library/busybox:1.36\n')
    out = subprocess.run([os.path.join(os.path.dirname(os.path.abspath(__file__)), "avx2-images.sh")], input=src,
                         text=True, capture_output=True).stdout
    assert out.splitlines() == ['- image: "docker.io/tossifoundation/tossi-ran-cu:avx2"',
                                '- image: docker.io/tossifoundation/isac-node:7e46491146-avx2',
                                '- image: docker.io/tossifoundation/tossi-ran-commercial-du:latest',
                                '- image: docker.io/library/busybox:1.36']
    assert "--post-renderer" in r.PREAMBLE and "CPU_AVX2" in r.PREAMBLE


def test_the_rfsimfix_du_maps_to_its_avx2_build_from_the_latest_source():
    out = subprocess.run([os.path.join(os.path.dirname(os.path.abspath(__file__)), "avx2-images.sh")],
                         input='- image: "docker.io/tossifoundation/tossi-ran-rfsim-du-sionna:ba333-rfsimfix"\n',
                         text=True, capture_output=True).stdout
    assert out.strip() == '- image: "docker.io/tossifoundation/tossi-ran-rfsim-du-sionna:073c1e279b-avx2"'
