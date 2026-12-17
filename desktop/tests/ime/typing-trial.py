#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
import argparse
import json
import time

PHRASES = (
    'Qp az PL zm aq ws ed rf tg yh uj ik ol p 123',
    'Pack my box with five dozen liquor jugs. 789',
    'QAZ plm ZX cv bn NM as df gh jk L 4056',
    'Quick brown fox jumps over the lazy dog. 90',
    'Ping Pong zip Zap maze Map loop pool qwerty 12',
)


def align(target, actual):
    row = [(i, 0, 0, 0, i) for i in range(len(actual) + 1)]
    for i, wanted in enumerate(target, 1):
        new = [(i, 0, i, 0, 0)]
        for j, typed in enumerate(actual, 1):
            cost, wrong, missed, repeated, extra = row[j - 1]
            sub = int(wanted != typed)
            diagonal = cost + sub, wrong + sub, missed, repeated, extra
            cost, wrong, missed, repeated, extra = row[j]
            deletion = cost + 1, wrong, missed + 1, repeated, extra
            cost, wrong, missed, repeated, extra = new[-1]
            dup = int(j > 1 and typed == actual[j - 2])
            insertion = cost + 1, wrong, missed, repeated + dup, extra + 1 - dup
            new.append(min(diagonal, deletion, insertion, key=lambda x: (x[0], -x[3], x[4])))
        row = new
    return row[-1]


class Trial:
    def __init__(self):
        self.first = []
        self.value = ''
        self.corrections = 0

    def update(self, value):
        if self.value.startswith(value):
            self.corrections += len(self.value) - len(value)
        elif value.startswith(self.value):
            self.first.extend(value[len(self.first):])
        else:
            raise ValueError('Only type or erase at the end')
        self.value = value

    def score(self, target):
        errors, wrong, missed, repeated, extra = align(target, self.first)
        return dict(target=len(target), first_errors=errors, substitutions=wrong,
                    omissions=missed, repeats=repeated, insertions=extra,
                    corrections=self.corrections, final_errors=align(target, self.value)[0])


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('backend', choices=['stock', 'touch-ime'])
    parser.add_argument('rotation', choices=['0', '90', '180', '270'])
    args = parser.parse_args()
    import gi
    gi.require_version('Gtk', '4.0')
    from gi.repository import Gtk

    app = Gtk.Application()
    scores = []
    trial = Trial()
    started = None

    def activate(application):
        win = Gtk.ApplicationWindow(application=application, title='Touch typing')
        box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=12)
        label = Gtk.Label(label=PHRASES[0], wrap=True, max_width_chars=30)
        entry = Gtk.Entry()
        entry.set_input_hints(Gtk.InputHints.NO_SPELLCHECK | Gtk.InputHints.NO_EMOJI)
        entry.set_max_length(100)
        next_button = Gtk.Button(label='Next')

        def changed(widget):
            nonlocal started
            if started is None:
                started = time.monotonic()
            try:
                trial.update(widget.get_text())
            except ValueError:
                reset()

        def reset(*_):
            nonlocal trial, started
            entry.set_text('')
            trial = Trial()
            started = None
            entry.grab_focus()

        def advance(*_):
            if not trial.value:
                return
            result = trial.score(PHRASES[len(scores)])
            result['seconds'] = time.monotonic() - started
            scores.append(result)
            if len(scores) == len(PHRASES):
                total = {k: sum(s[k] for s in scores) for k in result}
                total['first_error_pct'] = round(100 * total['first_errors'] / total['target'], 2)
                print(json.dumps({**vars(args), **total}))
                win.close()
                return
            label.set_text(PHRASES[len(scores)])
            reset()

        retry = Gtk.Button(label='Retry')
        retry.connect('clicked', reset)
        entry.connect('changed', changed)
        entry.connect('activate', advance)
        next_button.connect('clicked', advance)
        for widget in (label, entry, retry, next_button):
            box.append(widget)
        win.set_child(box)
        win.maximize()
        win.present()
        entry.grab_focus()

    app.connect('activate', activate)
    app.run([])


if __name__ == '__main__':
    main()
