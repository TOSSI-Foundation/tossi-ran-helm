# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0
# tossi-ran-host: a node's side of a real radio, for the TOSSI RAN deploy agent. nodeprep.py checks and sets up the
# Open Fronthaul SR-IOV VFs and a USRP's SFP NIC; the tossi-ptp chart runs ptp4l / phc2sys from it.
#   docker build -t docker.io/tossifoundation/tossi-ran-host:0.1.2 images/tossi-ran-host
FROM debian:trixie-slim
RUN apt-get update && apt-get install -y --no-install-recommends linuxptp iproute2 ethtool kmod pciutils iputils-ping \
      util-linux python3-minimal ca-certificates && rm -rf /var/lib/apt/lists/*
COPY nodeprep.py /usr/local/bin/nodeprep.py
RUN python3 /usr/local/bin/nodeprep.py 2>&1 | head -1 && ptp4l -v
LABEL org.opencontainers.image.title="tossi-ran-host" \
      org.opencontainers.image.description="TOSSI RAN node preparation: SR-IOV fronthaul VFs, PTP (linuxptp), USRP NIC" \
      org.opencontainers.image.source="https://github.com/TOSSI-Foundation/tossi-ran-helm"
ENTRYPOINT []
CMD ["python3", "/usr/local/bin/nodeprep.py"]
