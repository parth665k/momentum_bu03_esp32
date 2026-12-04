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