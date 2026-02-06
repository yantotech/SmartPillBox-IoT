#include <WiFi.h>             // Menghubungkan ESP32 ke jaringan WiFi
#include <WebSocketsClient.h> // Komunikasi real-time dengan server via WebSocket
#include <ESP32Servo.h>       // Mengontrol motor servo
#include <Wire.h>             // Komunikasi I2C (untuk OLED)
#include <Adafruit_GFX.h>     // Library grafis dasar untuk OLED
#include <Adafruit_SSD1306.h> // Library driver OLED SSD1306
#include <ArduinoJson.h>      // Parsing & pembuatan JSON untuk komunikasi server

// ===== WiFi / Server =====
// menyimpan konfigurasi koneksi WiFi dan alamat server WebSocket
const char* ssid     = "your_wifi_ssid";     // ganti dengan SSID WiFi sebenarnya
const char* password = "your_wifi_password"; // ganti dengan password WiFi sebenarnya
const char* ws_host  = "HOST_IP_OR_DOMAIN"; // ganti dengan alamat server sebenarnya
const int   ws_port  = 3000;
const char* ws_path  = "/";

// ===== Pinout =====
// Mapping pin ESP32 ke perangkat fisik (servo, tombol, buzzer, LED, sensor ultrasonik)
#define SERVO_PIN   18
#define BUTTON_PIN  4
#define BUZZER_PIN  27
#define LED1        13
#define LED2        12
#define LED3        14
#define US1_TRIG    25
#define US1_ECHO    22
#define US2_TRIG    21
#define US2_ECHO    19
#define US3_TRIG    5
#define US3_ECHO    17

// ===== OLED / I2C =====
// Konfigurasi dasar OLED dan I2C
#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 32
#define OLED_RESET -1
#define SDA_PIN 33
#define SCL_PIN 32

Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET);
WebSocketsClient webSocket;
Servo doorServo;

// ===== State Kompartemen & Jadwal =====
// Struktur dan variabel untuk menyimpan informasi obat per-kompartemen dan status minum per hari
bool   doorOpen   = false;
bool   buzzerOn   = false;
String modeSystem = "normal"; // "normal" | "filling"

// Struktur data untuk menyimpan info satu kompartemen obat
struct CompData {
  String name;   // Nama obat/kompartemen
  int    mins[6];   // Daftar jadwal minum (dalam menit 0..1439 dalam sehari)
  int    nTimes=0;  // Jumlah jadwal yang aktif
  bool   dueNow=false; // Apakah saat ini waktunya minum untuk kompartemen ini
};
CompData C[3];   // 3 kompartemen: C1, C2, C3

// Latch harian: menyimpan kapan obat terakhir diambil dan kapan resep dibuat
int  lastTakenYday[3] = {-1,-1,-1}; // hari keberapa dalam tahun saat obat diambil terakhir kali
int  createdYday[3]   = {-1,-1,-1}; // hari keberapa saat jadwal dibuat/dikirim
int  createdMin[3]    = {-1,-1,-1}; // menit keberapa saat jadwal dibuat/dikirim

// ===== WS throttle =====
// Variabel untuk membatasi frekuensi aksi (anti-bounce tombol, interval kirim status, dsb.)
unsigned long lastBtnMs=0;     const unsigned long DEBOUNCE_MS=200;
unsigned long lastStatusMs=0;  const unsigned long STATUS_MIN_INTERVAL=200;
unsigned long lastEvalMs=0;    const unsigned long EVAL_PERIOD_MS=300;

// ===== LED state cache -> web =====
// Cache kondisi LED terakhir yang dikirim ke server, supaya tidak spam kirim data
bool lastLed[3]={false,false,false};
bool haveLastLed=false;

// ===== util waktu =====
// Fungsi-fungsi utilitas untuk mendapatkan waktu sekarang dari NTP

// Mengambil struct tm dari sistem (waktu lokal), return true jika berhasil
static inline bool getTm(struct tm& t){ return getLocalTime(&t); }

// Mengembalikan hari keberapa dalam tahun (0..365), atau -1 jika gagal
static inline int  ydayNow(){ struct tm t; return getTm(t)? t.tm_yday : -1; }

// Mengembalikan menit keberapa dalam hari (0..1439), atau -1 jika gagal
static inline int  minutesNow(){ struct tm t; return getTm(t)? t.tm_hour*60 + t.tm_min : -1; }

// Mengubah string "HH:MM" menjadi menit 0..1439, atau -1 jika format tidak valid
int parseHM(const String& s){
  if (s.length()<4) return -1;
  int c=s.indexOf(':'); if (c<0) return -1;
  int h=s.substring(0,c).toInt();
  int m=s.substring(c+1).toInt();
  if (h<0||h>23||m<0||m>59) return -1;
  return h*60+m;
}

// Mengubah menit 0..1439 menjadi string "HH:MM" untuk ditampilkan
String fmtHM(int mm){
  if (mm<0) return "-";
  char buf[6]; snprintf(buf,sizeof(buf),"%02d:%02d",(mm/60)%24,mm%60);
  return String(buf);
}

// ===== rule due (5 menit sebelum, latching per-hari) =====
// Bagian ini berisi logika kapan obat dianggap "sudah waktunya diminum"

// Mengecek apakah satu jadwal (trgMin) sudah masuk jendela minum (5 menit sebelum sampai jam target)
// dan belum diminum hari ini
bool dueForSingleTime(int trgMin, int takenYday){
  int nowM=minutesNow(); if (nowM<0) return false;
  int today=ydayNow();   if (today<0) return false;
  if (takenYday==today) return false; // sudah diminum hari ini

  int start=trgMin-5; if (start<0) start+=1440;
  if (start<=trgMin) return (nowM>=start);
  return (nowM>=start || nowM<=trgMin); // menangani jika jendela melewati tengah malam
}

// Menentukan apakah suatu jadwal hari ini perlu dipertimbangkan
// Jadwal yang "start"-nya lebih awal dari waktu input pada hari yang sama akan diabaikan
bool considerToday(int start, int idx){
  int cY=createdYday[idx], cM=createdMin[idx], today=ydayNow();
  if (today<0) return true;
  if (cY!=today) return true;     // kalau jadwal dibuat bukan hari ini, semua jadwal boleh
  return (start>=cM);             // kalau dibuat hari ini, hanya jadwal setelah waktu dibuat yang dipakai
}

// Mengecek seluruh daftar jadwal untuk satu kompartemen, apakah kompartemen ini "due"
bool dueRuleList(const CompData& d, int takenYday, int idx){
  if (d.nTimes<=0) return false;
  for (int i=0;i<d.nTimes;i++){
    int trg=d.mins[i];
    int start=trg-5; if (start<0) start+=1440;
    if (!considerToday(start, idx)) continue;
    if (dueForSingleTime(trg, takenYday)) return true;
  }
  return false;
}

// ===== SRF05 =====
// Fungsi-fungsi pembacaan sensor ultrasonik untuk deteksi pengambilan obat

// Fungsi bantu tukar nilai (untuk hitung median)
static inline void iswap(long &a, long &b){ long t=a;a=b;b=t; }

// Membaca jarak dari satu sensor ultrasonik dalam satu kali pengukuran
long readDistanceMM(uint8_t trigPin,uint8_t echoPin){
  if (modeSystem=="filling") return 100000;  // Saat mode isi obat, anggap selalu jauh (supaya tidak ganggu logika)
  digitalWrite(trigPin,LOW); delayMicroseconds(3);
  digitalWrite(trigPin,HIGH); delayMicroseconds(12);
  digitalWrite(trigPin,LOW);
  unsigned long g=micros(); while(digitalRead(echoPin)==HIGH){ if(micros()-g>2000) break; }
  unsigned long dur=pulseInLong(echoPin,HIGH,60000UL);
  if (dur==0) return 100000;
  long mm=(dur*10)/58; if(mm<0)mm=0; if(mm>5000)mm=5000; return mm;
}

// Membaca jarak dengan mengambil median dari 3 kali pembacaan untuk mengurangi noise
long readDistanceMM_median3(uint8_t trig,uint8_t echo){
  long a=readDistanceMM(trig,echo); delay(25);
  long b=readDistanceMM(trig,echo); delay(25);
  long c=readDistanceMM(trig,echo);
  if(a>b)iswap(a,b); if(b>c)iswap(b,c); if(a>b)iswap(a,b);
  return b;  // nilai tengah (median)
}

// Mengecek apakah obat di kompartemen idx sudah diambil berdasarkan jarak sensor
bool takenByUltrasonic(int idx){
  uint8_t trig=(idx==0?US1_TRIG:idx==1?US2_TRIG:US3_TRIG);
  uint8_t echo=(idx==0?US1_ECHO:idx==1?US2_ECHO:US3_ECHO);
  return readDistanceMM_median3(trig,echo)<50;  // jika jarak < 5 cm, diasumsikan obat diambil
}

// ======== OLED: SOFTWARE MARQUEE PER-BARIS ========
// Bagian ini menangani teks berjalan (marquee) per-baris pada OLED

const int CHAR_W = 6;
const int LINE_H = 11;   // y: 0, 11, 22
const int MARQUEE_GAP_PX = 24;
const unsigned long SCROLL_PERIOD_MS = 120;
const int SCROLL_STEP_PX = 2;

String lineFull[3];          // isi lengkap setiap baris
int    lineWidthPx[3]={0,0,0};  // lebar teks dalam piksel
bool   lineScroll[3]={false,false,false}; // apakah baris ini perlu di-scroll
int    lineOffset[3]={0,0,0}; // offset scroll saat ini
unsigned long lastScrollMs=0;

// Menggambar satu frame OLED berdasarkan isi lineFull dan status scroll tiap baris
void renderOLEDFrame(){
  display.clearDisplay();
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  display.setTextWrap(false);

  for (int i=0;i<3;i++){
    int y=i*LINE_H;
    if (!lineScroll[i]){
      // Jika teks muat di layar, ditampilkan statis
      display.setCursor(0,y); display.println(lineFull[i]);
    }else{
      // Jika teks kepanjangan, dibuat marquee (berjalan)
      int loopW=lineWidthPx[i]+MARQUEE_GAP_PX;
      int x1=-lineOffset[i];
      display.setCursor(x1, y); display.println(lineFull[i]);
      display.setCursor(x1+loopW, y); display.println(lineFull[i]);
      int x2=x1+loopW;
      if (x2<SCREEN_WIDTH){
        display.setCursor(x2, y); display.println(lineFull[i]);
        display.setCursor(x2+loopW, y); display.println(lineFull[i]);
      }
    }
  }
  display.display();
}

// Mengupdate posisi scroll teks setiap beberapa milidetik
void tickMarquee(){
  unsigned long now=millis();
  if (now-lastScrollMs<SCROLL_PERIOD_MS) return;
  lastScrollMs=now;
  bool any=false;
  for (int i=0;i<3;i++){
    if (!lineScroll[i]) continue;
    any=true;
    int loopW=lineWidthPx[i]+MARQUEE_GAP_PX;
    lineOffset[i]=(lineOffset[i]+SCROLL_STEP_PX)%loopW;
  }
  if (any) renderOLEDFrame();  // Hanya redraw jika memang ada baris yang bergerak
}

// Membentuk teks satu baris OLED dari data kompartemen (nama dan jadwal)
String fmtLine(int idx){
  String times="-";
  if (C[idx].nTimes>0){
    times="";
    for (int k=0;k<C[idx].nTimes;k++){
      if (k) times += ",";
      times += " "+fmtHM(C[idx].mins[k]);
    }
    times.trim();
  }
  String nm=C[idx].name.length()?C[idx].name:String("-");
  return "C"+String(idx+1)+": "+nm+" "+times;
}

// Menyiapkan isi OLED untuk semua baris berdasarkan data terbaru kompartemen
void prepareOLED(){
  for (int i=0;i<3;i++){
    lineFull[i]=fmtLine(i);
    lineWidthPx[i]=lineFull[i].length()*CHAR_W;
    bool need=(lineWidthPx[i]>SCREEN_WIDTH);
    lineScroll[i]=need;
    if(!need) lineOffset[i]=0;
  }
  renderOLEDFrame();
}

// ===== WS helpers =====
// Fungsi pembantu untuk komunikasi status dengan server melalui WebSocket

// Mengirim status mode, pintu, dan buzzer ke server
void sendStatus(bool force=false){
  unsigned long now=millis();
  if (!force && (now-lastStatusMs)<STATUS_MIN_INTERVAL) return;
  lastStatusMs=now;
  StaticJsonDocument<256> doc;
  doc["type"]="status";
  JsonObject p=doc.createNestedObject("payload");
  p["mode"]=modeSystem;
  p["door"]=doorOpen?"open":"closed";
  p["buzzer"]=buzzerOn?"on":"off";
  String out; serializeJson(doc,out);
  webSocket.sendTXT(out);
}

// Mengirim update status LED kompartemen ke server hanya jika ada perubahan
void sendLedUpdateIfChanged(){
  bool cur[3]={C[0].dueNow,C[1].dueNow,C[2].dueNow};
  bool changed=!haveLastLed || cur[0]!=lastLed[0] || cur[1]!=lastLed[1] || cur[2]!=lastLed[2];
  if (!changed) return;
  haveLastLed=true; lastLed[0]=cur[0]; lastLed[1]=cur[1]; lastLed[2]=cur[2];
  StaticJsonDocument<128> doc;
  doc["type"]="led_update";
  JsonObject p=doc.createNestedObject("payload");
  p["C1"]=cur[0]; p["C2"]=cur[1]; p["C3"]=cur[2];
  String out; serializeJson(doc,out);
  webSocket.sendTXT(out);
}

// ===== Door =====
// Fungsi-fungsi untuk mengontrol pintu kotak obat (servo)

// Mengatur pintu dalam posisi buka/tutup dan kirim status ke server
void setDoor(bool open){
  doorOpen=open;
  doorServo.write(open?90:0);
  sendStatus(true);
}

// Membalik status pintu (jika buka jadi tutup, dan sebaliknya)
void toggleDoor(){ setDoor(!doorOpen); }

// ===== Evaluasi =====
// Fungsi inti untuk mengevaluasi apakah ada obat yang due, update LED, buzzer, dan latch

void evaluateIndicators(){
  // Hitung dulu untuk masing-masing kompartemen apakah saat ini due
  for (int i=0;i<3;i++) C[i].dueNow = dueRuleList(C[i], lastTakenYday[i], i);

  // Jika mode normal dan pintu terbuka, cek apakah obat sudah diambil via sensor ultrasonik
  if (modeSystem=="normal" && doorOpen){
    for (int i=0;i<3;i++){
      if (C[i].dueNow && takenByUltrasonic(i)){
        lastTakenYday[i]=ydayNow(); // catat bahwa hari ini obat sudah diambil
        C[i].dueNow=false;          // matikan status due untuk kompartemen ini
      }
    }
  }

  // Nyalakan/matikan LED berdasarkan dueNow tiap kompartemen
  digitalWrite(LED1, C[0].dueNow?HIGH:LOW);
  digitalWrite(LED2, C[1].dueNow?HIGH:LOW);
  digitalWrite(LED3, C[2].dueNow?HIGH:LOW);

  // Nyalakan buzzer jika ada minimal 1 kompartemen yang due
  bool anyDue=(C[0].dueNow||C[1].dueNow||C[2].dueNow);
  if (anyDue!=buzzerOn){
    buzzerOn=anyDue;
    digitalWrite(BUZZER_PIN, buzzerOn?HIGH:LOW);
    sendStatus(false); // kirim status baru ke server
  }
  sendLedUpdateIfChanged(); // kirim update LED ke server jika berubah
}

// ====== Bandingkan & apply hanya jika BERUBAH ======
// Bagian ini memastikan jadwal dan nama kompartemen hanya di-update jika benar-benar berbeda
// supaya latch (status sudah diminum) tidak ke-reset hanya karena refresh data yang sama

// Membandingkan dua array menit (jadwal) apakah sama persis
bool sameTimes(const int *a,int na,const int *b,int nb){
  if (na!=nb) return false;
  for (int i=0;i<na;i++) if (a[i]!=b[i]) return false;
  return true;
}

// Menerapkan perubahan kompartemen (nama + jadwal) hanya jika beda dari yang sekarang
void applyCompIfChanged(int idx, const String& newName, int *newMins, int newN){
  // cek beda?
  bool nameChanged = (newName != C[idx].name);
  bool timesChanged = !sameTimes(C[idx].mins, C[idx].nTimes, newMins, newN);
  if (!(nameChanged || timesChanged)) {
    // tidak berubah → JANGAN reset latch/timestamp
    return;
  }
  // berubah → simpan + reset latch
  C[idx].name = newName;
  C[idx].nTimes = newN;
  for (int i=0;i<newN;i++) C[idx].mins[i]=newMins[i];
  lastTakenYday[idx] = -1;
  createdYday[idx]   = ydayNow();
  createdMin[idx]    = minutesNow();
}

// ===== WS Events =====
// Fungsi callback untuk menangani event WebSocket (connect, terima pesan, dll.)
void onWsEvent(WStype_t type, uint8_t *payload, size_t length){
  switch(type){
    case WStype_CONNECTED:{
      // Saat pertama kali tersambung ke server, kirim pesan "hello" dan status awal
      StaticJsonDocument<64> hello; hello["type"]="hello"; hello["role"]="esp32";
      String s; serializeJson(hello,s); webSocket.sendTXT(s);
      sendStatus(true);
      break;
    }
    case WStype_TEXT:{
      // Saat menerima pesan teks dari server, parse sebagai JSON
      DynamicJsonDocument doc(4096);
      if (deserializeJson(doc,payload,length)) break;
      const char* t = doc["type"] | "";

      // Pesan untuk update status dasar (mode dan buzzer) dari server
      if (strcmp(t,"status_update")==0){
        if (doc["mode"].is<const char*>()){
          modeSystem=String(doc["mode"].as<const char*>());
          sendStatus(true);
        }
        if (doc["buzzer"].is<const char*>()){
          bool on = String(doc["buzzer"].as<const char*>())=="on";
          buzzerOn=on;
          digitalWrite(BUZZER_PIN,on?HIGH:LOW);
          sendStatus(true);
        }
      }
      // Pesan untuk update data kompartemen + OLED (nama & jadwal)
      else if (strcmp(t,"oled_update")==0){
        // Fungsi lambda untuk membaca data satu kompartemen dari JSON
        auto readComp = [&](const char* key, String& outName, int *outMins, int &outN){
          outName = String(doc["data"][key]["name"] | "-");
          outN = 0;
          if (doc["data"][key]["times"].is<JsonArray>()){
            // Multi-jadwal (array times)
            for (JsonVariant v: doc["data"][key]["times"].as<JsonArray>()){
              String s = String(v.as<const char*>()? v.as<const char*>() : "");
              s.trim();
              int m=parseHM(s);
              if (m>=0 && outN<6) outMins[outN++]=m;
            }
          } else {
            // Single waktu (field "time")
            String s=String(doc["data"][key]["time"] | "-");
            int m=parseHM(s);
            if (m>=0){ outMins[0]=m; outN=1; }
          }
        };

        // Baca data C1, C2, C3 dari JSON
        String n0,n1,n2; int t0[6],t1[6],t2[6]; int nT0=0,nT1=0,nT2=0;
        readComp("C1", n0, t0, nT0);
        readComp("C2", n1, t1, nT1);
        readComp("C3", n2, t2, nT2);

        // Terapkan HANYA jika ada perubahan (agar latch tidak ke-reset cuma karena refresh)
        applyCompIfChanged(0, n0, t0, nT0);
        applyCompIfChanged(1, n1, t1, nT1);
        applyCompIfChanged(2, n2, t2, nT2);

        // Update OLED & evaluasi ulang indikator
        prepareOLED();
        evaluateIndicators();
      }
      break;
    }
    default: break;
  }
}

// ===== Setup / Loop =====
// Fungsi utama Arduino: setup() untuk inisialisasi, loop() untuk logika berulang

// Fungsi setup: dipanggil sekali saat ESP32 menyala/reset
// Inisialisasi pin, servo, OLED, WiFi, waktu (NTP), WebSocket, dan tampilan awal
void setup(){
  Serial.begin(115200);

  pinMode(BUTTON_PIN, INPUT_PULLUP);
  pinMode(BUZZER_PIN, OUTPUT);
  pinMode(LED1, OUTPUT); pinMode(LED2, OUTPUT); pinMode(LED3, OUTPUT);
  digitalWrite(BUZZER_PIN, LOW); digitalWrite(LED1, LOW); digitalWrite(LED2, LOW); digitalWrite(LED3, LOW);

  pinMode(US1_TRIG, OUTPUT); pinMode(US1_ECHO, INPUT_PULLDOWN);
  pinMode(US2_TRIG, OUTPUT); pinMode(US2_ECHO, INPUT_PULLDOWN);
  pinMode(US3_TRIG, OUTPUT); pinMode(US3_ECHO, INPUT_PULLDOWN);

  doorServo.setPeriodHertz(50);
  doorServo.attach(SERVO_PIN, 500, 2500);
  setDoor(false);  // awalnya pintu ditutup

  // Inisialisasi OLED via I2C
  Wire.begin(SDA_PIN, SCL_PIN);
  Wire.setClock(100000);
  delay(100);
  if (!display.begin(SSD1306_SWITCHCAPVCC, 0x3C)) { for(;;); }

  // Tampilkan pesan awal di OLED
  display.clearDisplay();
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  display.setCursor(0,0);
  display.println("SmartPill Box");
  display.println("Connecting WiFi...");
  display.display();

  // Koneksi WiFi
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid, password);
  for (int i=0;i<60 && WiFi.status()!=WL_CONNECTED;i++){ delay(250); }

  // Jika WiFi sudah terhubung, set waktu dari NTP (offset 7 jam)
  if (WiFi.status()==WL_CONNECTED) configTime(7*3600,0,"pool.ntp.org","time.google.com");

  // Inisialisasi WebSocket ke server
  webSocket.begin(ws_host, ws_port, ws_path);
  webSocket.onEvent(onWsEvent);
  webSocket.setReconnectInterval(4000);

  // Set tampilan "Ready." pada OLED saat sistem siap
  lineFull[0]="Ready."; lineFull[1]=""; lineFull[2]="";
  lineWidthPx[0]=lineFull[0].length()*CHAR_W; lineScroll[0]=false;
  renderOLEDFrame();

  // Kirim status awal ke server
  sendStatus(true);
}

// Fungsi loop: dipanggil terus-menerus, menjalankan logika utama sistem
void loop(){
  // Menjaga koneksi WebSocket tetap hidup dan menangani pesan masuk
  webSocket.loop();

  // Cek tombol untuk toggle pintu dengan debounce
  if (digitalRead(BUTTON_PIN)==LOW && (millis()-lastBtnMs)>DEBOUNCE_MS){
    lastBtnMs=millis(); toggleDoor();
  }

  // Secara periodik mengevaluasi status jadwal, LED, buzzer, dan sensor ultrasonik
  if ((millis()-lastEvalMs) >= EVAL_PERIOD_MS){
    lastEvalMs=millis(); evaluateIndicators();
  }

  // Update animasi marquee di OLED jika ada teks yang perlu bergeser
  tickMarquee();
}
