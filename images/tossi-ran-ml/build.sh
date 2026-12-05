#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0
# Build tossi-ran-ml from ml/ of an OCUDU-RAN commit (default: the one the TOSSI RAN images are built from).
#   ./build.sh            REGISTRY/tossi-ran-ml:0.1.0-<rev>        (CPU torch)
#   CUDA=1 ./build.sh     REGISTRY/tossi-ran-ml:0.1.0-<rev>-cuda   (CUDA torch, for a GPU node)
#   PUSH=1 ...            push it too (after docker login)
# The slice-ML models (ml/slicemanager, 25 MB) stay out: Slice-ML is not trained from AI studio yet.
set -euo pipefail
cd "$(dirname "$0")"
OCUDU=${OCUDU:-../../../OCUDU-RAN}
REV=${REV:-ba333fef16}
REGISTRY=${REGISTRY:-docker.io/tossifoundation}
TAG=0.1.0-${REV:0:5}${CUDA:+-cuda}
ctx=$(mktemp -d)
trap 'rm -rf "$ctx"' EXIT
git -C "$OCUDU" archive "$REV" ml | tar -x -C "$ctx"
rm -rf "$ctx/ml/slicemanager" "$ctx/ml/datasets"
cp Dockerfile "$ctx/"
docker build -t "$REGISTRY/tossi-ran-ml:$TAG" --build-arg OCUDU_REV="$REV" \
  ${CUDA:+--build-arg TORCH_INDEX=https://download.pytorch.org/whl/cu124} "$ctx"
docker run --rm "$REGISTRY/tossi-ran-ml:$TAG"
[ -z "${PUSH:-}" ] || docker push "$REGISTRY/tossi-ran-ml:$TAG"
echo "$REGISTRY/tossi-ran-ml:$TAG"
