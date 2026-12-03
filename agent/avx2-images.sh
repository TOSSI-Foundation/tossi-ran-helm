#!/bin/sh
# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0
# Helm post-renderer (the agent adds it on a node whose CPU has no AVX-512): the TOSSI RAN images are compiled for
# AVX-512 (x86-64-v4) and stop with "illegal instruction" on AVX2-only CPUs (desktop Intel Core, many AMD); each one
# listed in AVX2_IMAGES also has an AVX2 build (x86-64-v3), tagged <tag>-avx2 (latest: avx2). Rewrites only those.
AVX2_IMAGES=${AVX2_IMAGES:-"tossi-ran-cu tossi-ran-rfsim-du-sionna isac-node"}
names=$(echo "$AVX2_IMAGES" | tr ' ' '|')
# an AVX2 build from other source than its AVX-512 twin: the rfsimfix DU's source (OCUDU 2eb6e5015f) is lost, its
# AVX2 build is dev_26_10 073c1e279b (ba333 + 3 NTN commits)
exec sed -E \
  -e "s#(/tossi-ran-rfsim-du-sionna):ba333-rfsimfix([\"' ]|$)#\1:073c1e279b-avx2\2#" \
  -e "s#(image: *[\"']?)([^\"' ]*/($names)):([^\"' @]+)#\1\2:\4-avx2#" \
  -e "s#:latest-avx2#:avx2#; s#-avx2-avx2#-avx2#; s#:avx2-avx2#:avx2#"
