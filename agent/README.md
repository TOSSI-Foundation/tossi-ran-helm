<!-- SPDX-FileCopyrightText: 2026 TOSSI Foundation -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# TOSSI RAN deploy agent

Deploys TOSSI RAN stacks (`stacks.yaml`) on a Kubernetes cluster from this package's charts and the TOSSI RAN images,
checks them against what the cluster offers, runs their lifecycle (pull, deploy, status, logs, stop), and answers the
operator through an LLM that changes nothing without the operator's approval. The NMS's RAN Deploy tab talks to it.

Needs, on the machine it runs on: Python 3.10+, `kubectl` and `helm` with a kubeconfig for the cluster, and
`pip install -r agent/requirements.txt`. It runs anywhere that reaches the cluster's API. Two cases need it on a
cluster node: a local-only image (imported from that host's docker), and the inter-gNB NTN handover (its script reads
the gNB logs on the node).

    python3 -m venv ~/.local/state/tossi-ran-agent/venv
    ~/.local/state/tossi-ran-agent/venv/bin/pip install -r agent/requirements.txt
    TOSSI_RAN_DEPLOY_TOKEN=<secret> ~/.local/state/tossi-ran-agent/venv/bin/python agent/ran_agent.py
    python3 agent/test_agent.py        # the checks that need no cluster

Settings (the module docstring of `ran_agent.py` lists the environment). Per stack, everything else is found on the
cluster and can be overridden with `PUT /api/deploy/stacks/<stack>/settings`:
- core: `CORE` (a found core), `AMF`, `PLMN`, `TAC`, `SST`, `SD`, `DNN`;
- UEs: `UE_KEY`, `UE_OPC`, `UE_IMSI_BASE`, `UE_IMAGE`;
- placement: `NODE`, `BIND`, `BIND2`;
- images: `REGISTRY`, `TAG`;
- site: `SITE_VALUES`.

API (`/api/deploy`): `stacks`, `stacks/<s>/{check,build,deploy,stop}` (jobs), `stacks/<s>/report` (the check, as
data), `stacks/<s>/status`, `stacks/<s>/configs`, `jobs[/<id>[/cancel]]`, `env`, `targets` (kubeconfig contexts),
`agent` (the chat: `message`, `decide`, `stop`, `reset`, `llm`).

The LLM is set with `PUT /api/deploy/agent/llm` (kept in `$TOSSI_RAN_VAR/llm.json`): `{"provider": "anthropic"}`
with an API key, or any OpenAI-compatible server, e.g.
`{"provider": "openai", "base_url": "http://<host>:8084/v1", "model": "qwen3-coder-next"}`.

`KNOWLEDGE.md` holds what running every stack taught us. The LLM reads it, and `check()` encodes most of it.
