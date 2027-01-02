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
    ForwarderRequest,
    ForwarderSummary,
    PackRequest,
    PackSummary,
    copy_pxp_to_3ds_sd,
    detect_3ds_sd_roots,
    find_forwarder_tools,
    find_pxp_pack_binary,
    format_bytes,
    get_preset,
    run_build_forwarder,
    run_pack,
    suggest_forwarder_output_path,
    suggest_output_path,
)


class PxpPackGuiApp:
    """Tkinter GUI wrapping `packer_controller` without blocking the UI thread."""

    def __init__(self, root: tk.Tk, initial_input: str | None = None) -> None:
        self.root = root
        self.root.title("PocketXP Packer (pxp-pack)")
        self.root.minsize(740, 660)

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
        self.var_fwd_title = tk.StringVar()
        self.var_fwd_icon = tk.StringVar()
        self.var_fwd_banner = tk.StringVar()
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

        # Optional 3DS Home Menu Forwarder (.cia) frame
        fwd_frame = ttk.LabelFrame(main, text="3. Optional: 3DS Home Menu Forwarder (.cia)", padding=8)
        fwd_frame.pack(fill=tk.X, pady=(0, 8))
        fwd_frame.columnconfigure(1, weight=1)

        ttk.Label(fwd_frame, text="Display Title:").grid(row=0, column=0, sticky=tk.W, **pad)
        ttk.Entry(fwd_frame, textvariable=self.var_fwd_title).grid(row=0, column=1, sticky=tk.EW, **pad)
        ttk.Label(fwd_frame, text="(auto from Game.ini if blank)", foreground="#555555").grid(
            row=0, column=2, sticky=tk.W, **pad
        )

        ttk.Label(fwd_frame, text="Icon PNG (48x48):").grid(row=1, column=0, sticky=tk.W, **pad)
        ttk.Entry(fwd_frame, textvariable=self.var_fwd_icon).grid(row=1, column=1, sticky=tk.EW, **pad)
        icon_btns = ttk.Frame(fwd_frame)
        icon_btns.grid(row=1, column=2, sticky=tk.E, **pad)
        ttk.Button(icon_btns, text="Pick...", command=self._pick_fwd_icon).pack(side=tk.LEFT, padx=(0, 4))
        ttk.Button(icon_btns, text="Clear", command=lambda: self.var_fwd_icon.set("")).pack(side=tk.LEFT)

        ttk.Label(fwd_frame, text="Banner PNG (256x128):").grid(row=2, column=0, sticky=tk.W, **pad)
        ttk.Entry(fwd_frame, textvariable=self.var_fwd_banner).grid(row=2, column=1, sticky=tk.EW, **pad)
        bnr_btns = ttk.Frame(fwd_frame)
        bnr_btns.grid(row=2, column=2, sticky=tk.E, **pad)
        ttk.Button(bnr_btns, text="Pick...", command=self._pick_fwd_banner).pack(side=tk.LEFT, padx=(0, 4))
        ttk.Button(bnr_btns, text="Clear", command=lambda: self.var_fwd_banner.set("")).pack(side=tk.LEFT)

        fwd_tools = find_forwarder_tools()
        fwd_hint = (
            "Ready to build .cia Home Menu shortcuts (bannertool + makerom + stub detected)."
            if fwd_tools.ready_for_cia
            else f"Note: missing {', '.join(fwd_tools.missing_tools)} for .cia creation (run inside docker/Dockerfile.3ds)."
        )
        ttk.Label(fwd_frame, text=fwd_hint, foreground="#444444").grid(
            row=3, column=0, columnspan=3, sticky=tk.W, padx=8, pady=(2, 0)
        )

        # Action bar
        actions = ttk.Frame(main)
        actions.pack(fill=tk.X, pady=(0, 6))

        self.btn_pack = ttk.Button(actions, text="Pack to .pxp", command=self._start_pack)
        self.btn_pack.pack(side=tk.LEFT, padx=(0, 6))

        self.btn_cancel = ttk.Button(actions, text="Cancel", command=self._cancel_pack, state=tk.DISABLED)
        self.btn_cancel.pack(side=tk.LEFT, padx=(0, 6))

        self.btn_forwarder = ttk.Button(
            actions,
            text="Create Forwarder (.cia)",
            command=self._start_forwarder,
        )
        self.btn_forwarder.pack(side=tk.LEFT, padx=(0, 6))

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
        log_frame = ttk.LabelFrame(main, text="4. Live Output Log", padding=6)
        log_frame.pack(fill=tk.BOTH, expand=True)
        self.log_widget = scrolledtext.ScrolledText(log_frame, height=10, state=tk.DISABLED, wrap=tk.WORD)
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
            self.btn_forwarder.configure(state=tk.DISABLED)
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
            self.btn_forwarder.configure(state=tk.NORMAL)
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

    def _pick_fwd_icon(self) -> None:
        chosen = filedialog.askopenfilename(
            title="Select Optional Forwarder Icon PNG",
            filetypes=[("PNG Images", "*.png"), ("All Files", "*.*")],
        )
        if chosen:
            self.var_fwd_icon.set(chosen)

    def _pick_fwd_banner(self) -> None:
        chosen = filedialog.askopenfilename(
            title="Select Optional Forwarder Banner PNG",
            filetypes=[("PNG Images", "*.png"), ("All Files", "*.*")],
        )
        if chosen:
            self.var_fwd_banner.set(chosen)

    def _start_forwarder(self) -> None:
        if self._worker is not None and self._worker.is_alive():
            return
        game_str = self.var_output.get().strip() or self.var_input.get().strip()
        if not game_str:
            messagebox.showwarning("Missing Game", "Select a game folder or packed .pxp first.")
            return
        game_path = Path(game_str)
        suggested_cia = suggest_forwarder_output_path(game_path)
        chosen_out = filedialog.asksaveasfilename(
            title="Save 3DS Home Menu Forwarder (.cia)",
            initialdir=str(suggested_cia.parent),
            initialfile=suggested_cia.name,
            defaultextension=".cia",
            filetypes=[("Nintendo 3DS CIA", "*.cia"), ("All Files", "*.*")],
        )
        if not chosen_out:
            return

        req = ForwarderRequest(
            game_path=game_path,
            output_cia=Path(chosen_out),
            title=self.var_fwd_title.get().strip(),
            icon_path=Path(self.var_fwd_icon.get().strip()) if self.var_fwd_icon.get().strip() else None,
            banner_path=Path(self.var_fwd_banner.get().strip()) if self.var_fwd_banner.get().strip() else None,
        )
        self._set_busy(True, determinate=False)
        self.var_summary.set("Building 3DS Home Menu forwarder (.cia)...")

        def worker() -> None:
            summary = run_build_forwarder(
                req,
                on_log=lambda line: self._event_queue.put(("log", line)),
            )
            self._event_queue.put(("forwarder_done", summary))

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
                elif kind == "forwarder_done":
                    assert isinstance(payload, ForwarderSummary)
                    self._set_busy(False)
                    if payload.ok and payload.output_cia is not None:
                        self.var_summary.set(f"Forwarder ready: {payload.output_cia.name}")
                        self._append_log(f"[forwarder] Created {payload.output_cia}")
                        messagebox.showinfo(
                            "Forwarder Created",
                            f"3DS Home Menu forwarder saved to:\n{payload.output_cia}",
                        )
                    else:
                        msg = payload.error_message or "Forwarder build failed."
                        self.var_summary.set(msg)
                        self._append_log(f"[forwarder] {msg}")
                        messagebox.showerror("Forwarder Build Failed", msg)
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
