import html

html_content = """<!DOCTYPE html>
<html lang="pl">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0, maximum-scale=1.0, user-scalable=no">
<title>Tomcyk Shifter - RS Control</title>
<style>
  :root {
    --bg-dark: #090b0e;
    --card-bg: #14171f;
    --card-border: #232936;
    --text-primary: #f0f3f6;
    --text-secondary: #8b949e;
    --audi-red: #E50000;
    --accent: #E50000;
  }
  * { box-sizing: border-box; margin: 0; padding: 0; font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, Helvetica, Arial, sans-serif; }
  body {
    background-color: var(--bg-dark);
    color: var(--text-primary);
    padding: 16px;
    display: flex;
    justify-content: center;
  }
  .container {
    width: 100%;
    max-width: 480px;
    display: flex;
    flex-direction: column;
    gap: 16px;
  }
  .header {
    text-align: center;
    padding: 18px 12px;
    background: linear-gradient(180deg, #181d26 0%, #12151c 100%);
    border: 1px solid var(--card-border);
    border-top: 4px solid var(--audi-red);
    border-radius: 14px;
    box-shadow: 0 4px 20px rgba(0,0,0,0.5);
  }
  .audi-rings {
    display: inline-flex;
    margin-bottom: 8px;
  }
  .audi-rings svg {
    height: 38px;
    fill: none;
    stroke: #d0d7de;
    stroke-width: 2.8;
  }
  .header h1 {
    font-size: 20px;
    letter-spacing: 2px;
    font-weight: 800;
    color: #fff;
    text-transform: uppercase;
  }
  .header p {
    font-size: 12px;
    color: var(--text-secondary);
    letter-spacing: 1px;
    margin-top: 4px;
  }
  .card {
    background: var(--card-bg);
    border: 1px solid var(--card-border);
    border-radius: 14px;
    padding: 18px;
    box-shadow: 0 4px 15px rgba(0,0,0,0.3);
  }
  .card-title {
    font-size: 13px;
    font-weight: 700;
    text-transform: uppercase;
    letter-spacing: 1.2px;
    color: var(--text-secondary);
    margin-bottom: 14px;
    display: flex;
    align-items: center;
    gap: 8px;
  }
  .card-title::before {
    content: "";
    display: inline-block;
    width: 4px;
    height: 14px;
    background: var(--accent);
    border-radius: 2px;
  }
  /* Live Status */
  .telemetry-row {
    display: flex;
    align-items: center;
    justify-content: space-between;
    gap: 16px;
  }
  .gear-display {
    width: 100px;
    height: 100px;
    background: #0d0f14;
    border: 2px solid var(--accent);
    border-radius: 50%;
    display: flex;
    align-items: center;
    justify-content: center;
    font-size: 52px;
    font-weight: 900;
    color: #fff;
    box-shadow: 0 0 25px rgba(229, 0, 0, 0.35);
    flex-shrink: 0;
  }
  .stats-grid {
    display: grid;
    grid-template-columns: 1fr 1fr;
    gap: 10px;
    flex-grow: 1;
  }
  .stat-box {
    background: #0d1017;
    border: 1px solid #1e2430;
    padding: 8px 10px;
    border-radius: 8px;
  }
  .stat-label {
    font-size: 11px;
    color: var(--text-secondary);
  }
  .stat-val {
    font-size: 15px;
    font-weight: 700;
    color: #fff;
    font-variant-numeric: tabular-nums;
  }
  /* Theme Selection */
  .theme-options {
    display: grid;
    grid-template-columns: 1fr 1fr;
    gap: 10px;
    margin-bottom: 14px;
  }
  .theme-btn {
    background: #0d1017;
    border: 2px solid #232936;
    border-radius: 10px;
    padding: 12px 10px;
    color: #fff;
    font-size: 13px;
    font-weight: 600;
    display: flex;
    align-items: center;
    gap: 8px;
    cursor: pointer;
    transition: all 0.2s;
  }
  .theme-btn.active {
    border-color: var(--accent);
    background: rgba(229, 0, 0, 0.12);
  }
  .color-dot {
    width: 14px;
    height: 14px;
    border-radius: 50%;
    border: 1px solid rgba(255,255,255,0.4);
    display: inline-block;
  }
  .custom-color-row {
    display: flex;
    align-items: center;
    justify-content: space-between;
    background: #0d1017;
    border: 1px solid #232936;
    border-radius: 10px;
    padding: 10px 14px;
    margin-top: 6px;
  }
  .custom-color-row label {
    font-size: 13px;
    color: var(--text-primary);
  }
  .custom-color-picker {
    display: flex;
    align-items: center;
    gap: 10px;
  }
  input[type="color"] {
    -webkit-appearance: none;
    border: none;
    width: 32px;
    height: 32px;
    border-radius: 50%;
    cursor: pointer;
    background: none;
  }
  input[type="color"]::-webkit-color-swatch-wrapper { padding: 0; }
  input[type="color"]::-webkit-color-swatch { border: 2px solid #fff; border-radius: 50%; }
  /* Toggles */
  .switch-row {
    display: flex;
    align-items: center;
    justify-content: space-between;
    padding: 10px 0;
    border-bottom: 1px solid #1e2430;
  }
  .switch-row:last-child { border-bottom: none; }
  .switch-label {
    font-size: 13px;
    color: var(--text-primary);
  }
  .switch-label span {
    display: block;
    font-size: 11px;
    color: var(--text-secondary);
  }
  .switch {
    position: relative;
    display: inline-block;
    width: 44px;
    height: 24px;
  }
  .switch input { opacity: 0; width: 0; height: 0; }
  .slider {
    position: absolute; cursor: pointer; top: 0; left: 0; right: 0; bottom: 0;
    background-color: #2b3240;
    transition: .3s;
    border-radius: 24px;
  }
  .slider:before {
    position: absolute; content: ""; height: 18px; width: 18px; left: 3px; bottom: 3px;
    background-color: white;
    transition: .3s;
    border-radius: 50%;
  }
  input:checked + .slider { background-color: var(--accent); }
  input:checked + .slider:before { transform: translateX(20px); }
  /* Save Button */
  .save-btn {
    width: 100%;
    padding: 15px;
    background: var(--accent);
    color: #fff;
    border: none;
    border-radius: 12px;
    font-size: 15px;
    font-weight: 800;
    letter-spacing: 1.5px;
    text-transform: uppercase;
    cursor: pointer;
    box-shadow: 0 4px 15px rgba(229,0,0,0.4);
    transition: transform 0.1s, opacity 0.2s;
  }
  .save-btn:active {
    transform: scale(0.98);
    opacity: 0.9;
  }
  .toast {
    display: none;
    text-align: center;
    padding: 10px;
    background: #059669;
    color: #fff;
    font-size: 13px;
    font-weight: 600;
    border-radius: 8px;
    margin-top: 10px;
    animation: fadeIn 0.3s;
  }
  @keyframes fadeIn { from { opacity: 0; transform: translateY(-5px); } to { opacity: 1; transform: translateY(0); } }
</style>
</head>
<body>
<div class="container">
  <div class="header">
    <div class="audi-rings">
      <svg viewBox="0 0 170 54">
        <circle cx="27" cy="27" r="23" />
        <circle cx="65" cy="27" r="23" />
        <circle cx="104" cy="27" r="23" />
        <circle cx="143" cy="27" r="23" />
      </svg>
    </div>
    <h1>Tomcyk Shifter</h1>
    <p>ESP32-C6 RS CONTROL PANEL</p>
  </div>

  <div class="card">
    <div class="card-title">TELEMETRIA NA ZYWO</div>
    <div class="telemetry-row">
      <div class="gear-display" id="gearDisp">N</div>
      <div class="stats-grid">
        <div class="stat-box">
          <div class="stat-label">Pochylenie X</div>
          <div class="stat-val" id="statX">+0.00</div>
        </div>
        <div class="stat-box">
          <div class="stat-label">Pochylenie Y</div>
          <div class="stat-val" id="statY">+0.00</div>
        </div>
        <div class="stat-box">
          <div class="stat-label">Przeciazenie</div>
          <div class="stat-val" id="statA">1.00g</div>
        </div>
        <div class="stat-box">
          <div class="stat-label">Wydajnosc</div>
          <div class="stat-val" id="statFPS">58 FPS</div>
        </div>
      </div>
    </div>
  </div>

  <div class="card">
    <div class="card-title">MOTYW WYSWIETLACZA</div>
    <div class="theme-options">
      <button class="theme-btn active" onclick="selectTheme(0, '#E50000')">
        <span class="color-dot" style="background:#E50000;"></span> Audi RS Red
      </button>
      <button class="theme-btn" onclick="selectTheme(1, '#FFFFFF')">
        <span class="color-dot" style="background:#FFFFFF;"></span> Classic White
      </button>
      <button class="theme-btn" onclick="selectTheme(2, '#00D2FF')">
        <span class="color-dot" style="background:#00D2FF;"></span> Cyber Cyan
      </button>
      <button class="theme-btn" onclick="selectTheme(3, '#F59E0B')">
        <span class="color-dot" style="background:#F59E0B;"></span> Racing Amber
      </button>
    </div>
    <div class="custom-color-row">
      <label for="colorPicker">Wlasny kolor (Hex):</label>
      <div class="custom-color-picker">
        <input type="color" id="colorPicker" value="#E50000" onchange="onCustomColorChange(this.value)">
        <span id="hexLabel" style="font-size:12px; font-weight:700; color:var(--text-secondary);">#E50000</span>
      </div>
    </div>
  </div>

  <div class="card">
    <div class="card-title">OPCJE LOGO AUDI</div>
    <div class="switch-row">
      <div class="switch-label">
        Pierscienie Audi na ekranie
        <span>Wyswietla logo 4 pierscieni nad biegiem</span>
      </div>
      <label class="switch">
        <input type="checkbox" id="logoCheck" checked>
        <span class="slider"></span>
      </label>
    </div>
    <div class="switch-row">
      <div class="switch-label">
        Pulsowanie logo (Breathing)
        <span>Plynna animacja podswietlenia pierscieni</span>
      </div>
      <label class="switch">
        <input type="checkbox" id="animCheck" checked>
        <span class="slider"></span>
      </label>
    </div>
  </div>

  <button class="save-btn" onclick="saveSettings()">ZASTOSUJ I ZAPISZ W SPIFFS</button>
  <div class="toast" id="toastBox">Ustawienia zapisane pomyslnie!</div>
</div>

<script>
let curTheme = 0;
let curColor = "E50000";

function selectTheme(t, hex) {
  curTheme = t;
  curColor = hex.replace("#", "");
  document.getElementById("colorPicker").value = hex;
  document.getElementById("hexLabel").innerText = hex.toUpperCase();
  updateThemeBtns();
  applyAccentColor(hex);
}

function onCustomColorChange(hex) {
  curTheme = 4;
  curColor = hex.replace("#", "");
  document.getElementById("hexLabel").innerText = hex.toUpperCase();
  updateThemeBtns();
  applyAccentColor(hex);
}

function applyAccentColor(hex) {
  document.documentElement.style.setProperty('--accent', hex);
  document.getElementById("gearDisp").style.borderColor = hex;
  document.getElementById("gearDisp").style.boxShadow = "0 0 25px " + hex + "55";
}

function updateThemeBtns() {
  const btns = document.querySelectorAll(".theme-btn");
  btns.forEach((btn, idx) => {
    if (idx === curTheme) {
      btn.classList.add("active");
    } else {
      btn.classList.remove("active");
    }
  });
}

function fetchStatus() {
  fetch('/api/status')
    .then(r => r.json())
    .then(d => {
      if (d.gear !== undefined) document.getElementById("gearDisp").innerText = d.gear;
      if (d.x !== undefined) document.getElementById("statX").innerText = (d.x > 0 ? "+" : "") + d.x.toFixed(2);
      if (d.y !== undefined) document.getElementById("statY").innerText = (d.y > 0 ? "+" : "") + d.y.toFixed(2);
      if (d.a !== undefined) document.getElementById("statA").innerText = d.a.toFixed(2) + "g";
      if (d.fps !== undefined) document.getElementById("statFPS").innerText = d.fps + " FPS";
    })
    .catch(() => {});
}
setInterval(fetchStatus, 400);

function loadInitialSettings() {
  fetch('/api/status')
    .then(r => r.json())
    .then(d => {
      if (d.theme !== undefined) curTheme = d.theme;
      if (d.color !== undefined) {
        curColor = d.color;
        let hex = "#" + d.color;
        document.getElementById("colorPicker").value = hex;
        document.getElementById("hexLabel").innerText = hex.toUpperCase();
        applyAccentColor(hex);
      }
      if (d.logo !== undefined) document.getElementById("logoCheck").checked = (d.logo === 1);
      if (d.anim !== undefined) document.getElementById("animCheck").checked = (d.anim === 1);
      updateThemeBtns();
    })
    .catch(() => {});
}
window.onload = loadInitialSettings;

function saveSettings() {
  const payload = {
    theme: curTheme,
    color: curColor,
    logo: document.getElementById("logoCheck").checked ? 1 : 0,
    anim: document.getElementById("animCheck").checked ? 1 : 0
  };
  fetch('/api/settings', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(payload)
  })
  .then(r => r.json())
  .then(d => {
    const t = document.getElementById("toastBox");
    t.style.display = "block";
    setTimeout(() => { t.style.display = "none"; }, 3000);
  })
  .catch(err => {
    alert("Blad zapisu ustawien: " + err);
  });
}
</script>
</body>
</html>"""

# Generate C header
out = []
out.append("/**")
out.append(" * Embedded HTML Web Panel for TomcykShifter")
out.append(" */")
out.append("#ifndef WEB_PAGE_H")
out.append("#define WEB_PAGE_H")
out.append("")
out.append("static const char index_html[] = ")

# Split into lines and C string literals
lines = html_content.splitlines()
for line in lines:
    escaped = line.replace('\\', '\\\\').replace('"', '\\"')
    out.append(f'    "{escaped}\\n"')

out.append(";\n")
out.append("#endif // WEB_PAGE_H\n")

with open('main/web_page.h', 'w', encoding='utf-8') as f:
    f.write('\n'.join(out))

print("Generated main/web_page.h successfully.")

