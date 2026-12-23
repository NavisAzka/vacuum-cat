#!/usr/bin/env python3
"""Editor pixel untuk 2 OLED 128x64 (mata kiri 0x3C, mata kanan 0x3D) di ESP32.

Gambar langsung di layar PC, hasilnya dikirim ke OLED lewat serial.
Butuh firmware ROBOT_KREATIF (src/main.cpp) yang sudah punya mode gambar.

Kontrol:
  Klik kiri  = gambar (putih)
  Klik kanan = hapus (hitam)
  Ctrl+Z     = undo kanvas yang terakhir diedit

Jalankan:
  python3 tools/oled_pixel_editor.py
"""

import time
import tkinter as tk
from tkinter import ttk, filedialog, messagebox

import serial
import serial.tools.list_ports

try:
    from PIL import Image
except ImportError:
    Image = None

W, H = 128, 64
SCALE = 5
BAUD = 115200
SEND_INTERVAL_MS = 100
UNDO_LIMIT = 50
BOOT_WAIT_S = 2.0  # ESP32 biasanya reset saat port dibuka, tunggu sampai selesai boot

COLOR_ON = "#7fdcff"
COLOR_OFF = "#000000"
COLOR_GRID = "#1a1a1a"

TOOLS = ["Pena", "Garis", "Kotak", "Kotak isi", "Elips", "Elips isi"]


def line_points(x0, y0, x1, y1):
    """Algoritma Bresenham."""
    pts = []
    dx, dy = abs(x1 - x0), -abs(y1 - y0)
    sx = 1 if x0 < x1 else -1
    sy = 1 if y0 < y1 else -1
    err = dx + dy
    while True:
        pts.append((x0, y0))
        if x0 == x1 and y0 == y1:
            break
        e2 = 2 * err
        if e2 >= dy:
            err += dy
            x0 += sx
        if e2 <= dx:
            err += dx
            y0 += sy
    return pts


def rect_points(x0, y0, x1, y1, filled):
    x0, x1 = sorted((x0, x1))
    y0, y1 = sorted((y0, y1))
    pts = []
    for y in range(y0, y1 + 1):
        for x in range(x0, x1 + 1):
            if filled or x in (x0, x1) or y in (y0, y1):
                pts.append((x, y))
    return pts


def ellipse_points(x0, y0, x1, y1, filled):
    x0, x1 = sorted((x0, x1))
    y0, y1 = sorted((y0, y1))
    cx, cy = (x0 + x1) / 2, (y0 + y1) / 2
    rx, ry = max((x1 - x0) / 2, 0.5), max((y1 - y0) / 2, 0.5)
    pts = []
    for y in range(y0, y1 + 1):
        for x in range(x0, x1 + 1):
            d = ((x - cx) / rx) ** 2 + ((y - cy) / ry) ** 2
            if filled:
                if d <= 1.0:
                    pts.append((x, y))
            else:
                # Tepi: di dalam elips tapi ada tetangga di luar
                if d <= 1.0 and any(
                    ((x + ox - cx) / rx) ** 2 + ((y + oy - cy) / ry) ** 2 > 1.0
                    for ox, oy in ((1, 0), (-1, 0), (0, 1), (0, -1))
                ):
                    pts.append((x, y))
    return pts


class OledCanvas:
    """Satu kanvas 128x64 yang mewakili satu OLED."""

    def __init__(self, app, parent, title, target_id):
        self.app = app
        self.target_id = target_id
        self.pixels = bytearray(W * H)
        self.undo_stack = []
        self.dirty = False
        self.drag_start = None
        self.last_pt = None
        self.draw_value = 1

        frame = ttk.LabelFrame(parent, text=title, padding=4)
        frame.pack(side=tk.LEFT, padx=6, pady=6)
        self.frame = frame

        self.canvas = tk.Canvas(
            frame, width=W * SCALE, height=H * SCALE,
            bg=COLOR_OFF, highlightthickness=0, cursor="crosshair",
        )
        self.canvas.pack()

        self.rects = []
        for y in range(H):
            for x in range(W):
                r = self.canvas.create_rectangle(
                    x * SCALE, y * SCALE, (x + 1) * SCALE, (y + 1) * SCALE,
                    fill=COLOR_OFF, outline=COLOR_GRID,
                )
                self.rects.append(r)
        self.preview_items = []

        btns = ttk.Frame(frame)
        btns.pack(fill=tk.X, pady=(4, 0))
        ttk.Button(btns, text="Bersihkan", command=self.clear).pack(side=tk.LEFT)
        ttk.Button(btns, text="Invert", command=self.invert).pack(side=tk.LEFT)
        ttk.Button(btns, text="Flip H", command=self.flip_h).pack(side=tk.LEFT)
        ttk.Button(btns, text="Buka gambar", command=self.load_image).pack(side=tk.LEFT)
        ttk.Button(btns, text="Simpan PNG", command=self.save_png).pack(side=tk.LEFT)

        c = self.canvas
        c.bind("<ButtonPress-1>", lambda e: self.on_press(e, 1))
        c.bind("<ButtonPress-3>", lambda e: self.on_press(e, 0))
        c.bind("<B1-Motion>", self.on_drag)
        c.bind("<B3-Motion>", self.on_drag)
        c.bind("<ButtonRelease-1>", self.on_release)
        c.bind("<ButtonRelease-3>", self.on_release)
        c.bind("<Motion>", self.on_motion)

    # ---- pixel ops -------------------------------------------------------
    def get(self, x, y):
        return self.pixels[y * W + x]

    def set(self, x, y, v):
        if 0 <= x < W and 0 <= y < H:
            i = y * W + x
            if self.pixels[i] != v:
                self.pixels[i] = v
                self.canvas.itemconfig(self.rects[i], fill=COLOR_ON if v else COLOR_OFF)
                self.dirty = True

    def plot_brush(self, x, y, v):
        size = self.app.brush.get()
        off = size // 2
        for by in range(size):
            for bx in range(size):
                self.set(x + bx - off, y + by - off, v)

    def set_all(self, data):
        for i, v in enumerate(data):
            if self.pixels[i] != v:
                self.pixels[i] = v
                self.canvas.itemconfig(self.rects[i], fill=COLOR_ON if v else COLOR_OFF)
        self.dirty = True

    def push_undo(self):
        self.undo_stack.append(bytes(self.pixels))
        if len(self.undo_stack) > UNDO_LIMIT:
            self.undo_stack.pop(0)
        self.app.last_canvas = self

    def undo(self):
        if self.undo_stack:
            self.set_all(self.undo_stack.pop())

    # ---- buttons ---------------------------------------------------------
    def clear(self):
        self.push_undo()
        self.set_all(bytes(W * H))

    def invert(self):
        self.push_undo()
        self.set_all(bytes(1 - v for v in self.pixels))

    def flip_h(self):
        self.push_undo()
        out = bytearray(W * H)
        for y in range(H):
            for x in range(W):
                out[y * W + x] = self.pixels[y * W + (W - 1 - x)]
        self.set_all(out)

    def load_image(self):
        if Image is None:
            messagebox.showerror("Pillow tidak ada", "Install dulu: pip install pillow")
            return
        path = filedialog.askopenfilename(
            filetypes=[("Gambar", "*.png *.jpg *.jpeg *.bmp *.gif"), ("Semua", "*.*")]
        )
        if not path:
            return
        img = Image.open(path).convert("L")
        img.thumbnail((W, H))
        canvas_img = Image.new("L", (W, H), 0)
        canvas_img.paste(img, ((W - img.width) // 2, (H - img.height) // 2))
        bw = canvas_img.point(lambda p: 255 if p >= 128 else 0)
        self.push_undo()
        self.set_all(bytes(1 if p else 0 for p in bw.getdata()))

    def save_png(self):
        if Image is None:
            messagebox.showerror("Pillow tidak ada", "Install dulu: pip install pillow")
            return
        path = filedialog.asksaveasfilename(defaultextension=".png",
                                            filetypes=[("PNG", "*.png")])
        if not path:
            return
        img = Image.new("1", (W, H))
        img.putdata([255 if v else 0 for v in self.pixels])
        img.save(path)

    # ---- mouse -----------------------------------------------------------
    def to_px(self, e):
        return (min(max(e.x // SCALE, 0), W - 1), min(max(e.y // SCALE, 0), H - 1))

    def on_motion(self, e):
        x, y = self.to_px(e)
        self.app.status_pos.set(f"{self.frame['text']}  x={x} y={y}")

    def on_press(self, e, value):
        self.push_undo()
        self.draw_value = value
        x, y = self.to_px(e)
        self.drag_start = (x, y)
        self.last_pt = (x, y)
        if self.app.tool.get() == "Pena":
            self.plot_brush(x, y, value)

    def on_drag(self, e):
        if self.drag_start is None:
            return
        self.on_motion(e)
        x, y = self.to_px(e)
        if self.app.tool.get() == "Pena":
            for px, py in line_points(*self.last_pt, x, y):
                self.plot_brush(px, py, self.draw_value)
            self.last_pt = (x, y)
        else:
            self.show_preview(self.shape_points(x, y))

    def on_release(self, e):
        if self.drag_start is None:
            return
        if self.app.tool.get() != "Pena":
            x, y = self.to_px(e)
            self.clear_preview()
            for px, py in self.shape_points(x, y):
                self.plot_brush(px, py, self.draw_value)
        self.drag_start = None

    def shape_points(self, x, y):
        x0, y0 = self.drag_start
        tool = self.app.tool.get()
        if tool == "Garis":
            return line_points(x0, y0, x, y)
        if tool in ("Kotak", "Kotak isi"):
            return rect_points(x0, y0, x, y, tool == "Kotak isi")
        return ellipse_points(x0, y0, x, y, tool == "Elips isi")

    def show_preview(self, pts):
        self.clear_preview()
        color = "#ffaa33" if self.draw_value else "#663300"
        for x, y in pts:
            self.preview_items.append(self.canvas.create_rectangle(
                x * SCALE, y * SCALE, (x + 1) * SCALE, (y + 1) * SCALE,
                fill=color, outline="",
            ))

    def clear_preview(self):
        for item in self.preview_items:
            self.canvas.delete(item)
        self.preview_items.clear()

    # ---- export ----------------------------------------------------------
    def to_u8g2_buffer(self):
        """Format page U8g2: 8 page x 128 kolom, bit0 = baris teratas page."""
        buf = bytearray(W * H // 8)
        for page in range(H // 8):
            for x in range(W):
                b = 0
                for bit in range(8):
                    if self.pixels[(page * 8 + bit) * W + x]:
                        b |= 1 << bit
                buf[page * W + x] = b
        return bytes(buf)

    def to_xbm(self):
        """Format XBM (baris per baris, LSB = pixel kiri) untuk drawXBMP()."""
        out = bytearray()
        for y in range(H):
            for xb in range(W // 8):
                b = 0
                for bit in range(8):
                    if self.pixels[y * W + xb * 8 + bit]:
                        b |= 1 << bit
                out.append(b)
        return bytes(out)


class App:
    def __init__(self, root):
        self.root = root
        root.title("OLED Pixel Editor - Mata Robot")
        self.ser = None
        self.ready_at = 0.0
        self.last_canvas = None

        self.tool = tk.StringVar(value="Pena")
        self.brush = tk.IntVar(value=1)
        self.live = tk.BooleanVar(value=True)
        self.port = tk.StringVar()
        self.status = tk.StringVar(value="Belum terhubung")
        self.status_pos = tk.StringVar()

        self.build_toolbar()

        canvases = ttk.Frame(root)
        canvases.pack()
        self.left = OledCanvas(self, canvases, "Mata kiri (0x3C, 0.96\")", 0)
        self.right = OledCanvas(self, canvases, "Mata kanan (0x3D, 1.3\")", 1)
        self.last_canvas = self.left

        self.build_bottom()

        root.bind("<Control-z>", lambda e: self.last_canvas.undo())
        root.protocol("WM_DELETE_WINDOW", self.on_close)

        self.refresh_ports()
        self.root.after(SEND_INTERVAL_MS, self.tick)

    # ---- UI --------------------------------------------------------------
    def build_toolbar(self):
        bar = ttk.Frame(self.root, padding=6)
        bar.pack(fill=tk.X)

        ttk.Label(bar, text="Port:").pack(side=tk.LEFT)
        self.port_box = ttk.Combobox(bar, textvariable=self.port, width=14)
        self.port_box.pack(side=tk.LEFT)
        ttk.Button(bar, text="⟳", width=3, command=self.refresh_ports).pack(side=tk.LEFT)
        self.connect_btn = ttk.Button(bar, text="Hubungkan", command=self.toggle_connect)
        self.connect_btn.pack(side=tk.LEFT, padx=(4, 16))

        ttk.Label(bar, text="Alat:").pack(side=tk.LEFT)
        ttk.Combobox(bar, textvariable=self.tool, values=TOOLS, width=10,
                     state="readonly").pack(side=tk.LEFT, padx=(0, 12))

        ttk.Label(bar, text="Ukuran kuas:").pack(side=tk.LEFT)
        ttk.Spinbox(bar, from_=1, to=8, textvariable=self.brush, width=3).pack(side=tk.LEFT)

    def build_bottom(self):
        bar = ttk.Frame(self.root, padding=6)
        bar.pack(fill=tk.X)

        ttk.Checkbutton(bar, text="Kirim langsung", variable=self.live).pack(side=tk.LEFT)
        ttk.Button(bar, text="Kirim sekarang", command=self.send_all).pack(side=tk.LEFT, padx=4)
        ttk.Button(bar, text="Kiri → Kanan", command=lambda: self.copy(self.left, self.right, False)).pack(side=tk.LEFT)
        ttk.Button(bar, text="Kiri → Kanan (cermin)", command=lambda: self.copy(self.left, self.right, True)).pack(side=tk.LEFT)
        ttk.Button(bar, text="Kanan → Kiri", command=lambda: self.copy(self.right, self.left, False)).pack(side=tk.LEFT)
        ttk.Button(bar, text="Export .h", command=self.export_header).pack(side=tk.LEFT, padx=(12, 0))
        ttk.Button(bar, text="Kembali ke animasi mata", command=self.resume_eyes).pack(side=tk.RIGHT)

        status = ttk.Frame(self.root, padding=(6, 0, 6, 6))
        status.pack(fill=tk.X)
        ttk.Label(status, textvariable=self.status).pack(side=tk.LEFT)
        ttk.Label(status, textvariable=self.status_pos).pack(side=tk.RIGHT)

    def copy(self, src, dst, mirror):
        dst.push_undo()
        if mirror:
            out = bytearray(W * H)
            for y in range(H):
                for x in range(W):
                    out[y * W + x] = src.pixels[y * W + (W - 1 - x)]
            dst.set_all(out)
        else:
            dst.set_all(src.pixels)

    # ---- serial ----------------------------------------------------------
    def refresh_ports(self):
        ports = [p.device for p in serial.tools.list_ports.comports()
                 if "USB" in p.device or "ACM" in p.device]
        self.port_box["values"] = ports
        if ports and not self.port.get():
            self.port.set(ports[0])

    def toggle_connect(self):
        if self.ser:
            self.ser.close()
            self.ser = None
            self.connect_btn.config(text="Hubungkan")
            self.status.set("Terputus")
            return
        try:
            s = serial.Serial()
            s.port = self.port.get()
            s.baudrate = BAUD
            s.timeout = 0
            # Jangan picu auto-reset ESP32 saat port dibuka
            s.dtr = False
            s.rts = False
            s.open()
        except serial.SerialException as e:
            messagebox.showerror("Gagal membuka port", str(e))
            return
        self.ser = s
        self.ready_at = time.monotonic() + BOOT_WAIT_S
        self.connect_btn.config(text="Putuskan")
        self.status.set(f"Terhubung ke {s.port}, menunggu ESP32 siap...")
        self.left.dirty = self.right.dirty = True

    def write(self, data):
        if not self.ser or time.monotonic() < self.ready_at:
            return False
        try:
            self.ser.write(data)
            return True
        except serial.SerialException as e:
            self.status.set(f"Error serial: {e}")
            self.ser = None
            self.connect_btn.config(text="Hubungkan")
            return False

    def send_canvas(self, c):
        buf = c.to_u8g2_buffer()
        frame = bytes([0xAA, 0x55, c.target_id]) + buf + bytes([sum(buf) & 0xFF])
        if self.write(frame):
            c.dirty = False

    def send_all(self):
        self.send_canvas(self.left)
        self.send_canvas(self.right)

    def resume_eyes(self):
        if self.write(b"E"):
            self.status.set("Kembali ke animasi mata (gambar berikutnya akan menimpa)")
            self.live.set(False)

    def tick(self):
        if self.ser:
            try:
                reply = self.ser.read(256)
                if b"ERR" in reply:
                    self.status.set("ESP32 menolak frame (checksum), mengirim ulang...")
                    self.left.dirty = self.right.dirty = True
            except serial.SerialException:
                pass
            if self.live.get():
                for c in (self.left, self.right):
                    if c.dirty:
                        self.send_canvas(c)
        self.root.after(SEND_INTERVAL_MS, self.tick)

    # ---- export ----------------------------------------------------------
    def export_header(self):
        path = filedialog.asksaveasfilename(defaultextension=".h", initialfile="eye_bitmaps.h",
                                            filetypes=[("C header", "*.h")])
        if not path:
            return
        lines = ["#pragma once", "#include <Arduino.h>", "",
                 "// Format XBM, pakai: u8g2.drawXBMP(0, 0, 128, 64, eye_left);", ""]
        for name, c in (("eye_left", self.left), ("eye_right", self.right)):
            data = c.to_xbm()
            lines.append(f"const uint8_t {name}[{len(data)}] PROGMEM = {{")
            for i in range(0, len(data), 16):
                chunk = ", ".join(f"0x{b:02X}" for b in data[i:i + 16])
                lines.append(f"  {chunk},")
            lines.append("};")
            lines.append("")
        with open(path, "w") as f:
            f.write("\n".join(lines))
        self.status.set(f"Disimpan ke {path}")

    def on_close(self):
        if self.ser:
            self.ser.close()
        self.root.destroy()


if __name__ == "__main__":
    root = tk.Tk()
    App(root)
    root.mainloop()
