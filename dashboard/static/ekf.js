/* EKF view, tuning knobs and keyboard drive. Adds to the page, removes nothing. */
(() => {
  const hist = new Map(), path = [];
  let est = null, hooked = null, showRaw = false;
  const el = (h) => { const d = document.createElement("div"); d.innerHTML = h; return d.firstElementChild; };
  const knobs = [["range_sd", "Range noise m", .02, .5, .01, .12], ["nlos_k", "NLOS weight", 0, 10, .5, 4],
    ["gate", "Gate (sigma)", 1, 6, .1, 3], ["huber", "Huber limit", .5, 3, .05, 1.345],
    ["speed_sd", "Odom noise m/s", .01, .5, .01, .05], ["gyro_sd", "Gyro noise deg/s", .1, 5, .1, .5],
    ["tag_h", "Tag height m", 0, 2, .01, 0], ["tag_fwd", "Tag forward m", -.3, .3, .005, 0]];
  const panel = el(`<div class="panel"><h3>EKF</h3>
    <p><label><input type="checkbox" data-t="gate_on" checked> Gate</label>
    <label><input type="checkbox" data-t="nlos_on" checked> NLOS</label>
    <label><input type="checkbox" data-t="huber_on" checked> Huber</label>
    <label><input type="checkbox" id="gyroFlip"> Flip gyro</label>
    <label><input type="checkbox" id="rawT"> Show raw on graph</label>
    <button type="button" class="hbtn" id="ekfReset">Reset filter</button></p>
    <div id="knobs" style="display:flex;flex-wrap:wrap;gap:12px"></div>
    <div id="ekfOut">Waiting. Set 3 anchor positions.</div>
    <p>Drive: hold W A S D or arrows, Space stops. <span id="rosNote"></span></p></div>`);
  document.querySelector(".grid2").before(panel);
  document.querySelector("#cards").after(panel, document.querySelector(".grid2"));
  for (const [k, n, lo, hi, st, v] of knobs) {
    const d = el(`<label>${n} <b>${v}</b><br><input type="range" data-k="${k}" min="${lo}" max="${hi}" step="${st}" value="${v}"></label>`);
    d.querySelector("input").oninput = e => { d.querySelector("b").textContent = e.target.value; send(); };
    panel.querySelector("#knobs").append(d);
  }
  for (const id of ["avgPanel", "surveyPanel"]) {   // collapsed, not removed
    const p = document.getElementById(id), d = el(`<details><summary>${p.querySelector("h3").firstChild.textContent}</summary></details>`);
    p.before(d); d.append(p);
  }
  let heights = {};
  try { heights = JSON.parse(localStorage.getItem("uwb.anchorH") || "{}"); } catch (e) {}
  setInterval(() => anchors.forEach(a => {
    if (a.el.querySelector(".ph")) return;
    const d = el(`<label> height <input type="number" step="0.01" class="ph" value="${heights[a.id] || 0}" style="width:5em"> m</label>`);
    d.querySelector("input").oninput = e => {
      heights[a.id] = +e.target.value;
      try { localStorage.setItem("uwb.anchorH", JSON.stringify(heights)); } catch (x) {}
    };
    a.el.querySelector(".pos").append(d);
  }), 500);
  function send(extra) {
    const params = {gyro_sign: panel.querySelector("#gyroFlip").checked ? -1 : 1};
    panel.querySelectorAll("[data-k]").forEach(i => params[i.dataset.k] = +i.value);
    panel.querySelectorAll("[data-t]").forEach(i => params[i.dataset.t] = i.checked ? 1 : 0);
    sendWs({type: "ekf", params, anchors: savedPos, heights, ...extra});
  }
  panel.addEventListener("change", e => { if (e.target.id === "rawT") showRaw = e.target.checked; else send(); });
  panel.querySelector("#ekfReset").onclick = () => { path.length = 0; send({reset: 1}); };
  setInterval(() => {
    if (wsRef && wsRef !== hooked) {
      hooked = wsRef;
      wsRef.addEventListener("message", e => {
        const m = JSON.parse(e.data);
        if (m.type !== "ekf") return;
        est = m; path.push([m.x, m.y]); if (path.length > 400) path.shift();
        const h = hist.get(m.anchor) || [], t = Date.now() / 1000;
        h.push([t, m.pred[m.anchor]]); while (h.length && h[0][0] < t - 35) h.shift();
        hist.set(m.anchor, h);
        panel.querySelector("#ekfOut").textContent =
          `x ${m.x.toFixed(2)}  y ${m.y.toFixed(2)}  heading ${(m.th * 180 / Math.PI).toFixed(0)}°  speed ${m.v.toFixed(2)} m/s  ` +
          `gyro ${m.gz.toFixed(1)}  bias ${m.bias.toFixed(2)} deg/s  ±${m.sd.toFixed(2)} m  odom ${m.odom ? "yes" : "no"}  ` +
          `| A${m.anchor}: raw ${m.raw.toFixed(2)}, diff ${m.diff.toFixed(2)}, ${m.rejected ? "rejected " + m.rej : "accepted"}  | resets ${m.resets}  | ${m.still ? "still" : "moving"}`;
        panel.querySelector("#rosNote").textContent = m.ros ? "" : "(ROS not running: drive disabled)";
      });
    }
    if (wsRef && wsRef.readyState === 1) send();
  }, 1000);
  const chart = window.drawChart, map = window.drawMap;
  window.drawChart = (list, now) => chart(showRaw ? list : list.map(a => ({...a, hist: hist.get(a.id) || []})), now);
  window.drawMap = list => {
    map(list);
    if (!est) return;
    const c = mapCv, w = c.clientWidth, h = c.clientHeight, b = anchorBounds(list), g = c.getContext("2d");
    const pw = w - 46, ph = h - 30, sc = Math.min(pw / (b.maxX - b.minX), ph / (b.maxY - b.minY));
    const X = x => 36 + (pw - (b.maxX - b.minX) * sc) / 2 + (x - b.minX) * sc;
    const Y = y => 8 + (ph - (b.maxY - b.minY) * sc) / 2 + (b.maxY - y) * sc;
    g.strokeStyle = g.fillStyle = "#b8f400"; g.lineWidth = 2; g.beginPath();
    path.forEach((p, i) => i ? g.lineTo(X(p[0]), Y(p[1])) : g.moveTo(X(p[0]), Y(p[1]))); g.stroke();
    const px = X(est.x), py = Y(est.y);
    g.beginPath(); g.arc(px, py, Math.max(4, est.sd * sc), 0, 7); g.stroke();
    g.beginPath(); g.moveTo(px, py); g.lineTo(px + 22 * Math.cos(est.th), py - 22 * Math.sin(est.th)); g.stroke();
    g.fillText("EKF", px, py + 18);
  };
  const keys = new Set(), MAP = {w: "u", arrowup: "u", s: "d", arrowdown: "d", a: "l", arrowleft: "l", d: "r", arrowright: "r"};
  const typing = e => /INPUT|TEXTAREA/.test(e.target.tagName) && e.target.type !== "checkbox" && e.target.type !== "range";
  const drive = () => sendWs({type: "drive", v: .15 * (keys.has("u") - keys.has("d")), w: .6 * (keys.has("l") - keys.has("r"))});
  addEventListener("keydown", e => {
    if (typing(e)) return;
    if (e.key === " ") { keys.clear(); drive(); e.preventDefault(); return; }
    const k = MAP[e.key.toLowerCase()];
    if (k) { keys.add(k); e.preventDefault(); }
  });
  addEventListener("keyup", e => { if (keys.delete(MAP[e.key.toLowerCase()])) drive(); });
  addEventListener("blur", () => { keys.clear(); drive(); });
  setInterval(() => { if (keys.size) drive(); }, 100);
})();
