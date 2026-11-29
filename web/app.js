// RiderCore dashboard. One Server-Sent Events stream from clusterd (/events),
// plus POST /api/cancel and POST /api/chaos/<action>.
"use strict";

const $ = (id) => document.getElementById(id);

const RING_LEN = 326.7;          // 2 * pi * 52, the countdown circle
const HISTORY = 120;             // latency chart: last 12 s at 10 updates/s
const STALE_MS = 2500;           // no update for this long = connection lost
const LOAD_TIMEOUT_MS = 8000;    // no first update by then = show a clear error

const p99s = [];
let countFrom = 30;
let lastState = "";
let lastMsgAt = 0;
let loaded = false;
let dispatchedAt = null;
let announcedAt = -1;

// [title, detail, banner classes]
const BANNERS = {
  NORMAL:     ["All clear", "Watching for crashes while you ride.", "bg-emerald-950 text-emerald-100 ring-emerald-500/50"],
  IMPACT:     ["Impact detected", "Checking whether it was a crash…", "bg-amber-950 text-amber-100 ring-amber-400/60"],
  COUNTDOWN:  ["Crash detected", "Emergency call starts when the countdown ends.", "bg-red-950 text-red-50 ring-red-500"],
  DISPATCHED: ["Emergency services called", "Your location and crash details were sent.", "bg-red-700 text-white ring-red-400"],
  CANCELLED:  ["Call cancelled", "You said you're OK. Ride safe.", "bg-sky-950 text-sky-100 ring-sky-400/50"],
  LOST:       ["No sensor data", "Crash detection is paused until the sensor reconnects.", "bg-zinc-800 text-zinc-50 ring-zinc-500"],
  OFFLINE:    ["Crash detector offline", "Waiting for it to restart.", "bg-zinc-800 text-zinc-50 ring-zinc-500"],
};

const KINDS = {
  fall: "Fall",
  "upright collision": "Collision, rider upright",
  borderline: "Possible crash",
  none: "Unknown",
};

const SEVERITY = { 1: "Minor", 2: "Moderate", 3: "Severe" };

const PROC_LABELS = {
  sensord: "Sensor input",
  crashd: "Crash detector",
  recorder: "Crash recorder",
  clusterd: "Dashboard",
  navmedia: "Navigation and music",
};

// ---- Helpers ----------------------------------------------------------------

function show(id, on) { $(id).classList.toggle("hidden", !on); }

function setText(id, value) {
  const el = $(id);
  const text = String(value);
  if (el.textContent !== text) el.textContent = text;
}

function fmt(n) {
  return typeof n === "number" && Number.isFinite(n) ? n.toLocaleString("en-US") : "–";
}

function announce(msg, urgent = false) {
  const el = $(urgent ? "sr-urgent" : "sr-polite");
  el.textContent = "";
  // A fresh text node after a tick makes screen readers repeat identical messages.
  setTimeout(() => (el.textContent = msg), 50);
}

function toast(msg) {
  const t = $("toast");
  t.textContent = msg;
  t.classList.remove("hidden");
  clearTimeout(toast.timer);
  toast.timer = setTimeout(() => t.classList.add("hidden"), 4000);
}

function setLink(kind, text) {
  const dot = { live: "bg-emerald-400", wait: "bg-amber-400", down: "bg-red-500" }[kind];
  $("link-dot").className = "h-2.5 w-2.5 rounded-full " + dot;
  setText("link-text", text);
}

// ---- Loading and staleness --------------------------------------------------

function finishLoading() {
  if (loaded) return;
  loaded = true;
  document.body.classList.remove("is-loading", "is-unreachable");
  $("rider").setAttribute("aria-busy", "false");
  setText("loading-sr", "");
  document.querySelectorAll(".skel-row").forEach((r) => r.remove());
}

setTimeout(() => {
  if (loaded) return;
  $("stale").querySelector("strong").textContent = "Can't reach RiderCore.";
  setText("stale-text", "Check that run_all.sh is running on the QNX VM. Still trying…");
  show("stale", true);
  document.body.classList.add("is-unreachable");
  setLink("down", "Not connected");
}, LOAD_TIMEOUT_MS);

setInterval(() => {
  if (!loaded) return;
  const stale = Date.now() - lastMsgAt > STALE_MS;
  if (stale === document.body.classList.contains("is-stale")) return;
  document.body.classList.toggle("is-stale", stale);
  $("stale").querySelector("strong").textContent = "Dashboard disconnected.";
  setText("stale-text", "Showing the last data received. Reconnecting…");
  show("stale", stale);
  if (stale) {
    setLink("down", "Disconnected");
    announce("Dashboard disconnected. The numbers shown are not live.");
  }
}, 500);

// ---- Rendering --------------------------------------------------------------

function setBanner(key) {
  const [title, detail, cls] = BANNERS[key];
  $("banner").className = "rounded-2xl px-5 py-4 ring-1 " + cls;
  setText("banner-title", title);
  setText("banner-detail", detail);
}

function renderBanner(s) {
  let key;
  if (!s.crashd) key = "OFFLINE";
  else if (s.sensor_lost && s.state === "NORMAL") key = "LOST";
  else key = BANNERS[s.state] ? s.state : "OFFLINE";
  if (key !== renderBanner.last && loaded && !["COUNTDOWN", "DISPATCHED"].includes(key)) {
    announce(BANNERS[key][0] + ". " + BANNERS[key][1]);
  }
  renderBanner.last = key;
  setBanner(key);
  // During the countdown the alert card says the same thing, bigger. Don't repeat it.
  show("banner", key !== "COUNTDOWN");
}

function renderCountdown(s) {
  const alerting = s.state === "COUNTDOWN";
  const starting = alerting && lastState !== "COUNTDOWN";
  show("alert", alerting);
  if (!alerting) { announcedAt = -1; return; }

  const borderline = s.kind === "borderline";
  if (starting) {
    countFrom = Math.max(s.countdown, borderline ? 60 : 30);
    resetOkButton();
    // Move focus to the one action that matters, so Enter or Space cancels.
    $("ok-btn").focus({ preventScroll: true });
    $("alert").scrollIntoView({ block: "center", behavior: matchMedia("(prefers-reduced-motion: reduce)").matches ? "auto" : "smooth" });
    announce(`${borderline ? "Possible crash" : "Crash detected"}. Calling emergency services in ${s.countdown} seconds. Press the I'm OK button to cancel.`, true);
    announcedAt = s.countdown;
  } else if ([20, 10, 5].includes(s.countdown) && announcedAt !== s.countdown) {
    announce(`${s.countdown} seconds until the emergency call.`, true);
    announcedAt = s.countdown;
  }

  setText("alert-title", borderline ? "Possible crash. Are you OK?" : "Crash detected");
  setText("count", s.countdown);
  $("ring").setAttribute("stroke-dashoffset", (RING_LEN * (1 - s.countdown / countFrom)).toFixed(1));
  document.title = `(${s.countdown}s) Crash detected · RiderCore`;
}

function renderDispatch(s) {
  const on = s.state === "DISPATCHED";
  show("dispatch", on);
  if (!on) { dispatchedAt = null; return; }
  if (!dispatchedAt) {
    dispatchedAt = new Date();
    announce("Emergency services called. Your location and crash details were sent.", true);
  }
  setText("d-time", dispatchedAt.toLocaleTimeString([], { hour: "2-digit", minute: "2-digit", second: "2-digit" }));
  setText("sev", `${SEVERITY[s.severity] || "Unknown"} (${s.severity} of 3)`);
  setText("d-kind", KINDS[s.kind] || s.kind);
  setText("d-g", s.peak_g.toFixed(1) + " g");
  setText("d-kmh", s.crash_kmh + " km/h");
  setText("d-lean", s.crash_lean + "°");
  const hasLoc = s.lat !== 0 || s.lon !== 0;
  setText("d-loc", hasLoc ? `${s.lat.toFixed(5)}, ${s.lon.toFixed(5)}` : "No GPS fix");
  setText("d-anchor", s.sealed ? s.anchor : "Sealing…");
}

function renderCluster(s) {
  setText("speed", Math.round(s.speed_kmh));
  const lean = Math.max(-90, Math.min(90, s.lean));
  const abs = Math.round(Math.abs(lean));
  setText("lean", abs + "°");
  setText("lean-dir", abs < 2 ? "upright" : lean < 0 ? "left" : "right");
  $("lean-needle").setAttribute("transform", `rotate(${lean} 100 100)`);

  const busy = s.state === "IMPACT" || s.state === "COUNTDOWN";
  let dot, text, help;
  if (s.sealed) {
    dot = "bg-emerald-400";
    text = "Sealed";
    help = "Crash data is locked in a hash chain, so any later edit shows.";
  } else if (busy) {
    dot = "bg-amber-400 motion-safe:animate-pulse";
    text = "Saving crash data…";
    help = "Keeping the seconds around the impact.";
  } else {
    dot = "bg-emerald-400";
    text = "Recording";
    help = "Keeps the last few seconds of riding data and seals them if you crash.";
  }
  $("bb-dot").className = "h-2.5 w-2.5 rounded-full " + dot;
  setText("bb-text", text);
  setText("bb-help", help);
  show("bb-details", s.sealed);
  if (s.sealed) {
    setText("bb-records", fmt(s.records));
    setText("bb-file", s.file);
    $("bb-file").title = s.file;
    setText("bb-anchor", s.anchor);
  }
}

function renderProcs(procs) {
  const body = $("procs");
  const rows = procs.map((p) => {
    const tr = document.createElement("tr");
    tr.className = "border-t border-zinc-800";

    const name = document.createElement("td");
    name.className = "py-2 pr-2";
    const label = document.createElement("span");
    label.className = "block";
    label.textContent = PROC_LABELS[p.name] || p.name;
    const raw = document.createElement("span");
    raw.className = "block font-mono text-xs text-zinc-400";
    raw.textContent = p.name;
    name.append(label, raw);

    const pid = document.createElement("td");
    pid.className = "font-mono tabular-nums";
    pid.textContent = p.pid || "–";

    const status = document.createElement("td");
    const dot = document.createElement("span");
    dot.className = "mr-1.5 inline-block h-2 w-2 rounded-full " + (p.alive ? "bg-emerald-400" : "bg-red-500");
    dot.setAttribute("aria-hidden", "true");
    status.className = p.alive ? "text-emerald-300" : "font-semibold text-red-300";
    status.append(dot, p.alive ? "Running" : "Down");

    const restarts = document.createElement("td");
    restarts.className = "text-right font-mono tabular-nums";
    restarts.textContent = p.restarts;

    tr.append(name, pid, status, restarts);
    return tr;
  });
  body.replaceChildren(...rows);
}

function renderEngineering(s) {
  setText("p50", fmt(s.p50));
  setText("p95", fmt(s.p95));
  setText("p99", fmt(s.p99));
  setText("pmax", fmt(s.max));
  setText("rx-ok", fmt(s.rx_ok));
  setText("rx-lost", fmt(s.rx_lost));
  setText("rx-rej", fmt(s.rx_rej));

  // Process table: rebuild only when something changed, so focus and selection survive.
  const sig = JSON.stringify(s.procs);
  if (sig !== renderEngineering.sig) { renderEngineering.sig = sig; renderProcs(s.procs); }

  show("demo-badge", s.demo);
  document.querySelectorAll(".chaos").forEach((b) => (b.disabled = !s.demo));
  setText("chaos-note", s.demo
    ? "Break things on purpose and watch safety keep running."
    : "Fault tests are off. Start RiderCore with run_all.sh to turn on demo mode.");

  p99s.push(s.crashd ? s.p99 : 0);
  if (p99s.length > HISTORY) p99s.shift();
  if ($("drawer").open) drawChart();
}

function render(s) {
  lastMsgAt = Date.now();
  if (!loaded) show("stale", false);
  finishLoading();
  if (document.body.classList.contains("is-stale")) {
    document.body.classList.remove("is-stale");
    show("stale", false);
    announce("Dashboard reconnected.");
  }
  setLink("live", "Live");

  renderBanner(s);
  renderCountdown(s);
  renderDispatch(s);
  renderCluster(s);
  renderEngineering(s);

  if (s.state !== "COUNTDOWN") document.title = s.state === "DISPATCHED" ? "Help called · RiderCore" : "RiderCore";
  lastState = s.state;
}

// ---- Latency chart ----------------------------------------------------------

function drawChart() {
  const c = $("chart");
  const ctx = c.getContext("2d");
  const dpr = devicePixelRatio || 1;
  const w = (c.width = c.clientWidth * dpr);
  const h = (c.height = c.clientHeight * dpr);
  const top = Math.max(200, ...p99s) * 1.2;
  const pad = 22 * dpr;

  ctx.clearRect(0, 0, w, h);
  ctx.font = `${11 * dpr}px ui-monospace, monospace`;
  ctx.lineWidth = 1;
  for (let i = 0; i <= 3; i++) {
    const y = pad + ((h - pad - 6 * dpr) * i) / 3;
    ctx.strokeStyle = "#27272a";
    ctx.beginPath(); ctx.moveTo(0, y); ctx.lineTo(w, y); ctx.stroke();
    ctx.fillStyle = "#a1a1aa";
    ctx.fillText(`${Math.round(top * (1 - i / 3))} µs`, 6 * dpr, y - 4 * dpr);
  }

  ctx.strokeStyle = "#34d399";
  ctx.lineWidth = 2 * dpr;
  ctx.lineJoin = "round";
  ctx.beginPath();
  p99s.forEach((v, i) => {
    const x = (i / (HISTORY - 1)) * w;
    const y = h - 6 * dpr - (v / top) * (h - pad - 6 * dpr);
    i ? ctx.lineTo(x, y) : ctx.moveTo(x, y);
  });
  ctx.stroke();

  if (p99s.length) {
    const now = p99s[p99s.length - 1];
    const peak = Math.max(...p99s);
    c.setAttribute("aria-label", `p99 decision time over the last 12 seconds: now ${fmt(now)} µs, highest ${fmt(peak)} µs.`);
  }
}

// ---- Actions ----------------------------------------------------------------

async function post(url) {
  try {
    // clusterd rejects POSTs without this header (blocks other sites' tabs).
    const r = await fetch(url, { method: "POST", headers: { "X-RiderCore": "1" } });
    const j = await r.json().catch(() => ({}));
    return { ok: r.ok && j.ok !== false, msg: j.msg || j.error || r.statusText };
  } catch {
    return { ok: false, msg: "Can't reach the dashboard server." };
  }
}

function resetOkButton() {
  $("ok-btn").disabled = false;
  setText("ok-main", "I'm OK");
  setText("ok-sub", "Cancel the emergency call");
}

$("ok-btn").addEventListener("click", async () => {
  const btn = $("ok-btn");
  btn.disabled = true;
  setText("ok-main", "Cancelling…");
  setText("ok-sub", "One moment");
  const r = await post("/api/cancel");
  if (r.ok) {
    toast("Call cancelled. Glad you're OK.");
  } else {
    resetOkButton();
    btn.focus();
    toast(r.msg === "nothing to cancel" ? "There's no call to cancel." : `Couldn't cancel: ${r.msg}. Try again.`);
  }
});

const CHAOS_DONE = {
  "kill-nav": "Navigation and music killed. Watch the supervisor restart it.",
  hog: "CPU overloaded for 10 s. Watch the p99 line.",
  flood: "3,000 junk packets sent. Watch the rejected count.",
  "kill-crashd": "Crash detector killed. Watch the supervisor restart it.",
};

document.querySelectorAll(".chaos").forEach((b) =>
  b.addEventListener("click", async () => {
    b.disabled = true;
    setText("chaos-msg", "Running…");
    const r = await post("/api/chaos/" + b.dataset.chaos);
    setText("chaos-msg", r.ok ? CHAOS_DONE[b.dataset.chaos] || r.msg : `Didn't run: ${r.msg}`);
    b.disabled = false;
  }));

// Remember whether the engineering drawer is open (demo runs reload often).
try {
  if (localStorage.getItem("rc-drawer") === "open") $("drawer").open = true;
} catch { /* storage blocked: default closed */ }
$("drawer").addEventListener("toggle", () => {
  try { localStorage.setItem("rc-drawer", $("drawer").open ? "open" : "closed"); } catch { /* ignore */ }
  if ($("drawer").open) drawChart();
});
addEventListener("resize", () => { if ($("drawer").open) drawChart(); });

// ---- Stream -----------------------------------------------------------------

function connect() {
  const es = new EventSource("/events");
  es.onopen = () => { if (!loaded) setLink("wait", "Connecting…"); };
  es.onmessage = (e) => {
    try { render(JSON.parse(e.data)); } catch (err) { console.error(err); }
  };
  es.onerror = () => { if (loaded) setLink("wait", "Reconnecting…"); };
}
connect();
