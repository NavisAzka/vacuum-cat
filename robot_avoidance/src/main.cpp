// Robot penghindar halangan: 2 motor differential (driver L298N / sejenis)
// + 3 sensor ultrasonik HC-SR04 (kiri, tengah, kanan).
//
// Robot maju terus. Saat ada halangan, robot berhenti, mundur sedikit,
// lalu berputar MENJAUHI sisi yang jaraknya lebih kecil (sisi yang lebih
// dekat ke halangan) selama 1 detik. Setelah itu cek lagi: aman -> maju,
// masih terhalang -> putar lagi 1 detik.
//
// Build: cd robot_avoidance && pio run -t upload

#include <Arduino.h>

// ---------------------------------------------------------------------------
// Pin motor (L298N)
// ---------------------------------------------------------------------------
#define M_LEFT_EN   14   // ENA (PWM)
#define M_LEFT_IN1  27
#define M_LEFT_IN2  26
#define M_RIGHT_IN1 25   // IN3
#define M_RIGHT_IN2 33   // IN4
#define M_RIGHT_EN  32   // ENB (PWM)

// ---------------------------------------------------------------------------
// Pin ultrasonik. TRIG ketiga sensor diparalel ke satu pin, ECHO masing-masing
// ke pin sendiri dan diukur serentak dengan interrupt.
// ECHO HC-SR04 keluar 5V -> pakai pembagi tegangan (mis. 1k + 2k) ke pin ESP32.
// GPIO 21 juga SDA I2C: jangan dipakai bersamaan dengan OLED di board yang sama.
// ---------------------------------------------------------------------------
#define US_TRIG         4    // paralel ke TRIG kiri, tengah, kanan
#define US_LEFT_ECHO    18
#define US_CENTER_ECHO  19
#define US_RIGHT_ECHO   21

// ---------------------------------------------------------------------------
// Parameter (sesuaikan saat uji coba)
// ---------------------------------------------------------------------------
const int SPEED_FWD  = 150;  // 0..255
const int SPEED_TURN = 120;
const int SPEED_BACK = 150;

const int DIST_FRONT_STOP = 5;  // cm, halangan di depan
const int DIST_SIDE_STOP  = 5;  // cm, halangan di samping
const int DIST_MAX        = 300; // cm, dipakai saat tidak ada pantulan

const uint32_t ECHO_TIMEOUT_US = 25000; // ~4 m
const uint32_t US_CYCLE_MS     = 60;    // jeda minimal antar trigger (saran datasheet)

const uint16_t BACK_MS      = 250;
const uint16_t TURN_MS      = 1000;  // lama sekali putar sebelum cek ulang depan

// Ubah jika motor berputar terbalik
const bool INVERT_LEFT  = false;
const bool INVERT_RIGHT = false;

// PWM
const int PWM_FREQ = 1000;
const int PWM_RES  = 8;
const int PWM_CH_LEFT  = 0;
const int PWM_CH_RIGHT = 1;

// ---------------------------------------------------------------------------
// Motor
// ---------------------------------------------------------------------------
void pwmInit() {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcAttach(M_LEFT_EN, PWM_FREQ, PWM_RES);
  ledcAttach(M_RIGHT_EN, PWM_FREQ, PWM_RES);
#else
  ledcSetup(PWM_CH_LEFT, PWM_FREQ, PWM_RES);
  ledcSetup(PWM_CH_RIGHT, PWM_FREQ, PWM_RES);
  ledcAttachPin(M_LEFT_EN, PWM_CH_LEFT);
  ledcAttachPin(M_RIGHT_EN, PWM_CH_RIGHT);
#endif
}

void pwmWrite(int pin, int ch, int duty) {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  (void)ch;
  ledcWrite(pin, duty);
#else
  (void)pin;
  ledcWrite(ch, duty);
#endif
}

// speed: -255 (mundur) .. 255 (maju)
void setMotor(int in1, int in2, int en, int ch, int speed, bool invert) {
  if (invert) speed = -speed;
  speed = constrain(speed, -255, 255);

  if (speed > 0) {
    digitalWrite(in1, HIGH);
    digitalWrite(in2, LOW);
  } else if (speed < 0) {
    digitalWrite(in1, LOW);
    digitalWrite(in2, HIGH);
  } else {
    digitalWrite(in1, LOW);
    digitalWrite(in2, LOW);
  }
  pwmWrite(en, ch, abs(speed));
}

void drive(int left, int right) {
  setMotor(M_LEFT_IN1, M_LEFT_IN2, M_LEFT_EN, PWM_CH_LEFT, left, INVERT_LEFT);
  setMotor(M_RIGHT_IN1, M_RIGHT_IN2, M_RIGHT_EN, PWM_CH_RIGHT, right, INVERT_RIGHT);
}

void forward()   { drive(SPEED_FWD, SPEED_FWD); }
void backward()  { drive(-SPEED_BACK, -SPEED_BACK); }
void turnLeft()  { drive(-SPEED_TURN, SPEED_TURN); }   // putar di tempat
void turnRight() { drive(SPEED_TURN, -SPEED_TURN); }
void stopMotor() { drive(0, 0); }

// ---------------------------------------------------------------------------
// Ultrasonik
// ---------------------------------------------------------------------------
enum { US_L, US_C, US_R, US_COUNT };

const uint8_t ECHO_PINS[US_COUNT] = { US_LEFT_ECHO, US_CENTER_ECHO, US_RIGHT_ECHO };

volatile uint32_t echoRise[US_COUNT];
volatile uint32_t echoWidth[US_COUNT];
volatile bool     echoDone[US_COUNT];
uint32_t lastTriggerMs = 0;

// Dipanggil tiap pin ECHO berubah: naik = mulai hitung, turun = selesai
void IRAM_ATTR echoIsr(void *arg) {
  uint8_t i = (uint8_t)(uintptr_t)arg;
  uint32_t now = micros();
  if (digitalRead(ECHO_PINS[i])) {
    echoRise[i] = now;
  } else if (echoRise[i] != 0 && !echoDone[i]) {
    echoWidth[i] = now - echoRise[i];
    echoDone[i] = true;
  }
}

int widthToCm(uint32_t us) {
  int cm = us * 0.0343 / 2;
  return min(cm, DIST_MAX);
}

struct Distances {
  int left, center, right;
};

// Satu trigger untuk ketiga sensor, ketiga ECHO diukur serentak
Distances readAll() {
  // Beri waktu gema trigger sebelumnya hilang
  uint32_t since = millis() - lastTriggerMs;
  if (since < US_CYCLE_MS) delay(US_CYCLE_MS - since);

  for (int i = 0; i < US_COUNT; i++) {
    echoRise[i] = 0;
    echoWidth[i] = 0;
    echoDone[i] = false;
  }

  digitalWrite(US_TRIG, LOW);
  delayMicroseconds(2);
  digitalWrite(US_TRIG, HIGH);
  delayMicroseconds(10);
  digitalWrite(US_TRIG, LOW);
  lastTriggerMs = millis();

  // Tunggu semua ECHO selesai atau timeout
  uint32_t start = micros();
  while (micros() - start < ECHO_TIMEOUT_US + 1000) {
    if (echoDone[US_L] && echoDone[US_C] && echoDone[US_R]) break;
    delayMicroseconds(100);
  }

  int cm[US_COUNT];
  for (int i = 0; i < US_COUNT; i++) {
    // Tidak ada pantulan / terlalu jauh = jarak maksimum
    bool ok = echoDone[i] && echoWidth[i] <= ECHO_TIMEOUT_US;
    cm[i] = ok ? widthToCm(echoWidth[i]) : DIST_MAX;
  }

  return { cm[US_L], cm[US_C], cm[US_R] };
}

void printDist(const Distances &d) {
  Serial.printf("L:%3d  C:%3d  R:%3d cm\n", d.left, d.center, d.right);
}

bool blocked(const Distances &d) {
  return d.center < DIST_FRONT_STOP ||
         d.left < DIST_SIDE_STOP ||
         d.right < DIST_SIDE_STOP;
}

// ---------------------------------------------------------------------------
// Menghindar
// ---------------------------------------------------------------------------
void avoid(const Distances &d) {
  stopMotor();
  delay(100);

  // Kalau halangan di depan, mundur sedikit dulu supaya ada ruang berputar
  if (d.center < DIST_FRONT_STOP) {
    backward();
    delay(BACK_MS);
    stopMotor();
    delay(50);
  }

  // Sisi dengan jarak lebih kecil = sisi halangan -> belok ke arah sebaliknya
  bool goRight = d.left < d.right;
  Serial.println(goRight ? "Halangan kiri -> belok KANAN" : "Halangan kanan -> belok KIRI");

  // Putar TURN_MS, berhenti, cek lagi. Masih terhalang -> putar lagi ke arah yang sama
  Distances now;
  do {
    if (goRight) turnRight(); else turnLeft();
    delay(TURN_MS);
    stopMotor();
    delay(100);

    now = readAll();
    printDist(now);
  } while (blocked(now));

  Serial.println("Depan aman -> maju");
}

// ---------------------------------------------------------------------------
void setup() {
  Serial.begin(115200);

  pinMode(M_LEFT_IN1, OUTPUT);
  pinMode(M_LEFT_IN2, OUTPUT);
  pinMode(M_RIGHT_IN1, OUTPUT);
  pinMode(M_RIGHT_IN2, OUTPUT);
  pwmInit();
  stopMotor();

  pinMode(US_TRIG, OUTPUT);
  digitalWrite(US_TRIG, LOW);
  for (int i = 0; i < US_COUNT; i++) {
    pinMode(ECHO_PINS[i], INPUT);
    attachInterruptArg(digitalPinToInterrupt(ECHO_PINS[i]), echoIsr,
                       (void *)(uintptr_t)i, CHANGE);
  }

  Serial.println("Robot penghindar halangan siap");
  delay(2000);  // waktu untuk menaruh robot di lantai
}

void loop() {
  Distances d = readAll();
  printDist(d);

  if (blocked(d)) {
    avoid(d);
  } else {
    forward();
  }

  delay(20);
}
