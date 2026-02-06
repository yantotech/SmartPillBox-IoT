// =============== KONFIG ===============
const SERVER_HOST =
  (location.hostname === "localhost" || location.hostname === "127.0.0.1")
    ? "localhost"
    : location.hostname;
const API_URL = `http://${SERVER_HOST}:3000`;
const WS_URL  = `ws://${SERVER_HOST}:3000`;

// =============== STATE ===============
let ws;
let currentMode   = "normal";
let latestDoor    = "closed";
let latestBuzzer  = "off";
let medsCache     = [];
let lastStatusStr = "";
// LED dari ESP32 (true=LED ON -> due). null = belum ada data.
let ledMap        = { C1:null, C2:null, C3:null };

// Apakah user sedang mengetik/klik input?
function isEditing() {
  const ae = document.activeElement;
  if (!ae) return false;
  const tag = ae.tagName.toLowerCase();
  return tag === "input" || tag === "select" || tag === "textarea";
}
function maybeRenderCompartments() {
  const cont = document.getElementById("compartments");
  if (!cont) return;
  if (currentMode === "filling" && isEditing()) return;
  renderCompartments(cont, medsCache);
}

// =============== WEBSOCKET ===============
function connectWS() {
  ws = new WebSocket(WS_URL);

  ws.onopen = () => {
    ws.send(JSON.stringify({ type: "hello", role: "web" }));
  };

  ws.onmessage = (ev) => {
    const msg = JSON.parse(ev.data);

    if (msg.type === "status" && msg.payload) {
      const s = JSON.stringify(msg.payload);
      if (s !== lastStatusStr) {
        lastStatusStr = s;
        currentMode   = msg.payload.mode   ?? currentMode;
        latestDoor    = msg.payload.door   ?? latestDoor;
        latestBuzzer  = msg.payload.buzzer ?? latestBuzzer;
        renderStatus();
        maybeRenderCompartments();
      }
    }

    if (msg.type === "led_update" && msg.payload) {
      const prev = JSON.stringify(ledMap);
      ledMap = {
        C1: typeof msg.payload.C1 === "boolean" ? msg.payload.C1 : ledMap.C1,
        C2: typeof msg.payload.C2 === "boolean" ? msg.payload.C2 : ledMap.C2,
        C3: typeof msg.payload.C3 === "boolean" ? msg.payload.C3 : ledMap.C3,
      };
      if (JSON.stringify(ledMap) !== prev) maybeRenderCompartments();
    }

    if (msg.type === "new_med" || msg.type === "reset_done" || msg.type === "stock_added") {
      loadMedications();
    }
  };

  ws.onclose = () => setTimeout(connectWS, 2000);
}
connectWS();

// =============== UTIL ===============
function showToast(msg, color = "bg-green-500") {
  const t = document.createElement("div");
  t.className = `toast ${color}`;
  t.textContent = msg;
  document.getElementById("toast")?.appendChild(t);
  setTimeout(() => t.remove(), 3000);
}
function fmtDate(dtStr) {
  if (!dtStr) return "-";
  const d = new Date(dtStr);
  const dd = String(d.getDate()).padStart(2, "0");
  const mm = String(d.getMonth()+1).padStart(2, "0");
  const yy = d.getFullYear();
  return `${dd}/${mm}/${yy}`;
}

// =============== STATUS UI ===============
function renderStatus() {
  const modeEl   = document.getElementById("mode-status");
  const doorEl   = document.getElementById("door-status");
  const buzzerEl = document.getElementById("buzzer-status");
  if (modeEl)   modeEl.textContent   = (currentMode === "filling" ? "Pengisian" : "Normal");
  if (doorEl)   doorEl.textContent   = (latestDoor === "open" ? "Terbuka" : "Tertutup");
  if (buzzerEl) buzzerEl.textContent = (latestBuzzer === "on" ? "On" : "Off");
}

// =============== API ===============
async function loadStatus() {
  try {
    const r = await fetch(`${API_URL}/status`);
    const s = await r.json();
    const p = { mode: s?.mode, door: s?.door, buzzer: s?.buzzer };
    const str = JSON.stringify(p);
    if (str !== lastStatusStr) {
      lastStatusStr = str;
      currentMode   = p.mode   ?? currentMode;
      latestDoor    = p.door   ?? latestDoor;
      latestBuzzer  = p.buzzer ?? latestBuzzer;
      renderStatus();
    }
  } catch (e) { console.warn("loadStatus err:", e); }
}

async function loadMedications() {
  try {
    const res = await fetch(`${API_URL}/medications`);
    medsCache = await res.json();
  } catch(e) {
    console.warn("loadMeds err:", e);
    medsCache = [];
  }
  maybeRenderCompartments();

  const hist = document.getElementById("history-container");
  if (hist) renderHistory(hist, medsCache);
}

// =============== HOME ===============
function renderCompartments(container, meds) {
  container.innerHTML = "";
  const comps  = ["C1","C2","C3"];
  const colors = ["red","yellow","green"];

  const active = { C1:null, C2:null, C3:null };
  meds.filter(m => m.is_active).forEach(m => active[m.compartment] = m);

  comps.forEach((c, i) => {
    const med = active[c];
    const box = document.createElement("div");
    box.className = "border-2 border-blue-200 rounded-xl p-4 bg-white";

    // === MODE PENGISIAN ===
    if (currentMode === "filling") {
      if (!med) {
        // form membuat resep baru
        box.innerHTML = `
          <div class="flex justify-between mb-2">
            <h3 class="font-bold">${c}</h3>
            <div class="w-4 h-4 rounded-full bg-${colors[i]}-400"></div>
          </div>
          <input id="${c}-name" class="input" placeholder="Nama Obat">
          <input id="${c}-freq" class="input" type="number" min="1" max="6" placeholder="Kali per hari">
          <div id="${c}-times"></div>
          <input id="${c}-total" class="input" type="number" placeholder="Jumlah tablet">
          <button class="btn-secondary w-full" onclick="saveMedication('${c}')">Simpan</button>
        `;
        const freqEl = box.querySelector(`#${c}-freq`);
        const timesWrap = box.querySelector(`#${c}-times`);
        freqEl.addEventListener("input", () => {
          const n = parseInt(freqEl.value) || 0;
          timesWrap.innerHTML = "";
          for (let k=0;k<n;k++) {
            timesWrap.innerHTML += `<input type="time" id="${c}-time-${k}" class="input">`;
          }
        });
      } else {
        // form tambah stok pada resep aktif
        const ledState = ledMap[c];
        const isDueNow = (ledState === true);
        const dotClass = isDueNow ? `bg-${colors[i]}-500 animate-pulse` : `bg-${colors[i]}-200`;

        box.innerHTML = `
          <div class="flex justify-between mb-2">
            <h3 class="font-bold">${c}</h3>
            <div class="w-4 h-4 rounded-full ${dotClass}"></div>
          </div>
          <div class="font-bold">${med.medication_name}</div>
          <div class="text-sm text-emerald-700 mb-2">${med.daily_frequency}x: ${med.schedule_times}</div>

          <div class="grid grid-cols-1 md:grid-cols-3 gap-2 items-center">
            <input id="${c}-add" class="input" type="number" min="1" placeholder="Tambah stok">
            <button class="btn-secondary col-span-1 md:col-span-2" onclick="addStock('${c}')">Tambah</button>
          </div>

          <div class="text-xs text-gray-500 mt-2">Total saat ini: <b>${med.total_pills}</b> tablet</div>
        `;
      }

      container.appendChild(box);
      return;
    }

    // === MODE NORMAL ===
    if (med) {
      const ledState = ledMap[c];
      const isDueNow = (ledState === true);

      const dotClass = isDueNow
        ? `bg-${colors[i]}-500 animate-pulse`
        : `bg-${colors[i]}-200`;

      box.innerHTML = `
        <div class="flex justify-between mb-2">
          <h3 class="font-bold">${c}</h3>
          <div class="w-4 h-4 rounded-full ${dotClass}"></div>
        </div>
        <div class="font-bold">${med.medication_name}</div>
        <div class="text-sm text-emerald-700">${med.daily_frequency}x: ${med.schedule_times}</div>
        ${isDueNow ? '<div class="text-red-600 mt-2 font-semibold">⏰ Waktunya minum obat!</div>' : ''}
      `;
    } else {
      box.innerHTML = `
        <div class="flex justify-between mb-2">
          <h3 class="font-bold">${c}</h3>
          <div class="w-4 h-4 rounded-full bg-gray-200"></div>
        </div>
        <div class="text-gray-500">Kosong</div>
      `;
    }

    container.appendChild(box);
  });
}

// =============== SIMPAN OBAT BARU ===============
async function saveMedication(comp) {
  const name  = document.getElementById(`${comp}-name`)?.value?.trim();
  const freq  = parseInt(document.getElementById(`${comp}-freq`)?.value || 0);
  const total = parseInt(document.getElementById(`${comp}-total`)?.value || 0);
  const times = [];
  for (let k=0;k<freq;k++) {
    const t = document.getElementById(`${comp}-time-${k}`)?.value;
    if (t) times.push(t);
  }
  if (!name || !freq || !times.length || !total) {
    showToast("Lengkapi semua kolom", "bg-red-500");
    return;
  }

  // start & end untuk history
  const start = new Date();
  const days  = Math.ceil(total / freq) || 1;
  const end   = new Date(start.getTime() + days * 86400000);

  try {
    const res = await fetch(`${API_URL}/medications`, {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({
        compartment: comp,
        medication_name: name,
        daily_frequency: freq,
        schedule_times: times.join(", "),
        total_pills: total,
        start_date: start.toISOString(),
        end_date: end.toISOString(),
        is_active: true
      }),
    });
    if (!res.ok) throw new Error(await res.text());
    showToast("Obat tersimpan");
    loadMedications();
  } catch (e) {
    console.error("saveMedication err", e);
    showToast("Gagal simpan data", "bg-red-500");
  }
}

// =============== TAMBAH STOK ===============
async function addStock(comp) {
  const add = parseInt(document.getElementById(`${comp}-add`)?.value || 0);
  if (!add || add <= 0) {
    showToast("Masukkan jumlah stok > 0", "bg-red-500");
    return;
  }
  try {
    const res = await fetch(`${API_URL}/medications/add_stock`, {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ compartment: comp, add_pills: add }),
    });
    if (!res.ok) throw new Error(await res.text());
    showToast("Stok berhasil ditambahkan");
    document.getElementById(`${comp}-add`).value = "";
    loadMedications();
  } catch (e) {
    console.error("addStock err", e);
    showToast("Gagal tambah stok", "bg-red-500");
  }
}

// =============== HISTORY ===============
function renderHistory(container, meds) {
  if (!meds.length) {
    container.innerHTML = `<div class="text-center text-gray-500 p-8">Belum ada data obat</div>`;
    return;
  }
  let html = `
    <table class="w-full border border-blue-100 rounded-lg overflow-hidden">
      <thead class="bg-blue-100 text-gray-800 font-bold">
        <tr>
          <th class="p-2 text-left">Nama Obat</th>
          <th class="p-2">Kompartemen</th>
          <th class="p-2">Frekuensi</th>
          <th class="p-2">Jadwal</th>
          <th class="p-2">Total Obat</th>
          <th class="p-2">Tanggal Mulai</th>
          <th class="p-2">Tanggal Selesai</th>
          <th class="p-2">Status</th>
        </tr>
      </thead><tbody>
  `;
  meds.forEach(m => {
    const status = m.is_active ? "Aktif" : "Selesai";
    const color  = m.is_active ? "text-green-700" : "text-gray-500";
    html += `
      <tr class="border-t border-blue-100 text-center">
        <td class="p-2 text-left font-semibold">${m.medication_name}</td>
        <td class="p-2">${m.compartment}</td>
        <td class="p-2">${m.daily_frequency}x/hari</td>
        <td class="p-2">${m.schedule_times}</td>
        <td class="p-2">${m.total_pills}</td>
        <td class="p-2">${fmtDate(m.start_date)}</td>
        <td class="p-2">${m.end_date ? fmtDate(m.end_date) : "-"}</td>
        <td class="p-2 ${color}">${status}</td>
      </tr>
    `;
  });
  html += "</tbody></table>";
  container.innerHTML = html;
}

// =============== EVENTS ===============
document.addEventListener("DOMContentLoaded", () => {
  const resetBtn = document.getElementById("reset-btn");
  const modeBtn  = document.getElementById("mode-toggle");
  const buzBtn   = document.getElementById("buzzer-toggle");

  if (resetBtn) {
    resetBtn.addEventListener("click", () => {
      if (!confirm("Reset semua resep aktif?")) return;
      ws?.send(JSON.stringify({ type: "reset_all" }));
      showToast("Reset dikirim");
    });
  }
  if (modeBtn) {
    modeBtn.addEventListener("click", () => {
      const next = (currentMode === "normal") ? "filling" : "normal";
      ws?.send(JSON.stringify({ type: "status_update", mode: next }));
      setTimeout(maybeRenderCompartments, 50);
    });
  }
  if (buzBtn) {
    buzBtn.addEventListener("click", () => {
      const next = latestBuzzer === "on" ? "off" : "on";
      ws?.send(JSON.stringify({ type: "status_update", buzzer: next }));
    });
  }

  loadStatus().then(loadMedications);
  setInterval(() => {
    if (!(currentMode === "filling" && isEditing())) {
      loadMedications();
    }
  }, 60000);
});
