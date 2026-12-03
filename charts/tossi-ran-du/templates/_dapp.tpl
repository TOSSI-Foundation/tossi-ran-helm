{{/*
SPDX-FileCopyrightText: 2026 TOSSI Foundation
SPDX-License-Identifier: Apache-2.0
*/}}

{{/*
dApps (values dapp.*): the pieces deployment.yaml includes when dapp.enabled. The dApp runtime admits a package only
from regular files under catalog_root, root-owned (or the DU's uid) and not group/other-writable, so the catalog is an
emptyDir that a root init container fills from the refs image and the packages' ConfigMaps (whose mounts are symlinks).
E3 has no authentication: it stays on the pod's loopback, and its clients (the E3 bridge, container dApps) are sidecars.
*/}}

{{- define "tossi-ran-du.dapp.volumes" -}}
{{- if .Values.dapp.enabled }}
- name: dapp-catalog
  emptyDir: {}
- name: dapp-run
  emptyDir: {}
{{- range $i, $cm := .Values.dapp.packageConfigMaps }}
- name: dapp-pkg-{{ $i }}
  configMap:
    name: {{ $cm | quote }}
{{- end }}
{{- end }}
{{- end -}}

{{- define "tossi-ran-du.dapp.init" -}}
{{- if .Values.dapp.enabled }}
- name: dapp-catalog
  image: "{{ .Values.dapp.refsImage.repository }}:{{ .Values.dapp.refsImage.tag }}"
  imagePullPolicy: IfNotPresent
  securityContext:
    runAsUser: 0
    runAsGroup: 0
    runAsNonRoot: false
    allowPrivilegeEscalation: false
  command: [ "sh", "-c" ]
  args:
    - |
      set -eu
      d=/catalog
      for s in {{ join " " .Values.dapp.refs }}; do
        for f in /dapps/$s /dapps/$s.so /dapps/$s.manifest.json /dapps/$s.spdx.json; do if [ -e "$f" ]; then cp "$f" "$d/"; fi; done
        [ -e "$d/$s.manifest.json" ] || { echo "no reference package $s in the refs image" >&2; exit 1; }
      done
      for p in /pkg/*; do
        [ -d "$p" ] || continue
        for f in "$p"/*; do cp -L "$f" "$d/$(basename "$f")"; done
      done
      chown -R 0:0 "$d" && chmod 0755 "$d"
      for f in "$d"/*; do if [ ! -e "$f" ]; then continue; fi; case $f in *.json|*.so) chmod 0644 "$f" ;; *) chmod 0755 "$f" ;; esac; done
      echo "dApp catalog:"; ls -l "$d"
  volumeMounts:
    - name: dapp-catalog
      mountPath: /catalog
    {{- range $i, $cm := .Values.dapp.packageConfigMaps }}
    - name: dapp-pkg-{{ $i }}
      mountPath: /pkg/{{ $i }}
      readOnly: true
    {{- end }}
{{- end }}
{{- end -}}

{{- define "tossi-ran-du.dapp.env" -}}
{{- if .Values.dapp.enabled }}
- name: OCUDU_INJECT_ENABLE
  value: {{ ternary "1" "0" .Values.dapp.injectLatency | quote }}
{{- end }}
{{- end -}}

{{- define "tossi-ran-du.dapp.mounts" -}}
{{- if .Values.dapp.enabled }}
- name: dapp-catalog
  mountPath: {{ .Values.dapp.catalogRoot }}
  readOnly: true
- name: dapp-run
  mountPath: /run/ocudu
{{- end }}
{{- end -}}

{{- /* the main container's command prefix: a DU that crashed leaves its management socket behind, and the next one
would refuse to start ("local management socket path already exists") */ -}}
{{- define "tossi-ran-du.dapp.prestart" -}}
{{- if .Values.dapp.enabled }}rm -f /run/ocudu/dapp-management.sock; {{ end }}
{{- end -}}

{{- define "tossi-ran-du.dapp.sidecars" -}}
{{- if .Values.dapp.enabled }}
{{- $e3 := .Values.dapp.e3Port }}
{{- with .Values.dapp.e3Bridge }}{{ if .enabled }}
- name: e3bridge
  image: "{{ .image.repository }}:{{ .image.tag }}"
  imagePullPolicy: IfNotPresent
  env:
    - name: E3_HOST
      value: "127.0.0.1"
    - name: E3_PORT
      value: {{ $e3 | quote }}
    - name: BRIDGE_PORT
      value: {{ .port | quote }}
  ports:
    - name: e3bridge
      containerPort: {{ .port }}
      protocol: TCP
  readinessProbe:
    httpGet:
      path: /health
      port: {{ .port }}
    periodSeconds: 5
  resources:
    requests: {cpu: 100m, memory: 128Mi}
    limits: {cpu: "1", memory: 512Mi}
{{- end }}{{ end }}
{{- range .Values.dapp.containers }}
- name: {{ .name }}
  image: {{ .image | quote }}
  imagePullPolicy: IfNotPresent
  {{- with .args }}
  args:
    {{- toYaml . | nindent 4 }}
  {{- end }}
  env:
    - name: E3_HOST
      value: "127.0.0.1"
    - name: E3_PORT
      value: {{ $e3 | quote }}
    {{- range $k, $v := .env }}
    - name: {{ $k }}
      value: {{ $v | quote }}
    {{- end }}
  resources:
    requests: {cpu: 100m, memory: 128Mi}
    limits: {cpu: "2", memory: 1Gi}
{{- end }}
{{- end }}
{{- end -}}
