#include <Arduino.h>
#include <Wire.h>
#include <U8g2lib.h>

// Set ke 1 untuk menjalankan I2C scanner saja (tanpa animasi mata)
#define RUN_I2C_SCANNER 0

// Gaya mata: 0 = mata kucing, 1 = mata oval (dari gambar oled_pixel_editor)
#define EYE_STYLE 1

// Mata oval: 1 = sabit mata kanan dibalik arahnya saat tertutup
#define OVAL_MIRROR_RIGHT 0

// OLED dipasang diputar 90 derajat (portrait). Gambar tetap dibuat dalam
// koordinat OLED 128x64 (sama seperti oled_pixel_editor), hanya arah gerak
// mata yang disesuaikan. 1 = diputar searah jarum jam, 0 = berlawanan.
// Kalau lirik kiri/kanan atau atas/bawah terbalik, ganti nilai ini.
#define OLED_ROTATED_CW 1

// 1 = OLED kanan (0x3D) dipasang terbalik 180 derajat dari OLED kiri.
// Dibalik lewat flip mode controller, jadi gambar dari editor ikut terbalik.
#define EYE_R_FLIP_180 1

// Skala gambar mata per OLED, supaya ukuran fisiknya sama.
// Kiri 0.96", kanan 1.3" -> kanan diperkecil 0.96 / 1.3 = 0.74
#define EYE_L_SCALE 1.0f
#define EYE_R_SCALE 0.74f

// Geser posisi mata secara vertikal (pixel OLED itu sendiri, negatif = naik)
#define EYE_L_OFFSET_Y 0
#define EYE_R_OFFSET_Y -32

// Default I2C pins ESP32 (DevKit)
#define I2C_SDA 21
#define I2C_SCL 22

// Mata kiri: 0.96" SSD1306 @0x3C, mata kanan: 1.3" SH1106 @0x3D
U8G2_SSD1306_128X64_NONAME_F_HW_I2C eyeL(U8G2_R0, U8X8_PIN_NONE, I2C_SCL, I2C_SDA);
U8G2_SH1106_128X64_NONAME_F_HW_I2C  eyeR(U8G2_R0, U8X8_PIN_NONE, I2C_SCL, I2C_SDA);

// OLED yang tidak menjawab di I2C dilewati (tidak di-init / digambar) supaya
// program tidak macet; dicek ulang berkala dan otomatis dipakai lagi kalau muncul.
bool eyeLOk = false;
bool eyeROk = false;

bool i2cPresent(uint8_t addr) {
  Wire.beginTransmission(addr);
  return Wire.endTransmission() == 0;
}

// Cek OLED yang belum terdeteksi, init kalau sekarang menjawab
void probeEyes() {
  if (!eyeLOk && i2cPresent(0x3C)) {
    eyeL.begin();
    eyeLOk = true;
    Serial.println("OLED kiri (0x3C) terdeteksi");
  }
  if (!eyeROk && i2cPresent(0x3D)) {
    eyeR.begin();
    eyeR.setFlipMode(EYE_R_FLIP_180);
    eyeROk = true;
    Serial.println("OLED kanan (0x3D) terdeteksi");
  }
}

// ---------------------------------------------------------------------------
// I2C scanner
// ---------------------------------------------------------------------------
void scanI2C() {
  uint8_t found = 0;

  Serial.println("Scanning I2C bus...");
  for (uint8_t addr = 1; addr < 127; addr++) {
    Wire.beginTransmission(addr);
    uint8_t err = Wire.endTransmission();

    if (err == 0) {
      Serial.printf("  Device found at 0x%02X\n", addr);
      found++;
    } else if (err == 4) {
      Serial.printf("  Unknown error at 0x%02X\n", addr);
    }
  }

  if (found == 0) {
    Serial.println("  No I2C devices found");
  } else {
    Serial.printf("Done, %u device(s) found\n", found);
  }
  Serial.println();
}

// ---------------------------------------------------------------------------
// Cat eyes
// ---------------------------------------------------------------------------
enum Mood { NORMAL, CUTE, HAPPY, SLEEPY };

const int EYE_RX = 30;  // radius horizontal bola mata
const int EYE_RY = 27;  // radius vertikal bola mata

struct EyeState {
  float gx = 0, gy = 0;    // arah pandang sekarang (-1..1)
  float tgx = 0, tgy = 0;  // arah pandang target
  float pupil = 0.3;       // 0 = celah tipis, 1 = bulat besar
  float tPupil = 0.3;
  float lid = 0;           // kelopak atas (0 = terbuka, 1 = tertutup)
  float tLid = 0;
  Mood mood = NORMAL;
} st;

uint32_t nextGazeAt = 0;
uint32_t nextMoodAt = 0;
uint32_t nextBlinkAt = 0;
uint32_t blinkStart = 0;
bool blinking = false;
bool doubleBlink = false;

const uint16_t BLINK_MS = 180;

inline float lerpTo(float cur, float target, float k) {
  return cur + (target - cur) * k;
}

inline int clampi(int v, int lo, int hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}

void setMood(Mood m) {
  st.mood = m;
  switch (m) {
    case NORMAL: st.tPupil = 0.25; st.tLid = 0.0;  break;
    case CUTE:   st.tPupil = 1.0;  st.tLid = 0.0;  break;
    case HAPPY:  st.tPupil = 0.8;  st.tLid = 0.0;  break;
    case SLEEPY: st.tPupil = 0.5;  st.tLid = 0.55; break;
  }
}

// Nilai tutup kelopak karena kedipan (0..1..0)
float blinkAmount(uint32_t now) {
  if (!blinking) return 0;
  uint32_t dt = now - blinkStart;
  if (dt >= BLINK_MS) {
    if (doubleBlink) {
      doubleBlink = false;
      blinkStart = now;
      return 0;
    }
    blinking = false;
    return 0;
  }
  return sinf(PI * dt / (float)BLINK_MS);
}

void updateState(uint32_t now) {
  // Arah pandang acak, kadang kembali ke tengah
  if (now >= nextGazeAt) {
    if (random(100) < 30) {
      st.tgx = 0;
      st.tgy = 0;
    } else {
      st.tgx = random(-100, 101) / 100.0f;
      st.tgy = random(-100, 101) / 100.0f;
    }
    // Kucing: pupil sedikit mengecil saat melirik, membesar saat fokus ke tengah
    if (st.mood == NORMAL) st.tPupil = (st.tgx == 0) ? 0.45 : 0.2;
    nextGazeAt = now + random(800, 3500);
  }

  // Ganti ekspresi
  if (now >= nextMoodAt) {
    int r = random(100);
    Mood m = r < 40 ? NORMAL : r < 70 ? CUTE : r < 85 ? HAPPY : SLEEPY;
    setMood(m);
    nextMoodAt = now + (m == HAPPY ? random(2000, 3500) : random(5000, 10000));
  }

  // Kedipan (kucing kedip pelan saat ngantuk, kadang kedip dua kali)
  if (!blinking && now >= nextBlinkAt && st.mood != HAPPY) {
    blinking = true;
    blinkStart = now;
    doubleBlink = random(100) < 25;
    nextBlinkAt = now + random(2000, 5000);
  }

  // Gerak halus
  st.gx = lerpTo(st.gx, st.tgx, 0.25);
  st.gy = lerpTo(st.gy, st.tgy, 0.25);
  st.pupil = lerpTo(st.pupil, st.tPupil, 0.12);
  st.lid = lerpTo(st.lid, st.tLid, 0.15);
}

void drawClosedEye(U8G2 &d, int cx, int cy) {
  // Lengkung "u" seperti mata kucing terpejam
  for (int t = 0; t < 3; t++) {
    d.drawEllipse(cx, cy - 4 + t, EYE_RX - 2, 8,
                  U8G2_DRAW_LOWER_LEFT | U8G2_DRAW_LOWER_RIGHT);
  }
}

void drawHappyEye(U8G2 &d, int cx, int cy) {
  // Bentuk "^" : elips putih dipotong elips hitam dari bawah
  d.setDrawColor(1);
  d.drawFilledEllipse(cx, cy + 4, EYE_RX, 20);
  d.setDrawColor(0);
  d.drawFilledEllipse(cx, cy + 16, EYE_RX + 4, 20);
  d.setDrawColor(1);
}

void drawEye(U8G2 &d, bool isLeft, float lidAmount) {
  d.clearBuffer();

  int cx = 64 + (int)(st.gx * 18);
  int cy = 32 + (int)(st.gy * 4);

  if (st.mood == HAPPY) {
    drawHappyEye(d, cx, cy);
    d.sendBuffer();
    return;
  }

  if (lidAmount > 0.92f) {
    drawClosedEye(d, cx, cy);
    d.sendBuffer();
    return;
  }

  // Bola mata + garis iris
  d.setDrawColor(1);
  d.drawFilledEllipse(cx, cy, EYE_RX, EYE_RY);
  d.setDrawColor(0);
  d.drawEllipse(cx, cy, EYE_RX - 4, EYE_RY - 4);

  // Pupil vertikal khas kucing: celah tipis -> bulat
  int px = cx + (int)(st.gx * 7);
  int py = cy + (int)(st.gy * 3);
  int prx = 3 + (int)(st.pupil * 15);
  int pry = 21 - (int)(st.pupil * 3);
  d.drawFilledEllipse(px, py, prx, pry);

  // Kilau mata (lebih besar saat pupil besar = makin imut)
  d.setDrawColor(1);
  int hx = px + (isLeft ? 4 : 6);
  int hy = py - 9;
  d.drawDisc(hx, hy, 3 + (int)(st.pupil * 3));
  d.drawDisc(px - 5, py + 8, 1 + (int)(st.pupil * 2));

  // Kelopak atas & bawah
  d.setDrawColor(0);
  int top = cy - EYE_RY - 1;
  int topLid = clampi(top + (int)(lidAmount * (EYE_RY + 1)), 0, 64);
  if (topLid > 0) d.drawBox(0, 0, 128, topLid);

  float botAmount = blinking ? lidAmount : 0;
  int bottom = cy + EYE_RY + 1;
  int botLid = clampi(bottom - (int)(botAmount * (EYE_RY + 1)), 0, 64);
  if (botLid < 64) d.drawBox(0, botLid, 128, 64 - botLid);

  d.setDrawColor(1);
  d.sendBuffer();
}

// ---------------------------------------------------------------------------
// Mata oval (bentuk dari gambar di oled_pixel_editor)
//
// Terbuka = oval penuh, tertutup = sabit tipis ")". Menutup digambar sebagai
// oval yang menyempit sambil "dimakan" oval kelopak dari kiri.
// ---------------------------------------------------------------------------
namespace oval {

// Bentuk dasar (diukur dari gambar, satuan pixel)
const float OPEN_RX = 24, OPEN_RY = 18;
const float CLOSED_RX = 10, CLOSED_RY = 22;
const float CLOSED_SHIFT = -9;  // sabit sedikit ke kiri dari tengah oval
const float CLOSED_THICK = 6;   // tebal sabit di bagian tengah

// Arah lirik dalam orientasi fisik (OLED portrait)
const float GAZE_X = 12;        // jangkauan lirik kiri/kanan
const float GAZE_Y = 20;        // jangkauan lirik atas/bawah
const uint16_t BLINK_MS = 220;

enum Expr { IDLE, SLEEPY, SURPRISED, HAPPY, LOOK_AROUND, PETTED, EXPR_COUNT };
const char *EXPR_NAMES[EXPR_COUNT] = { "IDLE", "SLEEPY", "SURPRISED", "HAPPY", "LOOK_AROUND", "PETTED" };
const uint16_t PETTED_MS = 2500;  // lama ekspresi dielus setelah elusan terakhir

struct State {
  float x = 0, y = 0;        // posisi pandang sekarang (pixel)
  float tx = 0, ty = 0;      // posisi pandang target
  float close = 0, tClose = 0;  // 0 = terbuka, 1 = sabit
  float scale = 1, tScale = 1;  // ukuran oval terbuka
  Expr expr = IDLE;
} s;

uint32_t nextGazeAt = 0;
uint32_t nextExprAt = 0;
uint32_t nextBlinkAt = 0;
uint32_t blinkStart = 0;
uint32_t exprStart = 0;
bool blinking = false;
bool doubleBlink = false;
int lookStep = 0;

inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }

void startBlink(uint32_t now, bool twice) {
  blinking = true;
  blinkStart = now;
  doubleBlink = twice;
}

void setExpr(Expr e, uint32_t now) {
  s.expr = e;
  exprStart = now;
  lookStep = 0;
  s.tScale = 1;
  s.tClose = 0;

  switch (e) {
    case IDLE:
      nextExprAt = now + random(5000, 10000);
      break;
    case SLEEPY:
      s.tClose = 0.55;
      s.tx = 0;
      s.ty = 4;
      nextExprAt = now + random(4000, 7000);
      break;
    case SURPRISED:
      s.tScale = 1.2;
      s.tx = 0;
      s.ty = -2;
      blinking = false;
      nextExprAt = now + 1500;
      break;
    case HAPPY:
      s.tScale = 1.05;
      s.tx = 0;
      s.ty = 0;
      nextExprAt = now + random(2000, 3500);
      break;
    case LOOK_AROUND:
      nextGazeAt = now;
      nextExprAt = now + 3000;
      break;
    case PETTED:
      // Mata menyipit senang "‿" (hanya dipicu sensor sentuh)
      s.tClose = 0.8;
      s.tx = 0;
      s.ty = 0;
      nextExprAt = now + PETTED_MS;
      break;
    default:
      break;
  }
  Serial.printf("Ekspresi: %s\n", EXPR_NAMES[e]);
}

void begin(uint32_t now) {
  setExpr(IDLE, now);
  nextGazeAt = now + 1000;
  nextBlinkAt = now + 1500;
}

// Nilai tutup karena kedipan (0..1..0)
float blinkAmount(uint32_t now) {
  if (!blinking) return 0;
  uint16_t len = (s.expr == SLEEPY) ? BLINK_MS * 2 : BLINK_MS;
  uint32_t dt = now - blinkStart;
  if (dt >= len) {
    if (doubleBlink) {
      doubleBlink = false;
      blinkStart = now;
    } else {
      blinking = false;
    }
    return 0;
  }
  return sinf(PI * dt / (float)len);
}

void update(uint32_t now) {
  // Ganti ekspresi: kembali ke IDLE, atau dari IDLE pilih ekspresi acak
  if (now >= nextExprAt) {
    if (s.expr != IDLE) {
      setExpr(IDLE, now);
    } else {
      int r = random(100);
      Expr e = r < 30 ? SLEEPY : r < 50 ? SURPRISED : r < 75 ? HAPPY : LOOK_AROUND;
      setExpr(e, now);
    }
    if (s.expr != SURPRISED) startBlink(now, false);
  }

  // Arah pandang
  if (now >= nextGazeAt) {
    if (s.expr == LOOK_AROUND) {
      // kiri -> kanan -> kiri -> tengah
      const float seq[] = { -1, 1, -1, 0 };
      s.tx = seq[lookStep % 4] * GAZE_X;
      s.ty = 0;
      lookStep++;
      nextGazeAt = now + 650;
    } else if (s.expr == IDLE) {
      if (random(100) < 30) {
        s.tx = 0;
        s.ty = 0;
      } else {
        s.tx = random(-100, 101) / 100.0f * GAZE_X;
        s.ty = random(-100, 101) / 100.0f * GAZE_Y;
      }
      nextGazeAt = now + random(800, 3500);
    } else {
      nextGazeAt = now + 500;
    }
  }

  // Kedipan acak (kadang dua kali)
  if (!blinking && now >= nextBlinkAt && s.expr != SURPRISED && s.expr != PETTED) {
    startBlink(now, random(100) < 25);
    nextBlinkAt = now + (s.expr == SLEEPY ? random(1500, 3000) : random(2000, 5000));
  }

  // Gerak halus (mengantuk lebih lambat)
  float k = (s.expr == SLEEPY) ? 0.08 : 0.3;
  s.x = lerpf(s.x, s.tx, k);
  s.y = lerpf(s.y, s.ty, k);
  s.close = lerpf(s.close, s.tClose, 0.12);
  s.scale = lerpf(s.scale, s.tScale, 0.25);
}

// Oval penuh dikurangi oval kelopak di sampingnya, digambar per baris.
// dir = +1: kelopak dari kiri (sabit ")"), dir = -1: dari kanan (sabit "(").
void fillEye(U8G2 &d, float cx, float cy, float rx, float ry, float off, int dir) {
  int y0 = max(0, (int)ceilf(cy - ry));
  int y1 = min(63, (int)floorf(cy + ry));

  for (int y = y0; y <= y1; y++) {
    float dy = (y - cy) / ry;
    float w = rx * sqrtf(max(0.0f, 1 - dy * dy));
    float xl = cx - w, xr = cx + w;

    // Kelopak sedikit lebih tinggi supaya ujung sabit runcing
    float ky = (y - cy) / (ry + 1.5f);
    if (ky * ky < 1) {
      float kw = rx * sqrtf(1 - ky * ky);
      if (dir > 0) xl = max(xl, cx - off + kw);
      else         xr = min(xr, cx + off - kw);
    }

    if (xr - xl < 0.6f) continue;  // buang titik tunggal di ujung oval
    int a = max(0, (int)lroundf(xl));
    int b = min(127, (int)lroundf(xr));
    if (b >= a) d.drawHLine(a, y, b - a + 1);
  }
}

// k = skala gambar (lihat EYE_L_SCALE / EYE_R_SCALE), berpusat di tengah layar
// offY = geser vertikal fisik (lihat EYE_L_OFFSET_Y / EYE_R_OFFSET_Y)
void drawEye(U8G2 &d, uint32_t now, float closeAmt, int dir, float k, float offY) {
  d.clearBuffer();
  d.setDrawColor(1);

  float t = constrain(closeAmt, 0.0f, 1.0f);
  t = t * t * (3 - 2 * t);  // smoothstep

  // Posisi pandang fisik (x kanan, y bawah)
  float px = s.x;
  float py = s.y;
  if (s.expr == HAPPY) py -= fabsf(sinf(now * 0.012f)) * 4;  // memantul
  if (s.expr == PETTED) py -= fabsf(sinf(now * 0.006f)) * 2;  // goyang pelan
  px *= k;
  py = py * k + offY;

  // Fisik -> koordinat buffer OLED 128x64
#if OLED_ROTATED_CW
  float ex = 64 + py;
  float ey = 32 - px;
#else
  float ex = 64 - py;
  float ey = 32 + px;
#endif

  // Oval sedikit memipih saat melirik ke samping (lebar fisik = ry buffer)
  float squash = 1 - 0.12f * fabsf(s.x) / GAZE_X;
  float rx = k * lerpf(OPEN_RX * s.scale, CLOSED_RX, t);
  float ry = k * lerpf(OPEN_RY * s.scale * squash, CLOSED_RY, t);
  float cx = ex + dir * k * CLOSED_SHIFT * t;

  // Kelopak mulai jauh di luar oval (terbuka), mendekat sampai tersisa sabit
  float off = (t < 0.01f) ? 1000 : lerpf(2 * rx + 2, k * CLOSED_THICK, t);
  fillEye(d, cx, ey, rx, ry, off, dir);

  d.sendBuffer();
}

void draw(uint32_t now) {
  float closeAmt = max(s.close, blinkAmount(now));
  if (eyeLOk) drawEye(eyeL, now, closeAmt, 1, EYE_L_SCALE, EYE_L_OFFSET_Y);
  if (eyeROk) drawEye(eyeR, now, closeAmt, OVAL_MIRROR_RIGHT ? -1 : 1, EYE_R_SCALE, EYE_R_OFFSET_Y);
}

}  // namespace oval

// ---------------------------------------------------------------------------
// Sensor sentuh di kepala (atas, bawah)
//
// Gesture:
//   TAP_TOP / TAP_BOTTOM  = hanya satu sensor ditekan lalu dilepas
//   STROKE_DOWN / UP      = dielus: sensor kedua disentuh dalam STROKE_WINDOW_MS
//                           setelah sensor pertama (atas->bawah = DOWN)
// Tap baru diputuskan STROKE_WINDOW_MS setelah dilepas, supaya awal elusan
// tidak salah terbaca sebagai tap.
// ---------------------------------------------------------------------------
#define TOUCH_USE_TTP223 1    // 1 = modul TTP223 (output digital HIGH), 0 = pin touch internal ESP32
#define TOUCH_TOP_PIN    32   // T9 (bisa dipakai kedua mode)
#define TOUCH_BOTTOM_PIN 33   // T8
#define TOUCH_DEBUG      1    // 1 = cetak setiap perubahan sensor ke Serial Monitor

namespace touch {

const uint16_t DEBOUNCE_MS = 30;
const uint16_t STROKE_WINDOW_MS = 600;
const float INTERNAL_RATIO = 0.7;  // pin internal: disentuh jika nilai < baseline * rasio

enum Gesture { NONE, TAP_TOP, TAP_BOTTOM, STROKE_DOWN, STROKE_UP };
const char *GESTURE_NAMES[] = { "NONE", "TAP_TOP", "TAP_BOTTOM", "STROKE_DOWN", "STROKE_UP" };

enum { TOP, BOTTOM, PAD_COUNT };

struct Pad {
  uint8_t pin;
  uint16_t baseline;
  bool raw;          // pembacaan mentah terakhir
  bool on;           // status setelah debounce
  uint32_t rawSince;
  uint32_t releaseAt;
} pads[PAD_COUNT] = { { TOUCH_TOP_PIN }, { TOUCH_BOTTOM_PIN } };

int first = -1;  // sensor yang memulai gesture, -1 = tidak ada
bool justPressed = false;  // true satu loop saat salah satu sensor baru disentuh

bool readRaw(Pad &p) {
#if TOUCH_USE_TTP223
  return digitalRead(p.pin) == HIGH;
#else
  return touchRead(p.pin) < p.baseline * INTERNAL_RATIO;
#endif
}

void begin() {
  for (auto &p : pads) {
#if TOUCH_USE_TTP223
    pinMode(p.pin, INPUT);
#else
    // Kalibrasi: jangan sentuh sensor saat ESP32 baru menyala
    uint32_t sum = 0;
    for (int i = 0; i < 16; i++) {
      sum += touchRead(p.pin);
      delay(5);
    }
    p.baseline = sum / 16;
    Serial.printf("Touch GPIO%d baseline: %u\n", p.pin, p.baseline);
#endif
  }
}

// Panggil terus di loop(); mengembalikan gesture yang baru selesai (atau NONE)
Gesture update(uint32_t now) {
  Gesture g = NONE;
  justPressed = false;

  for (int i = 0; i < PAD_COUNT; i++) {
    Pad &p = pads[i];
    bool r = readRaw(p);
    if (r != p.raw) {
      p.raw = r;
      p.rawSince = now;
#if TOUCH_DEBUG
      // Mentah = sebelum debounce; kalau sering berkedip tanpa disentuh, pin mengambang
      Serial.printf("[touch] %s GPIO%d mentah=%d", i == TOP ? "ATAS " : "BAWAH", p.pin, r);
#if !TOUCH_USE_TTP223
      Serial.printf(" nilai=%u baseline=%u", touchRead(p.pin), p.baseline);
#endif
      Serial.printf(" t=%lu\n", now);
#endif
    }
    if (p.raw == p.on || now - p.rawSince < DEBOUNCE_MS) continue;

    p.on = p.raw;
#if TOUCH_DEBUG
    Serial.printf("[touch] %s %s\n", i == TOP ? "ATAS " : "BAWAH", p.on ? "DITEKAN" : "DILEPAS");
#endif
    if (p.on) {
      justPressed = true;
      if (first < 0) {
        first = i;
      } else if (first != i) {
        // Sensor lain disentuh saat sensor pertama masih ditekan / baru dilepas
        Pad &f = pads[first];
        if (f.on || now - f.releaseAt <= STROKE_WINDOW_MS) {
          g = (first == TOP) ? STROKE_DOWN : STROKE_UP;
        }
        first = -1;
      }
    } else {
      p.releaseAt = now;
    }
  }

  // Tap: sensor pertama sudah dilepas dan tidak ada sensor lain menyusul
  if (first >= 0 && !pads[first].on && now - pads[first].releaseAt > STROKE_WINDOW_MS) {
    g = (first == TOP) ? TAP_TOP : TAP_BOTTOM;
    first = -1;
  }

  if (g != NONE) Serial.printf("Sentuh: %s\n", GESTURE_NAMES[g]);
  return g;
}

}  // namespace touch

// ---------------------------------------------------------------------------
// Servo tangan kucing
//
// Diam di posisi turun. Gerak berupa urutan langkah (posisi 0..100%, kecepatan,
// tahan), dijalankan tanpa delay supaya animasi mata tetap lancar.
// Servo pakai catu 5V sendiri, GND disatukan dengan ESP32.
// ---------------------------------------------------------------------------
#define PAW_PIN          25
#define PAW_DOWN_DEG     10   // sudut saat tangan turun (posisi diam)
#define PAW_UP_DEG       120  // sudut saat tangan terangkat penuh
#define PAW_RELEASE_IDLE 1    // 1 = matikan sinyal servo saat diam di bawah (tidak berdengung)
#define PAW_REVERSE      1    // 1 = arah putar servo dibalik (sudut jadi 180 - sudut)
#define PAW_CONTINUOUS   0    // 1 = tangan melambai terus-menerus tanpa henti (uji servo)
#define PAW_SWEEP_TEST   0    // 1 = uji: servo menyapu 0 -> 180 -> 0 derajat terus (gerakan lain diabaikan)
#define PAW_SWEEP_DEG_S  120  // kecepatan sapuan, derajat per detik
#define PAW_SWEEP_HOLD   300  // ms berhenti di ujung 0 / 180
#define PAW_DEBUG        1    // 1 = cetak awal/akhir gerakan dan sudut ke Serial Monitor

namespace paw {

const int PWM_CH = 0;
const int PWM_FREQ = 50;
const int PWM_RES = 16;
const uint16_t PULSE_MIN_US = 500;   // 0 derajat (SG90 / MG90S)
const uint16_t PULSE_MAX_US = 2400;  // 180 derajat
const uint16_t RELEASE_AFTER_MS = 500;

struct Step {
  uint8_t pos;     // 0 = turun, 100 = terangkat penuh
  uint16_t speed;  // persen per detik
  uint16_t holdMs; // tahan setelah sampai
};

// Melambai: angkat, goyang tiga kali, turun
const Step WAVE[] = {
  { 100, 250, 150 }, { 70, 300, 0 }, { 100, 300, 0 }, { 70, 300, 0 },
  { 100, 300, 0 }, { 70, 300, 0 }, { 100, 300, 200 }, { 0, 180, 0 },
};
// Angkat setengah, tahan sebentar, turun pelan
const Step RAISE[] = { { 60, 150, 900 }, { 0, 100, 0 } };
// Kedutan kecil
const Step TWITCH[] = { { 25, 300, 100 }, { 0, 300, 0 } };

#define PAW_SEQ(a) a, sizeof(a) / sizeof(a[0])

const Step *seq = nullptr;
uint8_t seqLen = 0;
uint8_t stepIdx = 0;
float pos = 0;
uint32_t lastUpdate = 0;
uint32_t reachedAt = 0;
uint32_t idleSince = 0;
uint32_t nextRandomAt = 0;
bool active = false;  // sinyal PWM sedang dikirim
bool continuous = PAW_CONTINUOUS;  // bisa diubah lewat Serial: 'C'

// Kirim sudut mentah 0..180 ke servo
void writeDeg(float deg) {
  uint32_t us = PULSE_MIN_US + (PULSE_MAX_US - PULSE_MIN_US) * deg / 180.0f;
  uint32_t duty = us * ((1UL << PWM_RES) - 1) / (1000000UL / PWM_FREQ);
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcWrite(PAW_PIN, duty);
#else
  ledcWrite(PWM_CH, duty);
#endif
  active = true;
}

void writePos() {
  float deg = PAW_DOWN_DEG + (PAW_UP_DEG - PAW_DOWN_DEG) * pos / 100.0f;
  if (PAW_REVERSE) deg = 180 - deg;
  writeDeg(deg);
}

void release() {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcWrite(PAW_PIN, 0);
#else
  ledcWrite(PWM_CH, 0);
#endif
  active = false;
}

bool busy() { return seq != nullptr; }

// force = potong gerakan yang sedang berjalan
void play(const Step *s, uint8_t len, bool force = false) {
  if (busy() && !force) return;
  seq = s;
  seqLen = len;
  stepIdx = 0;
  reachedAt = millis();
#if PAW_DEBUG
  Serial.printf("[paw] mulai gerak %u langkah, PWM pin %d\n", len, PAW_PIN);
#endif
}

void begin(uint32_t now) {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcAttach(PAW_PIN, PWM_FREQ, PWM_RES);
#else
  ledcSetup(PWM_CH, PWM_FREQ, PWM_RES);
  ledcAttachPin(PAW_PIN, PWM_CH);
#endif
  pos = 0;
  writePos();  // langsung ke posisi turun
  lastUpdate = now;
  idleSince = now;
  nextRandomAt = now + random(8000, 20000);
}

void update(uint32_t now) {
  float dt = (now - lastUpdate) / 1000.0f;
  lastUpdate = now;

#if PAW_SWEEP_TEST
  // Uji sapu penuh: 0 -> 180 (searah) lalu 180 -> 0 (berlawanan), terus-menerus
  static float sweepDeg = 0;
  static int sweepDir = 1;
  static uint32_t holdUntil = 0;
  if (now < holdUntil) return;
  sweepDeg += sweepDir * PAW_SWEEP_DEG_S * dt;
  if (sweepDeg >= 180 || sweepDeg <= 0) {
    sweepDeg = constrain(sweepDeg, 0.0f, 180.0f);
    sweepDir = -sweepDir;
    holdUntil = now + PAW_SWEEP_HOLD;
  }
  writeDeg(sweepDeg);

  // Debug: cetak sudut tiap 250 ms untuk memastikan perintah ke servo jalan
  static uint32_t nextLogAt = 0;
  if (now >= nextLogAt) {
    Serial.printf("[servo] %3.0f deg\n", sweepDeg);
    nextLogAt = now + 250;
  }
  return;
#endif

  // Mode terus-menerus: begitu satu lambaian selesai, langsung lambai lagi
  if (continuous && !busy()) play(PAW_SEQ(WAVE));

  // Gerak acak sesekali saat diam
  if (!busy() && now >= nextRandomAt) {
    int r = random(100);
    if (r < 45) {
      play(PAW_SEQ(TWITCH));
    } else if (r < 75) {
      play(PAW_SEQ(RAISE));
    } else {
      play(PAW_SEQ(WAVE));
#if EYE_STYLE == 1
      if (oval::s.expr == oval::IDLE) oval::setExpr(oval::HAPPY, now);
#endif
    }
    nextRandomAt = now + random(8000, 20000);
  }

  if (busy()) {
    const Step &st = seq[stepIdx];
    if (pos != st.pos) {
      float d = st.speed * dt;
      pos = (fabsf(st.pos - pos) <= d) ? st.pos : pos + (st.pos > pos ? d : -d);
      reachedAt = now;
      writePos();
    } else if (now - reachedAt >= st.holdMs) {
#if PAW_DEBUG
      float d = PAW_DOWN_DEG + (PAW_UP_DEG - PAW_DOWN_DEG) * pos / 100.0f;
      Serial.printf("[paw] langkah %u sampai, posisi %.0f%% = %.0f deg\n", stepIdx, pos, PAW_REVERSE ? 180 - d : d);
#endif
      if (++stepIdx >= seqLen) {
        seq = nullptr;
        idleSince = now;
      }
    }
  } else if (PAW_RELEASE_IDLE && active && now - idleSince > RELEASE_AFTER_MS) {
    release();
  }
}

}  // namespace paw

// ---------------------------------------------------------------------------
// Suara kucing dari flash (tanpa SD card). Hanya aktif di env face_audio
// (build flag -DFACE_AUDIO=1, aktif di platformio.ini).
//
// Amplifier HW-104 / PAM8403: input L <- GPIO 26, GND <- GND, VCC 5V.
// Data suara di include/sounds.h, dibuat dengan tools/wav_to_header.py.
// Timer hardware memanggil interrupt tiap sampel yang menulis langsung ke
// register DAC (DMA dac_continuous macet setelah beberapa waktu).
// ---------------------------------------------------------------------------
#ifndef FACE_AUDIO
#define FACE_AUDIO 0
#endif

#if FACE_AUDIO
#include <driver/dac_oneshot.h>
#include <driver/gptimer.h>
#include <soc/rtc_io_reg.h>
#include "sounds.h"

// Indeks suara di SOUNDS (include/sounds.h): 0 = m1, 1 = m2, 2 = m3
#define SND_PETTED        0
#define SND_TAP_TOP       2
#define SND_TAP_BOTTOM    1
#define SND_VOLUME        80     // persen (100 = puncak 90% setelah normalisasi)
#define SND_RANDOM_MIN_MS 20000  // suara acak sesekali
#define SND_RANDOM_MAX_MS 60000
#define SND_WAVE_AFTER    1      // 1 = tangan melambai setiap selesai mengeong

namespace sound {

const uint32_t TIMER_HZ = 40000000;

dac_oneshot_handle_t dac = nullptr;
gptimer_handle_t timer = nullptr;
uint32_t timerRate = 0;
uint32_t nextRandomAt = 0;

// Dibaca interrupt
const uint8_t *volatile data = nullptr;
volatile uint32_t len = 0;
volatile uint32_t pos = 0;
volatile bool playing = false;

static inline void IRAM_ATTR dacOut(uint8_t v) {
  SET_PERI_REG_BITS(RTC_IO_PAD_DAC2_REG, RTC_IO_PDAC2_DAC, v, RTC_IO_PDAC2_DAC_S);  // GPIO 26
}

// Satu sampel per panggilan timer
static bool IRAM_ATTR onSample(gptimer_handle_t, const gptimer_alarm_event_data_t *, void *) {
  if (!playing) return false;
  uint32_t p = pos;
  if (p >= len) {
    dacOut(128);  // diam di tengah, tidak "plop"
    playing = false;
    return false;
  }
  int v = 128 + ((int)data[p] - 128) * SND_VOLUME / 100;
  dacOut(v < 0 ? 0 : (v > 255 ? 255 : v));
  pos = p + 1;
  return false;
}

void begin(uint32_t now) {
  dac_oneshot_config_t dcfg = {};
  dcfg.chan_id = DAC_CHAN_1;  // GPIO 26; GPIO 25 tetap untuk servo
  gptimer_config_t tcfg = {};
  tcfg.clk_src = GPTIMER_CLK_SRC_DEFAULT;
  tcfg.direction = GPTIMER_COUNT_UP;
  tcfg.resolution_hz = TIMER_HZ;
  if (dac_oneshot_new_channel(&dcfg, &dac) != ESP_OK || gptimer_new_timer(&tcfg, &timer) != ESP_OK) {
    Serial.println("Suara: DAC / timer gagal");
    timer = nullptr;
    return;
  }
  dac_oneshot_output_voltage(dac, 128);

  gptimer_event_callbacks_t cbs = {};
  cbs.on_alarm = onSample;
  gptimer_register_event_callbacks(timer, &cbs, nullptr);
  gptimer_enable(timer);
  nextRandomAt = now + random(SND_RANDOM_MIN_MS, SND_RANDOM_MAX_MS);
  Serial.printf("Suara siap: %d suara di flash\n", SOUND_COUNT);
}

void setRate(uint32_t rate) {
  if (rate == timerRate) return;
  if (timerRate) gptimer_stop(timer);
  gptimer_alarm_config_t a = {};
  a.alarm_count = (TIMER_HZ + rate / 2) / rate;
  a.reload_count = 0;
  a.flags.auto_reload_on_alarm = true;
  gptimer_set_alarm_action(timer, &a);
  gptimer_set_raw_count(timer, 0);
  gptimer_start(timer);
  timerRate = rate;
}

// Putar suara ke-i (memotong suara yang sedang berjalan)
void play(int i) {
  if (!timer || i < 0 || i >= SOUND_COUNT) return;
  const Sound &s = SOUNDS[i];
  playing = false;
  setRate(s.rate);
  data = s.data;
  len = s.len;
  pos = 0;
  playing = true;
  Serial.printf("Suara: %s\n", s.name);
}

void stop() { playing = false; }

// Suara acak sesekali + lambai setelah suara selesai
void update(uint32_t now) {
  static bool wasPlaying = false;
  if (wasPlaying && !playing && SND_WAVE_AFTER) paw::play(PAW_SEQ(paw::WAVE));
  wasPlaying = playing;

  if (!timer || now < nextRandomAt) return;
  if (!playing) play(random(SOUND_COUNT));
  nextRandomAt = now + random(SND_RANDOM_MIN_MS, SND_RANDOM_MAX_MS);
}

}  // namespace sound
#endif

// Reaksi wajah terhadap sentuhan
void onTouch(touch::Gesture g, uint32_t now) {
#if FACE_AUDIO
  switch (g) {
    case touch::STROKE_DOWN:
    case touch::STROKE_UP:
      if (!sound::playing) sound::play(SND_PETTED);  // tidak diulang tiap elusan
      break;
    case touch::TAP_TOP:
      sound::play(SND_TAP_TOP);
      break;
    case touch::TAP_BOTTOM:
      sound::play(SND_TAP_BOTTOM);
      break;
    default:
      break;
  }
#endif

#if EYE_STYLE == 1
  switch (g) {
    case touch::STROKE_DOWN:
    case touch::STROKE_UP:
      // Dielus: mata menyipit senang, diperpanjang selama terus dielus
      if (oval::s.expr == oval::PETTED) oval::nextExprAt = now + oval::PETTED_MS;
      else oval::setExpr(oval::PETTED, now);
      break;
    case touch::TAP_TOP:
      // Kepala atas ditekan: kaget dan melirik ke atas
      oval::setExpr(oval::SURPRISED, now);
      oval::s.ty = -oval::GAZE_Y;
      break;
    case touch::TAP_BOTTOM:
      // Kepala bawah ditekan: melirik ke bawah sambil kedip dua kali
      oval::setExpr(oval::IDLE, now);
      oval::s.tx = 0;
      oval::s.ty = oval::GAZE_Y;
      oval::nextGazeAt = now + 1500;
      oval::startBlink(now, true);
      break;
    default:
      break;
  }
#else
  (void)g;
  (void)now;
#endif
}

// ---------------------------------------------------------------------------
// Mode gambar dari PC (tools/oled_pixel_editor.py)
//
// Frame: 0xAA 0x55 <target> <1024 byte buffer> <checksum>
//   target: 0 = kiri, 1 = kanan, 2 = keduanya
//   buffer: format page U8g2 (8 page x 128 kolom, bit0 = pixel paling atas)
//   checksum: jumlah semua byte buffer & 0xFF
// Byte 'E' di luar frame = kembali ke animasi mata.
// ---------------------------------------------------------------------------
const uint16_t FRAME_SIZE = 1024;
const uint16_t RX_TIMEOUT_MS = 500;

enum RxState { RX_IDLE, RX_HDR2, RX_TARGET, RX_DATA, RX_SUM };

RxState rxState = RX_IDLE;
uint8_t rxBuf[FRAME_SIZE];
uint16_t rxPos = 0;
uint8_t rxTarget = 0;
uint8_t rxSum = 0;
uint32_t rxLastByteAt = 0;
bool drawMode = false;

void showFrame(U8G2 &d) {
  memcpy(d.getBufferPtr(), rxBuf, FRAME_SIZE);
  d.sendBuffer();
}

void handleSerial() {
  if (rxState != RX_IDLE && millis() - rxLastByteAt > RX_TIMEOUT_MS) {
    rxState = RX_IDLE;
  }

  while (Serial.available()) {
    uint8_t b = Serial.read();
    rxLastByteAt = millis();

    switch (rxState) {
      case RX_IDLE:
        if (b == 0xAA) {
          rxState = RX_HDR2;
        } else if (b == 'E') {
          drawMode = false;
          Serial.println("EYES");
        }
#if EYE_STYLE == 1
        // '0'..'5' = paksa ekspresi mata oval (untuk uji coba lewat Serial Monitor)
        else if (b >= '0' && b < '0' + oval::EXPR_COUNT) {
          drawMode = false;
          oval::setExpr((oval::Expr)(b - '0'), millis());
        }
#endif
        // Uji tangan: 'W' = lambai, 'R' = angkat, 'T' = kedut
        else if (b == 'W') paw::play(PAW_SEQ(paw::WAVE), true);
        else if (b == 'R') paw::play(PAW_SEQ(paw::RAISE), true);
        else if (b == 'T') paw::play(PAW_SEQ(paw::TWITCH), true);
        else if (b == 'C') {
          paw::continuous = !paw::continuous;
          Serial.printf("Tangan terus-menerus %s\n", paw::continuous ? "NYALA" : "MATI");
        }
#if FACE_AUDIO
        // Uji suara: 'M' = suara acak, 'S' = berhenti
        else if (b == 'M') sound::play(random(SOUND_COUNT));
        else if (b == 'S') sound::stop();
#endif
        break;
      case RX_HDR2:
        rxState = (b == 0x55) ? RX_TARGET : RX_IDLE;
        break;
      case RX_TARGET:
        rxTarget = b;
        rxPos = 0;
        rxSum = 0;
        rxState = RX_DATA;
        break;
      case RX_DATA:
        rxBuf[rxPos++] = b;
        rxSum += b;
        if (rxPos >= FRAME_SIZE) rxState = RX_SUM;
        break;
      case RX_SUM:
        if (b == rxSum && rxTarget <= 2) {
          drawMode = true;
          if (rxTarget != 1 && eyeLOk) showFrame(eyeL);
          if (rxTarget != 0 && eyeROk) showFrame(eyeR);
          Serial.println("OK");
        } else {
          Serial.println("ERR");
        }
        rxState = RX_IDLE;
        break;
    }
  }
}

void setup() {
  // Buffer besar supaya frame 1KB tidak hilang saat sedang menggambar mata
  Serial.setRxBufferSize(2048);
  Serial.begin(115200);
  delay(500);

#if RUN_I2C_SCANNER
  Wire.begin(I2C_SDA, I2C_SCL);
  Serial.println("\nESP32 I2C Scanner");
#else
  randomSeed(esp_random());

  // Servo, sentuh, dan suara dulu: tetap jalan walaupun OLED bermasalah
  touch::begin();
  paw::begin(millis());
#if FACE_AUDIO
  sound::begin(millis());
#endif

  eyeL.setI2CAddress(0x3C * 2);
  eyeR.setI2CAddress(0x3D * 2);
  eyeL.setBusClock(400000);
  eyeR.setBusClock(400000);
  Wire.begin(I2C_SDA, I2C_SCL);
  Wire.setTimeOut(20);
  probeEyes();
  if (!eyeLOk) Serial.println("OLED kiri (0x3C) TIDAK menjawab, dilewati");
  if (!eyeROk) Serial.println("OLED kanan (0x3D) TIDAK menjawab, dilewati");

  setMood(NORMAL);
  uint32_t now = millis();
  nextGazeAt = now + 1000;
  nextMoodAt = now + 4000;
  nextBlinkAt = now + 1500;
#if EYE_STYLE == 1
  oval::begin(now);
  Serial.println("\nOval eyes started");
#else
  Serial.println("\nCat eyes started");
#endif
#endif
}

void loop() {
#if RUN_I2C_SCANNER
  scanI2C();
  delay(5000);
#else
  handleSerial();
  if (drawMode) return;

  uint32_t now = millis();

  // Cek OLED tiap 2 detik: yang hilang dilewati, yang muncul lagi dipakai lagi
  static uint32_t nextProbeAt = 0;
  if (now >= nextProbeAt) {
    if (eyeLOk && !i2cPresent(0x3C)) { eyeLOk = false; Serial.println("OLED kiri (0x3C) hilang"); }
    if (eyeROk && !i2cPresent(0x3D)) { eyeROk = false; Serial.println("OLED kanan (0x3D) hilang"); }
    probeEyes();
    nextProbeAt = now + 2000;
  }

  touch::Gesture g = touch::update(now);
  if (g != touch::NONE) onTouch(g, now);
  // Tangan langsung melambai begitu salah satu sensor disentuh (tidak diulang kalau masih bergerak)
  if (touch::justPressed) paw::play(PAW_SEQ(paw::WAVE));
  paw::update(now);
#if FACE_AUDIO
  sound::update(now);
#endif

#if EYE_STYLE == 1
  oval::update(now);
  oval::draw(now);
#else
  updateState(now);

  float lidAmount = max(st.lid, blinkAmount(now));
  if (eyeLOk) drawEye(eyeL, true, lidAmount);
  if (eyeROk) drawEye(eyeR, false, lidAmount);
#endif
#endif
}
