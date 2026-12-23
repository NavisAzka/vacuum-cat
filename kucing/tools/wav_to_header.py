#!/usr/bin/env python3
"""Ubah file suara (WAV / MP3 / format lain yang dibaca ffmpeg) jadi header C
untuk diputar langsung dari flash ESP32 lewat DAC 8 bit, tanpa SD card.

Tiap file dikonversi ke mono, sample rate RATE, lalu:
  - DC offset dibuang
  - level dinormalkan sampai puncak PEAK (supaya tidak perlu dikuatkan di ESP32)
  - dibulatkan ke 8 bit unsigned (128 = diam)

Contoh:
  python3 tools/wav_to_header.py ~/Downloads/m1.wav ~/Downloads/m2.mp3 \\
      -o include/sounds.h

Ukuran hasil = RATE byte per detik (16 kHz -> 16 KB/detik).
"""

import argparse
import array
import os
import re
import subprocess
import sys


def decode(path, rate):
    """Decode file apa saja ke PCM 16 bit mono lewat ffmpeg."""
    cmd = ["ffmpeg", "-v", "error", "-i", path, "-ac", "1", "-ar", str(rate),
           "-f", "s16le", "-acodec", "pcm_s16le", "-"]
    raw = subprocess.run(cmd, check=True, capture_output=True).stdout
    samples = array.array("h")
    samples.frombytes(raw)
    if sys.byteorder != "little":
        samples.byteswap()
    return samples


def to_u8(samples, peak):
    if not samples:
        return bytes(), 0, 1.0
    dc = sum(samples) / len(samples)
    centered = [s - dc for s in samples]
    src_peak = max(abs(s) for s in centered) or 1
    gain = peak * 32767 / src_peak
    out = bytes(max(0, min(255, round(128 + s * gain / 256))) for s in centered)
    return out, src_peak, gain


def c_name(path):
    base = os.path.splitext(os.path.basename(path))[0]
    return "SND_" + re.sub(r"\W", "_", base).upper()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("files", nargs="+")
    ap.add_argument("-o", "--output", required=True, help="file header .h yang dibuat")
    ap.add_argument("-r", "--rate", type=int, default=16000, help="sample rate (default 16000)")
    ap.add_argument("-p", "--peak", type=float, default=0.9, help="puncak setelah normalisasi, 0..1 (default 0.9)")
    ap.add_argument("-n", "--names", nargs="+", help="nama suara, urut sesuai file (default: nama file)")
    args = ap.parse_args()

    lines = [
        "// Dibuat otomatis oleh tools/wav_to_header.py, jangan diedit manual.",
        f"// Suara mono 8 bit unsigned (128 = diam), {args.rate} Hz.",
        "#pragma once",
        "#include <stdint.h>",
        "",
        "struct Sound {",
        "  const char *name;",
        "  const uint8_t *data;",
        "  uint32_t len;",
        "  uint32_t rate;",
        "};",
        "",
    ]
    entries = []
    total = 0
    if args.names and len(args.names) != len(args.files):
        ap.error("jumlah --names harus sama dengan jumlah file")
    labels = args.names or [os.path.splitext(os.path.basename(p))[0] for p in args.files]

    for path, label in zip(args.files, labels):
        samples = decode(path, args.rate)
        data, src_peak, gain = to_u8(samples, args.peak)
        name = c_name(label)
        total += len(data)
        print(f"{label} <- {os.path.basename(path)}: {len(data) / args.rate:.2f} s, {len(data)} B, "
              f"puncak asli {src_peak / 32768 * 100:.0f}%, dikuatkan {gain:.2f}x")

        lines.append(f"// {label} <- {os.path.basename(path)}: {len(data) / args.rate:.2f} detik")
        lines.append(f"const uint8_t {name}[{len(data)}] = {{")
        for i in range(0, len(data), 24):
            lines.append("  " + ", ".join(str(b) for b in data[i:i + 24]) + ",")
        lines.append("};")
        lines.append("")
        entries.append(f'  {{ "{label}", {name}, {len(data)}, {args.rate} }},')

    lines.append("const Sound SOUNDS[] = {")
    lines.extend(entries)
    lines.append("};")
    lines.append("const int SOUND_COUNT = sizeof(SOUNDS) / sizeof(SOUNDS[0]);")
    lines.append("")

    os.makedirs(os.path.dirname(os.path.abspath(args.output)), exist_ok=True)
    with open(args.output, "w") as f:
        f.write("\n".join(lines))
    print(f"Total {total} B ({total / 1024:.0f} KB) -> {args.output}")


if __name__ == "__main__":
    main()
