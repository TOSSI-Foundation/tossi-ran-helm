#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 TOSSI Foundation
# SPDX-License-Identifier: Apache-2.0
"""Write Helm values for the NTN runs of OCUDU-RAN's configs/ntn over the rfsimulator (OAI nrUE).

    tools/ntn-values.py geo   <OCUDU-RAN> <out_dir>        # out_dir/testbed.yaml: tossi-ran-rfsim-testbed
    tools/ntn-values.py leo   <OCUDU-RAN> <out_dir> [lead]
    tools/ntn-values.py nrppa <OCUDU-RAN> <out_dir> [lead] # LEO + NRPPa/PRS positioning (LMF in the core)
    tools/ntn-values.py ho    <OCUDU-RAN> <out_dir> [lead] # out_dir/{ue,sat1,sat2}.yaml: oai-nrue-rfsim + 2x tossi-ran
    tools/ntn-values.py satswitch <OCUDU-RAN> <out_dir> [lead]  # one gNB switching satellites (leo_satswitch.yml)
    tools/ntn-values.py rfsim-ho <OCUDU-RAN> <out_dir>       # out_dir/{gnb1,gnb2}.yaml: terrestrial Xn handover

The gNB config is the repo's file (with leo_nrppa.yml or leo_ho_sat{1,2}.yml merged on the LEO base, as
`gnb -c base -c overlay` does), with the log/pcap paths moved under the chart's log mount and
epoch_timestamp stamped `lead` seconds ahead. The gNB parses the epoch once and a LEO ephemeris must be fresh
when the UE connects, so write the file right before `helm install`, as scripts/run_leo_rfsim.sh does.
The UE side is the command line of scripts/run_{geo,leo,leo_ho}_rfsim.sh; position0, the LEO channelmod and
the PRS config go in through the oai-nrue-rfsim chart's `ueConfig`.

rfsim-ho is the terrestrial pair configs/gnb{1,2}_rfsim_ho_tossicore.yaml (one carrier, PCI 1 and 2, XnAP on the
node's loopback), with the core's identity from env when set: PLMN, TAC, SST, SD (empty SD: none).

Handover only (env): UE_IP, the UE pod's IP (it is the rfsimulator server); BIND1/BIND2, the N2/N3 addresses
of the two gNBs on the host network (both on the core's network); AMF, the core's N2 address (default: the config's).
"""
import datetime
import json
import os
import re
import sys

import yaml

RADIO = {"prb": 52, "numerology": 0, "band": 256, "frequency": 2185000000, "ssb": 62}
LEO_ARGS = ["--CO", "-190000000", "--time-sync-I", "0.1", "--ntn-initial-time-drift", "-40"]
GEO_POS = "position0 = { x = 6378137.0; y = 0.0; z = 0.0; };\n"
LEO_CONF = """position0 = { x = 0.0; y = 0.0; z = 6356752.314; };
channelmod = {
  max_chan = 10;
  modellist = "modellist_rfsimu_1";
  modellist_rfsimu_1 = (
    { model_name = "rfsimu_channel_enB0"; type = "SAT_LEO_TRANS"; noise_power_dB = -100; },
    { model_name = "rfsimu_channel_ue0";  type = "SAT_LEO_TRANS"; noise_power_dB = -100; }
  );
};
"""
# ue.ntn.leo.rfsim.prs.conf: the DL-PRS of configs/ntn/leo_nrppa.yml, for the UE Rx-Tx measurement.
PRS_CONF = """PRSs = ({
  Active_gNBs = 1;
  prs_config0 = ({
    gNB_id = 0; NumPRSResources = 1; PRSResourceSetPeriod = [160, 5]; SymbolStart = [4]; NumPRSSymbols = [4];
    NumRB = 48; RBOffset = 0; CombSize = 4; REOffset = [0]; PRSResourceOffset = [0]; PRSResourceRepetition = 1;
    PRSResourceTimeGap = 1; NPRS_ID = [1]; MutingPattern1 = []; MutingPattern2 = []; MutingBitRepetition = 1;
  });
});
"""
LOG = "/var/log/tossi-ran"


def merge(a, b):
    for k, v in b.items():
        a[k] = merge(a[k], v) if isinstance(v, dict) and isinstance(a.get(k), dict) else v
    return a


def gnb_config(repo, files, lead):
    cfg = {}
    for f in files:
        merge(cfg, yaml.safe_load(open(f"{repo}/configs/ntn/{f}")))
    if lead is not None:
        epoch = datetime.datetime.now(datetime.timezone.utc) + datetime.timedelta(seconds=lead)
        cfg["cell_cfg"]["ntn"]["epoch_timestamp"] = epoch.strftime("%Y-%m-%dT%H:%M:%S")
    cfg["log"]["filename"] = f"{LOG}/gnb.log"
    for k, v in cfg.get("pcap", {}).items():
        if k.endswith("filename"):
            cfg["pcap"][k] = re.sub(r"^/tmp/", f"{LOG}/", v)
    return cfg


def block(text, indent):
    pad = " " * indent
    return "\n".join(pad + line if line else "" for line in text.rstrip("\n").split("\n"))


def gnb_values(cfg, top="gnb"):
    body = block(yaml.safe_dump(cfg, sort_keys=False, width=200), 6 if top else 4)
    if top:
        return f"{top}:\n  config:\n    gnb-config.yml: |-\n{body}\n"
    return f"config:\n  gnb-config.yml: |-\n{body}\n"


def cfg_values(cfg, top, key):
    """{top: {config: {key: cfg}}} as values text (the CU's cu-config.yml, the DU's du-config.yml)."""
    return f"{top}:\n  config:\n    {key}: |-\n" + block(yaml.safe_dump(cfg, sort_keys=False, width=200), 6) + "\n"


def chart_config(chart, key):
    """A chart's default config (this package's charts/<chart>/values.yaml config.<key>)."""
    here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    return yaml.safe_load(yaml.safe_load(open(f"{here}/charts/{chart}/values.yaml"))["config"][key])


def ue_values(args, conf, top="ue"):
    pad = "  " if top else ""
    out = f"{top}:\n" if top else ""
    out += f"{pad}radio: {json.dumps(RADIO)}\n{pad}extraArgs: {json.dumps(args)}\n{pad}ueConfig: |\n"
    return out + block(conf, len(pad) + 2) + "\n"


def write(path, text, epoch_cfg=None):
    with open(path, "w") as f:
        if epoch_cfg is not None:
            f.write(f"# epoch_timestamp {epoch_cfg['cell_cfg']['ntn']['epoch_timestamp']} UTC\n")
        f.write(text)
    print(path)


def main():
    kind, repo, out = sys.argv[1], sys.argv[2], sys.argv[3]
    lead = int(sys.argv[4]) if len(sys.argv) > 4 else 20
    os.makedirs(out, exist_ok=True)
    if kind == "geo":
        cfg = gnb_config(repo, ["geo_rfsim_gnb.yml"], lead)
        args = ["--CO", "-190000000", "--rfsimulator.prop_delay", "119.36926"]
        write(f"{out}/testbed.yaml", gnb_values(cfg) + ue_values(args, GEO_POS), cfg)
    elif kind in ("leo", "nrppa"):
        files = ["leo_rfsim_gnb.yml"] + (["leo_nrppa.yml"] if kind == "nrppa" else [])
        cfg = gnb_config(repo, files, lead)
        conf = LEO_CONF + (PRS_CONF if kind == "nrppa" else "")
        write(f"{out}/testbed.yaml", gnb_values(cfg) + ue_values(LEO_ARGS, conf), cfg)
    elif kind == "satswitch":
        # One gNB, the satellite switch at epoch + SWITCH_AT s (scripts/run_leo_satswitch_rfsim.sh): the second
        # satellite's ephemeris shares the epoch, and t_service / t_service_start name the switch.
        cfg = gnb_config(repo, ["leo_rfsim_gnb.yml", "leo_satswitch.yml"], lead)
        ntn = cfg["cell_cfg"]["ntn"]
        epoch = ntn["epoch_timestamp"]
        switch = (datetime.datetime.strptime(epoch, "%Y-%m-%dT%H:%M:%S")
                  + datetime.timedelta(seconds=int(os.environ.get("SWITCH_AT", "252")))).strftime("%Y-%m-%dT%H:%M:%S")
        ntn["t_service"] = switch
        ntn["sat_switch_with_resync"]["epoch_timestamp"] = epoch
        ntn["sat_switch_with_resync"]["t_service_start"] = switch
        write(f"{out}/testbed.yaml", gnb_values(cfg) + ue_values(LEO_ARGS, LEO_CONF), cfg)
    elif kind == "leo-cu-du":
        # CU and DU over F1 on the LEO pass: the DU takes the gNB's radio, cell and SRBs over the DU chart's own
        # config, the CU the gNB's timers for the long round trip (the AMF, PLMN and slices come from the core)
        leo = gnb_config(repo, ["leo_rfsim_gnb.yml"], lead)
        du = chart_config("tossi-ran-du", "du-config.yml")
        du.update({k: leo[k] for k in ("ru_sdr", "cell_cfg", "srbs") if k in leo})
        cu = chart_config("tossi-ran-cu", "cu-config.yml")
        merge(cu, {"cu_cp": {k: v for k, v in leo["cu_cp"].items() if k != "amf"}})
        write(f"{out}/testbed.yaml", cfg_values(cu, "cu", "cu-config.yml") + cfg_values(du, "du", "du-config.yml")
              + ue_values(LEO_ARGS, LEO_CONF), leo)
    elif kind == "sionna":
        # the monolithic gNB over a Sionna ray-traced channel (configs/gnb_sionna_rfsim.yaml), its live channel at
        # LIVE_CHANNEL (the Sionna channel service, AI studio Simulation)
        cfg = gnb_config(repo, ["../gnb_sionna_rfsim.yaml"], None)
        live = os.environ.get("LIVE_CHANNEL") or "127.0.0.1:5566"
        cfg["ru_sdr"]["device_args"] = re.sub(r"live=tcp://[^,]+", f"live=tcp://{live}", cfg["ru_sdr"]["device_args"])
        write(f"{out}/testbed.yaml", gnb_values(cfg) + "  image:\n    variant: sionna\n")
    elif kind in ("ho", "dualsat"):
        # ho: the inter-satellite handover pair (leo_ho_sat*.yml); dualsat: both satellites serving the UE at once for
        # positioning (leo_dualsat_sat*.yml, scripts/run_leo_dualsat_rfsim.sh)
        ue_ip, binds = os.environ["UE_IP"], [os.environ["BIND1"], os.environ["BIND2"]]
        epoch = None
        for i, bind in ((1, binds[0]), (2, binds[1])):
            cfg = gnb_config(repo, ["leo_rfsim_gnb.yml", f"leo_{'ho' if kind == 'ho' else 'dualsat'}_sat{i}.yml"], lead)
            if epoch:  # one epoch for both satellites: the pass table in leo_ho_sat2.yml is relative to it
                cfg["cell_cfg"]["ntn"]["epoch_timestamp"] = epoch
            epoch = cfg["cell_cfg"]["ntn"]["epoch_timestamp"]
            cfg["cu_cp"]["amf"]["addr"] = os.environ.get("AMF") or cfg["cu_cp"]["amf"]["addr"]
            cfg["cu_cp"]["amf"]["bind_addr"] = bind
            cfg["cu_up"]["ngu"]["socket"][0]["bind_addr"] = bind
            cfg["ru_sdr"]["device_args"] = re.sub(r"serveraddr=[^,]+", f"serveraddr={ue_ip}", cfg["ru_sdr"]["device_args"])
            cfg["remote_control"] = {"enabled": True, "bind_addr": "127.0.0.1", "port": 8010 + i}
            # JSON metrics to remote-control subscribers (an NMS), as OCUDU-RAN's README "External NMS interface"
            m = cfg.setdefault("metrics", {})
            m["enable_json"] = True
            m.setdefault("layers", {}).update({"enable_sched_ue": True, "enable_rlc": True, "enable_du_low": True})
            m.setdefault("periodicity", {}).setdefault("du_report_period", 1000)
            write(f"{out}/sat{i}.yaml", gnb_values(cfg, top=None), cfg)
        write(f"{out}/ue.yaml", ue_values(LEO_ARGS, LEO_CONF, top=None))
    elif kind == "rfsim-ho":
        ue_ip, binds = os.environ["UE_IP"], [os.environ["BIND1"], os.environ["BIND2"]]
        plmn, tac, sst, sd = (os.environ.get(k) for k in ("PLMN", "TAC", "SST", "SD"))
        for i, bind in ((1, binds[0]), (2, binds[1])):
            cfg = gnb_config(repo, [f"../gnb{i}_rfsim_ho_tossicore.yaml"], None)
            cc, cp = cfg["cell_cfg"], cfg["cu_cp"]
            cp["amf"]["addr"] = os.environ.get("AMF") or cp["amf"]["addr"]
            cp["amf"]["bind_addr"] = bind
            cfg["cu_up"]["ngu"]["socket"][0].update(bind_addr=bind, ext_addr=bind)
            cfg["ru_sdr"]["device_args"] = re.sub(r"serveraddr=[^,]+", f"serveraddr={ue_ip}", cfg["ru_sdr"]["device_args"])
            # the core's identity, wherever the config names it (TAI list, cell, the neighbour cell)
            sl = {"sst": int(sst or 1), **({"sd": int(sd)} if sd else {})} if (sst or sd is not None) else None
            for ta in cp["amf"]["supported_tracking_areas"]:
                ta["tac"] = int(tac or ta["tac"])
                for pl in ta["plmn_list"]:
                    pl["plmn"] = plmn or pl["plmn"]
                    if sl:
                        pl["tai_slice_support_list"] = [sl]
            cc["plmn"], cc["tac"] = plmn or cc["plmn"], int(tac or cc["tac"])
            if sl:
                cc["slicing"] = [sl]
            for c in cp.get("mobility", {}).get("cells", []):
                if "plmn" in c:
                    c["plmn"], c["tac"] = plmn or c["plmn"], int(tac or c["tac"])
            # remote control (the NMS's metrics and its handover button): 8021, 8022, apart from the NTN pair's 8011/8012
            cfg["remote_control"] = {"enabled": True, "bind_addr": "127.0.0.1", "port": 8020 + i}
            m = cfg.setdefault("metrics", {})
            m["enable_json"] = True
            m.setdefault("layers", {}).update({"enable_sched_ue": True, "enable_rlc": True, "enable_du_low": True})
            m.setdefault("periodicity", {}).setdefault("du_report_period", 1000)
            write(f"{out}/gnb{i}.yaml", gnb_values(cfg, top=None))
    else:
        sys.exit(f"unknown kind {kind}")


if __name__ == "__main__":
    main()
