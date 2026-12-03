#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0
"""stage-refs.py <sdk build dir> <out dir>: the reference dApp packages this TOSSI-RAN port runs (TOSSI-RAN
docs/DAPP_CATALOG.md), each as its three files (artifact, <stem>.manifest.json, <stem>.spdx.json), and catalog.json:
one entry per package, from its manifest, with what the port's rfsim runs showed.

Left out: ref_spectrumd_cpu (its worker exits at start-up, a race in the process supervisor: use ref_spectrum_cpu),
Class A (the GPU receiver is not ported), the CUDA and Python packages, and the failure fixtures."""
import hashlib
import json
import shutil
import sys
from pathlib import Path

# stem: (status, note)
REFS = {
    "ref_scheduler_cpu": ("tested", "Class B reference scheduler: ships as a pass-through (every stage off); its stages "
                          "(rank, MCS, OLLA, packing, TPC, PRB avoidance) are set live. About 2 us per slot call"),
    "ref_spectrum_cpu": ("tested", "Class C UL spectrum, in the DU process: the spectrum authority (interference map, quiet "
                         "periods). One spectrum authority per DU"),
    "ref_srs_isac_cpu": ("tested", "Class C SRS-ISAC, in the DU process: needs periodic SRS (cell_cfg.srs)"),
    "ref_srs_isacd_cpu": ("tested", "Class C SRS-ISAC as a separate process the DU supervises (shared-memory ring); "
                          "survives a worker kill. Needs periodic SRS"),
    "ref_spectrum_observerd_cpu": ("untested", "Class C UL spectrum observer as a separate process: no authority, may run "
                                   "beside ref_spectrum_cpu"),
    "ref_srs_channel_estimator_cpu": ("untested", "SRS channel estimator, in the DU process"),
}


def sha256(p: Path) -> str:
    return hashlib.sha256(p.read_bytes()).hexdigest()


def main(build: Path, out: Path):
    out.mkdir(parents=True, exist_ok=True)
    catalog = []
    for stem, (status, note) in REFS.items():
        mf = build / f"{stem}.manifest.json"
        m = json.loads(mf.read_text())
        art = build / m["artifact"]
        sbom = build / m["provenance"]["sbom"]
        if sha256(art) != m["sha256"]:
            sys.exit(f"{stem}: the artifact's sha256 is not the manifest's")
        for src in (art, mf, sbom):
            shutil.copy2(src, out / src.name)
        (out / art.name).chmod(0o755 if not art.suffix else 0o644)
        ifs = m.get("interfaces", [])
        catalog.append({
            "stem": stem, "package_id": m["package_id"], "name": m["global_name"], "vendor": m["vendor"],
            "version": m["version"], "artifact": art.name, "manifest": mf.name, "sbom": sbom.name,
            "sha256": m["sha256"], "bytes": art.stat().st_size,
            "placements": m["placements"], "backends": m["backends"],
            "class": "".join(sorted({i["class"] for i in ifs})),
            "interfaces": [{"id": i["interface_id"], "hex": f"0x{i['interface_id']:08x}", "class": i["class"],
                            "capabilities": i.get("capabilities", 0)} for i in ifs],
            "status": status, "note": note, "source": "reference",
        })
        print(f"{stem}: {art.name} {art.stat().st_size} B, class {catalog[-1]['class']}, {status}")
    (out / "catalog.json").write_text(json.dumps({"packages": catalog}, indent=1))


if __name__ == "__main__":
    main(Path(sys.argv[1]), Path(sys.argv[2]))
