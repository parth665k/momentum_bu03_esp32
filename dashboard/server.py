#!/usr/bin/env python3
"""
Momentum BU03 UWB dashboard server.

  anchors --UDP/JSON--> this server --WebSocket--> browser (static/index.html)

Only real anchor packets are shown. Nothing is simulated: an anchor appears
on the page when its first packet arrives, and shows OFFLINE if it goes quiet.

Usage:
  pip install -r requirements.txt
  python server.py

Then open http://localhost:8080

Anchor packet (one JSON object per UDP datagram):
  {"anchor":1,"tag":1,"dist":2.347,"seq":1042,"range_ok":1030,"range_bad":12}
  - "dist" is null when a ranging exchange failed
  - "seq" increments per packet from that anchor, used to count lost packets
"""
import argparse
import asyncio
import json
import time
from collections import deque
from pathlib import Path

from aiohttp import web

STATIC_DIR = Path(__file__).resolve().parent / "static"
HIST_LEN = 1500  # readings kept per anchor for page reloads

clients = set()
state = {}  # anchor id -> dict


async def safe_send(ws, text):
    try:
        await ws.send_str(text)
    except Exception:
        clients.discard(ws)


def broadcast(msg):
    text = json.dumps(msg)
    for ws in list(clients):
        asyncio.ensure_future(safe_send(ws, text))


def ingest(pkt, ip=None):
    """Handle one decoded anchor packet."""
    try:
        aid = int(pkt["anchor"])
        seq = int(pkt.get("seq", 0))
    except (KeyError, TypeError, ValueError):
        return
    dist = pkt.get("dist")
    dist = float(dist) if isinstance(dist, (int, float)) else None
    now = time.time()
    print(
    f"UDP RX | source={ip} | anchor={aid} | tag={pkt.get('tag')} "
    f"| seq={seq} | distance={dist}",
    flush=True
    )
    s = state.setdefault(
        aid, {"lost": 0, "seq": None, "hist": deque(maxlen=HIST_LEN)}
    )
    if s["seq"] is not None:
        if seq > s["seq"] + 1:
            s["lost"] += seq - s["seq"] - 1
        elif seq < s["seq"]:
            s["lost"] = 0  # anchor rebooted, counters restarted
    s["seq"] = seq
    s.update(
        ip=ip,
        tag=pkt.get("tag"),
        dist=dist,
        t=now,
        range_ok=pkt.get("range_ok"),
        range_bad=pkt.get("range_bad"),
    )
    if dist is not None:
        s["hist"].append((now, dist))

    broadcast(
        {
            "type": "reading",
            "anchor": aid,
            "tag": s["tag"],
            "dist": dist,
            "lost": s["lost"],
            "range_ok": s["range_ok"],
            "range_bad": s["range_bad"],
            "ip": ip,
        }
    )


def snapshot():
    now = time.time()
    return {
        "type": "snapshot",
        "anchors": {
            str(a): {
                "dist": s.get("dist"),
                "age": now - s["t"],
                "lost": s["lost"],
                "range_ok": s.get("range_ok"),
                "range_bad": s.get("range_bad"),
                "ip": s.get("ip"),
                "hist": [[now - t, d] for t, d in s["hist"]],
            }
            for a, s in state.items()
        },
    }


class AnchorUdp(asyncio.DatagramProtocol):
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
        async for _ in ws:
            pass
    finally:
        clients.discard(ws)
    return ws


async def main():
    ap = argparse.ArgumentParser(description="Momentum BU03 UWB dashboard")
    ap.add_argument("--udp-port", type=int, default=4210)
    ap.add_argument("--http-port", type=int, default=8080)
    args = ap.parse_args()

    app = web.Application()
    app.add_routes([web.get("/", index), web.get("/ws", ws_handler)])
    runner = web.AppRunner(app)
    await runner.setup()
    await web.TCPSite(runner, "0.0.0.0", args.http_port).start()

    loop = asyncio.get_running_loop()
    await loop.create_datagram_endpoint(
        AnchorUdp, local_addr=("0.0.0.0", args.udp_port)
    )
    print(f"listening for anchors on UDP {args.udp_port}")
    print(f"open http://localhost:{args.http_port}")
    await asyncio.Event().wait()


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        pass