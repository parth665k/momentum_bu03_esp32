# UWB dashboard

Live distance page for the BU03 ranging POC. Anchors compute the DS-TWR
distance and send it over Wi-Fi (UDP) to this server. The server forwards it
to the browser over WebSocket. The tag only talks UWB and never touches the
network.

```text
tag --UWB--> anchor --Wi-Fi/UDP--> server.py --WebSocket--> browser
```

## Run

```bash
cd dashboard
pip install -r requirements.txt
python server.py --sim     # fake anchors, no hardware
python server.py           # real anchors, UDP port 4210
```

Open http://localhost:8080. On Windows, allow Python through the firewall for
UDP 4210, otherwise anchor packets are dropped silently.

## Anchor packet

One JSON object per UDP datagram:

```json
{"anchor":1,"tag":1,"dist":2.347,"seq":1042,"range_ok":1030,"range_bad":12}
```

| Field | Meaning |
|---|---|
| `anchor` | Anchor ID (new IDs appear on the page automatically) |
| `tag` | Tag ID that was ranged |
| `dist` | Distance in metres. Omit or `null` if the exchange failed |
| `seq` | Per-anchor packet counter, used to count lost packets |
| `range_ok` / `range_bad` | Counters from the firmware diagnostics line |
