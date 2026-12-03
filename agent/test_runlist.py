# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0

"""The Running list (runlist.py): python3 agent/test_runlist.py"""
import runlist as r

STACKS = {"rfsim-gnb": {"rel": "rfsim"}, "rfsim-cu-du": {"rel": "rfsim"}, "isac-live-sim": {"rel": "isac-node isac-sim"},
          "seven-path": {"rel": "cu du"}}


def test_two_contexts_of_one_cluster_are_one_server_and_the_node_name_wins():
    view = {"clusters": [{"name": "a", "cluster": {"server": "https://192.0.2.11:6443"}},
                         {"name": "b", "cluster": {"server": "https://192.0.2.14:6443"}}],
            "contexts": [{"name": "host", "context": {"cluster": "a"}}, {"name": "192-0-2-11", "context": {"cluster": "a"}},
                         {"name": "192-0-2-14", "context": {"cluster": "b"}}]}
    assert r.clusters(view) == ["192-0-2-11", "192-0-2-14"]
    assert r.clusters({"clusters": [{"name": "a", "cluster": {"server": "s"}}], "contexts": [{"name": "host", "context": {"cluster": "a"}}]}) == ["host"]


def test_a_shared_release_goes_to_the_stack_that_installed_it_last():
    got = r.stacks_on({"rfsim", "isac-node", "other"}, STACKS, {"rfsim": "rfsim-cu-du"})
    assert got == {"isac-live-sim": ["isac-node"], "rfsim-cu-du": ["rfsim"]}
    assert set(r.stacks_on({"rfsim"}, STACKS, {})) == {"rfsim-gnb", "rfsim-cu-du"}


def test_one_word_per_stack():
    assert r.state_of(["deployed", "deployed"], False) == "deployed"
    assert r.state_of(["deployed", "failed"], False) == "failed"
    assert r.state_of(["pending-upgrade"], False) == r.state_of(["deployed"], True) == "deploying"


if __name__ == "__main__":
    for n, f in list(globals().items()):
        if n.startswith("test_"):
            f()
            print("ok", n)
