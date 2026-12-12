{{/*
SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
SPDX-License-Identifier: BSD-3-Clause-Open-MPI
*/}}

{{/*
Expand the name of the chart.
*/}}
{{- define "tossi-ran-du.name" -}}
{{- default .Chart.Name .Values.nameOverride | trunc 63 | trimSuffix "-" }}
{{- end }}

{{/*
Create a default fully qualified app name.
*/}}
{{- define "tossi-ran-du.fullname" -}}
{{- if .Values.fullnameOverride }}
{{- tpl .Values.fullnameOverride . | trunc 63 | trimSuffix "-" }}
{{- else }}
{{- $name := default .Chart.Name .Values.nameOverride }}
{{- if contains $name .Release.Name }}
{{- .Release.Name | trunc 63 | trimSuffix "-" }}
{{- else }}
{{- printf "%s-%s" .Release.Name $name | trunc 63 | trimSuffix "-" }}
{{- end }}
{{- end }}
{{- end }}

{{/*
Main configmap name
*/}}
{{- define "tossi-ran-du.mainConfigmapName" -}}
{{- with .Values.configmap }}
  {{- with .main }}
    {{- if .nameOverride }}
      {{- .nameOverride | trunc 63 | trimSuffix "-" -}}
    {{- else }}
      {{- printf "%s-config" (include "tossi-ran-du.fullname" $) | trunc 63 | trimSuffix "-" -}}
    {{- end }}
  {{- else }}
    {{- printf "%s-config" (include "tossi-ran-du.fullname" $) | trunc 63 | trimSuffix "-" -}}
  {{- end }}
{{- else }}
  {{- printf "%s-config" (include "tossi-ran-du.fullname" .) | trunc 63 | trimSuffix "-" -}}
{{- end }}
{{- end }}

{{/*
O1 mode configmap (values.o1Config)
*/}}
{{- define "tossi-ran-du.o1ConfigmapName" -}}
{{- with .Values.configmap }}
  {{- with .o1 }}
    {{- if .nameOverride }}
      {{- .nameOverride | trunc 63 | trimSuffix "-" -}}
    {{- else }}
      {{- printf "%s-o1-config" (include "tossi-ran-du.fullname" $) | trunc 63 | trimSuffix "-" -}}
    {{- end }}
  {{- else }}
    {{- printf "%s-o1-config" (include "tossi-ran-du.fullname" $) | trunc 63 | trimSuffix "-" -}}
  {{- end }}
{{- else }}
  {{- printf "%s-o1-config" (include "tossi-ran-du.fullname" .) | trunc 63 | trimSuffix "-" -}}
{{- end }}
{{- end }}

{{/*
Entrypoint script configmap
*/}}
{{- define "tossi-ran-du.entrypointConfigmapName" -}}
{{- with .Values.configmap }}
  {{- with .entrypoint }}
    {{- if .nameOverride }}
      {{- .nameOverride | trunc 63 | trimSuffix "-" -}}
    {{- else }}
      {{- printf "%s-entrypoint" (include "tossi-ran-du.fullname" $) | trunc 63 | trimSuffix "-" -}}
    {{- end }}
  {{- else }}
    {{- printf "%s-entrypoint" (include "tossi-ran-du.fullname" $) | trunc 63 | trimSuffix "-" -}}
  {{- end }}
{{- else }}
  {{- printf "%s-entrypoint" (include "tossi-ran-du.fullname" .) | trunc 63 | trimSuffix "-" -}}
{{- end }}
{{- end }}

{{/*
Create chart name and version as used by the chart label.
*/}}
{{- define "tossi-ran-du.chart" -}}
{{- printf "%s-%s" .Chart.Name .Chart.Version | replace "+" "_" | trunc 63 | trimSuffix "-" }}
{{- end }}

{{/*
Common labels
*/}}
{{- define "tossi-ran-du.labels" -}}
helm.sh/chart: {{ include "tossi-ran-du.chart" . }}
{{ include "tossi-ran-du.selectorLabels" . }}
{{- if .Chart.AppVersion }}
app.kubernetes.io/version: {{ .Chart.AppVersion | quote }}
{{- end }}
app.kubernetes.io/managed-by: {{ .Release.Service }}
{{- end }}

{{/*
Selector labels
*/}}
{{- define "tossi-ran-du.selectorLabels" -}}
app.kubernetes.io/name: {{ include "tossi-ran-du.name" . }}
app.kubernetes.io/instance: {{ .Release.Name }}
{{- end }}

{{/*
Create the name of the service account to use
*/}}
{{- define "tossi-ran-du.serviceAccountName" -}}
{{- include "tossi-ran-du.fullname" . }}
{{- end }}

{{/*
Create the image path
*/}}
{{- define "tossi-ran-du.image" -}}
{{- if eq (substr 0 7 (.tag | toString)) "sha256:" -}}
{{- printf "%s@%s" .repository (.tag | toString) -}}
{{- else -}}
{{- printf "%s:%s" .repository (.tag | toString) -}}
{{- end -}}
{{- end -}}

{{/*
Main container image reference, with the tag defaulting to the chart appVersion.
Without the fallback an unset image.tag renders "<repository>:", which is not a
valid image reference and leaves the chart with no usable default version.
*/}}
{{- define "tossi-ran-du.mainImage" -}}
{{- $repo := .Values.image.repository | default (printf "%s/%s" (trimSuffix "/" .Values.image.registry) (include "tossi-ran-du.imageName" .)) -}}
{{- $image := dict "repository" $repo "tag" (default .Chart.AppVersion .Values.image.tag) -}}
{{- include "tossi-ran-du.image" $image -}}
{{- end -}}

{{/*
Create the image path for the passed in image field of netconf-server image
*/}}
{{- define "tossi-ran-du.o1.netconfServer.image" -}}
{{- if eq (substr 0 7 (.tag | toString)) "sha256:" -}}
{{- printf "%s@%s" .repository (.tag | toString) -}}
{{- else -}}
{{- printf "%s:%s" .repository (.tag | toString) -}}
{{- end -}}
{{- end -}}

{{/*
Create the image path for the passed in image field of o1-adapter image
*/}}
{{- define "tossi-ran-du.o1.o1Adapter.image" -}}
{{- if eq (substr 0 7 (.tag | toString)) "sha256:" -}}
{{- printf "%s@%s" .repository (.tag | toString) -}}
{{- else -}}
{{- printf "%s:%s" .repository (.tag | toString) -}}
{{- end -}}
{{- end -}}

{{/*
Fail unless resources.requests and resources.limits both set cpu and memory.
*/}}
{{- define "tossi-ran-du.requireResources" -}}
{{- $resources := .Values.resources | default dict -}}
{{- range $kind := list "requests" "limits" -}}
{{- range $name := list "cpu" "memory" -}}
{{- $_ := required (printf "resources.%s.%s is required (set cpu and memory in both resources.requests and resources.limits)" $kind $name) (get (get $resources $kind | default dict) $name) -}}
{{- end -}}
{{- end -}}
{{- end -}}

{{/*
Name of the headless service that publishes this pod's outer IPsec address.
A cluster IP service cannot be used: it forwards only the ports it declares, and it
rewrites addresses, which breaks the peer address detection IKE relies on.
*/}}
{{- define "tossi-ran-du.ipsec.serviceName" -}}
{{- printf "%s-ipsec" (include "tossi-ran-du.fullname" .) | trunc 63 | trimSuffix "-" -}}
{{- end -}}

{{/*
Name of the configmap holding the IPsec configuration.
*/}}
{{- define "tossi-ran-du.ipsec.configmapName" -}}
{{- printf "%s-ipsec-config" (include "tossi-ran-du.fullname" .) | trunc 63 | trimSuffix "-" -}}
{{- end -}}

{{/*
Sidecar image reference.
*/}}
{{- define "tossi-ran-du.ipsec.image" -}}
{{- include "tossi-ran-du.image" .Values.ipsec.image -}}
{{- end -}}

{{/*
Every application config document joined into one string, so it can be searched.
*/}}
{{- define "tossi-ran-du.ipsec.configBlob" -}}
{{- range $name, $doc := .Values.config }}
{{ $doc }}
{{- end }}
{{- end -}}

{{/*
Pull one section out of an application config document, by key name.

The config is an opaque string rather than a structure, so this works on text: it finds a
line whose only content is "<key>:" and returns every following line indented further than
that one. Comment lines are dropped, so a value that only appears in a comment cannot
satisfy a check.

Reading whole documents instead would be wrong in both directions. A wildcard bind address
is correct under some keys and is the plaintext bypass under the F1 ones, and an address
mentioned anywhere at all would otherwise look like a binding.

Call with: dict "blob" <string> "key" <string>
*/}}
{{- define "tossi-ran-du.ipsec.section" -}}
{{- $key := printf "%s:" .key -}}
{{- $out := list -}}
{{- $collect := false -}}
{{- $indent := 0 -}}
{{- range $line := splitList "\n" .blob -}}
  {{- $text := trim $line -}}
  {{- if and (ne $text "") (not (hasPrefix "#" $text)) -}}
    {{- $width := len (regexFind "^ *" $line) -}}
    {{- if $collect -}}
      {{- if le $width $indent -}}
        {{- $collect = false -}}
      {{- else -}}
        {{- $out = append $out $text -}}
      {{- end -}}
    {{- end -}}
    {{- if eq $text $key -}}
      {{- $collect = true -}}
      {{- $indent = $width -}}
    {{- end -}}
  {{- end -}}
{{- end -}}
{{- join "\n" $out -}}
{{- end -}}

{{/*
Refuse to render anything that would leave a protected interface unprotected.

Every one of these is a way the tunnel can end up configured but bypassed, which looks
like success and is not. A failed install is recoverable; plaintext on the wire is not.
*/}}
{{- define "tossi-ran-du.ipsec.validate" -}}
{{- if .Values.ipsec.enabled -}}

{{- if .Values.network.hostNetwork -}}
{{- fail "ipsec.enabled needs network.hostNetwork to be false: with host networking the pod shares the node's network namespace, so it is not a separate tunnel endpoint and its traffic cannot be told apart from the node's" -}}
{{- end -}}

{{- if (.Values.o1).enable_ocudu_o1 -}}
{{- fail "ipsec.enabled cannot be combined with o1.enable_ocudu_o1: in O1 mode the application config is written at runtime, so the chart cannot check that the application binds to the protected addresses, and the O1 interface can move it off them later" -}}
{{- end -}}

{{- if not (semverCompare ">=1.29.0-0" .Capabilities.KubeVersion.Version) -}}
{{- fail (printf "ipsec.enabled needs Kubernetes 1.29 or newer, and this cluster reports %s: the sidecar has to start before the application and stop after it, which only a sidecar init container guarantees" .Capabilities.KubeVersion.Version) -}}
{{- end -}}

{{- if .Values.f1cService.enabled -}}
{{- fail "ipsec.enabled needs f1cService.enabled to be false: that service publishes an unprotected path to the F1-C port on the pod address, which is the bypass this feature exists to close" -}}
{{- end -}}
{{- if .Values.f1uService.enabled -}}
{{- fail "ipsec.enabled needs f1uService.enabled to be false: that service publishes an unprotected path to the F1-U port on the pod address, which is the bypass this feature exists to close" -}}
{{- end -}}

{{- if and (not .Values.networkPolicy.enabled) (not .Values.ipsec.allowWithoutNetworkPolicy) -}}
{{- fail "ipsec.enabled needs networkPolicy.enabled to be true: without a policy the application can still address the peer directly and send in clear, and nothing inside the pod can stop it. Set ipsec.allowWithoutNetworkPolicy to true only where unprotected traffic is blocked some other way" -}}
{{- end -}}

{{- if not .Values.ipsec.certSecret -}}
{{- fail "ipsec.certSecret is required: it holds tls.crt, tls.key and ca.crt, and without them the peer cannot be authenticated" -}}
{{- end -}}
{{- if and .Values.ipsec.certManager.enabled (not .Values.ipsec.certManager.issuerRef.name) -}}
{{- fail "ipsec.certManager.issuerRef.name is required when ipsec.certManager.enabled is true: without an issuer the certificate is never signed and the secret is never written" -}}
{{- end -}}
{{- if not .Values.ipsec.localId -}}
{{- fail "ipsec.localId is required: it is the identity this pod presents, and it has to match the certificate in ipsec.certSecret" -}}
{{- end -}}
{{- if not .Values.ipsec.peers -}}
{{- fail "ipsec.peers is empty: there is no one to build an association with, so the sidecar would run and protect nothing" -}}
{{- end -}}
{{- range $peerName, $peer := .Values.ipsec.peers -}}
{{- if not $peer.id -}}
{{- fail (printf "ipsec.peers.%s.id is required: without it any certificate signed by the CA would be accepted, from any peer" $peerName) -}}
{{- end -}}
{{- end -}}
{{- if not (has .Values.ipsec.encapsulation (list "udp" "native")) -}}
{{- fail (printf "ipsec.encapsulation is %q, and the only values are \"udp\" and \"native\"" .Values.ipsec.encapsulation) -}}
{{- end -}}

{{- if eq (int .Values.ipsec.ike.replayWindow) 0 -}}
{{- fail "ipsec.ike.replayWindow is 0, which switches replay protection off: a captured packet could then be replayed and accepted. Give it a width instead" -}}
{{- end -}}
{{/*
A window wider than 32 needs extended sequence numbers. Without them the kernel cannot hold
a bitmap that size and ends up with a window of 1 — narrower than the 32 it would have used
had nobody asked for anything. The configuration loads either way and nothing reports it,
so this is refused at render time rather than discovered on a capture.
*/}}
{{- if gt (int .Values.ipsec.ike.replayWindow) 32 -}}
{{- $esp := .Values.ipsec.ike.espProposal -}}
{{- range $child, $conn := .Values.ipsec.connections -}}
{{- $esp = printf "%s %s" $esp (toString ($conn.espProposal | default "")) -}}
{{- end -}}
{{- if not (contains "esn" $esp) -}}
{{- fail (printf "ipsec.ike.replayWindow is %d, and a window wider than 32 needs extended sequence numbers: add esn to espProposal, or the kernel silently falls back to a window of 1" (int .Values.ipsec.ike.replayWindow)) -}}
{{- end -}}
{{- end -}}
{{- if not .Values.ipsec.connections -}}
{{- fail "ipsec.connections is empty: the sidecar would run and protect nothing" -}}
{{- end -}}

{{- $peerKeys := keys .Values.ipsec.peers | sortAlpha -}}
{{- $carried := list -}}
{{- $names := list -}}
{{- $ids := list -}}
{{- range $child, $conn := .Values.ipsec.connections -}}
  {{- $ifName := include "tossi-ran-du.ipsec.ifName" (dict "name" $child "conn" $conn) -}}
  {{- if gt (len $ifName) 15 -}}
  {{- fail (printf "ipsec.connections.%s.ifName is %q, which is longer than the 15 characters an interface name can hold" $child $ifName) -}}
  {{- end -}}
  {{- if has $ifName $names -}}
  {{- fail (printf "ipsec.connections.%s.ifName is %q, and another connection already uses that name" $child $ifName) -}}
  {{- end -}}
  {{- $names = append $names $ifName -}}
  {{- $id := int (include "tossi-ran-du.ipsec.ifId" (dict "name" $child "conn" $conn)) -}}
  {{- if eq $id 0 -}}
  {{- fail (printf "ipsec.connections.%s.ifId is 0, and interface id 0 selects no tunnel at all" $child) -}}
  {{- end -}}
  {{- if has $id $ids -}}
  {{- fail (printf "ipsec.connections.%s.ifId is %d, and another connection already uses that id, so the two would share one tunnel" $child $id) -}}
  {{- end -}}
  {{- $ids = append $ids $id -}}
  {{- if not $conn.local -}}
  {{- fail (printf "ipsec.connections.%s.local is required: it is the protected address this pod binds to" $child) -}}
  {{- end -}}
  {{- if and $conn.protocol (not (has (toString $conn.protocol) (list "sctp" "udp" "tcp"))) -}}
  {{- fail (printf "ipsec.connections.%s.protocol is %q, and the only values are \"sctp\", \"udp\" and \"tcp\". Leave it out to admit any protocol between the two protected addresses" $child $conn.protocol) -}}
  {{- end -}}
  {{- if hasKey $conn "replayWindow" -}}
  {{- fail (printf "ipsec.connections.%s.replayWindow is set, and the replay window is not a per-connection setting: the daemon takes one width for all of them. Set ipsec.ike.replayWindow instead" $child) -}}
  {{- end -}}
  {{- if not $conn.remote -}}
  {{- fail (printf "ipsec.connections.%s.remote is required: it is the peer's protected address" $child) -}}
  {{- end -}}
  {{/*
  Which association carries this interface. With one peer there is nothing to choose, so
  the key may be left out. With two there is, and guessing would silently put an interface
  on the wrong association, where the peer identity checked is not the one that owns it.
  */}}
  {{- $peerName := "" -}}
  {{- if $conn.peer -}}
    {{- $peerName = toString $conn.peer -}}
  {{- else if eq (len $peerKeys) 1 -}}
    {{- $peerName = first $peerKeys -}}
  {{- else -}}
    {{- fail (printf "ipsec.connections.%s.peer is required: there is more than one entry in ipsec.peers, so which association carries this interface cannot be guessed" $child) -}}
  {{- end -}}
  {{- if not (has $peerName $peerKeys) -}}
  {{- fail (printf "ipsec.connections.%s.peer is %q, and ipsec.peers has no entry by that name" $child $peerName) -}}
  {{- end -}}
  {{- $carried = append $carried $peerName -}}
{{- end -}}

{{/*
A peer nothing names would render an association that protects no traffic. The daemon
would establish it, the readiness probe would see an established association, and the
interface it was meant to protect would be somewhere else entirely, in clear.
*/}}
{{- range $peerName, $peer := .Values.ipsec.peers -}}
{{- if not (has $peerName $carried) -}}
{{- fail (printf "ipsec.peers.%s carries no connection: the daemon would hold an association that protects nothing, and report itself ready for it" $peerName) -}}
{{- end -}}
{{- end -}}

{{- $blob := include "tossi-ran-du.ipsec.configBlob" . -}}
{{- $protected := "" -}}
{{- range $key := (list "f1ap" "f1u") -}}
{{- $protected = printf "%s\n%s" $protected (include "tossi-ran-du.ipsec.section" (dict "blob" $blob "key" $key)) -}}
{{- end -}}
{{/*
Every address the protected sections name has to be one this chart knows about. A wildcard
leaves the application listening on the pod address as well, and a service name sends it
straight out of the tunnel. Both look like a working configuration and neither is protected.
*/}}
{{- $allowed := list "auto" -}}
{{- range $child, $conn := .Values.ipsec.connections -}}
{{- $allowed = append $allowed (toString $conn.local) -}}
{{- $allowed = append $allowed (toString $conn.remote) -}}
{{- end -}}
{{- $addrKeys := list "addr" "addrs" "bind_addr" "bind_addrs" "ext_addr" "ext_bind_addr" "peer_addrs" -}}
{{/*
Every one of these keys takes a list as readily as a scalar, and a list writes its values on
their own lines with no key beside them. Reading the key alone would see `bind_addrs:` with
nothing after it, then a bare `- 0.0.0.0` that looks like no address at all, and let both
through. So a line that is only a list item is measured against the key that opened the
list, and any other line closes it.
*/}}
{{- $pending := false -}}
{{- range $line := splitList "\n" $protected -}}
{{- $text := trim $line -}}
{{- $item := hasPrefix "- " $text -}}
{{- $body := trim (trimPrefix "- " $text) -}}
{{- $parts := splitn ":" 2 $body -}}
{{- $k := trim $parts._0 -}}
{{- $v := trimAll "\"'" (trim (default "" $parts._1)) -}}
{{- $addr := "" -}}
{{- if has $k $addrKeys -}}
  {{- $pending = true -}}
  {{- if ne $v "" -}}
    {{- $addr = $v -}}
    {{- $pending = false -}}
  {{- end -}}
{{- else if and $item $pending -}}
  {{- $addr = trimAll "\"'" $body -}}
{{- else -}}
  {{- $pending = false -}}
{{- end -}}
{{- if and (ne $addr "") (not (has $addr $allowed)) -}}
{{- if or (eq $addr "0.0.0.0") (eq $addr "::") -}}
{{- fail (printf "the application config still binds a protected interface to the wildcard address %s. With IPsec on, the application listens on the pod address as well as the protected one, so the tunnel can be walked around. Bind it to its address from ipsec.connections instead" $addr) -}}
{{- end -}}
{{- fail (printf "the application config points a protected interface at %q, which is not one of the addresses in ipsec.connections. Traffic to or from it would not enter the tunnel" $addr) -}}
{{- end -}}
{{- end -}}
{{- range $child, $conn := .Values.ipsec.connections -}}
{{- if not (contains $conn.local $protected) -}}
{{- fail (printf "ipsec.connections.%s.local is %s, and no protected section of the application config mentions it. The application would keep its old addresses and its traffic would not enter the tunnel" $child $conn.local) -}}
{{- end -}}
{{- end -}}

{{/*
A protected user-plane interface must not sit on the port the policy has to leave open for
the core.

The policy allows GTP-U to the core on UDP 2152 for N3, and a NetworkPolicy rule names a
port and an address range, never a peer. The peer's pod address is inside that range, so
while a protected interface uses that same port, the one rule opened for the core also
permits plaintext traffic straight to the peer, around the tunnel. The core's port is fixed
in the application and cannot move; F1-U's and Xn-U's are configurable, so they are what
move.

An absent bind_port is the same as 2152, because that is what the application defaults to.
A section the config does not carry at all is not checked, because that interface is not in
use.
*/}}
{{- $corePort := 2152 -}}
{{- $planes := list
      (dict "key" "f1u" "name" "F1-U" "flag" "allowF1uOnCorePort" "allow" .Values.ipsec.allowF1uOnCorePort) -}}
{{- range $plane := $planes -}}
{{- $section := include "tossi-ran-du.ipsec.section" (dict "blob" $blob "key" $plane.key) -}}
{{- if ne (trim $section) "" -}}
{{- $port := $corePort -}}
{{- range $line := splitList "\n" $section -}}
  {{- $parts := splitn ":" 2 $line -}}
  {{- if eq (trimPrefix "- " (trim $parts._0)) "bind_port" -}}
    {{- $port = int (trimAll "\"'" (trim (default "" $parts._1))) -}}
  {{- end -}}
{{- end -}}
{{- if and (eq $port $corePort) (not $plane.allow) -}}
{{- fail (printf "the application config leaves %s on UDP %d, which is the port the policy has to open for the core. That one rule then also permits plaintext %s to the peer's pod address, around the tunnel. Set %s.bind_port to another port on both ends, or set ipsec.%s to true if there is no core to reach" $plane.name $corePort $plane.name $plane.key $plane.flag) -}}
{{- end -}}
{{- end -}}
{{- end -}}

{{- end -}}
{{- end -}}

{{/*
The tunnel interface for a connection. Defaults to `ipsec-<name>`, which is what it always
was in practice, so it is only worth setting where a specific name is required.

Call with: dict "name" <string> "conn" <map>
*/}}
{{- define "tossi-ran-du.ipsec.ifName" -}}
{{- default (printf "ipsec-%s" .name) .conn.ifName -}}
{{- end -}}

{{/*
The interface id for a connection. Purely local — nothing about it is negotiated or sent —
so the two ends need not agree on it and there is nothing to coordinate. Derived from the
connection name so it is stable across renders and unique without anyone counting. The
uniqueness guard still runs, because an override can collide with a derived one.

Call with: dict "name" <string> "conn" <map>
*/}}
{{- define "tossi-ran-du.ipsec.ifId" -}}
{{- if .conn.ifId -}}
{{- .conn.ifId -}}
{{- else -}}
{{- add (mod (int (adler32sum .name)) 65535) 1 -}}
{{- end -}}
{{- end -}}

{{/*
The peer that carries a connection. With exactly one peer the key may be left out, which
keeps a single-peer deployment reading the way it always did. The validation helper
refuses to render the moment that shortcut becomes ambiguous.
*/}}
{{- define "tossi-ran-du.ipsec.peerOf" -}}
{{- if .conn.peer -}}
{{- toString .conn.peer -}}
{{- else -}}
{{- first (keys .peers | sortAlpha) -}}
{{- end -}}
{{- end -}}

{{/*
The sidecar's security context, with NET_BIND_SERVICE removed when IKE no longer binds a
privileged port. The capability is only there for that bind: the socket plugin refuses to
open a privileged port without it however permissive the runtime is, and needs nothing once
the port is not privileged.
*/}}
{{- define "tossi-ran-du.ipsec.securityContext" -}}
{{- $ctx := deepCopy .Values.ipsec.securityContext -}}
{{- if .Values.ipsec.ikeOnNatTPortOnly -}}
{{- $_ := set $ctx.capabilities "add" (without $ctx.capabilities.add "NET_BIND_SERVICE") -}}
{{- end -}}
{{- toYaml $ctx -}}
{{- end -}}

{{/*
Name of the Secret holding the NETCONF SSH user's password (key "password").
Production: o1.netconfServer.ssh.passwordSecret (operator-managed Secret).
Dev/test: a chart-created Secret named after the release.
Fails rendering when o1.netconfServer.ssh.username is set but neither is.
*/}}
{{- define "tossi-ran-du.netconfSshCredentialsSecretName" -}}
{{- $ssh := ((.Values.o1).netconfServer).ssh | default dict -}}
{{- if $ssh.passwordSecret -}}
{{- $ssh.passwordSecret -}}
{{- else if $ssh.password -}}
{{- printf "%s-netconf-ssh-credentials" (include "tossi-ran-du.fullname" $) | trunc 63 | trimSuffix "-" -}}
{{- else -}}
{{- fail "o1.netconfServer.ssh: set passwordSecret (existing Secret with key \"password\", production) or password (chart creates the Secret, dev/test) when username is set" -}}
{{- end -}}
{{- end }}

{{/*
`config` du-config.yml with template expressions expanded, so a config can refer to values
(values-zmq.yaml takes the UE's socket address from radio.zmq.ueAddr). A config without
template expressions passes through unchanged.
*/}}
{{- define "tossi-ran-du.configText" -}}
{{- tpl (index .Values.config "du-config.yml" | default "") . -}}
{{- end -}}

{{/*
"true" when the DU container ends up with capability $cap: privileged, or listed in
securityContext.capabilities.add. Takes (list $ctx $cap).
*/}}
{{- define "tossi-ran-du.hasCap" -}}
{{- $sc := (index . 0).Values.securityContext | default dict -}}
{{- if or $sc.privileged (has (index . 1) (dig "capabilities" "add" list $sc)) -}}true{{- end -}}
{{- end -}}

{{/*
Check radio.mode against config and the pod. The Service, the container port, the devices
and the NetworkPolicy follow radio.*, while the DU follows config; a mismatch leaves the
radio unreachable, or the DU without the device or privilege its radio needs, and the
DU fails at start where the cause is harder to see. With O1 the config is generated at
runtime, so only the pod is checked.
  rfsim     ru_sdr.device_driver rfsimulator, serverport=radio.rfsim.port
  zmq       ru_sdr.device_driver zmq, tx_port=tcp://*:radio.zmq.txPort
  split8    ru_sdr.device_driver uhd; a USB USRP needs radio.split8.usb.enabled (and
            privileged), a network USRP needs hostNetwork
  split7_2  ru_ofh. With hal.eal_args the transport is DPDK, which needs hugepages (or
            --no-huge); without, it is raw sockets on a host interface: hostNetwork,
            NET_RAW, NET_ADMIN and uid 0
*/}}
{{- define "tossi-ran-du.validateRadio" -}}
{{- $r := .Values.radio | default dict -}}
{{- $mode := toString $r.mode -}}
{{- if not (has $mode (list "rfsim" "zmq" "split8" "split7_2")) -}}
{{- fail (printf "radio.mode is %q: use rfsim, zmq, split8 or split7_2" $mode) -}}
{{- end -}}
{{- $o1 := (.Values.o1).enable_ocudu_o1 -}}
{{- $cfg := fromYaml (include "tossi-ran-du.configText" .) -}}
{{- $driver := toString (dig "ru_sdr" "device_driver" "" $cfg) -}}
{{- $args := toString (dig "ru_sdr" "device_args" "" $cfg) -}}
{{- $hasOfh := hasKey $cfg "ru_ofh" -}}
{{- $want := dict "rfsim" "rfsimulator" "zmq" "zmq" "split8" "uhd" -}}
{{- if not $o1 -}}
{{- if eq $mode "split7_2" -}}
{{- /* fapi.l1.kind aerial: NVIDIA Aerial drives the O-RU (its cuphycontroller config), the DU config is the L2's only */ -}}
{{- $aerial := and (.Values.fapi).enabled (eq (toString ((.Values.fapi).l1).kind) "aerial") -}}
{{- if not (or $hasOfh $aerial) -}}
{{- fail "radio.mode is split7_2 but config du-config.yml has no ru_ofh section (use values-split7_2-*.yaml)" -}}
{{- end -}}
{{- else -}}
{{- if $hasOfh -}}
{{- fail (printf "config du-config.yml drives an O-RU (ru_ofh) but radio.mode is %s: set radio.mode split7_2" $mode) -}}
{{- end -}}
{{- /* rfsim with the Sionna channel: the sionna driver (rfsimulator plus a ray-traced channel, live= a CIR feed), only in
       the sionna images (image.variant sionna) */ -}}
{{- $sionna := and (eq $mode "rfsim") (eq $driver "sionna") -}}
{{- if and $sionna (ne (toString (.Values.image).variant) "sionna") -}}
{{- fail "config du-config.yml sets ru_sdr.device_driver sionna: only the sionna images have it, set image.variant sionna" -}}
{{- end -}}
{{- if and (ne $driver (get $want $mode)) (not $sionna) -}}
{{- fail (printf "radio.mode is %s but config du-config.yml sets ru_sdr.device_driver %q, not %q (use the values file for the mode, see radio in values.yaml)" $mode $driver (get $want $mode)) -}}
{{- end -}}
{{- end -}}
{{- if and (eq $mode "rfsim") (not (regexMatch (printf "serverport=%v\\b" $r.rfsim.port) $args)) -}}
{{- fail (printf "radio.rfsim.port is %v but ru_sdr.device_args in config du-config.yml does not set serverport=%v" $r.rfsim.port $r.rfsim.port) -}}
{{- end -}}
{{- if and (eq $mode "zmq") (not (regexMatch (printf "tx_port=tcp://(\\*|0\\.0\\.0\\.0):%v\\b" $r.zmq.txPort) $args)) -}}
{{- fail (printf "radio.zmq.txPort is %v but ru_sdr.device_args in config du-config.yml does not bind tx_port=tcp://*:%v" $r.zmq.txPort $r.zmq.txPort) -}}
{{- end -}}
{{- if and (eq $mode "zmq") (not (regexMatch "rx_port=tcp://[^:,]+:[0-9]+" $args)) -}}
{{- fail "ru_sdr.device_args in config du-config.yml has no rx_port=tcp://<host>:<port>: set radio.zmq.ueAddr to the UE's transmit socket (the srsue-zmq Service, host:port)" -}}
{{- end -}}
{{- end -}}
{{- if eq $mode "split8" -}}
{{- $usb := $r.split8.usb.enabled -}}
{{- if and $usb (not .Values.securityContext.privileged) -}}
{{- fail "radio.split8.usb.enabled needs securityContext.privileged: true, to open the USRP's USB device node, which changes once UHD loads the firmware (see values-split8-b210.yaml)" -}}
{{- end -}}
{{- if and (not $o1) (regexMatch "type=b2" $args) (not $usb) -}}
{{- fail "ru_sdr.device_args names a USB USRP (type=b200) but radio.split8.usb.enabled is false (see values-split8-b210.yaml)" -}}
{{- end -}}
{{- if and (not $o1) (regexMatch "(type=(x3|x4|n3|e3|usrp2)|addr=)" $args) (not .Values.network.hostNetwork) -}}
{{- fail "ru_sdr.device_args names a network USRP but network.hostNetwork is false: UHD tells the USRP where to stream by the address it sees, which must be the host NIC wired to it (see values-split8-x310.yaml)" -}}
{{- end -}}
{{- end -}}
{{- if and (eq $mode "split7_2") (not $o1) -}}
{{- $eal := toString (dig "hal" "eal_args" "" $cfg) -}}
{{- if $eal -}}
{{- $res := .Values.resources | default dict -}}
{{- $huge := or (hasKey ($res.limits | default dict) "hugepages-1Gi") (hasKey ($res.limits | default dict) "hugepages-2Mi") -}}
{{- if and (not $huge) (not (contains "--no-huge" $eal)) -}}
{{- fail "config du-config.yml runs ru_ofh over DPDK (hal.eal_args) but resources has no hugepages-1Gi or hugepages-2Mi (see values-split7_2-dpdk.yaml)" -}}
{{- end -}}
{{- else -}}
{{- if not .Values.network.hostNetwork -}}
{{- fail "config du-config.yml runs ru_ofh over raw sockets (no hal section), which bind to a host interface: set network.hostNetwork: true (see values-split7_2-socket.yaml), or use DPDK with SR-IOV (values-split7_2-dpdk.yaml)" -}}
{{- end -}}
{{- if not (and (include "tossi-ran-du.hasCap" (list . "NET_RAW")) (include "tossi-ran-du.hasCap" (list . "NET_ADMIN"))) -}}
{{- fail "ru_ofh over raw sockets needs NET_RAW (raw socket) and NET_ADMIN (interface MTU) in securityContext.capabilities.add (see values-split7_2-socket.yaml)" -}}
{{- end -}}
{{- $sc := .Values.securityContext | default dict -}}
{{- $psc := .Values.podSecurityContext | default dict -}}
{{- $uid := "" -}}
{{- if hasKey $sc "runAsUser" }}{{ $uid = toString $sc.runAsUser }}{{ else if hasKey $psc "runAsUser" }}{{ $uid = toString $psc.runAsUser }}{{ end -}}
{{- if ne $uid "0" -}}
{{- fail "ru_ofh over raw sockets needs runAsUser: 0: the odu binary's file capabilities do not include NET_RAW/NET_ADMIN, and Kubernetes does not hand added capabilities to a non-root process (see values-split7_2-socket.yaml)" -}}
{{- end -}}
{{- if or $sc.runAsNonRoot $psc.runAsNonRoot -}}
{{- fail "ru_ofh over raw sockets runs as uid 0, so runAsNonRoot must be false in securityContext and podSecurityContext (see values-split7_2-socket.yaml)" -}}
{{- end -}}
{{- end -}}
{{- end -}}
{{- end -}}

{{/*
The DU config as rendered into the ConfigMap: `config` du-config.yml (template expressions
expanded) with these values applied where set:
  f1.cuAddr      -> f1ap.addrs
  core.plmn      -> cell_cfg.plmn
  core.tac       -> cell_cfg.tac
  core.sst/sd    -> cell_cfg.slicing (one slice)
  logLevel       -> log.all_level
  configOverlay  -> merged over the config last: a top-level key the config lacks is set as given (false and 0
                    kept, e.g. bsr_ml.actuation.enabled: false); a key both have as maps is merged, and there only
                    non-empty values win (sprig mergeOverwrite), e.g. metrics.enable_json: true
Unset values leave the config as written (comments included).
*/}}
{{- define "tossi-ran-du.renderedConfig" -}}
{{- $raw := include "tossi-ran-du.configText" . -}}
{{- $g := (.Values.global | default dict).core | default dict -}}
{{- $c := .Values.core | default dict -}}
{{- $cu := tpl (toString ((.Values.f1 | default dict).cuAddr | default "")) . -}}
{{- $plmn := toString (coalesce $c.plmn $g.plmn | default "") -}}
{{- $tac := toString (coalesce $c.tac $g.tac | default "") -}}
{{- $sst := toString (coalesce $c.sst $g.sst | default "") -}}
{{- $sd := toString (coalesce $c.sd $g.sd | default "") -}}
{{- $logLevel := toString (.Values.logLevel | default "") -}}
{{- $ov := .Values.configOverlay | default dict -}}
{{- if not (or $cu $plmn $tac $sst $sd $logLevel $ov) -}}
{{- $raw -}}
{{- else -}}
{{- $cfg := fromYaml $raw -}}
{{- if $logLevel -}}
{{- $log := get $cfg "log" | default dict -}}
{{- $_ := set $log "all_level" $logLevel -}}
{{- $_ := set $cfg "log" $log -}}
{{- end -}}
{{- if $cu -}}
{{- $f1ap := get $cfg "f1ap" | default dict -}}
{{- $_ := unset $f1ap "cu_cp_addr" -}}
{{- $_ := set $f1ap "addrs" $cu -}}
{{- $_ := set $cfg "f1ap" $f1ap -}}
{{- end -}}
{{- $cell := get $cfg "cell_cfg" | default dict -}}
{{- if $plmn }}{{ $_ := set $cell "plmn" $plmn }}{{ end -}}
{{- if $tac }}{{ $_ := set $cell "tac" (atoi $tac) }}{{ end -}}
{{- if or $sst $sd -}}
{{- $slice := dict "sst" (atoi (default "1" $sst)) -}}
{{- if $sd }}{{ $_ := set $slice "sd" (atoi $sd) }}{{ end -}}
{{- $_ := set $cell "slicing" (list $slice) -}}
{{- end -}}
{{- if $cell }}{{ $_ := set $cfg "cell_cfg" $cell }}{{ end -}}
{{- range $k, $v := deepCopy $ov -}}
{{- $have := get $cfg $k -}}
{{- if and (kindIs "map" $have) (kindIs "map" $v) -}}
{{- $_ := set $cfg $k (mergeOverwrite $have $v) -}}
{{- else -}}
{{- $_ := set $cfg $k $v -}}
{{- end -}}
{{- end -}}
{{- toYaml $cfg -}}
{{- end -}}
{{- end -}}

{{/*
Fail without a CU to connect to: neither f1.cuAddr nor f1ap.addrs (or its old name
cu_cp_addr) in the config. odu's built-in default is a loopback address, which in a pod
reaches nothing. With O1 the config is generated at runtime and not checked.
*/}}
{{- define "tossi-ran-du.validateF1" -}}
{{- if not (.Values.o1).enable_ocudu_o1 -}}
{{- $cfg := fromYaml (include "tossi-ran-du.renderedConfig" .) -}}
{{- if not (or (dig "f1ap" "addrs" "" $cfg) (dig "f1ap" "cu_cp_addr" "" $cfg)) -}}
{{- fail "no CU to connect to: set f1.cuAddr to the CU's F1-C address, e.g. <cu release>-tossi-ran-cu-f1c (the tossi-ran-cu chart's F1-C Service)" -}}
{{- end -}}
{{- end -}}
{{- end -}}


{{/*
The TOSSI-RAN image for this chart's radio: one image per role and radio (the TOSSI-RAN image sheet), the
variant appended. Refuses a radio.mode or image.variant that has no image.
*/}}
{{- define "tossi-ran-du.imageName" -}}
{{- $mode := .Values.radio.mode -}}
{{- $variant := .Values.image.variant | default "" -}}
{{- $names := dict "rfsim" "tossi-ran-rfsim-du" "zmq" "tossi-ran-sdr-du" "split8" "tossi-ran-sdr-du" "split7_2" "tossi-ran-commercial-du" -}}
{{- $variants := dict "rfsim" (list "" "sionna" "dapp") "zmq" (list "" "dapp") "split8" (list "" "dapp") "split7_2" (list "" "acc100" "gpu-prach" "gpu-inline" "dapp") -}}
{{- if and .Values.dapp.enabled .Values.fapi.enabled -}}
{{- fail "dapp.enabled with fapi.enabled: the FAPI split has no dApp build (its Class C hooks are in odu_low)" -}}
{{- end -}}
{{- if and .Values.dapp.enabled (ne $variant "dapp") (not .Values.image.repository) -}}
{{- fail "dapp.enabled needs image.variant dapp (the DU with the dApp runtime), or an image.repository of such a DU" -}}
{{- end -}}
{{- if .Values.fapi.enabled -}}
{{- /* the FAPI split's L2: no variant (image.variant names the L1's, tossi-ran-du.l1Image) */ -}}
{{- $names = dict "rfsim" "tossi-ran-rfsim-du-fapi" "zmq" "tossi-ran-sdr-du-fapi" "split8" "tossi-ran-sdr-du-fapi" "split7_2" "tossi-ran-commercial-du-fapi" -}}
{{- $variant = "" -}}
{{- end -}}
{{- if not (hasKey $names $mode) -}}
{{- fail (printf "radio.mode %q has no TOSSI-RAN image; set image.repository" $mode) -}}
{{- end -}}
{{- $ok := get $variants $mode -}}
{{- if not (has $variant $ok) -}}
{{- fail (printf "image.variant %q has no image for radio.mode %s (variants for %s: %s)" $variant $mode $mode (join ", " (without $ok "") | default "none")) -}}
{{- end -}}
{{- if $variant -}}{{ printf "%s-%s" (get $names $mode) $variant }}{{- else -}}{{ get $names $mode }}{{- end -}}
{{- end -}}

{{/*
The FAPI split's L1 image: tossi-ran-<radio>-l1-fapi, image.variant appended (fapi.l1.repository overrides).
*/}}
{{- define "tossi-ran-du.l1Image" -}}
{{- if .Values.dapp.enabled -}}
{{- fail "dapp.enabled with fapi.enabled: the FAPI split has no dApp build (its Class C hooks are in odu_low)" -}}
{{- end -}}
{{- $mode := .Values.radio.mode -}}
{{- $variant := .Values.image.variant | default "" -}}
{{- $names := dict "rfsim" "tossi-ran-rfsim-l1-fapi" "zmq" "tossi-ran-sdr-l1-fapi" "split8" "tossi-ran-sdr-l1-fapi" "split7_2" "tossi-ran-commercial-l1-fapi" -}}
{{- $variants := dict "rfsim" (list "" "acc100" "gpu-prach") "zmq" (list "" "acc100" "gpu-prach") "split8" (list "" "acc100" "gpu-prach") "split7_2" (list "" "acc100" "gpu-prach" "gpu-inline") -}}
{{- if not (has $variant (get $variants $mode)) -}}
{{- fail (printf "image.variant %q has no FAPI L1 image for radio.mode %s (%s)" $variant $mode (join ", " (without (get $variants $mode) ""))) -}}
{{- end -}}
{{- $name := get $names $mode -}}
{{- if $variant }}{{ $name = printf "%s-%s" $name $variant }}{{ end -}}
{{- $repo := .Values.fapi.l1.repository | default (printf "%s/%s" (trimSuffix "/" .Values.image.registry) $name) -}}
{{- include "tossi-ran-du.image" (dict "repository" $repo "tag" (.Values.fapi.l1.tag | default .Values.image.tag | default .Chart.AppVersion)) -}}
{{- end -}}

{{/*
The FAPI split's two configs from the rendered DU config, as YAML of {l1: odu_low's, l2: odu_high's}: the radio
(ru_sdr, ru_ofh, ru_dummy), hal and expert_phy go to odu_low (and a copy of expert_execution: its OFH and PHY
threads) with fapi_split_l1 (pair 0 of 2, DPDK primary) and
its log (stdout: its container's log); the rest to odu_high with fapi_split_l2 (pair 1, secondary),
without metrics.layers.enable_du_low and enable_ru (odu_high has neither: its INI parser refuses the keys).
*/}}
{{- define "tossi-ran-du.fapiConfigs" -}}
{{- $cfg := fromYaml (include "tossi-ran-du.renderedConfig" .) -}}
{{- $f := .Values.fapi -}}
{{- $l1 := dict -}}
{{- range $k := list "ru_sdr" "ru_ofh" "ru_dummy" "hal" "expert_phy" -}}
{{- if hasKey $cfg $k }}{{ $_ := set $l1 $k (get $cfg $k) }}{{ $_ := unset $cfg $k }}{{ end -}}
{{- end -}}
{{- if not (hasKey $l1 "hal") }}{{ $_ := set $l1 "hal" (dict "eal_args" $f.l1.ealArgs) }}{{ end -}}
{{- with get $cfg "expert_execution" }}{{ $_ := set $l1 "expert_execution" (deepCopy .) }}{{ end -}}
{{- $ep := get $l1 "expert_phy" | default dict -}}
{{- if not (hasKey $ep "max_proc_delay") }}{{ $_ := set $ep "max_proc_delay" (int $f.l1.maxProcDelay) }}{{ end -}}
{{- $_ := set $l1 "expert_phy" $ep -}}
{{- $_ := set $l1 "fapi_split_l1" (dict "xsm_device_name" $f.xsm.device "dpdk_proc_type" "primary" "xsm_pair_index" 0 "xsm_num_pairs" 2) -}}
{{- /* odu_low logs to stdout (its container's log): all_level info for its APP channel, whose "[xSM] ... waiting for
peer" line is its ready line (resources/fapi-run.sh), every other channel at the DU's level */ -}}
{{- $log := get $cfg "log" | default dict -}}
{{- $lvl := get $log "all_level" | default "warning" -}}
{{- $l1log := dict "filename" "stdout" "all_level" "info" -}}
{{- range $k := list "phy_level" "ofh_level" "radio_level" "fapi_level" "hal_level" "lib_level" }}{{ $_ := set $l1log $k (get $log $k | default $lvl) }}{{ end -}}
{{- $_ := set $l1 "log" $l1log -}}
{{- range $k, $v := deepCopy ($f.l1.config | default dict) -}}
{{- $have := get $l1 $k -}}
{{- if and (kindIs "map" $have) (kindIs "map" $v) }}{{ $_ := set $l1 $k (mergeOverwrite $have $v) }}{{ else }}{{ $_ := set $l1 $k $v }}{{ end -}}
{{- end -}}
{{- $m := get $cfg "metrics" | default dict -}}
{{- $layers := get $m "layers" | default dict -}}
{{- range $k := list "enable_du_low" "enable_ru" }}{{ if hasKey $layers $k }}{{ $_ := unset $layers $k }}{{ end }}{{ end -}}
{{- $_ := set $cfg "fapi_split_l2" (mergeOverwrite (get $cfg "fapi_split_l2" | default dict) (dict "xsm_device_name" $f.xsm.device "xsm_pair_index" 1 "xsm_file_prefix" $f.xsm.filePrefix "dpdk_proc_type" "secondary")) -}}
{{- toYaml (dict "l1" $l1 "l2" $cfg) -}}
{{- end -}}
