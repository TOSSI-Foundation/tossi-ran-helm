# Security Configuration Guide

This guide covers security aspects of deploying the TOSSI RAN Helm chart, including Pod Security Standards, the service account, security contexts, and Pod Disruption Budgets.

## Table of Contents

- [Pod Security Standards](#pod-security-standards)
- [Service Account](#service-account)
- [Security Contexts](#security-contexts)
- [Pod Disruption Budget](#pod-disruption-budget)
- [Namespace Security](#namespace-security)
- [Production Best Practices](#production-best-practices)

---

## Pod Security Standards

Kubernetes Pod Security Standards (PSS) define security policies at three levels: Privileged, Baseline, and Restricted.

### Compatibility Matrix

| Security Level | Compatible | Notes |
|---------------|-----------|-------|
| **Privileged** | ✅ Yes | Required by every deployment mode, including the non-privileged SR-IOV default |
| **Baseline** | ❌ No | Baseline allows a fixed list of capabilities that does not include `SYS_NICE`, `IPC_LOCK` or `PERFMON` |
| **Restricted** | ❌ No | Restricted allows no added capability except `NET_BIND_SERVICE` and requires `allowPrivilegeEscalation: false` |

### Required Capabilities

The default security context adds three Linux capabilities:

- `SYS_NICE`: the gNB runs its fronthaul timing, fronthaul I/O and worker threads at `SCHED_FIFO`
  real-time priority. Without it the gNB starts, prints
  `Scheduling priority of thread "..." not changed`, and misses its fronthaul deadlines
  (`Real-time timing worker woke up late`, `dropped late downlink resource grid`).
- `IPC_LOCK`: DPDK maps its hugepage memory for DMA through VFIO. The kernel counts that pinned
  memory, at least one 1 GiB hugepage, against the container's locked-memory limit
  (`RLIMIT_MEMLOCK`) unless the process holds `IPC_LOCK`. Kubernetes cannot set this limit; a
  container inherits it from the container runtime, and a runtime started by systemd inherits
  systemd's default of 8 MiB unless its unit raises it. Without the capability DPDK stops with
  `EAL: Cannot set up DMA remapping, error 12 (Cannot allocate memory)`, and the kernel logs
  `vfio_pin_pages_remote: RLIMIT_MEMLOCK (8388608) exceeded`. Only nodes whose container
  runtime runs with an unlimited locked-memory limit work without it.
- `PERFMON`: the gNB reads the CPU energy counters (RAPL) with `perf_event_open()` for its power
  metrics. The gNB runs without it; only the power metric is missing.

The image carries all three as permitted-only file capabilities on `/usr/local/bin/gnb` (no
effective bit). The gNB starts with whichever of them the container grants and raises them at
startup, so a capability left out of `capabilities.add` only disables what depends on it, as
described above. Older images set the effective bit (`getcap` shows `=ep`); with those, the
kernel refuses to start the binary (`EPERM`) unless the container grants all three.

### Recommended Configuration

**For production:**

Use SR-IOV mode with the minimum-privilege shape (chart default from 3.6.0 onward), in a
namespace that enforces the Privileged level:

```yaml
network:
  hostNetwork: false

sriovConfig:
  enabled: true

podSecurityContext:
  runAsNonRoot: true
  runAsUser: 1000
  runAsGroup: 1000
  fsGroup: 1000

securityContext:
  allowPrivilegeEscalation: true   # required so file caps take effect
  privileged: false
  capabilities:
    drop: ["ALL"]
    add:
      - SYS_NICE
      - IPC_LOCK
      - PERFMON
```

### Prerequisites for the minimum-privilege default

The chart default only works end-to-end when two infra conditions are met. Without them the gNB pod will start but fail at DPDK init or silently fail to transmit.

1. **Image must have file capabilities baked into the `gnb` binary.** The chart-default pod runs as uid=1000. Linux drops inherited capabilities on `execve()` to a non-root uid unless the binary itself declares them via xattrs. The OCUDU Dockerfile includes:
   ```dockerfile
   RUN setcap cap_sys_nice,cap_ipc_lock,cap_perfmon+p /usr/local/bin/gnb
   ```
   Verify in the built image with `getcap /usr/local/bin/gnb` → expect `cap_ipc_lock,cap_sys_nice,cap_perfmon=p`.

   File capabilities only apply while `allowPrivilegeEscalation` is `true`. Setting it to `false` sets `no_new_privs`, and the kernel then ignores file capabilities, so the gNB runs with none of the three.

   The image must also make DPDK/UHD/ROHC libs findable without `LD_LIBRARY_PATH` (setcap triggers ld.so secure mode which strips that env var). Add:
   ```dockerfile
   RUN printf '%s\n' \
         /opt/dpdk/<DPDK_VERSION>/lib/x86_64-linux-gnu \
         /opt/dpdk/<DPDK_VERSION>/lib \
         /opt/uhd/<UHD_VERSION>/lib/x86_64-linux-gnu \
         /opt/uhd/<UHD_VERSION>/lib \
         /opt/rohc/lib \
         > /etc/ld.so.conf.d/tossi-ran.conf \
       && ldconfig
   ```

The OCUDU images are built with these requirements by default, but if using a custom image or older OCUDU image, these steps are necessary.

2. **Node's containerd must enable `device_ownership_from_security_context`.** Without it, `/dev/vfio/<group>` is bind-mounted into the pod as `root:root 0600`, and uid=1000 can't open it. In `/etc/containerd/config.toml` under `[plugins."io.containerd.cri.v1.runtime"]`:
   ```toml
   device_ownership_from_security_context = true
   ```
   Restart containerd. After this, VFIO device nodes exposed to the pod are chown'd to the pod's `runAsUser` / `runAsGroup`.

---

## Health Probes

From chart 3.6.0, the main container uses `tty: true` + `stdin: true` so gNB's stdout is bound to a pseudo-terminal. This makes glibc's stdio line-buffered, so gNB stdout console appears in `kubectl logs` in real time instead of sitting in a block buffer until a subscriber connects.

| Field | Default (liveness) | Default (readiness) | Meaning |
|---|---|---|---|
| `enabled` | `true` | `true` | Install the probe |
| `initialDelaySeconds` | `90` | `15` | Delay before first check |
| `periodSeconds` | `30` | `5` | How often to probe |
| `timeoutSeconds` | `1` | `1` | How long a single check may take |
| `failureThreshold` | `3` | `30` | Consecutive failures before "unhealthy" |
| `successThreshold` | `1` | `1` | Consecutive successes to flip back |

---

## Service Account

Nothing in the gNB pod (`entrypoint.sh`, the `gnb` binary) uses the Kubernetes API.
The chart therefore creates a ServiceAccount of its own for the pod, named after the
release, and:

- **mounts no token**: `automountServiceAccountToken: false` on the ServiceAccount and
  on the pod spec, so a compromised container holds no credential for the API;
- **binds no Role**: there is no Role or RoleBinding, so the account can do nothing in
  the API even if a token were obtained.

A dedicated account, rather than the namespace's `default`, keeps the gNB apart from
every other pod in the namespace: a Role bound to `default` by another chart or an
operator never applies to it, the API server's audit log attributes calls to the gNB
alone, and policies keyed to a workload's identity (RBAC, service-mesh authorization,
cloud IAM bindings) can target it. CIS Kubernetes Benchmark 5.1.5 asks for exactly this.

`serviceAccount.annotations` adds annotations to the account, for example a cloud
identity binding:

```yaml
serviceAccount:
  annotations:
    eks.amazonaws.com/role-arn: arn:aws:iam::123456789012:role/gnb
```

A sidecar that needs the Kubernetes API is a change to the chart, not a value: it
would need the token mounted on that container and a Role for what it reads. Open an
issue describing the use case.

---

## Security Contexts

The chart supports two security context configurations based on the deployment mode.

### Mode 1: SR-IOV with vfio-pci (Recommended)

**Use when**: `hostNetwork: false` and `sriovConfig.enabled: true`

```yaml
podSecurityContext:
  runAsNonRoot: true
  runAsUser: 1000
  runAsGroup: 1000
  fsGroup: 1000

securityContext:
  allowPrivilegeEscalation: true   # required for file caps on execve
  privileged: false
  capabilities:
    drop: ["ALL"]
    add:
      - SYS_NICE      # SCHED_FIFO real-time threads
      - IPC_LOCK      # DPDK DMA memory pinned through VFIO
      - PERFMON       # RAPL power metric; optional
```

**Advantages:**
- ✅ Non-root (uid 1000), drops ALL and adds only the three capabilities above
- ✅ No privileged mode
- ✅ NetworkPolicy support

**Requirements:**
- vfio-pci driver loaded; IOMMU enabled in BIOS
- SR-IOV Device Plugin configured
- A namespace that enforces the Privileged Pod Security level (see [Required Capabilities](#required-capabilities))
- **Image has** `setcap cap_sys_nice,cap_ipc_lock,cap_perfmon+p /usr/local/bin/gnb`
- **Node's containerd has** `device_ownership_from_security_context = true`

See the "Prerequisites for the minimum-privilege default" section above for details on the last two items. See [network-modes.md](network-modes.md) and [sriov-setup.md](sriov-setup.md) for network/SR-IOV setup.

With O1, the o1-adapter and netconf-server sidecars also run as uid 1000; `values-o1.yaml` adds the pod sysctl `net.ipv4.ip_unprivileged_port_start: "0"` so the netconf-server can bind port 830 (see [o1.md](o1.md)).

### Mode 2: Host Network (Fallback)

**Use when**: `hostNetwork: true` and `sriovConfig.enabled: false`

```yaml
securityContext:
  privileged: true
  capabilities:
    add:
      - SYS_NICE
      - NET_ADMIN
```

**Advantages:**
- ✅ Simpler setup (no SR-IOV configuration)
- ✅ Direct hardware access

**Disadvantages:**
- ❌ Requires privileged mode
- ❌ Only compatible with Privileged PSS
- ❌ NetworkPolicy bypassed
- ❌ Reduced security isolation

### Pod-Level Security Context

Optional pod-level security context:

```yaml
podSecurityContext:
  runAsNonRoot: true
  runAsUser: 1000
  runAsGroup: 1000
  fsGroup: 1000
```

**Note**: Pod-level security may conflict with privileged container requirements. Test thoroughly.

---

## Pod Disruption Budget

Pod Disruption Budgets (PDB) ensure application availability during voluntary disruptions like node drains and cluster upgrades.

### Configuration

```yaml
podDisruptionBudget:
  enabled: true
  minAvailable: 0
  unhealthyPodEvictionPolicy: AlwaysAllow
```

### Key Parameters

#### `minAvailable` vs `maxUnavailable`

Use **only one** of these:

- **`minAvailable: 0`** (Recommended for single replica)
  - Allows all pods to be disrupted
  - Doesn't block node maintenance
  - Appropriate for stateless or single-instance workloads

- **`maxUnavailable: 1`** (For multi-replica)
  - Allows one pod to be unavailable at a time
  - Ensures at least N-1 pods remain available

#### `unhealthyPodEvictionPolicy`

Controls how unhealthy pods are handled during eviction:

- **`AlwaysAllow`** (Default, **Recommended for Production**)
  - Unhealthy pods can be evicted
  - Prevents stuck pods from blocking cluster operations
  - Allows self-healing (new pods can replace failed ones)
  - Required by many cloud-native compliance frameworks

- **`IfHealthyBudget`** (Not recommended)
  - Protects unhealthy pods
  - May block node drains if all pods are unhealthy
  - Can cause cluster maintenance issues

---

## Namespace Security

### Pod Security Standards Labels

Both deployment modes need a namespace that enforces the Privileged level: host network mode
runs a privileged container, and SR-IOV mode adds capabilities that Baseline rejects (see
[Required Capabilities](#required-capabilities)).

```bash
kubectl create namespace tossi-ran
kubectl label namespace tossi-ran \
  pod-security.kubernetes.io/enforce=privileged \
  pod-security.kubernetes.io/audit=privileged \
  pod-security.kubernetes.io/warn=privileged \
  --overwrite
```

### NetworkPolicy Isolation

Enable NetworkPolicies for additional network-level security:

```yaml
networkPolicy:
  enabled: true
```

**Note**: Only effective when `hostNetwork: false`. See [networkpolicy.md](networkpolicy.md) for details.

---

## Security Best Practices

### 1. Keep the Pod Off the Default Service Account

The chart's ServiceAccount carries no token and no Role; leave it that way. If a
cluster policy requires every workload to name its account (CIS 5.1.5), the chart
already complies.

### 2. Prefer Non-Privileged Mode

Use SR-IOV with vfio-pci whenever possible:

```yaml
network:
  hostNetwork: false
sriovConfig:
  enabled: true
securityContext:
  allowPrivilegeEscalation: true   # file capabilities need it
  privileged: false
```

### 3. Enable Pod Disruption Budget

Protect against disruptions:

```yaml
podDisruptionBudget:
  enabled: true
  unhealthyPodEvictionPolicy: AlwaysAllow
```

### 4. Apply NetworkPolicies

Restrict network traffic (when using CNI):

```yaml
networkPolicy:
  enabled: true
```

### 5. Define Resource Limits

Prevent resource exhaustion:

```yaml
resources:
  limits:
    cpu: 12
    memory: 16Gi
  requests:
    cpu: 12
    memory: 16Gi
```

### 6. Use Namespace Isolation

Deploy in a dedicated namespace, so the Privileged level the gNB needs applies to nothing else:

```bash
kubectl create namespace tossi-ran
kubectl label namespace tossi-ran pod-security.kubernetes.io/enforce=privileged
```

### 7. Regular Security Audits

```bash
# Check security contexts
kubectl get pod -n tossi-ran -o jsonpath='{.items[*].spec.containers[*].securityContext}'

# Verify the gNB's service account can do nothing in the API
kubectl auth can-i --list --as=system:serviceaccount:tossi-ran:<release>-tossi-ran -n tossi-ran

# Check NetworkPolicies
kubectl get networkpolicy -n tossi-ran
```

---

## Troubleshooting

### Pod Fails to Start (Security Context Issues)

**Symptom**: Pod in `CreateContainerError` or `CrashLoopBackOff`

**Check**:
```bash
kubectl describe pod <pod-name> -n tossi-ran
kubectl logs <pod-name> -n tossi-ran
```

**Common causes**:
1. Missing capabilities
2. Incorrect privileged setting
3. Pod Security Standards violation

**Solution**: Match security context to deployment mode (see [Security Contexts](#security-contexts)).

### "Forbidden" or "no token" Errors from a Sidecar

**Symptom**: a sidecar added to the pod reports `Forbidden` from the Kubernetes API, or
finds no token under `/var/run/secrets/kubernetes.io/serviceaccount`.

**Cause**: the chart mounts no token and binds no Role, because nothing it ships uses
the API.

**Solution**: a sidecar that needs the API is a chart change (a token mounted on that
container and a Role for what it reads), not a value; open an issue describing the use
case.

### Node Drain Blocked by PDB

**Symptom**: `kubectl drain` hangs or reports PDB violation

**Check**:
```bash
kubectl get pdb -n tossi-ran
kubectl describe pdb <pdb-name> -n tossi-ran
```

**Solution**: 
- Ensure `minAvailable: 0` for single-replica deployments
- Set `unhealthyPodEvictionPolicy: AlwaysAllow`
- Check pod health status

---

## Additional Resources

- [Kubernetes Pod Security Standards](https://kubernetes.io/docs/concepts/security/pod-security-standards/)
- [RBAC Documentation](https://kubernetes.io/docs/reference/access-authn-authz/rbac/)
- [Pod Disruption Budgets](https://kubernetes.io/docs/tasks/run-application/configure-pdb/)
- [Security Context Configuration](https://kubernetes.io/docs/tasks/configure-pod-container/security-context/)
- [Network Modes Documentation](network-modes.md)
- [SR-IOV Setup Guide](sriov-setup.md)
- [NetworkPolicy Configuration](networkpolicy.md)
