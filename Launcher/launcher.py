#!/usr/bin/env python3
from __future__ import annotations

import subprocess
import sys
import threading

import client

NAMES = {"proton": "Proton", "wine": "Wine"}
CSS = """
window { background: #0a0f1a; color: #f1f5f9; }
headerbar { background: #0a0f1a; color: #f1f5f9; border: none; box-shadow: none; min-height: 36px; }
label.brand { font-size: 24px; font-weight: 800; }
label.dim { color: #8494ac; font-size: 12px; }
button.launch { background: #1f2e42; background-image: none; color: #f1f5f9; border: 1px solid #2b3d56; border-radius: 8px;
                padding: 18px; font-size: 16px; font-weight: 700; box-shadow: none; }
button.stop { background: #1f2e42; background-image: none; color: #f1f5f9; border: 1px solid #2b3d56; border-radius: 8px;
              box-shadow: none; }
button.launch:hover { background: #2a3e59; }
button.launch:disabled { opacity: 0.45; }
textview, textview text { background: #0d1421; color: #a9b6c9; font-size: 11px; }
progressbar trough, progressbar progress { min-height: 4px; }
progressbar progress { background: #7eaae0; }
"""


def run_terminal(runtime: str) -> int:
    def report(text, fraction):
        print(text if fraction is None else f"[{fraction:4.0%}] {text}", flush=True)

    try:
        command, env = client.prepare(runtime, report)
        return subprocess.call(command, env=env)
    except (client.LaunchError, OSError) as error:
        print(error, file=sys.stderr)
        return 1


def run_window() -> int:
    import gi

    gi.require_version("Gtk", "4.0")
    gi.require_version("Gdk", "4.0")
    from gi.repository import Gdk, GLib, Gtk

    class Window(Gtk.ApplicationWindow):
        def __init__(self, app):
            super().__init__(application=app, title="RoRvzzzWare", default_width=520, default_height=420)
            self.set_titlebar(Gtk.HeaderBar(title_widget=Gtk.Box()))
            self.runtime = "proton"
            box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=12, margin_top=4, margin_bottom=20,
                          margin_start=24, margin_end=24)
            box.append(Gtk.Label(label="RoRvzzzWare", xalign=0, css_classes=["brand"]))
            box.append(Gtk.Label(label=f"Roblox {client.required_version()}", xalign=0, css_classes=["dim"]))
            row = Gtk.Box(spacing=12, homogeneous=True)
            self.buttons = {}
            for runtime, name in NAMES.items():
                button = Gtk.Button(label=f"Launch {name}", css_classes=["launch"])
                button.connect("clicked", lambda _button, key=runtime: self.launch(key))
                self.buttons[runtime] = button
                row.append(button)
            box.append(row)
            self.progress = Gtk.ProgressBar(visible=False)
            box.append(self.progress)
            status = Gtk.Box(spacing=12)
            self.status = Gtk.Label(label="Ready", xalign=0, hexpand=True, ellipsize=3, css_classes=["dim"])
            self.stop_button = Gtk.Button(label="Stop", visible=False, css_classes=["stop"])
            self.stop_button.connect("clicked", lambda _button: self.stop())
            status.append(self.status)
            status.append(self.stop_button)
            box.append(status)
            self.log = Gtk.TextView(editable=False, cursor_visible=False, monospace=True,
                                    wrap_mode=Gtk.WrapMode.WORD_CHAR, top_margin=10, bottom_margin=10,
                                    left_margin=10, right_margin=10)
            self.scroll = Gtk.ScrolledWindow(vexpand=True, child=self.log)
            box.append(self.scroll)
            self.set_child(box)

        def show_progress(self, text, fraction):
            self.progress.set_visible(fraction is not None)
            if fraction is not None:
                self.progress.set_fraction(fraction)
            if not text:
                return False
            self.status.set_label(text)
            buffer = self.log.get_buffer()
            buffer.insert(buffer.get_end_iter(), text + "\n")
            if buffer.get_line_count() > 2000:
                buffer.delete(buffer.get_start_iter(), buffer.get_iter_at_line(500)[1])
            GLib.idle_add(self.scroll_down)
            return False

        def scroll_down(self):
            adjustment = self.scroll.get_vadjustment()
            adjustment.set_value(adjustment.get_upper())
            return False

        def set_busy(self, busy, game=None):
            self.stop_button.set_visible(game is not None)
            for button in self.buttons.values():
                button.set_sensitive(not busy)
            return False

        def launch(self, runtime):
            self.runtime = runtime
            self.set_busy(True)
            threading.Thread(target=self.work, args=(runtime,), daemon=True).start()

        def work(self, runtime):
            def report(text, fraction):
                GLib.idle_add(self.show_progress, text, fraction)

            try:
                command, env = client.prepare(runtime, report)
                game = subprocess.Popen(command, env=env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                        stderr=subprocess.STDOUT, text=True, errors="replace",
                                        start_new_session=True)
                GLib.idle_add(self.set_busy, True, game)
                report(f"Running with {NAMES[runtime]}", None)
                for line in game.stdout:
                    report(line.rstrip(), None)
                code = game.wait()
                report("Roblox closed" if code == 0 else f"Roblox exited with code {code}", None)
            except Exception as error:
                report(f"Error: {error}", None)
            finally:
                GLib.idle_add(self.set_busy, False)

        def stop(self):
            self.stop_button.set_visible(False)
            threading.Thread(target=self.stop_work, args=(self.runtime,), daemon=True).start()

        def stop_work(self, runtime):
            try:
                client.stop(runtime)
            except (OSError, subprocess.SubprocessError) as error:
                GLib.idle_add(self.show_progress, f"Error: {error}", None)
                GLib.idle_add(self.stop_button.set_visible, True)

    def activate(app):
        provider = Gtk.CssProvider()
        provider.load_from_data(CSS, -1)
        Gtk.StyleContext.add_provider_for_display(Gdk.Display.get_default(), provider,
                                                  Gtk.STYLE_PROVIDER_PRIORITY_USER + 1)
        (app.get_active_window() or Window(app)).present()

    app = Gtk.Application(application_id="dev.rorvzzz.Launcher")
    app.connect("activate", activate)
    return app.run(None)


def main() -> int:
    if len(sys.argv) == 1:
        return run_window()
    if len(sys.argv) == 2 and sys.argv[1] in NAMES:
        return run_terminal(sys.argv[1])
    print("Usage: launcher.py [proton|wine]", file=sys.stderr)
    return 2


if __name__ == "__main__":
    raise SystemExit(main())
