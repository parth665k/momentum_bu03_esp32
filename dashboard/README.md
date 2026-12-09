## Run

```bash
cd dashboard
pip install -r requirements.txt
python server.py
```

Open http://localhost:8080. Nothing is simulated: an anchor appears when its
first packet arrives and greys out (OFFLINE) when it stops. On Windows, allow
Python through the firewall for UDP 4210.

## Position map

Type each anchor's real x/y (metres, one common origin) into its card. The
page saves them in the browser. Two anchors give two mirror-image candidate
points; three or more give a single position.

## Antenna delay calibration

Put the tag at a distance you measured yourself, type it in the "Antenna delay
calibration" panel and press Set. The anchor tunes its own antenna delay and
the tag's in real time until its measured average matches, keeping the two
values equal (within 1). The delays shown are read-only. Values are saved in
flash once locked. The anchor listens for the command on UDP 4211
(`--cmd-port`, Kconfig `UWB_REPORT_CMD_PORT`). Press Stop to freeze the delays.
