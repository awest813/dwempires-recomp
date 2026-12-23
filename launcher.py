#!/usr/bin/env python3
"""Dynasty Warriors 5: Empires — Cross-Platform Recompilation Launcher (Windows / Linux / Web)."""

import datetime
import json
import os
import platform
import queue
import shutil
import struct
import subprocess
import sys
import threading
import time
import urllib.request
import webbrowser
from pathlib import Path
import tkinter as tk
from tkinter import filedialog, messagebox, ttk

ROOT = Path(__file__).resolve().parent
RECOMP_DIR = ROOT / "ps2-web-recomp-main"
GAME_NAME = "dw5e"
EXPECTED_BOOT = "SLUS_213.98"
GAME_DIR = RECOMP_DIR / "games" / GAME_NAME
CONFIG_PATH = ROOT / "launcher_config.json"

DEFAULT_ISO = ROOT / "Dynasty Warriors 5 - Empires (USA)" / "Dynasty Warriors 5 - Empires (USA).iso"
DEFAULT_ELF = GAME_DIR / "disc" / EXPECTED_BOOT
DEFAULT_MEMCARD = GAME_DIR / "dw5e.ps2"
DEFAULT_PATCHES = GAME_DIR / "patches.txt"

WIN_EXE = RECOMP_DIR / "build" / f"windows-{GAME_NAME}" / "ps2run.exe"
LINUX_BIN = RECOMP_DIR / "build" / f"native-{GAME_NAME}" / "ps2run"
WEB_BUILD = RECOMP_DIR / "build" / f"web-{GAME_NAME}"
SERVE_SCRIPT = RECOMP_DIR / "scripts" / "serve.py"

IS_WINDOWS = platform.system() == "Windows"
IS_LINUX = platform.system() == "Linux"

# Palette — Dark slate + Dynasty Warriors crimson & gold
BG = "#121318"
SURFACE = "#1b1d26"
SURFACE_ALT = "#232633"
BORDER = "#2f3344"
FG = "#eceef4"
MUTED = "#9aa0b4"
CRIMSON = "#b92b27"
CRIMSON_HOVER = "#d43833"
GOLD = "#d9a441"
GREEN = "#3fb950"
AMBER = "#d29922"
RED = "#f85149"

AUDIO_BUFFER_PRESETS = {
    "Low (40ms)": "40",
    "Balanced (80ms)": "80",
    "Safe (120ms)": "120",
}


def inspect_ps2_iso(path_str: str) -> dict:
    """Fast (<1ms) ISO 9660 + SYSTEM.CNF inspector for PS2 disc images."""
    p = Path(path_str) if path_str else Path("")
    if not path_str or not p.is_file():
        return {"ok": False, "match": False, "message": "No ISO selected or file not found"}
    try:
        size = p.stat().st_size
        if size < 17 * 2048:
            return {"ok": False, "match": False, "message": "File is too small to be a PS2 ISO"}
        with p.open("rb") as f:
            f.seek(16 * 2048)
            pvd = f.read(2048)
            if pvd[:6] != b"\x01CD001":
                return {"ok": False, "match": False, "message": "Not a valid ISO 9660 image (missing CD001)"}
            root_lba, root_size = struct.unpack_from("<I", pvd, 158)[0], struct.unpack_from("<I", pvd, 166)[0]
            f.seek(root_lba * 2048)
            root_data = f.read(min(root_size, 65536))
            off = 0
            boot_elf, vmode = "", ""
            while off < len(root_data):
                rec_len = root_data[off]
                if rec_len == 0:
                    off = (off // 2048 + 1) * 2048
                    continue
                rec = root_data[off : off + rec_len]
                off += rec_len
                nlen = rec[32]
                name = rec[33 : 33 + nlen].decode("ascii", "ignore").split(";")[0].upper()
                if name == "SYSTEM.CNF":
                    cnf_lba = struct.unpack_from("<I", rec, 2)[0]
                    cnf_size = min(struct.unpack_from("<I", rec, 10)[0], 4096)
                    f.seek(cnf_lba * 2048)
                    cnf = f.read(cnf_size).decode("ascii", "ignore")
                    for line in cnf.splitlines():
                        if "=" not in line:
                            continue
                        k, v = (x.strip() for x in line.split("=", 1))
                        if k.upper() == "BOOT2":
                            boot_elf = v.rsplit("\\", 1)[-1].split(";")[0].strip()
                        elif k.upper() == "VMODE":
                            vmode = v.strip()
                    break
        gib = size / (1024 ** 3)
        if not boot_elf:
            return {"ok": False, "match": False, "message": f"ISO 9660 valid ({gib:.2f} GiB), but SYSTEM.CNF not found"}
        is_match = boot_elf.upper() == EXPECTED_BOOT.upper()
        tag = f"{boot_elf}" + (f" ({vmode})" if vmode else "") + f" · {gib:.2f} GiB"
        if is_match:
            return {"ok": True, "match": True, "boot": boot_elf, "message": f"Verified DW5E ISO · {tag}"}
        return {"ok": True, "match": False, "boot": boot_elf, "message": f"Different PS2 ISO · {tag} (expected {EXPECTED_BOOT})"}
    except Exception as exc:
        return {"ok": False, "match": False, "message": f"Could not read ISO: {exc}"}


def find_dw5e_iso() -> str:
    """Scan workspace and common nearby folders for a valid DW5E ISO."""
    candidates: list[Path] = []
    if DEFAULT_ISO.is_file():
        candidates.append(DEFAULT_ISO)
    for base in (ROOT, ROOT.parent, GAME_DIR):
        if not base.is_dir():
            continue
        for p in base.glob("*.iso"):
            if p not in candidates:
                candidates.append(p)
        for p in base.glob("*/*.iso"):
            if p not in candidates:
                candidates.append(p)
    best_any = ""
    for c in candidates:
        info = inspect_ps2_iso(str(c))
        if info["match"]:
            return str(c)
        if info["ok"] and not best_any:
            best_any = str(c)
    return best_any


def count_vu1_programs() -> int:
    vu_dir = GAME_DIR / "vu1"
    if not vu_dir.is_dir():
        return 0
    return sum(1 for p in vu_dir.iterdir() if p.suffix.lower() == ".bin")


def count_entries() -> int:
    entries = GAME_DIR / "entries.txt"
    if not entries.is_file():
        return 0
    return len(entries.read_text(encoding="utf-8", errors="ignore").split())


def default_config() -> dict:
    return {
        "mode": "windows" if IS_WINDOWS else ("linux" if IS_LINUX else "web"),
        "iso": str(DEFAULT_ISO) if DEFAULT_ISO.is_file() else find_dw5e_iso(),
        "memcard": str(DEFAULT_MEMCARD),
        "patches": str(DEFAULT_PATCHES) if DEFAULT_PATCHES.is_file() else "",
        "scale": "2",
        "widescreen": True,
        "fullscreen": False,
        "edge_aa": False,
        "sdl_fallback": False,
        "single_thread": False,
        "volume": 100,
        "muted": False,
        "reverb": True,
        "audio_buffer": "Balanced (80ms)",
        "save_slot": "1",
        "web_port": "8620",
        "web_lan": False,
    }


def load_config() -> dict:
    defaults = default_config()
    if CONFIG_PATH.is_file():
        try:
            saved = json.loads(CONFIG_PATH.read_text(encoding="utf-8"))
            if isinstance(saved, dict):
                defaults.update(saved)
        except Exception:
            pass
    if not defaults.get("iso") or not Path(defaults["iso"]).is_file():
        found = find_dw5e_iso()
        if found:
            defaults["iso"] = found
    return defaults


def save_config(cfg: dict) -> None:
    try:
        CONFIG_PATH.write_text(json.dumps(cfg, indent=2), encoding="utf-8")
    except Exception:
        pass


class DW5ELauncher(tk.Tk):
    def __init__(self) -> None:
        super().__init__()
        self.title("Dynasty Warriors 5: Empires — Recomp Launcher")
        self.configure(bg=BG)
        self.geometry("860x760")
        self.minsize(800, 690)

        self.cfg = load_config()
        self.log_queue: queue.Queue[str] = queue.Queue()
        self.native_proc: subprocess.Popen | None = None
        self.web_proc: subprocess.Popen | None = None
        self.web_url: str | None = None
        self.iso_info: dict = {}

        self._setup_styles()
        self._build_ui()
        self._refresh_iso_status()
        self._refresh_status()
        self.after(100, self._drain_logs)
        self.protocol("WM_DELETE_WINDOW", self._on_close)

    def _setup_styles(self) -> None:
        style = ttk.Style(self)
        style.theme_use("clam")
        style.configure("TFrame", background=BG)
        style.configure("Card.TFrame", background=SURFACE, relief="flat")
        style.configure("TLabel", background=BG, foreground=FG, font=("Segoe UI", 10))
        style.configure("Card.TLabel", background=SURFACE, foreground=FG, font=("Segoe UI", 10))
        style.configure("Muted.TLabel", background=SURFACE, foreground=MUTED, font=("Segoe UI", 9))
        style.configure("Header.TLabel", background=BG, foreground=GOLD, font=("Segoe UI", 18, "bold"))
        style.configure("Sub.TLabel", background=BG, foreground=MUTED, font=("Segoe UI", 9))
        style.configure("Section.TLabel", background=SURFACE, foreground=GOLD, font=("Segoe UI", 10, "bold"))
        style.configure("TCheckbutton", background=SURFACE, foreground=FG, font=("Segoe UI", 10))
        style.map("TCheckbutton", background=[("active", SURFACE)])
        style.configure("TRadiobutton", background=SURFACE, foreground=FG, font=("Segoe UI", 10))
        style.map("TRadiobutton", background=[("active", SURFACE)])
        style.configure(
            "TEntry",
            fieldbackground=SURFACE_ALT,
            foreground=FG,
            insertcolor=FG,
            bordercolor=BORDER,
            lightcolor=BORDER,
            darkcolor=BORDER,
        )
        style.configure(
            "TCombobox",
            fieldbackground=SURFACE_ALT,
            background=SURFACE_ALT,
            foreground=FG,
            arrowcolor=GOLD,
        )
        style.configure("Horizontal.TScale", background=SURFACE, troughcolor=SURFACE_ALT)

    def _btn(self, parent, text, command, primary=False, width=None) -> tk.Button:
        bg = CRIMSON if primary else SURFACE_ALT
        hover = CRIMSON_HOVER if primary else BORDER
        fg = "#ffffff" if primary else FG
        font = ("Segoe UI", 11, "bold") if primary else ("Segoe UI", 9)
        b = tk.Button(
            parent,
            text=text,
            command=command,
            bg=bg,
            fg=fg,
            activebackground=hover,
            activeforeground="#ffffff",
            relief="flat",
            bd=0,
            padx=14 if primary else 9,
            pady=8 if primary else 4,
            font=font,
            cursor="hand2",
            width=width,
        )
        b.bind("<Enter>", lambda _e: b.configure(bg=hover) if b["state"] != "disabled" else None)
        b.bind("<Leave>", lambda _e: b.configure(bg=bg) if b["state"] != "disabled" else None)
        return b

    def _build_ui(self) -> None:
        outer = ttk.Frame(self, padding=16)
        outer.pack(fill="both", expand=True)

        # Header
        hdr = ttk.Frame(outer)
        hdr.pack(fill="x", pady=(0, 10))
        left_hdr = ttk.Frame(hdr)
        left_hdr.pack(side="left", fill="x", expand=True)
        ttk.Label(left_hdr, text="DYNASTY WARRIORS 5: EMPIRES", style="Header.TLabel").pack(anchor="w")
        ttk.Label(left_hdr, text="SLUS-21398  ·  Static Recompilation Launcher (Web / Windows / Linux)", style="Sub.TLabel").pack(anchor="w")

        self.status_badge = tk.Label(
            hdr,
            text="",
            bg=SURFACE_ALT,
            fg=GREEN,
            font=("Segoe UI", 9, "bold"),
            padx=10,
            pady=5,
        )
        self.status_badge.pack(side="right", anchor="n")

        # Launch Mode + Primary Action Card
        mode_card = ttk.Frame(outer, style="Card.TFrame", padding=12)
        mode_card.pack(fill="x", pady=(0, 10))
        ttk.Label(mode_card, text="LAUNCH TARGET", style="Section.TLabel").pack(anchor="w", pady=(0, 6))

        mode_row = ttk.Frame(mode_card, style="Card.TFrame")
        mode_row.pack(fill="x")

        self.mode_var = tk.StringVar(value=self.cfg["mode"])
        modes = [
            ("windows", f"Windows Native {'(Ready)' if WIN_EXE.is_file() else '(Not Built)'}"),
            ("web", f"Web Browser {'(Ready)' if (WEB_BUILD / 'ps2web.html').is_file() else '(Not Built)'}"),
            ("linux", f"Linux Native {'(Ready)' if LINUX_BIN.is_file() else '(Not Built)'}"),
        ]
        for val, label in modes:
            ttk.Radiobutton(
                mode_row,
                text=label,
                value=val,
                variable=self.mode_var,
                command=self._on_mode_change,
            ).pack(side="left", padx=(0, 18))

        action_row = ttk.Frame(mode_card, style="Card.TFrame")
        action_row.pack(fill="x", pady=(10, 0))
        self.play_btn = self._btn(action_row, "Launch Game", self._launch, primary=True)
        self.play_btn.pack(side="left")
        self.open_browser_btn = self._btn(action_row, "Open Browser", self._open_browser)
        self.open_browser_btn.pack(side="left", padx=(8, 0))
        self.open_browser_btn.configure(state="disabled")
        self.stop_btn = self._btn(action_row, "Stop Running", self._stop_active)
        self.stop_btn.pack(side="left", padx=(8, 0))
        self.stop_btn.configure(state="disabled")
        self._btn(action_row, "Reset Defaults", self._reset_defaults).pack(side="right")

        self.stats_lbl = ttk.Label(action_row, text="", style="Muted.TLabel")
        self.stats_lbl.pack(side="right", padx=(0, 12))

        # Settings Grid (2 columns)
        grid = ttk.Frame(outer)
        grid.pack(fill="x", pady=(0, 10))
        grid.columnconfigure(0, weight=1)
        grid.columnconfigure(1, weight=1)

        # Left Column: Graphics & Audio
        left_col = ttk.Frame(grid, style="Card.TFrame", padding=12)
        left_col.grid(row=0, column=0, sticky="nsew", padx=(0, 6))
        ttk.Label(left_col, text="GRAPHICS & PERFORMANCE", style="Section.TLabel").pack(anchor="w", pady=(0, 6))

        scale_row = ttk.Frame(left_col, style="Card.TFrame")
        scale_row.pack(fill="x", pady=3)
        ttk.Label(scale_row, text="Internal Resolution:", style="Card.TLabel").pack(side="left")
        self.scale_var = tk.StringVar(value=str(self.cfg["scale"]))
        ttk.Combobox(scale_row, textvariable=self.scale_var, values=["1", "2", "3"], state="readonly", width=5).pack(side="left", padx=8)
        ttk.Label(scale_row, text="(1x PS2 · 2x HD · 3x FHD)", style="Muted.TLabel").pack(side="left")

        self.widescreen_var = tk.BooleanVar(value=bool(self.cfg["widescreen"]))
        self.fullscreen_var = tk.BooleanVar(value=bool(self.cfg["fullscreen"]))
        self.edge_aa_var = tk.BooleanVar(value=bool(self.cfg["edge_aa"]))
        self.sdl_fallback_var = tk.BooleanVar(value=bool(self.cfg["sdl_fallback"]))
        self.single_thread_var = tk.BooleanVar(value=bool(self.cfg["single_thread"]))

        ttk.Checkbutton(left_col, text="16:9 Widescreen (--widescreen)", variable=self.widescreen_var).pack(anchor="w", pady=1)
        ttk.Checkbutton(left_col, text="Start Fullscreen (--fullscreen / F11)", variable=self.fullscreen_var).pack(anchor="w", pady=1)
        ttk.Checkbutton(left_col, text="Edge Antialiasing (WebGPU post-AA)", variable=self.edge_aa_var).pack(anchor="w", pady=1)
        ttk.Checkbutton(left_col, text="Force SDL2 Renderer (fallback)", variable=self.sdl_fallback_var).pack(anchor="w", pady=1)
        ttk.Checkbutton(left_col, text="Single-threaded mode (PS2_ONE_THREAD)", variable=self.single_thread_var).pack(anchor="w", pady=1)

        # Audio controls inside left column
        ttk.Label(left_col, text="AUDIO (SPU2 HARDWARE)", style="Section.TLabel").pack(anchor="w", pady=(10, 4))

        vol_row = ttk.Frame(left_col, style="Card.TFrame")
        vol_row.pack(fill="x", pady=2)
        ttk.Label(vol_row, text="Volume:", style="Card.TLabel").pack(side="left")
        self.volume_var = tk.IntVar(value=int(self.cfg.get("volume", 100)))
        self.muted_var = tk.BooleanVar(value=bool(self.cfg.get("muted", False)))
        self.vol_lbl = ttk.Label(vol_row, text="", style="Muted.TLabel", width=5)
        ttk.Scale(
            vol_row,
            from_=0,
            to=100,
            orient="horizontal",
            variable=self.volume_var,
            command=lambda _v: self._update_volume_label(),
        ).pack(side="left", fill="x", expand=True, padx=8)
        self.vol_lbl.pack(side="left")
        ttk.Checkbutton(vol_row, text="Mute", variable=self.muted_var, command=self._update_volume_label).pack(side="left", padx=(6, 0))
        self._update_volume_label()

        buf_row = ttk.Frame(left_col, style="Card.TFrame")
        buf_row.pack(fill="x", pady=2)
        ttk.Label(buf_row, text="Audio Buffer:", style="Card.TLabel").pack(side="left")
        self.audio_buf_var = tk.StringVar(value=self.cfg.get("audio_buffer", "Balanced (80ms)"))
        ttk.Combobox(
            buf_row,
            textvariable=self.audio_buf_var,
            values=list(AUDIO_BUFFER_PRESETS.keys()),
            state="readonly",
            width=16,
        ).pack(side="left", padx=8)
        self.reverb_var = tk.BooleanVar(value=bool(self.cfg.get("reverb", True)))
        ttk.Checkbutton(buf_row, text="SPU2 Reverb", variable=self.reverb_var).pack(side="left", padx=(6, 0))

        # Right Column: ISO Picker, Saves, & Web Server
        right_col = ttk.Frame(grid, style="Card.TFrame", padding=12)
        right_col.grid(row=0, column=1, sticky="nsew", padx=(6, 0))
        ttk.Label(right_col, text="DISC IMAGE (ISO PICKER)", style="Section.TLabel").pack(anchor="w", pady=(0, 6))

        self.iso_var = tk.StringVar(value=self.cfg["iso"])
        self.memcard_var = tk.StringVar(value=self.cfg["memcard"])
        self.patches_var = tk.StringVar(value=self.cfg["patches"])
        self.port_var = tk.StringVar(value=str(self.cfg["web_port"]))
        self.lan_var = tk.BooleanVar(value=bool(self.cfg["web_lan"]))

        self._file_row(right_col, "Disc ISO:", self.iso_var, self._browse_iso, extra=("Scan", self._scan_iso))
        self.iso_var.trace_add("write", lambda *_: self._refresh_iso_status())

        self.iso_status_lbl = tk.Label(
            right_col,
            text="",
            bg=SURFACE_ALT,
            fg=MUTED,
            font=("Segoe UI", 9),
            anchor="w",
            padx=8,
            pady=4,
        )
        self.iso_status_lbl.pack(fill="x", pady=(4, 8))

        ttk.Label(right_col, text="SAVES & PATCHES", style="Section.TLabel").pack(anchor="w", pady=(2, 4))
        self._file_row(right_col, "Memcard:", self.memcard_var, self._browse_memcard, extra=("Backup", self._backup_memcard))
        self._file_row(right_col, "Patches:", self.patches_var, self._browse_patches)

        save_row = ttk.Frame(right_col, style="Card.TFrame")
        save_row.pack(fill="x", pady=(4, 8))
        ttk.Label(save_row, text="Slot:", style="Card.TLabel").pack(side="left")
        self.save_slot_var = tk.StringVar(value=str(self.cfg.get("save_slot", "1")))
        slot_box = ttk.Combobox(save_row, textvariable=self.save_slot_var, values=["1", "2", "3", "4"], state="readonly", width=3)
        slot_box.pack(side="left", padx=(4, 8))
        slot_box.bind("<<ComboboxSelected>>", lambda _e: self._refresh_status())
        self.quickstate_lbl = ttk.Label(save_row, text="", style="Muted.TLabel")
        self.quickstate_lbl.pack(side="left")
        self._btn(save_row, "Saves Folder", self._open_saves_folder).pack(side="right")

        ttk.Label(right_col, text="WEB SERVER", style="Section.TLabel").pack(anchor="w", pady=(2, 4))
        web_row = ttk.Frame(right_col, style="Card.TFrame")
        web_row.pack(fill="x", pady=2)
        ttk.Label(web_row, text="Port:", style="Card.TLabel").pack(side="left")
        ttk.Entry(web_row, textvariable=self.port_var, width=7).pack(side="left", padx=(6, 12))
        ttk.Checkbutton(web_row, text="Allow LAN / Co-op (0.0.0.0)", variable=self.lan_var).pack(side="left")

        # Controls hint bar
        ctrl = ttk.Frame(outer, style="Card.TFrame", padding=(12, 7))
        ctrl.pack(fill="x", pady=(0, 10))
        ttk.Label(
            ctrl,
            text="Controls:  Arrows = D-Pad · I/J/K/L = Move · U/O or Num4/6/8/2 = Camera · Z/X/A/S = X/O/Sq/Tri · Q/W/1/2 = L1/R1/L2/R2 · F5/F9/F6 = Save/Load/Slot · F11 = Fullscreen",
            style="Muted.TLabel",
        ).pack(anchor="w")

        # Log output
        log_card = ttk.Frame(outer, style="Card.TFrame", padding=10)
        log_card.pack(fill="both", expand=True)
        log_hdr = ttk.Frame(log_card, style="Card.TFrame")
        log_hdr.pack(fill="x", pady=(0, 6))
        ttk.Label(log_hdr, text="CONSOLE OUTPUT", style="Section.TLabel").pack(side="left")
        self._btn(log_hdr, "Clear Log", self._clear_log).pack(side="right")

        self.log_text = tk.Text(
            log_card,
            bg="#0d0e12",
            fg="#d0d6e4",
            insertbackground=FG,
            relief="flat",
            font=("Consolas", 9),
            wrap="word",
            height=9,
            state="disabled",
        )
        scroll = ttk.Scrollbar(log_card, command=self.log_text.yview)
        self.log_text.configure(yscrollcommand=scroll.set)
        scroll.pack(side="right", fill="y")
        self.log_text.pack(fill="both", expand=True)

        self._on_mode_change()
        self._log("Launcher ready. Select a target and click Launch Game.")

    def _file_row(self, parent, label, var, browse_cmd, extra=None) -> None:
        row = ttk.Frame(parent, style="Card.TFrame")
        row.pack(fill="x", pady=2)
        ttk.Label(row, text=label, style="Card.TLabel", width=9).pack(side="left")
        ttk.Entry(row, textvariable=var).pack(side="left", fill="x", expand=True, padx=(0, 4))
        self._btn(row, "...", browse_cmd, width=3).pack(side="left")
        if extra:
            self._btn(row, extra[0], extra[1]).pack(side="left", padx=(4, 0))

    def _update_volume_label(self) -> None:
        if self.muted_var.get():
            self.vol_lbl.configure(text="MUTE")
        else:
            self.vol_lbl.configure(text=f"{int(self.volume_var.get())}%")

    def _refresh_iso_status(self) -> None:
        info = inspect_ps2_iso(self.iso_var.get().strip())
        self.iso_info = info
        if info["match"]:
            self.iso_status_lbl.configure(text=f"✓ {info['message']}", fg=GREEN)
        elif info["ok"]:
            self.iso_status_lbl.configure(text=f"⚠ {info['message']}", fg=AMBER)
        else:
            self.iso_status_lbl.configure(text=f"✕ {info['message']}", fg=RED)

    def _refresh_status(self) -> None:
        vu = count_vu1_programs()
        entries = count_entries()
        self.stats_lbl.configure(text=f"AOT VU1: {vu}  ·  Entries: {entries}")
        ready = sum([WIN_EXE.is_file(), (WEB_BUILD / "ps2web.html").is_file(), LINUX_BIN.is_file()])
        self.status_badge.configure(text=f"{ready}/3 Builds Ready", fg=GREEN if ready == 3 else AMBER)

        mc = Path(self.memcard_var.get().strip() or str(DEFAULT_MEMCARD))
        slot = self.save_slot_var.get()
        qs = mc.with_suffix(f".slot{slot}.state")
        if qs.is_file():
            ts = datetime.datetime.fromtimestamp(qs.stat().st_mtime).strftime("%Y-%m-%d %H:%M")
            self.quickstate_lbl.configure(text=f"Saved ({ts})")
        else:
            self.quickstate_lbl.configure(text="Empty (F5 to save)")

    def _on_mode_change(self) -> None:
        mode = self.mode_var.get()
        if mode == "web":
            self.play_btn.configure(text="Start Web Server & Play")
        elif mode == "windows":
            self.play_btn.configure(text="Launch Windows Native")
        else:
            self.play_btn.configure(text="Launch Linux Native")

    def _persist(self) -> None:
        save_config({
            "mode": self.mode_var.get(),
            "iso": self.iso_var.get().strip(),
            "memcard": self.memcard_var.get().strip(),
            "patches": self.patches_var.get().strip(),
            "scale": self.scale_var.get(),
            "widescreen": self.widescreen_var.get(),
            "fullscreen": self.fullscreen_var.get(),
            "edge_aa": self.edge_aa_var.get(),
            "sdl_fallback": self.sdl_fallback_var.get(),
            "single_thread": self.single_thread_var.get(),
            "volume": int(self.volume_var.get()),
            "muted": self.muted_var.get(),
            "reverb": self.reverb_var.get(),
            "audio_buffer": self.audio_buf_var.get(),
            "save_slot": self.save_slot_var.get(),
            "web_port": self.port_var.get().strip() or "8620",
            "web_lan": self.lan_var.get(),
        })

    def _reset_defaults(self) -> None:
        d = default_config()
        self.mode_var.set(d["mode"])
        self.iso_var.set(d["iso"])
        self.memcard_var.set(d["memcard"])
        self.patches_var.set(d["patches"])
        self.scale_var.set(d["scale"])
        self.widescreen_var.set(d["widescreen"])
        self.fullscreen_var.set(d["fullscreen"])
        self.edge_aa_var.set(d["edge_aa"])
        self.sdl_fallback_var.set(d["sdl_fallback"])
        self.single_thread_var.set(d["single_thread"])
        self.volume_var.set(d["volume"])
        self.muted_var.set(d["muted"])
        self.reverb_var.set(d["reverb"])
        self.audio_buf_var.set(d["audio_buffer"])
        self.save_slot_var.set(d["save_slot"])
        self.port_var.set(d["web_port"])
        self.lan_var.set(d["web_lan"])
        self._update_volume_label()
        self._on_mode_change()
        self._refresh_iso_status()
        self._refresh_status()
        self._persist()
        self._log("[launcher] Settings reset to defaults.")

    def _browse_iso(self) -> None:
        cur = Path(self.iso_var.get().strip())
        init_dir = str(cur.parent) if cur.parent.is_dir() else str(ROOT)
        p = filedialog.askopenfilename(
            title="Select Dynasty Warriors 5: Empires ISO",
            initialdir=init_dir,
            filetypes=[("PS2 Disc Image", "*.iso"), ("All Files", "*.*")],
        )
        if p:
            self.iso_var.set(p)
            self._persist()
            self._log(f"[iso] Selected: {p} ({self.iso_info.get('message', '')})")

    def _scan_iso(self) -> None:
        found = find_dw5e_iso()
        if found:
            self.iso_var.set(found)
            self._persist()
            self._log(f"[iso] Auto-detected: {found} ({self.iso_info.get('message', '')})")
        else:
            messagebox.showinfo("Scan ISO", f"No PS2 .iso files found in:\n{ROOT}")

    def _browse_memcard(self) -> None:
        cur = Path(self.memcard_var.get().strip() or str(DEFAULT_MEMCARD))
        init_dir = str(cur.parent) if cur.parent.is_dir() else str(GAME_DIR)
        p = filedialog.asksaveasfilename(
            title="Select Memory Card File",
            initialdir=init_dir,
            defaultextension=".ps2",
            filetypes=[("PS2 Memory Card", "*.ps2"), ("All Files", "*.*")],
        )
        if p:
            self.memcard_var.set(p)
            self._refresh_status()
            self._persist()

    def _browse_patches(self) -> None:
        p = filedialog.askopenfilename(
            title="Select Patches File",
            initialdir=str(GAME_DIR),
            filetypes=[("Patch Files", "*.txt *.pnach"), ("All Files", "*.*")],
        )
        if p:
            self.patches_var.set(p)
            self._persist()

    def _backup_memcard(self) -> None:
        src = Path(self.memcard_var.get().strip())
        if not src.is_file():
            messagebox.showinfo("Backup Save", f"No memory card file exists yet at:\n{src}")
            return
        backup_dir = GAME_DIR / "backups"
        backup_dir.mkdir(parents=True, exist_ok=True)
        stamp = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
        dst = backup_dir / f"{src.stem}_{stamp}{src.suffix}"
        shutil.copy2(src, dst)
        self._log(f"[save] Backed up memory card to {dst}")

    def _open_saves_folder(self) -> None:
        folder = Path(self.memcard_var.get().strip() or str(DEFAULT_MEMCARD)).parent
        folder.mkdir(parents=True, exist_ok=True)
        if IS_WINDOWS:
            os.startfile(str(folder))
        else:
            subprocess.Popen(["xdg-open", str(folder)])

    def _log(self, text: str) -> None:
        self.log_queue.put(text)

    def _clear_log(self) -> None:
        self.log_text.configure(state="normal")
        self.log_text.delete("1.0", "end")
        self.log_text.configure(state="disabled")

    def _drain_logs(self) -> None:
        try:
            while True:
                line = self.log_queue.get_nowait()
                self.log_text.configure(state="normal")
                self.log_text.insert("end", line.rstrip("\r\n") + "\n")
                self.log_text.see("end")
                self.log_text.configure(state="disabled")
        except queue.Empty:
            pass
        self._check_processes()
        self.after(100, self._drain_logs)

    def _check_processes(self) -> None:
        if self.native_proc is not None and self.native_proc.poll() is not None:
            rc = self.native_proc.returncode
            self._log(f"[native] Process exited with code {rc}")
            self.native_proc = None
            self._refresh_status()
        if self.web_proc is not None and self.web_proc.poll() is not None:
            rc = self.web_proc.returncode
            self._log(f"[web] Server exited with code {rc}")
            self.web_proc = None
            self.web_url = None
            self.open_browser_btn.configure(state="disabled")
            self._refresh_status()
        active = self.native_proc is not None or self.web_proc is not None
        self.stop_btn.configure(state="normal" if active else "disabled")

    def _stream_pipe(self, proc: subprocess.Popen, prefix: str) -> None:
        assert proc.stdout is not None
        for line in proc.stdout:
            self._log(f"{prefix}{line.rstrip()}")

    def _launch(self) -> None:
        self._persist()
        iso = Path(self.iso_var.get().strip())
        if not self.iso_info.get("ok"):
            messagebox.showerror("Invalid ISO", f"Cannot launch:\n{self.iso_info.get('message', 'ISO not found')}")
            return
        if not self.iso_info.get("match"):
            if not messagebox.askyesno("ISO Mismatch", f"{self.iso_info.get('message')}\n\nLaunch anyway?"):
                return

        mode = self.mode_var.get()
        if mode == "web":
            self._launch_web(iso)
        elif mode == "windows":
            self._launch_native(WIN_EXE, iso)
        else:
            self._launch_native(LINUX_BIN, iso, is_linux=True)

    def _launch_native(self, exe: Path, iso: Path, is_linux: bool = False) -> None:
        if self.native_proc is not None:
            messagebox.showinfo("Already Running", "A native game session is already running.")
            return
        if not exe.is_file():
            messagebox.showerror("Missing Build", f"Executable not found:\n{exe}")
            return
        if not DEFAULT_ELF.is_file():
            messagebox.showerror("Missing ELF", f"Game ELF not found:\n{DEFAULT_ELF}")
            return
        if is_linux and IS_WINDOWS:
            messagebox.showinfo(
                "Linux Build on Windows",
                "You are currently on Windows. Use 'Windows Native' or 'Web Browser', or run ./play-dw5e.sh on Linux.",
            )
            return

        cmd = [
            str(exe),
            str(DEFAULT_ELF),
            "--disc",
            str(iso),
            "--game",
            str(GAME_DIR),
            "--window",
        ]
        memcard = self.memcard_var.get().strip()
        if memcard:
            Path(memcard).parent.mkdir(parents=True, exist_ok=True)
            cmd += ["--memcard", memcard]
        if self.widescreen_var.get():
            cmd.append("--widescreen")
        if self.fullscreen_var.get():
            cmd.append("--fullscreen")
        patches = self.patches_var.get().strip()
        if patches and Path(patches).is_file():
            cmd += ["--patches", patches]

        env = os.environ.copy()
        env["PS2_SCALE"] = self.scale_var.get()
        env["PS2_TITLE"] = "Dynasty Warriors 5: Empires"
        env["PS2_VOLUME"] = "0" if self.muted_var.get() else str(int(self.volume_var.get()))
        env["PS2_AUDIO_BUFFER_MS"] = AUDIO_BUFFER_PRESETS.get(self.audio_buf_var.get(), "80")
        env["PS2_SAVE_SLOT"] = self.save_slot_var.get()
        if self.reverb_var.get():
            env.pop("PS2_SPU2_NO_REVERB", None)
        else:
            env["PS2_SPU2_NO_REVERB"] = "1"
        if self.edge_aa_var.get():
            env["PS2_EDGE_AA"] = "1"
        else:
            env.pop("PS2_EDGE_AA", None)
        if self.sdl_fallback_var.get():
            env["PS2_SDL_RENDERER"] = "1"
        else:
            env.pop("PS2_SDL_RENDERER", None)
        if self.single_thread_var.get():
            env["PS2_ONE_THREAD"] = "1"
        else:
            env.pop("PS2_ONE_THREAD", None)

        self._log(
            f"[native] Launching: scale={env['PS2_SCALE']}x  wide={self.widescreen_var.get()}  "
            f"vol={env['PS2_VOLUME']}%  buf={env['PS2_AUDIO_BUFFER_MS']}ms  reverb={self.reverb_var.get()}"
        )
        creationflags = subprocess.CREATE_NO_WINDOW if IS_WINDOWS else 0
        self.native_proc = subprocess.Popen(
            cmd,
            cwd=str(RECOMP_DIR),
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            bufsize=1,
            creationflags=creationflags,
        )
        threading.Thread(target=self._stream_pipe, args=(self.native_proc, ""), daemon=True).start()
        self.stop_btn.configure(state="normal")

    def _launch_web(self, iso: Path) -> None:
        if self.web_proc is not None:
            self._open_browser()
            return
        if not (WEB_BUILD / "ps2web.html").is_file():
            messagebox.showerror("Missing Web Build", f"Web build not found:\n{WEB_BUILD / 'ps2web.html'}")
            return
        try:
            port = int(self.port_var.get().strip() or "8620")
        except ValueError:
            messagebox.showerror("Invalid Port", "Web server port must be a number.")
            return

        host = "0.0.0.0" if self.lan_var.get() else "127.0.0.1"
        cmd = [
            sys.executable,
            str(SERVE_SCRIPT),
            str(WEB_BUILD),
            str(iso),
            str(port),
            "--host",
            host,
            "--game",
            str(GAME_DIR),
        ]
        self._log(f"[web] Starting server on {host}:{port} ...")
        creationflags = subprocess.CREATE_NO_WINDOW if IS_WINDOWS else 0
        self.web_proc = subprocess.Popen(
            cmd,
            cwd=str(RECOMP_DIR),
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            bufsize=1,
            creationflags=creationflags,
        )
        scale = self.scale_var.get()
        aspect = "16:9" if self.widescreen_var.get() else "4:3"
        self.web_url = f"http://127.0.0.1:{port}/?PS2_SCALE={scale}&aspect={aspect}"
        self.open_browser_btn.configure(state="normal")
        self.stop_btn.configure(state="normal")
        threading.Thread(target=self._stream_pipe, args=(self.web_proc, "[web] "), daemon=True).start()
        threading.Thread(target=self._wait_and_open_browser, args=(self.web_url,), daemon=True).start()

    def _wait_and_open_browser(self, url: str) -> None:
        for _ in range(30):
            if self.web_proc is None or self.web_proc.poll() is not None:
                return
            try:
                with urllib.request.urlopen(url, timeout=0.5) as resp:
                    if resp.status == 200:
                        self._log(f"[web] Ready at {url} — opening browser...")
                        webbrowser.open(url)
                        return
            except Exception:
                time.sleep(0.15)
        webbrowser.open(url)

    def _open_browser(self) -> None:
        if self.web_url:
            webbrowser.open(self.web_url)

    def _stop_active(self) -> None:
        if self.native_proc is not None:
            self._log("[native] Stopping game process...")
            self.native_proc.terminate()
        if self.web_proc is not None:
            self._log("[web] Stopping web server...")
            self.web_proc.terminate()

    def _on_close(self) -> None:
        self._persist()
        self._stop_active()
        self.destroy()


if __name__ == "__main__":
    app = DW5ELauncher()
    app.mainloop()
