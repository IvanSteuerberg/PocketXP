#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Zero-terminal cross-platform tkinter desktop GUI for PocketXP `pxp-pack`.

Requires only Python 3 standard library (`tkinter` + `ttk`) and a compiled
`pxp-pack` / `pxp-pack.exe` binary.
"""

from __future__ import annotations

from pathlib import Path
import queue
import sys
import threading
import tkinter as tk
from tkinter import filedialog, messagebox, scrolledtext, ttk

# Ensure local sibling import works regardless of working directory.
_THIS_DIR = Path(__file__).resolve().parent
if str(_THIS_DIR) not in sys.path:
    sys.path.insert(0, str(_THIS_DIR))

from packer_controller import (  # noqa: E402
    PRESETS,
    PackRequest,
    PackSummary,
    copy_pxp_to_3ds_sd,
    detect_3ds_sd_roots,
    find_pxp_pack_binary,
    format_bytes,
    get_preset,
    run_pack,
    suggest_output_path,
)


class PxpPackGuiApp:
    """Tkinter GUI wrapping `packer_controller` without blocking the UI thread."""

    def __init__(self, root: tk.Tk, initial_input: str | None = None) -> None:
        self.root = root
        self.root.title("PocketXP Packer (pxp-pack)")
        self.root.minsize(720, 560)

        self._event_queue: queue.Queue[tuple[str, object]] = queue.Queue()
        self._cancel_event: threading.Event | None = None
        self._worker: threading.Thread | None = None

        self.var_input = tk.StringVar()
        self.var_output = tk.StringVar()
        self.var_soundfont = tk.StringVar()
        self.var_binary = tk.StringVar()
        self.var_preset = tk.StringVar(value=PRESETS[0].id)
        self.var_preset_desc = tk.StringVar(value=PRESETS[0].description)
        self.var_verify = tk.BooleanVar(value=True)
        self.var_summary = tk.StringVar(
            value="Select a game folder or .rgssad archive, pick a preset, and click Pack to .pxp."
        )

        detected = find_pxp_pack_binary()
        if detected is not None:
            self.var_binary.set(str(detected))

        self._build_ui()

        if initial_input:
            self._set_input_path(Path(initial_input))

        self.root.after(50, self._drain_events)

    def _build_ui(self) -> None:
        pad = {"padx": 8, "pady": 4}
        main = ttk.Frame(self.root, padding=10)
        main.pack(fill=tk.BOTH, expand=True)

        # Header
        header = ttk.Frame(main)
        header.pack(fill=tk.X, pady=(0, 8))
        ttk.Label(
            header,
            text="PocketXP — Nintendo 3DS Asset Packer",
            font=("TkDefaultFont", 13, "bold"),
        ).pack(anchor=tk.W)
        ttk.Label(
            header,
            text="Convert any RGSS1 project folder or .rgssad archive into a compact, hardware-ready .pxp bundle.",
        ).pack(anchor=tk.W)

        # Input / Output frame
        io_frame = ttk.LabelFrame(main, text="1. Project & Output", padding=8)
        io_frame.pack(fill=tk.X, pady=(0, 8))
        io_frame.columnconfigure(1, weight=1)

        ttk.Label(io_frame, text="Game Input:").grid(row=0, column=0, sticky=tk.W, **pad)
        ttk.Entry(io_frame, textvariable=self.var_input).grid(row=0, column=1, sticky=tk.EW, **pad)
        input_btns = ttk.Frame(io_frame)
        input_btns.grid(row=0, column=2, sticky=tk.E, **pad)
        ttk.Button(input_btns, text="Folder...", command=self._pick_input_folder).pack(side=tk.LEFT, padx=(0, 4))
        ttk.Button(input_btns, text=".rgssad...", command=self._pick_input_archive).pack(side=tk.LEFT)

        ttk.Label(io_frame, text="Output .pxp:").grid(row=1, column=0, sticky=tk.W, **pad)
        ttk.Entry(io_frame, textvariable=self.var_output).grid(row=1, column=1, sticky=tk.EW, **pad)
        ttk.Button(io_frame, text="Save As...", command=self._pick_output_file).grid(
            row=1, column=2, sticky=tk.E, **pad
        )

        ttk.Label(io_frame, text="SoundFont (.sf2):").grid(row=2, column=0, sticky=tk.W, **pad)
        ttk.Entry(io_frame, textvariable=self.var_soundfont).grid(row=2, column=1, sticky=tk.EW, **pad)
        sf_btns = ttk.Frame(io_frame)
        sf_btns.grid(row=2, column=2, sticky=tk.E, **pad)
        ttk.Button(sf_btns, text="Optional...", command=self._pick_soundfont).pack(side=tk.LEFT, padx=(0, 4))
        ttk.Button(sf_btns, text="Clear", command=lambda: self.var_soundfont.set("")).pack(side=tk.LEFT)

        ttk.Label(io_frame, text="pxp-pack Tool:").grid(row=3, column=0, sticky=tk.W, **pad)
        ttk.Entry(io_frame, textvariable=self.var_binary).grid(row=3, column=1, sticky=tk.EW, **pad)
        ttk.Button(io_frame, text="Locate...", command=self._pick_binary).grid(
            row=3, column=2, sticky=tk.E, **pad
        )

        # Presets frame
        preset_frame = ttk.LabelFrame(main, text="2. Target Preset", padding=8)
        preset_frame.pack(fill=tk.X, pady=(0, 8))

        for preset in PRESETS:
            ttk.Radiobutton(
                preset_frame,
                text=preset.label,
                value=preset.id,
                variable=self.var_preset,
                command=self._on_preset_changed,
            ).pack(anchor=tk.W, padx=4, pady=2)

        ttk.Label(
            preset_frame,
            textvariable=self.var_preset_desc,
            wraplength=660,
            foreground="#444444",
        ).pack(anchor=tk.W, padx=22, pady=(2, 6))

        ttk.Checkbutton(
            preset_frame,
            text="Verify archive integrity after packing (--verify)",
            variable=self.var_verify,
        ).pack(anchor=tk.W, padx=4)

        # Action bar
        actions = ttk.Frame(main)
        actions.pack(fill=tk.X, pady=(0, 6))

        self.btn_pack = ttk.Button(actions, text="Pack to .pxp", command=self._start_pack)
        self.btn_pack.pack(side=tk.LEFT, padx=(0, 6))

        self.btn_cancel = ttk.Button(actions, text="Cancel", command=self._cancel_pack, state=tk.DISABLED)
        self.btn_cancel.pack(side=tk.LEFT, padx=(0, 6))

        self.btn_copy_sd = ttk.Button(
            actions,
            text="Copy to 3DS SD Card",
            command=self._start_copy_to_sd,
            state=tk.DISABLED,
        )
        self.btn_copy_sd.pack(side=tk.RIGHT)

        # Progress + summary
        self.progress = ttk.Progressbar(main, mode="indeterminate")
        self.progress.pack(fill=tk.X, pady=(0, 4))

        ttk.Label(main, textvariable=self.var_summary, font=("TkDefaultFont", 10, "bold")).pack(
            anchor=tk.W, pady=(0, 4)
        )

        # Log stream
        log_frame = ttk.LabelFrame(main, text="3. Live Output Log", padding=6)
        log_frame.pack(fill=tk.BOTH, expand=True)
        self.log_widget = scrolledtext.ScrolledText(log_frame, height=12, state=tk.DISABLED, wrap=tk.WORD)
        self.log_widget.pack(fill=tk.BOTH, expand=True)

    def _on_preset_changed(self) -> None:
        preset = get_preset(self.var_preset.get())
        self.var_preset_desc.set(preset.description)

    def _set_input_path(self, path: Path) -> None:
        self.var_input.set(str(path))
        if not self.var_output.get().strip():
            self.var_output.set(str(suggest_output_path(path)))

    def _pick_input_folder(self) -> None:
        chosen = filedialog.askdirectory(title="Select RGSS1 Game Folder")
        if chosen:
            self._set_input_path(Path(chosen))

    def _pick_input_archive(self) -> None:
        chosen = filedialog.askopenfilename(
            title="Select RGSS Archive",
            filetypes=[("RGSS Archives", "*.rgssad *.rgss2a *.rgss3a"), ("All Files", "*.*")],
        )
        if chosen:
            self._set_input_path(Path(chosen))

    def _pick_output_file(self) -> None:
        chosen = filedialog.asksaveasfilename(
            title="Save Packed .pxp Archive",
            defaultextension=".pxp",
            filetypes=[("PocketXP Archive", "*.pxp"), ("All Files", "*.*")],
        )
        if chosen:
            self.var_output.set(chosen)

    def _pick_soundfont(self) -> None:
        chosen = filedialog.askopenfilename(
            title="Select Optional MIDI SoundFont (.sf2)",
            filetypes=[("SoundFont 2", "*.sf2"), ("All Files", "*.*")],
        )
        if chosen:
            self.var_soundfont.set(chosen)

    def _pick_binary(self) -> None:
        chosen = filedialog.askopenfilename(
            title="Locate pxp-pack Executable",
            filetypes=[("Executable", "pxp-pack pxp-pack.exe *"), ("All Files", "*.*")],
        )
        if chosen:
            self.var_binary.set(chosen)

    def _append_log(self, text: str) -> None:
        self.log_widget.configure(state=tk.NORMAL)
        self.log_widget.insert(tk.END, text + "\n")
        self.log_widget.see(tk.END)
        self.log_widget.configure(state=tk.DISABLED)

    def _clear_log(self) -> None:
        self.log_widget.configure(state=tk.NORMAL)
        self.log_widget.delete("1.0", tk.END)
        self.log_widget.configure(state=tk.DISABLED)

    def _set_busy(self, busy: bool, determinate: bool = False) -> None:
        if busy:
            self.btn_pack.configure(state=tk.DISABLED)
            self.btn_copy_sd.configure(state=tk.DISABLED)
            self.btn_cancel.configure(state=tk.NORMAL if not determinate else tk.DISABLED)
            if determinate:
                self.progress.stop()
                self.progress.configure(mode="determinate", maximum=100, value=0)
            else:
                self.progress.configure(mode="indeterminate")
                self.progress.start(15)
        else:
            self.progress.stop()
            self.progress.configure(mode="determinate", value=0)
            self.btn_pack.configure(state=tk.NORMAL)
            self.btn_cancel.configure(state=tk.DISABLED)
            out_exists = bool(self.var_output.get().strip()) and Path(self.var_output.get().strip()).is_file()
            self.btn_copy_sd.configure(state=tk.NORMAL if out_exists else tk.DISABLED)

    def _start_pack(self) -> None:
        if self._worker is not None and self._worker.is_alive():
            return
        in_str = self.var_input.get().strip()
        out_str = self.var_output.get().strip()
        if not in_str:
            messagebox.showwarning("Missing Input", "Please select a game folder or .rgssad archive first.")
            return
        if not out_str:
            out_str = str(suggest_output_path(in_str))
            self.var_output.set(out_str)

        bin_str = self.var_binary.get().strip()
        sf_str = self.var_soundfont.get().strip()
        request = PackRequest(
            input_path=Path(in_str),
            output_path=Path(out_str),
            preset_id=self.var_preset.get(),
            soundfont_path=Path(sf_str) if sf_str else None,
            verify=bool(self.var_verify.get()),
            binary_path=Path(bin_str) if bin_str else None,
        )

        self._clear_log()
        self.var_summary.set("Packing in progress...")
        self._cancel_event = threading.Event()
        self._set_busy(True, determinate=False)

        def worker() -> None:
            summary = run_pack(
                request,
                on_log=lambda line: self._event_queue.put(("log", line)),
                cancel_event=self._cancel_event,
            )
            self._event_queue.put(("pack_done", summary))

        self._worker = threading.Thread(target=worker, daemon=True)
        self._worker.start()

    def _cancel_pack(self) -> None:
        if self._cancel_event is not None:
            self._cancel_event.set()
            self._append_log("[gui] Cancelling pack...")

    def _start_copy_to_sd(self) -> None:
        out_str = self.var_output.get().strip()
        if not out_str or not Path(out_str).is_file():
            messagebox.showwarning("Missing Output", "Pack a .pxp archive before copying to a 3DS SD card.")
            return

        detected = detect_3ds_sd_roots()
        sd_root: Path | None = None
        if len(detected) == 1:
            if messagebox.askyesno(
                "3DS SD Card Detected",
                f"Detected 3DS SD card at:\n{detected[0]}\n\n"
                f"Copy {Path(out_str).name} to {detected[0] / '3ds' / 'pocketxp' / 'games'}?",
            ):
                sd_root = detected[0]
        if sd_root is None:
            initial = str(detected[0]) if detected else None
            chosen = filedialog.askdirectory(
                title="Select Nintendo 3DS SD Card Root (contains /3ds/)",
                initialdir=initial,
            )
            if not chosen:
                return
            sd_root = Path(chosen)

        self._set_busy(True, determinate=True)
        self.var_summary.set(f"Copying {Path(out_str).name} to {sd_root}...")

        def worker() -> None:
            try:
                dest = copy_pxp_to_3ds_sd(
                    Path(out_str),
                    sd_root,
                    progress_callback=lambda copied, total: self._event_queue.put(
                        ("copy_progress", (copied, total))
                    ),
                )
                self._event_queue.put(("copy_done", (True, str(dest))))
            except Exception as exc:
                self._event_queue.put(("copy_done", (False, str(exc))))

        self._worker = threading.Thread(target=worker, daemon=True)
        self._worker.start()

    def _drain_events(self) -> None:
        try:
            while True:
                kind, payload = self._event_queue.get_nowait()
                if kind == "log":
                    self._append_log(str(payload))
                elif kind == "pack_done":
                    assert isinstance(payload, PackSummary)
                    self._on_pack_done(payload)
                elif kind == "copy_progress":
                    copied, total = payload  # type: ignore[misc]
                    pct = 100.0 if total <= 0 else min(100.0, (copied * 100.0) / total)
                    self.progress.configure(value=pct)
                elif kind == "copy_done":
                    ok, msg = payload  # type: ignore[misc]
                    self._set_busy(False)
                    if ok:
                        self.var_summary.set(f"Copied to 3DS SD: {msg}")
                        self._append_log(f"[sd] Copied successfully to {msg}")
                        messagebox.showinfo("Copied to 3DS SD", f"Archive copied to:\n{msg}")
                    else:
                        self.var_summary.set(f"SD copy failed: {msg}")
                        self._append_log(f"[sd] Error: {msg}")
                        messagebox.showerror("SD Copy Failed", msg)
        except queue.Empty:
            pass
        self.root.after(50, self._drain_events)

    def _on_pack_done(self, summary: PackSummary) -> None:
        self._set_busy(False)
        if summary.ok:
            delta = summary.size_delta_percent
            delta_str = ""
            if delta is not None:
                delta_str = f" ({delta:+.1f}%)"
            warn_str = f"Warnings: {len(summary.warnings)}"
            self.var_summary.set(
                f"Done! {format_bytes(summary.input_bytes)} -> "
                f"{format_bytes(summary.output_bytes)}{delta_str} | {warn_str}"
            )
            if summary.warnings:
                self._append_log("--- Warnings ---")
                for w in summary.warnings:
                    self._append_log(f"  ! {w}")
        else:
            self.var_summary.set(summary.error_message or "Packing failed.")
            if summary.error_message:
                self._append_log(f"[error] {summary.error_message}")


def main(argv: list[str] | None = None) -> int:
    args = sys.argv[1:] if argv is None else argv
    initial_input = args[0] if args else None
    root = tk.Tk()
    PxpPackGuiApp(root, initial_input=initial_input)
    root.mainloop()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
