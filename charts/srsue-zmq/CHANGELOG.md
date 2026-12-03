<!-- SPDX-FileCopyrightText: 2026 TOSSI Foundation -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Changelog

## 0.1.0 (2026-11-02)

First version: one srsUE (srsRAN 4G 23.11) over ZeroMQ for tossi-ran's `radio.mode zmq`, configured
as the OCUDU srsUE tutorial (10 MHz FDD, band 3). StatefulSet of one, Service for the uplink
socket, subscriber key and OPc in a Secret, Ready when the PDU session is up, `component=ue`
label so `tools/k8s-e2e.sh` tests it like the OAI UEs. Render-time checks of `zmq.gnbAddr`, the
IMSI and the key and OPc.
