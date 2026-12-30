"""Range accuracy logger: phone page at /phone, two CSV files next to this file."""
import asyncio
import csv
import statistics
import time
from pathlib import Path

from aiohttp import web

DIR = Path(__file__).resolve().parent
SUMMARY = DIR / "accuracy_summary.csv"
SAMPLES = DIR / "accuracy_samples.csv"
SUMMARY_FIELDS = ["id", "time", "anchor", "actual_m", "avg_1s_m", "err_1s_m", "n_1s",
                  "avg_5s_m", "err_5s_m", "std_5s_m", "n_5s", "dly_tag", "dly_anchor"]
SAMPLE_FIELDS = ["log_id", "t_s", "anchor", "seq", "actual_m", "raw_m", "dly_tag", "dly_anchor"]
RECORD_S = 5.0

wanted = None   # anchor the tag should log, 0 = off, None = never asked
last = {}       # newest packet of each anchor
rec = None      # recording in progress
message = ""


def is_ready(p, anchor):
    """Tag is in logging mode on this anchor and both use the same delay."""
    return p.get("log") == anchor and p.get("dly_t") is not None and p.get("dly_a") == p.get("dly_t")


def on_packet(p):
    aid = p.get("anchor")
    now = time.monotonic()
    last[aid] = (now, p)
    if (rec and aid == rec["anchor"] and now - rec["t0"] <= RECORD_S
            and is_ready(p, aid) and isinstance(p.get("raw"), (int, float))):
        rec["samples"].append({
            "log_id": rec["id"], "t_s": round(now - rec["t0"], 3), "anchor": aid,
            "seq": p.get("seq"), "actual_m": rec["actual"], "raw_m": p["raw"],
            "dly_tag": p["dly_t"], "dly_anchor": p["dly_a"]})


def read(path):
    if not path.exists():
        return []
    with path.open(newline="", encoding="utf-8") as fh:
        return list(csv.DictReader(fh))


def write(path, fields, rows):
    tmp = path.with_suffix(".tmp")
    with tmp.open("w", newline="", encoding="utf-8") as fh:
        w = csv.DictWriter(fh, fields)
        w.writeheader()
        w.writerows(rows)
    tmp.replace(path)


def finish():
    global rec, message
    r, rec = rec, None
    s = r["samples"]
    if not s:
        message = "No data, nothing saved"
        return
    all_m = [x["raw_m"] for x in s]
    first = [x["raw_m"] for x in s if x["t_s"] <= 1.0]
    avg1 = statistics.fmean(first) if first else None
    avg5 = statistics.fmean(all_m)
    row = {
        "id": r["id"], "time": time.strftime("%Y-%m-%d %H:%M:%S"), "anchor": r["anchor"],
        "actual_m": r["actual"],
        "avg_1s_m": "" if avg1 is None else round(avg1, 4),
        "err_1s_m": "" if avg1 is None else round(avg1 - r["actual"], 4),
        "n_1s": len(first),
        "avg_5s_m": round(avg5, 4), "err_5s_m": round(avg5 - r["actual"], 4),
        "std_5s_m": round(statistics.pstdev(all_m), 4), "n_5s": len(all_m),
        "dly_tag": s[-1]["dly_tag"], "dly_anchor": s[-1]["dly_anchor"]}
    try:
        before = read(SAMPLES)
        write(SAMPLES, SAMPLE_FIELDS, before + s)
        try:
            write(SUMMARY, SUMMARY_FIELDS, read(SUMMARY) + [row])
        except OSError:
            write(SAMPLES, SAMPLE_FIELDS, before)  # keep the two files matching
            raise
        message = f"Saved #{r['id']}" + (" (few samples)" if len(all_m) < 20 else "")
    except OSError:
        message = "NOT saved: close the CSV in Excel and log again"


def state():
    now = time.monotonic()
    t, p = last.get(wanted, (0, {}))
    live = now - t < 1.0
    return {
        "rows": read(SUMMARY), "wanted": wanted, "message": message,
        "ready": bool(live and is_ready(p, wanted)),
        "dist": p.get("raw") if live else None, "dly": p.get("dly_t") if live else None,
        "rec": max(0.0, RECORD_S - (now - rec["t0"])) if rec else None}


async def get_state(request):
    return web.json_response(state())


async def post_action(request):
    global wanted, rec, message
    body = await request.json()
    action = body.get("action")
    if action == "select" and body.get("anchor") in (0, 1, 2, 3) and not rec:
        wanted, message = body["anchor"], ""
        request.app["send_tag"]({"cmd": "log", "anchor": wanted})
    elif action == "start" and not rec and state()["ready"]:
        actual = float(body.get("actual", 0))
        if 0.0 < actual < 200.0:
            ids = [int(r["id"]) for r in read(SUMMARY)]
            rec = {"id": max(ids, default=0) + 1, "anchor": wanted,
                   "actual": round(actual, 3), "t0": time.monotonic(), "samples": []}
            message = ""
    elif action == "undo" and not rec:
        rows = read(SUMMARY)
        if rows:
            gone = rows.pop()["id"]
            try:
                write(SAMPLES, SAMPLE_FIELDS, [x for x in read(SAMPLES) if x["log_id"] != gone])
                write(SUMMARY, SUMMARY_FIELDS, rows)
                message = f"Removed #{gone}"
            except OSError:
                message = "Undo failed: close the CSV in Excel"
    return web.json_response(state())


async def phone(request):
    return web.FileResponse(DIR / "static" / "phone.html")


async def download(request):
    path = SUMMARY if "summary" in request.path else SAMPLES
    if not path.exists():
        raise web.HTTPNotFound(text="Nothing logged yet")
    return web.FileResponse(path, headers={
        "Content-Disposition": f'attachment; filename="{path.name}"'})


async def ticker(app):
    async def run():
        sent = 0.0
        while True:
            now = time.monotonic()
            if rec and now - rec["t0"] >= RECORD_S:
                finish()
            if wanted is not None and now - sent >= 1.0:  # UDP can drop, so repeat
                app["send_tag"]({"cmd": "log", "anchor": wanted})
                sent = now
            await asyncio.sleep(0.05)

    task = asyncio.create_task(run())
    yield
    task.cancel()


def setup(app, send_tag):
    app["send_tag"] = send_tag
    app.router.add_get("/phone", phone)
    app.router.add_get("/api/accuracy", get_state)
    app.router.add_post("/api/accuracy", post_action)
    app.router.add_get("/accuracy_summary.csv", download)
    app.router.add_get("/accuracy_samples.csv", download)
    app.cleanup_ctx.append(ticker)
