# VACUMCAT — Robotika Kreatif

Firmware robot VACUMCAT untuk mata kuliah Robotika Kreatif. Robot ini memakai dua ESP32 yang masing-masing menjalankan satu program PlatformIO:

| Folder | Isi |
|---|---|
| [`kucing/`](kucing) | Wajah kucing: 2 OLED sebagai mata, sensor sentuh, servo kaki yang melambai, dan suara kucing |
| [`robot_avoidance/`](robot_avoidance) | Robot penghindar halangan: 2 motor DC dan 3 sensor ultrasonik |

## Build dan upload

Butuh [PlatformIO](https://platformio.org/) (CLI atau ekstensi VS Code). Masuk ke folder program yang mau di-upload:

```bash
cd kucing            # atau: cd robot_avoidance
pio run -t upload
pio device monitor   # Serial Monitor, 115200 baud
```

## kucing

Board: ESP32 DevKit. Library: U8g2 (diunduh otomatis oleh PlatformIO).

| Komponen | Pin |
|---|---|
| OLED kiri 0.96" SSD1306 (0x3C) dan OLED kanan 1.3" SH1106 (0x3D) | I2C SDA 21, SCL 22 |
| Sensor sentuh atas / bawah | GPIO 32 / GPIO 33 |
| Servo kaki MG90S | GPIO 25 |
| Amplifier PAM8403 (input L) | GPIO 26 (DAC) |

Suara kucing disimpan di flash sebagai `include/sounds.h`. Untuk mengganti suara, ubah file WAV jadi header dengan:

```bash
cd kucing
python3 tools/wav_to_header.py a.wav b.wav c.wav -n m1 m2 m3 -r 22050 -o include/sounds.h
```

`tools/oled_pixel_editor.py` adalah editor piksel untuk menggambar bentuk mata OLED.

## robot_avoidance

Board: ESP32 DevKit. Tanpa library tambahan.

| Komponen | Pin |
|---|---|
| Motor kiri (L298N ENA, IN1, IN2) | GPIO 14, 27, 26 |
| Motor kanan (L298N IN3, IN4, ENB) | GPIO 25, 33, 32 |
| TRIG ketiga HC-SR04 (diparalel) | GPIO 4 |
| ECHO kiri / tengah / kanan | GPIO 18 / 19 / 21 |

Pin ECHO HC-SR04 keluar 5 V, jadi pasang pembagi tegangan (misalnya 1k + 2k) sebelum masuk ke ESP32.

Robot berjalan maju. Kalau ada halangan, robot berhenti, mundur sedikit, lalu berputar menjauhi sisi yang lebih dekat ke halangan selama 1 detik, kemudian mengecek lagi. Kecepatan motor dan jarak ambang bisa diatur di bagian parameter `src/main.cpp`.
