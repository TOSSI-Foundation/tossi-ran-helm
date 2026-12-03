<!-- SPDX-FileCopyrightText: 2026 TOSSI Foundation -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# TOSSI RAN RU emulator

Emulates an O-RAN 7.2x radio unit (O-RU) so a split 7.2 gNB can be tested without one: the
OCUDU-RAN `ru_emulator` checks the gNB's downlink C-plane and U-plane against its reception
windows, answers uplink C-plane with U-plane, and answers PRACH C-plane with a real PRACH
preamble the gNB must detect. It prints a KPI table every second: packets on time, early and late
per plane, sequence errors, corrupt frames, packets sent.

Derived from the upstream `ru-emulator` chart 2.5.3
([ocudu_helm](https://gitlab.com/ocudu/ocudu_elements/ocudu_helm) @ `1e934ea`). Differences:

- **Raw-socket fronthaul** on a host interface, besides the upstream DPDK NIC: `hostNetwork`, root
  with `NET_RAW`/`NET_ADMIN`, checked at render time.
- **Free-form config** (`config."ru_emulator.yml"`), so every option of the emulator works,
  including those the upstream template does not list (`prach_inject_real_preamble`,
  `enable_promiscuous`, SRS replay).
- **Image**: `localhost/tossi-ran`, which ships `ru_emulator` next to the gNB.
- Readiness and liveness probes, Recreate strategy, logs on stdout by default.

The defaults pair with tossi-ran's `values-split7_2-ru-emulator.yaml` on one node, joined by the
veth pair of `tools/ofh-veth.sh`:

```bash
sudo tools/ofh-veth.sh up
helm install ru charts/tossi-ran-ru-emulator
helm install gnb charts/tossi-ran -f charts/tossi-ran/values-split7_2-ru-emulator.yaml \
  --set network.bindAddress=<node address facing the core>
tools/k8s-split72-test.sh
kubectl logs -f deploy/ru-tossi-ran-ru-emulator        # KPI table
```

For another gNB config, keep the two in step: bandwidth, VLAN, eAxC IDs (`dl_port_id`,
`ul_port_id`, `prach_port_id`), compression, PRACH format and root/preamble, and MACs; and make the
emulator's `t2a_*` reception windows contain the gNB's `t1a_*` transmit windows. See
`charts/tossi-ran/docs/radio-modes.md` for what the test showed.

With a DPDK NIC, add a `dpdk` section with `eal_args` to the config and either `sriovConfig.enabled`
(a VF from the SR-IOV device plugin, as upstream) or `hostNetwork` with the device passed in; the
upstream entrypoint fills in the VF's PCI address and MAC.

## Parameters

| Key | Default | Description |
|---|---|---|
| `image.repository` / `tag` | `localhost/tossi-ran` / `ubuntu-24.04-avx2-0fc9ea0` | Image with `/usr/local/bin/ru_emulator` |
| `network.hostNetwork` | `true` | Use the host's interfaces; required for raw sockets |
| `podSecurityContext` / `securityContext` | root; `SYS_NICE`, `IPC_LOCK`, `NET_RAW`, `NET_ADMIN` | Raw sockets need root and the two NET capabilities |
| `sriovConfig.enabled` / `extendedResourceName` / `vfCount` | `false` | SR-IOV VF for DPDK |
| `resources` | 2 CPU / 2Gi | The emulator's threads busy-poll |
| `persistence.*` | disabled | Log volume; point `log.filename` into `mountPath` when enabled |
| `config."ru_emulator.yml"` | veth test pair, 20 MHz | Emulator configuration |

## License

BSD-3-Clause-Open-MPI, as the upstream chart. See [LICENSE](LICENSE).
