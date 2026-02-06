# 💊 SmartPill Box (IoT)

SmartPill Box adalah sistem **Internet of Things (IoT)** yang dirancang untuk membantu pengelolaan dan pengingat konsumsi obat secara otomatis menggunakan **ESP32**, **Node.js backend**, dan **web interface**.

---

## 🚀 Fitur Utama
- ⏰ Pengingat minum obat berbasis waktu
- 📡 Monitoring status pill box melalui web
- 🔌 Komunikasi ESP32 dengan server
- 🧠 Backend API menggunakan Node.js
- 🌐 Web interface sederhana dan responsif

---

## 📂 Struktur Folder
```bash
SMARTPILL_BOX/
│
├── backend/
│   ├── node_modules/
│   ├── database.sql
│   ├── package.json
│   ├── package-lock.json
│   └── server.js
│
├── esp32/
│   └── SmartPill_Box/
│       └── SmartPill_Box.ino
│
├── web/
│   ├── index.html
│   ├── history.html
│   ├── script.js
│   └── style.css
│
├── .gitignore
└── README.md