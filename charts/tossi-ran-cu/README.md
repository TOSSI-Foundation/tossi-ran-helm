<!-- SPDX-FileCopyrightText: 2026 TOSSI Foundation -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# tossi-ran-cu: TOSSI RAN CU

The CU (`ocu`: CU-CP and CU-UP, with RRC, PDCP, SDAP) of a split TOSSI RAN gNB. It connects to
the 5G core over N2 (AMF) and N3 (UPF) and serves one or more [tossi-ran-du](../tossi-ran-du) over F1.
No radio, no real-time PHY: no devices, privileges or isolated cores.

Derived from the official `ocudu-cu` chart 1.15.0
([ocudu_helm](https://gitlab.com/ocudu/ocudu_elements/ocudu_helm) @ `1e934ea`). Its templates, values,
Services (N2, N3, F1-C, F1-U), O1 and IPsec are unchanged apart from the names.

## Quick start

```bash
helm install cu charts/tossi-ran-cu --set core.amfAddr=<AMF N2 address>
helm install du charts/tossi-ran-du --set f1.cuAddr=cu-tossi-ran-cu-f1c

# OAI CN5G docker compose on the same node: N2/N3 from the node's address on its bridge
helm install cu charts/tossi-ran-cu --set network.hostNetwork=true --set network.bindAddress=192.168.70.129
```

## Addresses

| Interface | Binds to | Set by |
|---|---|---|
| N2 (`cu_cp.amf.bind_addr`), N3 (`cu_up.ngu.socket`) | `network.bindAddress`, else the pod IP | the entrypoint, as upstream; upstream skips it with hostNetwork, here `network.bindAddress` applies in either mode |
| F1-C (`cu_cp.f1ap.bind_addrs`), F1-U (`cu_up.f1u.socket`) | `f1.bindAddress`, else the pod IP | the entrypoint, unless the config sets them |

F1 stays on the pod address when `network.bindAddress` moves N2/N3 to a core-facing one: DUs
reach the CU through its F1-C Service `<release>-tossi-ran-cu-f1c`, which leads to the pod. F1-U
binds port 2151 because N3 holds 2152 on the same address; tossi-ran-du sends to 2151.

`core.amfAddr`, `core.plmn`, `core.tac`, `core.sst`, `core.sd` override the AMF address and the
tracking area in the config. The DUs' cells must be in that tracking area: give them the same
`core.*` values.

## What differs from ocudu-cu

| Area | ocudu-cu 1.15.0 | tossi-ran-cu |
|---|---|---|
| Image | `registry.gitlab.com/ocudu/ocudu/images/cu` | `adityagairola23/tossi-ran-cu` |
| F1 addresses | in the config, by hand | filled in by the entrypoint (`f1.bindAddress`, else the pod IP) |
| N2/N3 with hostNetwork | not injected | `network.bindAddress` |
| Capabilities | adds SYS_NICE | adds SYS_NICE and IPC_LOCK: the `ocu` binary's file capabilities (upstream's image sets both), without which exec fails with EPERM |
| `core.*`, `logLevel` | none | override AMF address, tracking area, `log.all_level` |
| Default config | loopback addresses, AMF 127.0.1.100 | AMF 192.168.70.132 (OAI CN5G docker compose), PLMN 00101, TAC 1, F1-U on 2151 |
| Timestamped log folders | whenever `persistence.preserveOldLogs` (default true) | only with `persistence.enabled`: an emptyDir loses them anyway, and the log keeps one path for the test tools |
| Names | `/var/log/ocudu`, `ocudu-*` | `/var/log/tossi-ran`, `tossi-ran-*` |

## License

BSD-3-Clause-Open-MPI, as `ocudu-cu`. See [LICENSE](LICENSE).
