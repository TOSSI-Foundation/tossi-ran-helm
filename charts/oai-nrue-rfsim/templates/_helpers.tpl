{{/*
SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
SPDX-FileCopyrightText: 2026 TOSSI Foundation
SPDX-License-Identifier: BSD-3-Clause-Open-MPI
*/}}

{{/*
Expand the name of the chart.
*/}}
{{- define "oai-nrue.name" -}}
{{- default .Chart.Name .Values.nameOverride | trunc 63 | trimSuffix "-" }}
{{- end }}

{{/*
Create a default fully qualified app name.
Truncated at 52 characters: StatefulSet pods add "-<ordinal>" and the controller-revision-hash
label adds the name plus a hash, which must stay within 63.
*/}}
{{- define "oai-nrue.fullname" -}}
{{- if .Values.fullnameOverride }}
{{- tpl .Values.fullnameOverride . | trunc 52 | trimSuffix "-" }}
{{- else }}
{{- $name := default .Chart.Name .Values.nameOverride }}
{{- if contains $name .Release.Name }}
{{- .Release.Name | trunc 52 | trimSuffix "-" }}
{{- else }}
{{- printf "%s-%s" .Release.Name $name | trunc 52 | trimSuffix "-" }}
{{- end }}
{{- end }}
{{- end }}

{{/*
Create chart name and version as used by the chart label.
*/}}
{{- define "oai-nrue.chart" -}}
{{- printf "%s-%s" .Chart.Name .Chart.Version | replace "+" "_" | trunc 63 | trimSuffix "-" }}
{{- end }}

{{/*
Common labels
*/}}
{{- define "oai-nrue.labels" -}}
helm.sh/chart: {{ include "oai-nrue.chart" . }}
{{ include "oai-nrue.selectorLabels" . }}
{{- if .Chart.AppVersion }}
app.kubernetes.io/version: {{ .Chart.AppVersion | quote }}
{{- end }}
app.kubernetes.io/managed-by: {{ .Release.Service }}
app.kubernetes.io/component: ue
{{- end }}

{{/*
Selector labels
*/}}
{{- define "oai-nrue.selectorLabels" -}}
app.kubernetes.io/name: {{ include "oai-nrue.name" . }}
app.kubernetes.io/instance: {{ .Release.Name }}
{{- end }}

{{- define "oai-nrue.serviceAccountName" -}}
{{- include "oai-nrue.fullname" . }}
{{- end }}

{{/*
Image reference: repository:tag, defaulting the tag to the chart's appVersion.
*/}}
{{- define "oai-nrue.image" -}}
{{- printf "%s:%s" .Values.image.repository (.Values.image.tag | default .Chart.AppVersion | toString) }}
{{- end }}

{{/*
The gNB rfsim server address, rendered with tpl so values can reference the release.
*/}}
{{- define "oai-nrue.serverAddr" -}}
{{- $addr := tpl (required "rfsim.serverAddr is required: the gNB's rfsim Service (tossi-ran <fullname>-rfsim) or IP" .Values.rfsim.serverAddr) . -}}
{{- $addr -}}
{{- end }}

{{/*
Name of the Secret holding the subscriber key and OPc, or empty when neither is set and OAI's
built-in defaults apply.
*/}}
{{- define "oai-nrue.secretName" -}}
{{- if .Values.subscriber.existingSecret -}}
{{- .Values.subscriber.existingSecret -}}
{{- else if or .Values.subscriber.key .Values.subscriber.opc -}}
{{- printf "%s-subscriber" (include "oai-nrue.fullname" .) -}}
{{- end -}}
{{- end }}

{{/*
Fail unless resources.requests and resources.limits both set cpu and memory.
*/}}
{{- define "oai-nrue.requireResources" -}}
{{- $resources := .Values.resources | default dict -}}
{{- range $kind := list "requests" "limits" -}}
{{- range $name := list "cpu" "memory" -}}
{{- $_ := required (printf "resources.%s.%s is required (set cpu and memory in both resources.requests and resources.limits)" $kind $name) (get (get $resources $kind | default dict) $name) -}}
{{- end -}}
{{- end -}}
{{- end -}}

{{/*
Fail on values nr-uesoftmodem or the core would reject at runtime.
*/}}
{{- define "oai-nrue.validate" -}}
{{- if gt (int .Values.replicaCount) 64 -}}
{{- fail "replicaCount is above 64, the UE limit of the OAI rfsim_ocudu build" -}}
{{- end -}}
{{- if and .Values.subscriber.key (not (regexMatch "^[0-9a-fA-F]{32}$" .Values.subscriber.key)) -}}
{{- fail "subscriber.key must be 32 hex characters" -}}
{{- end -}}
{{- if and .Values.subscriber.opc (not (regexMatch "^[0-9a-fA-F]{32}$" .Values.subscriber.opc)) -}}
{{- fail "subscriber.opc must be 32 hex characters" -}}
{{- end -}}
{{- end -}}

{{/*
Subscriber settings: the chart value when set, else global.core (shared by
tossi-ran-rfsim-testbed with the gNB chart), else the TOSSI/OAI CN5G default.
*/}}
{{- define "oai-nrue.globalCore" -}}
{{- toYaml ((.Values.global | default dict).core | default dict) -}}
{{- end -}}

{{/* IMSI printf format: subscriber.imsiFormat, else the PLMN padded to 15 digits. */}}
{{- define "oai-nrue.imsiFormat" -}}
{{- $g := include "oai-nrue.globalCore" . | fromYaml -}}
{{- if .Values.subscriber.imsiFormat -}}
{{- .Values.subscriber.imsiFormat -}}
{{- else -}}
{{- $plmn := toString (coalesce $g.plmn "00101") -}}
{{- printf "%s%%0%dd" $plmn (sub 15 (len $plmn)) -}}
{{- end -}}
{{- end -}}

{{- define "oai-nrue.dnn" -}}
{{- $g := include "oai-nrue.globalCore" . | fromYaml -}}
{{- toString (coalesce .Values.subscriber.dnn $g.dnn "oai") -}}
{{- end -}}

{{- define "oai-nrue.sst" -}}
{{- $g := include "oai-nrue.globalCore" . | fromYaml -}}
{{- toString (coalesce .Values.subscriber.sst $g.sst 1) -}}
{{- end -}}

{{- define "oai-nrue.sd" -}}
{{- $g := include "oai-nrue.globalCore" . | fromYaml -}}
{{- toString (coalesce .Values.subscriber.sd $g.sd | default "") -}}
{{- end -}}
