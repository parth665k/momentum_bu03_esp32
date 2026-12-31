"""EKF (x, y, heading, speed, gyro bias) plus optional ROS 2 odom input and keyboard drive."""
import math, threading, time
from collections import deque
import numpy as np

P = dict(gate_on=1, nlos_on=1, huber_on=1, range_sd=0.12, nlos_k=4.0, gate=3.0, huber=1.345,
         speed_sd=0.05, gyro_sd=0.5, gyro_sign=1, tag_h=0.0, tag_fwd=0.0)
anchors, heights, ranges, rej = {}, {}, {}, {}
x, Pm, wz, last, odom, resets = None, None, 0.0, 0.0, None, 0
node, cmd, cmd_t, moving = None, (0.0, 0.0), 0.0, False


acc, gyr = deque(maxlen=25), deque(maxlen=25)  # last 0.5 s of IMU


def still(now):
    """Wheels stopped and not turning, accelerometer quiet, gyro steady and near zero."""
    if not odom or now - odom[1] > 0.5 or abs(odom[0]) > 0.01 or abs(odom[2]) > 0.02:
        return False
    if len(acc) < 25 or now - acc[0][0] > 1.0:
        return False
    g = [v for _, v in gyr]
    return (np.std([v for _, v in acc]) < 0.15 and np.std(g) < math.radians(0.5)
            and abs(np.mean(g)) < math.radians(10))


def reset():
    global x
    x = None
    rej.clear()


def dz(i):
    return heights.get(i, 0.0) - P["tag_h"]


def init(now):
    global x, Pm, last
    ids = [i for i, (_, t) in ranges.items() if i in anchors and now - t < 1.0]
    if len(ids) < 3:
        return
    p = np.array([anchors[i] for i in ids], float)
    d = np.sqrt(np.maximum(np.array([ranges[i][0] for i in ids]) ** 2 - np.array([dz(i) for i in ids]) ** 2, 0))
    A = 2 * (p[1:] - p[0])
    if np.linalg.matrix_rank(A, tol=0.05) < 2:
        return
    b = d[0] ** 2 - d[1:] ** 2 + (p[1:] ** 2).sum(1) - (p[0] ** 2).sum()
    xy = np.linalg.lstsq(A, b, rcond=None)[0]
    bias = 0.0 if x is None else x[4]
    x = np.array([xy[0], xy[1], 0.0, 0.0, bias])
    Pm = np.diag([0.25, 0.25, 9.0, 0.25, 0.001])
    last = now


def update(H, y, R):
    global x, Pm
    K = Pm @ H / (H @ Pm @ H + R)
    x = x + K * y
    Pm = (np.eye(5) - np.outer(K, H)) @ Pm


def predict(now):
    global Pm, last
    dt = min(max(now - last, 0.0), 0.5)
    last = now
    th, v = x[2], x[3]
    F = np.eye(5)
    F[0, 2], F[0, 3] = -v * math.sin(th) * dt, math.cos(th) * dt
    F[1, 2], F[1, 3] = v * math.cos(th) * dt, math.sin(th) * dt
    F[2, 4] = -dt
    x[0] += v * math.cos(th) * dt
    x[1] += v * math.sin(th) * dt
    x[2] += (wz - x[4]) * dt
    q = math.radians(P["gyro_sd"])
    Pm = F @ Pm @ F.T + np.diag([1e-4, 1e-4, q * q, 0.25, 1e-6]) * dt
    if odom and now - odom[1] < 0.5:
        update(np.array([0, 0, 0, 1.0, 0]), odom[0] - x[3], P["speed_sd"] ** 2)
    if still(now):  # hold speed at zero, measure gyro bias
        update(np.array([0, 0, 0, 1.0, 0]), -x[3], 1e-4)
        update(np.array([0, 0, 0, 0, 1.0]), wz - x[4], 1e-4)


def on_packet(k):
    """Returns a message for the page, or None."""
    global wz, resets
    now = time.monotonic()
    if k.get("imu"):
        wz = math.radians(k.get("gz", 0.0)) * P["gyro_sign"]
        acc.append((now, math.hypot(k.get("ax", 0.0), k.get("ay", 0.0), k.get("az", 0.0))))
        gyr.append((now, wz))
        if x is not None:
            predict(now)
        return None
    a, z = k.get("anchor"), k.get("raw", k.get("dist"))
    if a not in anchors or not isinstance(z, (int, float)):
        return None
    ranges[a] = (z, now)
    if x is None:
        init(now)
        return None
    predict(now)
    f, th = P["tag_fwd"], x[2]
    dx = x[0] + f * math.cos(th) - anchors[a][0]
    dy = x[1] + f * math.sin(th) - anchors[a][1]
    h = math.sqrt(dx * dx + dy * dy + dz(a) ** 2) or 1e-6
    H = np.array([dx, dy, f * (dy * math.cos(th) - dx * math.sin(th)), 0, 0]) / h
    y, nl = z - h, max(k.get("nlos") or 0.0, 0.0)
    R = (P["range_sd"] * (1 + P["nlos_k"] * nl * P["nlos_on"])) ** 2
    S = H @ Pm @ H + R
    e = abs(y) / math.sqrt(S)
    bad = bool(P["gate_on"]) and e > P["gate"] * (0.8 if y > 0 else 1.0)  # stricter for too long
    if P["huber_on"] and e > P["huber"]:
        R *= e / P["huber"]
    if bad:
        rej[a] = rej.get(a, 0) + 1
        if rej[a] >= 10 and sum(n >= 3 for n in rej.values()) >= 2:
            reset()
            resets += 1
            init(now)
            return None
    else:
        rej[a] = 0
        update(H, y, R)
    pred = {i: math.sqrt((x[0] + f * math.cos(x[2]) - p[0]) ** 2 + (x[1] + f * math.sin(x[2]) - p[1]) ** 2
                         + dz(i) ** 2) for i, p in anchors.items()}
    return {"type": "ekf", "anchor": a, "x": x[0], "y": x[1], "th": x[2], "v": x[3],
            "bias": math.degrees(x[4]), "gz": math.degrees(wz), "sd": math.sqrt(Pm[0, 0] + Pm[1, 1]),
            "pred": pred, "raw": z, "rejected": bad, "diff": y, "rej": rej.get(a, 0),
            "resets": resets, "still": bool(still(now)), "odom": bool(odom and now - odom[1] < 0.5), "ros": node is not None}


def config(m):
    for key, v in m.get("params", {}).items():
        if key in P:
            P[key] = float(v)
    anchors.update({int(i): (float(p[0]), float(p[1])) for i, p in m.get("anchors", {}).items()})
    heights.update({int(i): float(h) for i, h in m.get("heights", {}).items()})
    if m.get("reset"):
        reset()


def drive(v, w):
    global cmd, cmd_t
    cmd, cmd_t = (max(-0.3, min(0.3, float(v))), max(-1.0, min(1.0, float(w)))), time.monotonic()


def start_ros():
    global node
    try:
        import rclpy
        from geometry_msgs.msg import Twist
        from nav_msgs.msg import Odometry
    except ImportError:
        print("ROS 2 not found: no odometry, keyboard drive disabled")
        return
    rclpy.init()
    node = rclpy.create_node("uwb_dashboard")
    pub = node.create_publisher(Twist, "/cmd_vel", 10)

    def on_odom(m):
        global odom
        odom = (m.twist.twist.linear.x, time.monotonic(), m.twist.twist.angular.z)

    def tick():
        global moving
        live = time.monotonic() - cmd_t < 0.3
        if live or moving:  # one zero on release, then silent
            t = Twist()
            if live:
                t.linear.x, t.angular.z = cmd
            pub.publish(t)
        moving = live

    node.create_subscription(Odometry, "/odom", on_odom, 10)
    node.create_timer(0.1, tick)
    threading.Thread(target=rclpy.spin, args=(node,), daemon=True).start()
