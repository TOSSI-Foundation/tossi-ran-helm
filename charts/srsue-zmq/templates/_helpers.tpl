{{/*
SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
SPDX-FileCopyrightText: 2026 TOSSI Foundation
SPDX-License-Identifier: BSD-3-Clause-Open-MPI
*/}}

{{/*
Expand the name of the chart.
*/}}
{{- define "srsue.name" -}}
{{- default .Chart.Name .Values.nameOverride | trunc 63 | trimSuffix "-" }}
{{- end }}

{{/*
Fully qualified app name, truncated at 52 for the StatefulSet's pod and revision labels.
*/}}
{{- define "srsue.fullname" -}}
{{- if .Values.fullnameOverride }}
{{- .Values.fullnameOverride | trunc 52 | trimSuffix "-" }}
{{- else }}
{{- $name := default .Chart.Name .Values.nameOverride }}
{{- if contains $name .Release.Name }}
{{- .Release.Name | trunc 52 | trimSuffix "-" }}
{{- else }}
{{- printf "%s-%s" .Release.Name $name | trunc 52 | trimSuffix "-" }}
{{- end }}
{{- end }}
{{- end }}

{{- define "srsue.chart" -}}
{{- printf "%s-%s" .Chart.Name .Chart.Version | replace "+" "_" | trunc 63 | trimSuffix "-" }}
{{- end }}

{{/*
Common labels. component=ue is what tools/k8s-e2e.sh selects UEs by, as for oai-nrue-rfsim.
*/}}
{{- define "srsue.labels" -}}
helm.sh/chart: {{ include "srsue.chart" . }}
{{ include "srsue.selectorLabels" . }}
{{- if .Chart.AppVersion }}
app.kubernetes.io/version: {{ .Chart.AppVersion | quote }}
{{- end }}
app.kubernetes.io/managed-by: {{ .Release.Service }}
app.kubernetes.io/component: ue
{{- end }}

{{- define "srsue.selectorLabels" -}}
app.kubernetes.io/name: {{ include "srsue.name" . }}
app.kubernetes.io/instance: {{ .Release.Name }}
{{- end }}

{{- define "srsue.secretName" -}}
{{- .Values.subscriber.existingSecret | default (printf "%s-subscriber" (include "srsue.fullname" .)) }}
{{- end }}

{{/*
Render-time checks: a gNB address, a 15-digit IMSI, hex key and OPc.
*/}}
{{- define "srsue.validate" -}}
{{- if not (regexMatch "^[^:]+:[0-9]+$" .Values.zmq.gnbAddr) -}}
{{- fail (printf "zmq.gnbAddr %q must be host:port of the gNB's downlink ZeroMQ socket (tossi-ran: <release>-tossi-ran-zmq:2000)" .Values.zmq.gnbAddr) -}}
{{- end -}}
{{- if not (regexMatch "^[0-9]{15}$" (toString .Values.subscriber.imsi)) -}}
{{- fail (printf "subscriber.imsi %q must be 15 digits" (toString .Values.subscriber.imsi)) -}}
{{- end -}}
{{- if not .Values.subscriber.existingSecret -}}
{{- range $k := list "key" "opc" -}}
{{- if not (regexMatch "^[0-9a-fA-F]{32}$" (toString (index $.Values.subscriber $k))) -}}
{{- fail (printf "subscriber.%s must be 32 hex digits" $k) -}}
{{- end -}}
{{- end -}}
{{- end -}}
{{- end -}}
