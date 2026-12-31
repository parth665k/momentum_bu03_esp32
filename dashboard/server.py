#!/usr/bin/env python3
"""
Momentum BU03 UWB dashboard server.

  tag --UDP/JSON--> this server --WebSocket--> browser (static/index.html)

The tag computes every distance and is the only node on Wi-Fi. Only real tag
packets are shown. Nothing is simulated: an anchor appears on the page when the
tag first reports a range to it, and shows OFFLINE if it goes quiet.

Usage:
  pip install -r requirements.txt
  python server.py

Then open http://localhost:8080

Tag packet (one JSON object per UDP datagram):
  {"anchor":1,"tag":1,"dist":2.347,"seq":1042,"range_ok":1030,"range_bad":12}
  - "dist" is null when a ranging exchange failed
  - "anchor" is the anchor the distance was measured to, "tag" is the reporter
  - "seq" increments per packet for each anchor, used to count lost packets
  - delay calibration fields: "dly_a" / "dly_t" (anchor and tag antenna delay,
    "dly_a" is null until the anchor has reported), "cal" (0 idle, 1 tuning,
    2 locked, 3 limit), "target" (true distance the tag holds, or null),
    "cal_avg" (mean of its last batch, or null)

Commands sent back to the tag (UDP, port --cmd-port, from the browser):
  {"cmd":"target","anchor":2,"dist":1.5}   true distance in metres, tag starts tuning
  {"cmd":"stop","anchor":2}                stop tuning, keep the delays as they are
"""
import threading
import sys
import csv
import argparse
import asyncio
import json
import time
from collections import deque
from pathlib import Path

from aiohttp import web

import accuracy
import ekf

STATIC_DIR = Path(__file__).resolve().parent / "static"
HIST_LEN = 1500  # readings kept per anchor for page reloads

clients = set()
state = {}  # anchor id -> dict
udp_transport = None
cmd_port = 4211
tag_ip = None  # source of the last tag packet


def send_cmd(aid, cmd):
    """Send a command to the tag's real IP (source of the last packet for
    this anchor id)."""
    s = state.get(aid)
    if udp_transport is None or not s or not s.get("ip"):
        print(f"CMD not sent: no tag has reported anchor {aid} yet", flush=True)
        return
    udp_transport.sendto(json.dumps(cmd).encode(), (s["ip"], cmd_port))
    print(f"CMD TX | anchor={aid} | {cmd}", flush=True)


def handle_ws(m):
    """Message from the browser."""
    global log_label
    if m.get("type") == "label":
        log_label = str(m.get("label", "")).strip()
        print(f"LABEL = {log_label!r}", flush=True)
        broadcast({"type": "label", "label": log_label})
        return
    if m.get("type") == "ekf":
        ekf.config(m)
        return
    if m.get("type") == "drive":
        ekf.drive(m.get("v", 0), m.get("w", 0))
        return
    if m.get("type") == "tag_cmd":
        cmd = m.get("cmd")
        if udp_transport is None or not tag_ip or not isinstance(cmd, dict):
            print("CMD not sent: no tag packet received yet", flush=True)
            return
        udp_transport.sendto(json.dumps(cmd, separators=(",", ":")).encode(), (tag_ip, cmd_port))
        print(f"CMD TX | {cmd}", flush=True)
        return
    try:
        aid = int(m.get("anchor"))
    except (TypeError, ValueError):
        return
    if m.get("type") == "cal_target":
        try:
            dist = float(m.get("dist"))
        except (TypeError, ValueError):
            return
        if 0.0 < dist < 200.0:
            send_cmd(aid, {"cmd": "target", "anchor": aid, "dist": round(dist, 4)})
    elif m.get("type") == "cal_stop":
        send_cmd(aid, {"cmd": "stop", "anchor": aid})


async def safe_send(ws, text):
    try:
        await ws.send_str(text)
    except Exception:
        clients.discard(ws)


def broadcast(msg):
    text = json.dumps(msg)
    for ws in list(clients):
        asyncio.ensure_future(safe_send(ws, text))


# NLOS log: one CSV row per reading. Type a note + Enter in this terminal to
# label the rows that follow, e.g. "A1 person, true 2.50".
LOG_PATH = Path(__file__).with_name("range_log.csv")
LOG_FIELDS = ["anchor", "seq", "dist", "nlos", "gap_db", "pp_fp", "raw", "outlier", "gate"]
log_label = ""


def log_row(pkt):
    new = not LOG_PATH.exists()
    with LOG_PATH.open("a", newline="", encoding="utf-8") as fh:
        w = csv.writer(fh)
        if new:
            w.writerow(["time", *LOG_FIELDS, "label"])
        w.writerow([f"{time.time():.3f}", *(pkt.get(k) for k in LOG_FIELDS), log_label])


def read_labels():
    global log_label
    for line in sys.stdin:
        log_label = line.strip()
        print(f"LABEL = {log_label!r}", flush=True)


def ingest(pkt, ip=None):
    """Handle one decoded tag packet."""
    global tag_ip
    tag_ip = ip or tag_ip
    if pkt.get("survey"):
        broadcast({**pkt, "type": "survey"})
        return
    out = ekf.on_packet(pkt)
    if out:
        broadcast(out)
    try:
        aid = int(pkt["anchor"])
        seq = int(pkt.get("seq", 0))
    except (KeyError, TypeError, ValueError):
        return
    log_row(pkt)
    accuracy.on_packet(pkt)
    dist = pkt.get("dist")
    dist = float(dist) if isinstance(dist, (int, float)) else None
    now = time.time()
    print(
    f"UDP RX | source={ip} | anchor={aid} | tag={pkt.get('tag')} "
    f"| seq={seq} | distance={dist} | nlos={pkt.get('nlos')} | outlier={pkt.get('outlier')}",
    flush=True
    )
    s = state.setdefault(
        aid, {"lost": 0, "seq": None, "hist": deque(maxlen=HIST_LEN)}
    )
    if s["seq"] is not None:
        if seq > s["seq"] + 1:
            s["lost"] += seq - s["seq"] - 1
        elif seq < s["seq"]:
            s["lost"] = 0  # tag rebooted, counters restarted
    s["seq"] = seq
    s.update(
        ip=ip,
        tag=pkt.get("tag"),
        dist=dist,
        nlos=pkt.get("nlos"),
        t=now,
        range_ok=pkt.get("range_ok"),
        range_bad=pkt.get("range_bad"),
        dly_a=pkt.get("dly_a"),
        dly_t=pkt.get("dly_t"),
        cal=pkt.get("cal"),
        target=pkt.get("target"),
        cal_avg=pkt.get("cal_avg"),
    )
    if dist is not None:
        s["hist"].append((now, dist))

    broadcast(
        {
            "type": "reading",
            "anchor": aid,
            "tag": s["tag"],
            "dist": dist,
            "nlos": s["nlos"],
            "lost": s["lost"],
            "range_ok": s["range_ok"],
            "range_bad": s["range_bad"],
            "dly_a": s["dly_a"],
            "dly_t": s["dly_t"],
            "cal": s["cal"],
            "target": s["target"],
            "cal_avg": s["cal_avg"],
            "gate": pkt.get("gate"),
            "ip": ip,
        }
    )


def snapshot():
    now = time.time()
    return {
        "type": "snapshot",
        "label": log_label,
        "anchors": {
            str(a): {
                "dist": s.get("dist"),
                "nlos": s.get("nlos"),
                "age": now - s["t"],
                "lost": s["lost"],
                "range_ok": s.get("range_ok"),
                "range_bad": s.get("range_bad"),
                "dly_a": s.get("dly_a"),
                "dly_t": s.get("dly_t"),
                "cal": s.get("cal"),
                "target": s.get("target"),
                "cal_avg": s.get("cal_avg"),
                "ip": s.get("ip"),
                "hist": [[now - t, d] for t, d in s["hist"]],
            }
            for a, s in state.items()
        },
    }


class TagUdp(asyncio.DatagramProtocol):
    def datagram_received(self, data, addr):
        try:
            pkt = json.loads(data)
        except ValueError:
            return
        if isinstance(pkt, dict):
            ingest(pkt, addr[0])


async def index(request):
    return web.FileResponse(STATIC_DIR / "index.html")


async def ws_handler(request):
    ws = web.WebSocketResponse(heartbeat=15)
    await ws.prepare(request)
    clients.add(ws)
    await ws.send_str(json.dumps(snapshot()))
    try:
        async for msg in ws:
            if msg.type != web.WSMsgType.TEXT:
                continue
            try:
                m = json.loads(msg.data)
            except ValueError:
                continue
            if isinstance(m, dict):
                handle_ws(m)
    finally:
        clients.discard(ws)
    return ws


async def main():
    ap = argparse.ArgumentParser(description="Momentum BU03 UWB dashboard")
    ap.add_argument("--udp-port", type=int, default=4210)
    ap.add_argument("--http-port", type=int, default=8080)
    ap.add_argument("--cmd-port", type=int, default=4211,
                    help="UDP port the tag listens on for commands")
    args = ap.parse_args()
    global udp_transport, cmd_port
    cmd_port = args.cmd_port

    app = web.Application()
    app.add_routes([web.get("/", index), web.get("/ws", ws_handler)])

    def send_tag(cmd):
        if udp_transport is not None and tag_ip:
            udp_transport.sendto(json.dumps(cmd).encode(), (tag_ip, cmd_port))

    accuracy.setup(app, send_tag)
    async def ekf_js(request):
        return web.FileResponse(STATIC_DIR / "ekf.js")

    app.add_routes([web.get("/ekf.js", ekf_js)])
    ekf.start_ros()
    runner = web.AppRunner(app)
    await runner.setup()
    await web.TCPSite(runner, "0.0.0.0", args.http_port).start()

    loop = asyncio.get_running_loop()
    udp_transport, _ = await loop.create_datagram_endpoint(
        TagUdp, local_addr=("0.0.0.0", args.udp_port)
    )
    print(f"listening for the tag on UDP {args.udp_port}")
    print(f"open http://localhost:{args.http_port}")
    await asyncio.Event().wait()


if __name__ == "__main__":
    threading.Thread(target=read_labels, daemon=True).start()
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        pass