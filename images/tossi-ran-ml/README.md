<!-- SPDX-FileCopyrightText: 2026 TOSSI Foundation -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# tossi-ran-ml

The AI-RAN trainers of OCUDU-RAN (`ml/training`) in an image, for AI studio's training jobs: the RAN deploy agent runs
it as a Kubernetes Job, copies the chosen datasets in, runs the stack's trainer (`agent/stacks.yaml`, `ml.models`) and
copies the model out. Nothing runs on the host.

```bash
./build.sh                 # docker.io/tossifoundation/tossi-ran-ml:0.1.0-ba333
CUDA=1 ./build.sh          # ...-cuda, torch with CUDA for the CSI GRU on a GPU node
PUSH=1 ./build.sh          # and push (docker login first)
```

The agent takes the image from `TOSSI_RAN_ML_IMAGE` (and `TOSSI_RAN_ML_IMAGE_CUDA` for GPU nodes), or a stack's
`ML_IMAGE` setting. Build it from the same OCUDU commit as the DU images (`REV`), so the models it writes are ones the
DU's loader reads.
