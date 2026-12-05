#!/bin/bash
# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0
# build.sh NMS_REPO TAG [ENVS_FROM] : the tossi-isac-sim image from the NMS repo's isac-sim (the service) and envs/ (the
# environments). ENVS_FROM: an earlier tossi-isac-sim image whose environments are reused (no package download but the
# CPU torch), else they are built from envs/. Layers zstd-compressed (smaller downloads; containerd 1.5+ reads them).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); nms=$1; tag=$2; from=${3:-envs-build}
ctx=$(mktemp -d); trap 'rm -rf "$ctx"' EXIT
cp -r "$here/Dockerfile" "$here/envs" "$here/nohugetlb.c" "$ctx/"
mkdir "$ctx/service" && (cd "$nms/isac-sim" && tar c --exclude=__pycache__ --exclude='*.pyc' app isac-tools sionna-map requirements.txt) | tar x -C "$ctx/service"
docker buildx build --build-arg ENVS_FROM="$from" \
  --output "type=image,name=docker.io/tossifoundation/tossi-isac-sim:$tag,compression=zstd,compression-level=19,force-compression=true,oci-mediatypes=true" "$ctx"
