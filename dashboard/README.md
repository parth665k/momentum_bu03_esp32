## Run

```bash
cd dashboard
pip install -r requirements.txt
python server.py
```

Open http://localhost:8080. Nothing is simulated: the tag computes every
distance and sends the packets; an anchor appears when the tag first reports a
range to it and greys out (OFFLINE) when that stops. On Windows, allow
Python through the firewall for UDP 4210.

Options: `--udp-port` (tag reports, default 4210), `--http-port` (default
8080), `--cmd-port` (commands to the tag, default 4211).

## Position map

Type each anchor's real x/y (metres, one common origin) into its card. The
page saves them in the browser. Two anchors give two mirror-image candidate
points; three or more give a single position.

## Average distance

Mean, spread, min / max and sample count over a selectable window (0.25 to
5 s). The default 0.25 s keeps the lag small for a robot at 0.8 m/s.

## Antenna delay calibration

The panel is hidden in a popup: click **Delay calibration** in the header to
open it, and close it with Close, Esc or a click outside.

Put the tag at a distance you measured yourself, type it in and press Set. The
tag tunes its own antenna delay and the anchor's in real time until its
measured average matches, keeping the two values equal (within 1). The delays
shown are read-only. Values are saved in flash once locked. The tag listens
for the command on UDP 4211 (`--cmd-port`, Kconfig `UWB_REPORT_CMD_PORT`) and
only accepts it from the dashboard server IP set in menuconfig. Press Stop to
freeze the delays.

If Set does nothing, check that the laptop reaches the tag over Wi-Fi and
not through a VPN (Tailscale with accept-routes enabled breaks it).
