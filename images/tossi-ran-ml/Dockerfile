# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0

# tossi-ran-ml: OCUDU-RAN's AI-RAN trainers (ml/training, ml/analysis, the seed models), run by the RAN deploy agent as a
# Kubernetes Job (agent/ran_agent.py train): BSR periodicity and UL MCS (scikit-learn), predictive CSI (Wiener; GRU on
# torch). The context is ml/ of the OCUDU commit the DU images are built from (build.sh), so a model it trains is one
# the DU loads. CPU torch by default; TORCH_INDEX=https://download.pytorch.org/whl/cu124 for the CUDA variant.
FROM python:3.12-slim
ARG TORCH_INDEX=https://download.pytorch.org/whl/cpu
ARG OCUDU_REV=unknown
RUN pip install --no-cache-dir numpy scikit-learn joblib pyyaml \
 && pip install --no-cache-dir --index-url ${TORCH_INDEX} torch \
 && useradd -u 1000 -m ml
COPY ml /opt/ocudu/ml
LABEL org.opencontainers.image.title="tossi-ran-ml" org.tossi.ocudu-rev="${OCUDU_REV}"
WORKDIR /opt/ocudu
USER 1000
CMD ["python3", "-c", "import sklearn, torch; print('tossi-ran-ml', sklearn.__version__, torch.__version__, torch.cuda.is_available())"]
