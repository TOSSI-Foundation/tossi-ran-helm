{{/*
SPDX-FileCopyrightText: 2026 TOSSI Foundation
SPDX-License-Identifier: Apache-2.0
*/}}

{{- define "tossi-ptp.name" -}}{{ .Release.Name | trunc 53 | trimSuffix "-" }}{{- end -}}
{{- define "tossi-ptp.domain" -}}
{{- if .Values.config -}}{{ regexFind "domainNumber\\s+\\d+" .Values.config | regexFind "\\d+" | default "0" }}{{- else -}}{{ .Values.profile.domainNumber | default 0 }}{{- end -}}
{{- end -}}
