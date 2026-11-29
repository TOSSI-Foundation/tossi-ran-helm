{{/*
SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
SPDX-License-Identifier: BSD-3-Clause-Open-MPI
*/}}

#
# Copyright 2021-2026 Software Radio Systems Limited
#
# By using this file, you agree to the terms and conditions set
# forth in the LICENSE file which can be found at the top level of
# the distribution.
#

{{/*
Expand the name of the chart.
*/}}
{{- define "ru-emulator.name" -}}
{{- default .Chart.Name .Values.nameOverride | trunc 63 | trimSuffix "-" }}
{{- end }}

{{/*
Create a default fully qualified app name.
We truncate at 63 chars because some Kubernetes name fields are limited to this (by the DNS naming spec).
If release name contains chart name it will be used as a full name.
*/}}
{{- define "ru-emulator.fullname" -}}
{{- if .Values.fullnameOverride }}
{{- .Values.fullnameOverride | trunc 63 | trimSuffix "-" }}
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
ConfigMap name (nil-safe override)
*/}}
{{- define "ru-emulator.configmapName" -}}
{{- with .Values.configmap }}
  {{- if .nameOverride }}
    {{- .nameOverride | trunc 63 | trimSuffix "-" -}}
  {{- else }}
    {{- printf "%s-config" (include "ru-emulator.fullname" $) | trunc 63 | trimSuffix "-" -}}
  {{- end }}
{{- else }}
  {{- printf "%s-config" (include "ru-emulator.fullname" .) | trunc 63 | trimSuffix "-" -}}
{{- end }}
{{- end }}

{{/*
Create chart name and version as used by the chart label.
*/}}
{{- define "ru-emulator.chart" -}}
{{- printf "%s-%s" .Chart.Name .Chart.Version | replace "+" "_" | trunc 63 | trimSuffix "-" }}
{{- end }}

{{/*
Common labels
*/}}
{{- define "ru-emulator.labels" -}}
helm.sh/chart: {{ include "ru-emulator.chart" . }}
{{ include "ru-emulator.selectorLabels" . }}
{{- if .Chart.AppVersion }}
app.kubernetes.io/version: {{ .Chart.AppVersion | quote }}
{{- end }}
app.kubernetes.io/managed-by: {{ .Release.Service }}
{{- end }}

{{/*
Selector labels
*/}}
{{- define "ru-emulator.selectorLabels" -}}
app.kubernetes.io/name: {{ include "ru-emulator.name" . }}
app.kubernetes.io/instance: {{ .Release.Name }}
{{- end }}

{{/*
Fail early on a pod that cannot reach its fronthaul port. Without a `dpdk` section the
emulator uses raw sockets on network_interface, a host interface: hostNetwork, NET_RAW,
NET_ADMIN and uid 0. With `dpdk` it needs a device: an SR-IOV VF, or hostNetwork with the
device passed in some other way.
*/}}
{{- define "ru-emulator.validate" -}}
{{- $cfg := fromYaml (index .Values.config "ru_emulator.yml" | default "") -}}
{{- if not (dig "ru_emu" "cells" list $cfg) -}}
{{- fail "config ru_emulator.yml has no ru_emu.cells" -}}
{{- end -}}
{{- if hasKey $cfg "dpdk" -}}
{{- if not (or .Values.network.hostNetwork .Values.sriovConfig.enabled) -}}
{{- fail "config ru_emulator.yml uses DPDK but the pod gets no NIC: enable sriovConfig, or network.hostNetwork" -}}
{{- end -}}
{{- else -}}
{{- if not .Values.network.hostNetwork -}}
{{- fail "config ru_emulator.yml has no dpdk section, so the emulator uses raw sockets on network_interface, a host interface: set network.hostNetwork: true" -}}
{{- end -}}
{{- $sc := .Values.securityContext | default dict -}}
{{- $caps := dig "capabilities" "add" list $sc -}}
{{- if not (or $sc.privileged (and (has "NET_RAW" $caps) (has "NET_ADMIN" $caps))) -}}
{{- fail "raw-socket fronthaul needs NET_RAW and NET_ADMIN in securityContext.capabilities.add" -}}
{{- end -}}
{{- $psc := .Values.podSecurityContext | default dict -}}
{{- $uid := "" -}}
{{- if hasKey $sc "runAsUser" }}{{ $uid = toString $sc.runAsUser }}{{ else if hasKey $psc "runAsUser" }}{{ $uid = toString $psc.runAsUser }}{{ end -}}
{{- if ne $uid "0" -}}
{{- fail "raw-socket fronthaul needs runAsUser: 0 (Kubernetes does not raise added capabilities for a non-root process)" -}}
{{- end -}}
{{- end -}}
{{- end -}}
