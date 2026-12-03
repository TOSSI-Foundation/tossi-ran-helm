<!-- SPDX-FileCopyrightText: 2026 TOSSI Foundation -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# coRAN Labs ISAC node image

OAI `nr-uesoftmodem` with the CSI-RS sensing tap, built from
[coranlabs/ISAC_node_nrUE](https://github.com/coranlabs/ISAC_node_nrUE) (cloned at build time, `ISAC_REF`, default
`main`). It includes UHD 4.7.0 for the USRP (X410 in the reference testbed) and the receiver tools in
`/opt/isac/tools`. The tools run headless in the image: the CSI monitor, `isac_range_doppler.py --headless`, and the
selftest, which runs at build time. Deployed by the `isac-node` chart, and by the `isac-liteon` stack of the deploy agent
(the NMS's Deploy → ISAC tab). Background: https://coranlabs.com/isac.

## The local development registry

Images under development go to a registry on the build host, so a cluster or a developer pulls
`localhost:5050/coranlabs/isac-node:<tag>` without Docker Hub. Port 5000 is taken by the NMS backend, so the registry
uses 5050:

    docker run -d --name tossi-registry --restart=always -p 127.0.0.1:5050:5000 -v tossi-registry:/var/lib/registry registry:2

Build and push (tag = the ISAC_node_nrUE commit, plus `latest`):

    REF=$(git ls-remote https://github.com/coranlabs/ISAC_node_nrUE.git refs/heads/main | cut -c1-10)
    docker build -f images/isac-node/Dockerfile --build-arg ISAC_REF=$REF \
      -t localhost:5050/coranlabs/isac-node:$REF -t localhost:5050/coranlabs/isac-node:latest images/isac-node
    docker push localhost:5050/coranlabs/isac-node:$REF && docker push localhost:5050/coranlabs/isac-node:latest
    curl -s localhost:5050/v2/coranlabs/isac-node/tags/list

The charts and stacks pull `docker.io/adityagairola23/isac-node:<REF>` (the published name, like every TOSSI image).
Tag the build with it too, and push it to Docker Hub for any other server:

    docker tag localhost:5050/coranlabs/isac-node:$REF docker.io/adityagairola23/isac-node:$REF
    docker push docker.io/adityagairola23/isac-node:$REF

The registry listens on the host's loopback only and has no authentication. A cluster node on the same host pulls
from it as `localhost:5050/...`. Other hosts need the registry bound to an address they reach, with TLS or their
runtime's insecure-registry setting.

## Running it by hand

    docker run --rm -it --privileged --network host localhost:5050/coranlabs/isac-node \
      nr-uesoftmodem -O ue.conf --usrp-args "type=x4xx,addr=192.168.20.2,clock_source=external,time_source=external" \
      -r 273 --numerology 1 --band 78 -C 3450720000 --ssb 1518 --ue-nb-ant-rx 2 --ue-nb-ant-tx 1 --ue-rxgain 40 \
      --ue-fo-compensation --ue-timing-correction-disable --uecap_file /opt/oai-nr-ue/etc/uecap_ports1.xml \
      --isac-udp 127.0.0.1:5556
    docker run --rm -it --network host localhost:5050/coranlabs/isac-node \
      python3 /opt/isac/tools/isac_csi_monitor.py --bind 127.0.0.1 --port 5556 --csi-type trs --rx 0
