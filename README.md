<!-- SPDX-FileCopyrightText: 2026 TOSSI Foundation -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

<p align="center">
  <img src="docs/images/tossi_logo.webp" width="96" alt="TOSSI logo">
</p>

<h1 align="center">TOSSI RAN Helm</h1>

<p align="center">
  Helm charts, container images and a deploy agent that run TOSSI RAN on Kubernetes.
</p>

<p align="center">
  <a href="https://github.com/TOSSI-Foundation/TOSSI-RAN-dApp"><b>TOSSI RAN</b></a>
  &nbsp;·&nbsp;
  <a href="https://tossi.org/docs/">Documentation</a>
  &nbsp;·&nbsp;
  <a href="#getting-started">Getting started</a>
</p>

## Overview

This repository deploys [TOSSI RAN](https://github.com/TOSSI-Foundation/TOSSI-RAN-dApp) (gNB, CU and DU) on a
Kubernetes cluster and connects it to an external 5G core such as TOSSI Core. It contains:

- Helm charts for the gNB, the CU, the DU, an O-RU emulator, simulated UEs and test beds;
- the Dockerfiles and build scripts of the images the charts use;
- the RAN deploy agent, which deploys and runs RAN stacks for the RAN Deploy tab of TOSSI NMS.

The `tossi-ran`, `tossi-ran-cu`, `tossi-ran-du` and `tossi-ran-ru-emulator` charts are based on the OCUDU Helm charts
([ocudu_helm](https://gitlab.com/ocudu/ocudu_elements/ocudu_helm), Software Radio Systems). The `tossi-ran` chart is
derived from the `ocudu-gnb` chart 3.15.0, and the features of that chart (SR-IOV, DPDK and hugepages, CPU pinning,
O1, IPsec, NetworkPolicy, LoadBalancer N2/N3) work unchanged.

## Charts

| Chart | Description |
|---|---|
| `tossi-ran` | gNB (CU and DU in one pod) with a radio selected by `radio.mode` |
| `tossi-ran-cu` | CU (`ocu`, CU-CP and CU-UP): N2/N3 to the core, F1 to one or more DUs |
| `tossi-ran-du` | DU (`odu`) with the same radios as `tossi-ran`, connected to a `tossi-ran-cu` over F1 |
| `tossi-ran-ru-emulator` | O-RU emulator to test a split 7.2x gNB over Open Fronthaul, on a DPDK NIC or a host interface |
| `tossi-ran-rfsim-testbed` | gNB (or CU and DU) with the RF simulator and simulated OAI UEs, wired together for end-to-end tests without radio hardware |
| `oai-nrue-rfsim` | Simulated 5G NR UEs (OAI nr-uesoftmodem over the RF simulator), one pod per UE |
| `srsue-zmq` | Simulated 5G NR UE (srsUE from srsRAN 4G) over ZeroMQ |
| `tossi-ptp` | PTP for a split 7.2x node (`ptp4l` on the fronthaul port, `phc2sys` for the system clock) |
| `leo-tracker` | The TOSSI RAN LEO tracker (`scripts/leo_tracker.py`) for an NTN run of the test bed |
| `tossi-isac-sim` | The TOSSI ISAC simulation service (Sionna on a GPU) |
| `isac-node` | ISAC node: OAI nr-uesoftmodem with a CSI-RS sensing tap on a USRP |

Each of the main charts has its own README with its parameters, and `charts/tossi-ran/docs/` has guides for the radio
modes, SR-IOV, hugepages, network modes, security, O1, IPsec and storage.

### Radio modes

`tossi-ran` and `tossi-ran-du` drive one of four radios, selected with `radio.mode`:

| `radio.mode` | Radio | UEs |
|---|---|---|
| `rfsim` (default) | OAI RF simulator, IQ samples over TCP | simulated OAI UEs (`oai-nrue-rfsim`) |
| `zmq` | ZeroMQ, IQ samples over TCP | one simulated srsUE (`srsue-zmq`) |
| `split8` | USRP over UHD (B210, X310, N310) | real UEs |
| `split7_2` | O-RAN 7.2x fronthaul to an O-RU or the RU emulator (SR-IOV and DPDK, or a kernel interface) | real UEs |

Each mode has a values file (`values-zmq.yaml`, `values-split8-b210.yaml`, `values-split7_2-dpdk.yaml`, ...). The chart
refuses to render when the gNB configuration drives another radio or the pod lacks what the radio needs, so a mismatch
fails at `helm install`. Further values files enable O1 (`values-o1.yaml`), dApps over the RF simulator
(`values-dapp-rfsim.yaml`) and sensing with TOSSI SenF (`values-senf-sensing.yaml`).

## Getting started

The charts install from this repository. The core address and the cell identity are set with `core.amfAddr`,
`core.plmn`, `core.tac`, `core.sst` and `core.sd`.

```sh
# RF simulator gNB with 4 OAI UEs
helm install gnb charts/tossi-ran
helm install ue charts/oai-nrue-rfsim --set rfsim.serverAddr=gnb-tossi-ran-rfsim --set replicaCount=4

# ZeroMQ, with one srsUE
helm install gnb charts/tossi-ran -f charts/tossi-ran/values-zmq.yaml
helm install ue charts/srsue-zmq

# split 7.2x, O-RU through SR-IOV VFs and DPDK
helm install gnb charts/tossi-ran -f charts/tossi-ran/values-split7_2-dpdk.yaml --set core.amfAddr=<AMF>

# split 7.2x against the RU emulator on one node, no NIC needed
sudo tools/ofh-veth.sh up
helm install ru charts/tossi-ran-ru-emulator
helm install gnb charts/tossi-ran -f charts/tossi-ran/values-split7_2-ru-emulator.yaml \
  --set network.bindAddress=<node address facing the core>
tools/k8s-split72-test.sh
```

The example cells in the values files come from the OCUDU example configurations. For a real radio, set the frequency
you are licensed for, the gains of your RF path, and the O-RU parameters (MAC, VLAN, eAxC IDs, compression, timing)
from the O-RU vendor guide.

## RAN deploy agent

`agent/` holds the RAN deploy agent. It deploys the stacks listed in `agent/stacks.yaml` from these charts, checks them
against what the cluster offers, and runs their lifecycle (pull, deploy, status, logs, stop) through an HTTP API under
`/api/deploy`. Its chat uses an LLM (the Anthropic API or an OpenAI-compatible server) that changes nothing without the
operator's approval. It needs Python 3.10 or later, `kubectl` and `helm` with a kubeconfig for the cluster:

```sh
python3 -m venv ~/.local/state/tossi-ran-agent/venv
~/.local/state/tossi-ran-agent/venv/bin/pip install -r agent/requirements.txt
TOSSI_RAN_DEPLOY_TOKEN=<secret> ~/.local/state/tossi-ran-agent/venv/bin/python agent/ran_agent.py
python3 agent/test_agent.py        # checks that need no cluster
```

See [agent/README.md](agent/README.md) for the settings and the API.

## Build from source

The charts use prebuilt TOSSI RAN images. To build them yourself:

- `tools/build-images.sh -s <TOSSI RAN repository or bundle>` builds `tossi-ran` (gNB, CU, DU and `ru_emulator` with
  the RF simulator, ZeroMQ, UHD and DPDK drivers), `srsue-zmq` and `oai-nrue-rfsim`. Use `-k` to import them into k3s
  and `-m x86-64-v4` for AVX-512 hosts.
- `images/tossi-ran-images/` builds the full set of TOSSI RAN images, including the FAPI split, GPU PRACH and inline
  GPU variants, with `python3 build.py gen`, `builder`, `build`, `check` and `push`. The GPU builds need NVIDIA MathDx,
  which is not included. See [images/tossi-ran-images/README.md](images/tossi-ran-images/README.md).

To set your own image, use `image.repository` and `image.tag`.

### Tests

| Script | Checks |
|---|---|
| `tools/chart-checks.sh` | Offline: `helm lint`, renders every values file, tries each refused combination and parses every rendered config with `gnb --dryrun` |
| `tools/k8s-e2e.sh` | Every simulated UE registers, then ping and iperf3 run through each UE |
| `tools/k8s-rfsim-regression.sh`, `tools/k8s-split72-test.sh` | RF simulator and split 7.2x tests on a cluster |
| `tools/rfsim-ho.sh`, `tools/ntn-ho.sh` | Xn handover between two gNBs over the RF simulator, terrestrial and LEO |

## Project layout

```text
charts/     Helm charts (see Charts)
images/     Dockerfiles of the gNB, UE, ISAC, ML training, node host and xFAPI images, and the TOSSI RAN image build
agent/      RAN deploy agent, its stack list and tests
tools/      image build, chart checks, Kubernetes tests and fronthaul helpers
ocudu/      gNB configurations and scripts copied from TOSSI RAN
patches/    patches to the TOSSI RAN source, applied by images/tossi-ran
```

## License

Files written by the TOSSI Foundation are licensed under the Apache License, Version 2.0 (see [LICENSE](LICENSE)). The
`tossi-ran`, `tossi-ran-cu`, `tossi-ran-du` and `tossi-ran-ru-emulator` charts contain OCUDU Helm chart files under the
BSD-3-Clause-Open-MPI licence (the `LICENSE` file in each of these charts). Each file states its licence, and
[NOTICE](NOTICE) lists the other components. The images built by `images/` contain OpenAirInterface and srsRAN 4G
software under their own licences, which apply to anyone who distributes those images.

## References

| Project | Use in this repository | Licence |
|---|---|---|
| [ocudu_helm](https://gitlab.com/ocudu/ocudu_elements/ocudu_helm) (Software Radio Systems) | Upstream of the `tossi-ran`, `tossi-ran-cu`, `tossi-ran-du` and `tossi-ran-ru-emulator` charts | BSD-3-Clause-Open-MPI |
| [OCUDU](https://gitlab.com/ocudu/ocudu) | Base of TOSSI RAN; gNB configurations in `ocudu/configs/` | BSD-3-Clause-Open-MPI |
| [ocudu-dapp-platform](https://gitlab.com/ocudu/work_groups/wg2_ai_ran/ocudu-dapp-platform) (DeepSig Inc.) | dApp package manifest schema (`agent/dapp/`) | BSD-3-Clause-Clear |
| [TOSSI RAN](https://github.com/TOSSI-Foundation/TOSSI-RAN-dApp) | gNB, CU, DU and RU emulator in the images | BSD-3-Clause-Open-MPI, Apache-2.0 |
| [tossi-senf](https://github.com/TOSSI-Foundation/tossi-senf) | Sensing function used by `values-senf-sensing.yaml` | Apache-2.0 |
| OpenAirInterface | nr-uesoftmodem and RF simulator in the UE and ISAC images (not in this repository) | OAI Public License (CSSL) |
| srsRAN 4G | srsUE in the `srsue-zmq` image (not in this repository) | AGPL-3.0 |
| O-RAN.WG4.CUS | O-RAN Open Fronthaul (split 7.2x) | Specification |
| 3GPP TS 38.473 | F1 Application Protocol (CU and DU charts) | Specification |
| 3GPP TS 38.413 | NG Application Protocol (N2 to the AMF) | Specification |
