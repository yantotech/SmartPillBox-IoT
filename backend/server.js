const path = require("path");
const express = require("express");
const http = require("http");
const WebSocket = require("ws");
const mysql = require("mysql2");
const cors = require("cors");

const app = express();
app.use(cors());
app.use(express.json());

// ====== MySQL ======
const db = mysql.createConnection({
  host: "localhost",
  user: "root",
  password: "",
  database: "smartpillbox"
});
db.connect((err) => {
  if (err) throw err;
  console.log("MySQL connected");
});

// ====== HTTP + WS ======
const server = http.createServer(app);
const wss = new WebSocket.Server({ server });

function broadcastTo(role, obj) {
  const s = JSON.stringify(obj);
  wss.clients.forEach(c => {
    if (c.readyState === WebSocket.OPEN && (!role || c.role === role)) {
      c.send(s);
    }
  });
}

// Simpan LAST LED STATE agar web yang baru join langsung sinkron
let lastLedState = null;

function sendOLEDUpdate() {
  db.query(
    "SELECT compartment, medication_name, schedule_times FROM medications WHERE is_active=1",
    (err, rows) => {
      if (err) { console.error(err); return; }

      // Siapkan payload default untuk C1..C3
      const data = { C1: null, C2: null, C3: null };

      rows.forEach(r => {
        // Pakai resep aktif pertama per kompartemen
        if (data[r.compartment]) return;

        // Pecah string "HH:MM, HH:MM, ..." menjadi array times
        const timesArr = String(r.schedule_times || "")
          .split(",")
          .map(s => s.trim())
          .filter(s => s.length >= 4); // saringan sederhana

        data[r.compartment] = {
          name: r.medication_name,
          // Backward compatibility: kirim 'time' pertama (untuk kode lama)
          time: timesArr[0] || "-",
          // KUNCI: kirim semua jadwal ke ESP
          times: timesArr
        };
      });

      broadcastTo(null, { type: "oled_update", data });
    }
  );
}

wss.on("connection", (ws) => {
  ws.role = "web"; // default; akan diubah setelah "hello"
  console.log("WS client connected");

  // snapshot awal
  db.query("SELECT * FROM device_status WHERE id=1", (e, rows) => {
    if (!e && rows[0]) ws.send(JSON.stringify({ type: "status", payload: rows[0] }));
  });
  if (lastLedState) {
    ws.send(JSON.stringify({ type: "led_update", payload: lastLedState }));
  }
  sendOLEDUpdate();

  ws.on("message", (buf) => {
    let msg;
    try { msg = JSON.parse(buf.toString()); } catch { return; }

    // Identifikasi peran
    if (msg.type === "hello" && msg.role) {
      ws.role = msg.role; // "web" | "esp32"
      return;
    }

    // ==== Perintah dari WEB ====
    if (msg.type === "status_update" && ws.role === "web") {
      const { mode, door, buzzer } = msg;

      db.query(
        "UPDATE device_status SET mode=COALESCE(?,mode), door=COALESCE(?,door), buzzer=COALESCE(?,buzzer) WHERE id=1",
        [mode || null, door || null, buzzer || null],
        (err) => {
          if (err) { console.error(err); return; }
          // broadcast ke WEB agar UI responsif
          broadcastTo("web", { type: "status", payload: { mode, door, buzzer } });
          // teruskan ke ESP32
          broadcastTo("esp32", { type: "status_update", mode, door, buzzer });
        }
      );
      return;
    }

    // ==== Reset dari WEB ====
    if (msg.type === "reset_all" && ws.role === "web") {
      db.query("UPDATE medications SET is_active=0, end_date=NOW() WHERE is_active=1", (err) => {
        if (err) { console.error(err); return; }
        broadcastTo(null, { type: "reset_done" });
        sendOLEDUpdate();
      });
      return;
    }

    // ==== STATUS dari ESP32 ====
    if (msg.type === "status" && ws.role === "esp32") {
      const p = msg.payload || {};
      const { mode, door, buzzer } = p;
      db.query(
        "UPDATE device_status SET mode=COALESCE(?,mode), door=COALESCE(?,door), buzzer=COALESCE(?,buzzer) WHERE id=1",
        [mode || null, door || null, buzzer || null],
        () => {}
      );
      broadcastTo("web", { type: "status", payload: p });
      return;
    }

    // ==== LED UPDATE dari ESP32 → WEB ====
    if (msg.type === "led_update" && ws.role === "esp32") {
      lastLedState = msg.payload || null;        // simpan untuk klien baru
      broadcastTo("web", { type: "led_update", payload: lastLedState });
      return;
    }
  });

  ws.on("close", () => console.log("WS disconnected"));
});

// ====== REST + Static Web ======
app.use("/", express.static(path.join(__dirname, "..", "web")));

app.get("/medications", (req, res) => {
  db.query("SELECT * FROM medications ORDER BY created_at DESC", (err, rows) => {
    if (err) return res.status(500).json({ error: err.message });
    res.json(rows);
  });
});

/**
 * Buat resep baru (menonaktifkan resep aktif di kompartemen tsb).
 * Dipakai saat awal mengisi kompartemen.
 */
app.post("/medications", (req, res) => {
  const m = req.body || {};
  if (!m.compartment || !m.medication_name || !m.daily_frequency || !m.schedule_times || !m.total_pills) {
    return res.status(400).json({ error: "Invalid payload" });
  }
  db.query("UPDATE medications SET is_active=0, end_date=NOW() WHERE is_active=1 AND compartment=?", [m.compartment], (e1) => {
    if (e1) return res.status(500).json({ error: e1.message });
    db.query("INSERT INTO medications SET ?", m, (e2, r) => {
      if (e2) return res.status(500).json({ error: e2.message });
      res.json({ status: "ok", id: r.insertId });
      broadcastTo(null, { type: "new_med" });
      sendOLEDUpdate();
    });
  });
});

/**
 * Tambah stok pada resep aktif (tanpa menonaktifkan).
 * body: { compartment: "C1"|"C2"|"C3", add_pills: number }
 * Hitung ulang end_date = start_date + ceil(total_pills / daily_frequency) hari
 */
app.post("/medications/add_stock", (req, res) => {
  const { compartment, add_pills } = req.body || {};
  const add = parseInt(add_pills, 10);
  if (!compartment || !Number.isFinite(add) || add <= 0) {
    return res.status(400).json({ error: "Invalid payload" });
  }

  // Ambil resep aktif
  db.query(
    "SELECT id, total_pills, daily_frequency, start_date FROM medications WHERE is_active=1 AND compartment=? ORDER BY id DESC LIMIT 1",
    [compartment],
    (e, rows) => {
      if (e) return res.status(500).json({ error: e.message });
      if (!rows.length) return res.status(404).json({ error: "No active medication in this compartment" });

      const med = rows[0];
      const newTotal = (parseInt(med.total_pills, 10) || 0) + add;
      const freq = parseInt(med.daily_frequency, 10) || 1;

      // pastikan start_date ada
      const startDateSQL = med.start_date ? "start_date" : "NOW()";
      const startDateExpr = med.start_date ? "start_date" : "NOW()";

      // end_date = start + ceil(total/freq) hari
      db.query(
        `
        UPDATE medications
        SET total_pills = ?,
            start_date = ${startDateExpr},
            end_date = DATE_ADD(${startDateExpr}, INTERVAL CEILING(? / ?) DAY)
        WHERE id = ?
        `,
        [newTotal, newTotal, freq, med.id],
        (e2) => {
          if (e2) return res.status(500).json({ error: e2.message });
          res.json({ status: "ok", total_pills: newTotal });
          // beri tahu web untuk refresh UI
          broadcastTo(null, { type: "stock_added", compartment, total_pills: newTotal });
          sendOLEDUpdate();
        }
      );
    }
  );
});

app.get("/status", (req, res) => {
  db.query("SELECT * FROM device_status WHERE id=1", (err, rows) => {
    if (err) return res.status(500).json({ error: err.message });
    res.json(rows[0] || {});
  });
});

const PORT = 3000;
server.listen(PORT, () => console.log(`Server running at http://localhost:${PORT}`));
