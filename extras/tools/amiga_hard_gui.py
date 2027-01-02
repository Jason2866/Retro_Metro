#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Retro_Metro contributors
#
# SPDX-License-Identifier: MIT

"""amiga_hard.py with a window: open the Amiga's hard disk ("Hard disk.hdf" in
/retro_metro/saves/amiga on the card), put Workbench and WHDLoad on it, drop
files, folders and .lha archives on it, and save.

    amiga_hard_gui.py [IMAGE]

Leave the Amiga first. Needs Qt for Python (PySide6), in an environment of its
own, for example:

    python3 -m venv ~/st_disk_env
    ~/st_disk_env/bin/pip install PySide6-Essentials
    ~/st_disk_env/bin/python extras/tools/amiga_hard_gui.py
"""

import os
import sys

import amiga_hard
from st_disk import DiskError

try:
    from PySide6.QtCore import QSettings, QStandardPaths, Qt
    from PySide6.QtWidgets import (
        QApplication,
        QFileDialog,
        QHBoxLayout,
        QInputDialog,
        QLabel,
        QMessageBox,
        QProgressBar,
        QPushButton,
        QStackedWidget,
        QTreeWidgetItem,
        QVBoxLayout,
        QWidget,
    )
except ImportError:
    sys.exit("amiga_hard_gui: Qt for Python is missing.\n" + __doc__[__doc__.index("Needs") :].rstrip())

from st_disk_gui import Tree, size_text

TITLE = "Amiga hard disk"
HINT = (
    "<h3>Open the hard disk, or drop its file here</h3>It is “Hard disk.hdf” in /retro_metro/saves/amiga on the card."
    "<br>If there is none yet, make one with New."
)
IMAGES = "Amiga hard disk (*.hdf)"
WORKBENCH = (
    "Choose all disks of your own Workbench (.adf, .adz or .zip): Workbench, Extras, Fonts and so on. WHDLoad needs version 2.0 or newer."
)
WHDLOAD = (
    "<p>Choose these files together, or one after the other:</p><ul>"
    "<li><b>WHDLoad_usr.lha</b> from <a href='https://whdload.de'>whdload.de</a></li>"
    "<li><b>skick346.lha</b> from <a href='https://aminet.net/package/util/boot/skick346'>Aminet</a></li>"
    "<li>your <b>Kickstart 1.3</b> (34.5, 256 KB)</li></ul>"
    "<p>Many games need the last two as well. Add the games themselves with “Add files”.</p>"
)
PATH, ENTRY = Qt.ItemDataRole.UserRole, Qt.ItemDataRole.UserRole + 1
Buttons = QMessageBox.StandardButton


class Window(QWidget):
    def __init__(self):
        super().__init__()
        self.path, self.stamp, self.original = None, None, None  # the file, as it was opened
        self.disk = None  # with what was added
        self.steps = []  # functions that each add something to a disk, for Undo
        self.settings = QSettings("Retro_Metro", "amiga_hard")
        self.setAcceptDrops(True)
        self.resize(760, 560)

        self.need_disk = [
            self.button("Workbench…", self.pick_workbench),
            self.button("WHDLoad…", self.pick_whdload),
            self.button("New folder…", self.new_folder),
            self.button("Add files…", self.pick_files),
            self.button("Add folder…", self.pick_folder),
        ]
        self.undo_button = self.button("Undo", self.undo)
        self.undo_button.setToolTip("Takes back what you have added last")
        top = QHBoxLayout()
        top.addWidget(self.button("Open…", self.pick_disk))
        top.addWidget(self.button("New…", self.pick_new))
        top.addStretch()
        for b in (*self.need_disk, self.undo_button):
            top.addWidget(b)

        hint = QLabel(HINT)
        hint.setAlignment(Qt.AlignmentFlag.AlignCenter)
        self.tree = Tree(self.undo)
        self.tree.setHeaderLabels(["On DH0:", "Size", "Added from"])
        self.tree.setColumnWidth(0, 340)
        self.tree.setColumnWidth(1, 90)
        self.tree.itemSelectionChanged.connect(self.selected)
        self.stack = QStackedWidget()
        self.stack.addWidget(hint)
        self.stack.addWidget(self.tree)

        self.bar = QProgressBar(textVisible=False)
        self.state, self.target = QLabel(wordWrap=True), QLabel()
        self.save_button = self.button("Save", self.save)
        self.save_button.setDefault(True)
        bottom = QHBoxLayout()
        bottom.addWidget(self.target)
        bottom.addStretch()
        bottom.addWidget(self.save_button)
        layout = QVBoxLayout(self)
        layout.addLayout(top)
        layout.addWidget(self.stack, 1)
        layout.addWidget(self.bar)
        layout.addWidget(self.state)
        layout.addLayout(bottom)
        self.show_disk()

    def button(self, text, action):
        b = QPushButton(text)
        b.clicked.connect(lambda: action())
        return b

    def failed(self, text):
        QMessageBox.warning(self, TITLE, text)

    # ---- The hard disk

    def open(self, path):
        try:
            disk, stamp = amiga_hard.read(path)
        except (DiskError, OSError) as e:
            return self.failed(f"Not opened: {e}")
        self.path, self.stamp, self.original, self.steps = path, stamp, bytes(disk.data), []
        self.disk = disk
        self.settings.setValue("disk", os.path.dirname(path))
        self.tree.clear()  # nothing of the last one stays open
        self.show_disk()

    def build(self, steps):
        """The disk as it was opened, with these steps done; and what the last one said"""
        disk, told = amiga_hard.HardDisk(self.original), None
        for step in steps:
            told = step(disk)
        return disk, told

    def read(self, what, paths):
        """What is in these files, or None. The steps are done again after each change, and
        must not find other files then."""
        try:
            return [i for path in paths for i in what(path)]
        except (DiskError, OSError) as e:
            self.failed(f"Not added: {e}")
            return None

    def do(self, step):
        """False: it couldn't be done, and the disk is as it was"""
        self.setCursor(Qt.CursorShape.WaitCursor)
        try:
            self.disk, told = self.build(self.steps + [step])
        except amiga_hard.Exists:
            raise
        except (DiskError, OSError) as e:
            self.failed(f"Not added: {e}")
            return False
        finally:
            self.unsetCursor()
        self.steps.append(step)
        self.show_disk()
        if isinstance(told, list):
            self.state.setText("\n".join([*told, self.state.text()]))
        return True

    def add(self, paths, to):
        for path in map(os.path.abspath, paths):
            items = self.read(amiga_hard.scan, [path])
            if items is None:
                continue

            def step(disk, items=items, there="refuse"):
                amiga_hard.add_files(disk, items, to, there)

            try:
                self.do(step)
            except amiga_hard.Exists as e:
                question = f"{e}. Replace it, and any other files of {os.path.basename(path)} that are there?"
                if QMessageBox.question(self, TITLE, question) == Buttons.Yes:
                    self.do(lambda disk, step=step: step(disk, there="replace"))

    def undo(self):
        if self.steps:
            self.disk, _ = self.build(self.steps[:-1])
            self.steps.pop()
            self.show_disk()

    def save(self):
        try:
            self.stamp = amiga_hard.write(self.disk, self.path, self.stamp)
        except (DiskError, OSError) as e:
            QMessageBox.critical(self, TITLE, f"The hard disk wasn't saved, and its file is as it was: {e}")
            return False
        self.original, self.steps = bytes(self.disk.data), []
        self.disk, _ = self.build([])
        self.show_disk()
        self.state.setText(f"Saved {os.path.basename(self.path)}. " + self.state.text())
        return True

    def may_leave(self):
        """Asks about what isn't saved yet"""
        if not self.steps:
            return True
        choice = QMessageBox.question(
            self, TITLE, "Save what you have added?", Buttons.Save | Buttons.Discard | Buttons.Cancel
        )
        return choice == Buttons.Discard or (choice == Buttons.Save and self.save())

    # ---- The window

    def show_disk(self):
        opened = set()

        def remember(row):
            if row.isExpanded():
                opened.add(row.data(0, PATH))
            for n in range(row.childCount()):
                remember(row.child(n))

        def fill(parent, folder, path):
            for e in sorted(folder.items, key=lambda e: (e.items is None, e.name.lower())):
                own = path + (e.name,)
                row = QTreeWidgetItem(parent, [amiga_hard.text(e.name), size_text(e.total())])
                row.setData(0, PATH, own)
                row.setData(0, ENTRY, e)
                row.setTextAlignment(1, Qt.AlignmentFlag.AlignRight | Qt.AlignmentFlag.AlignVCenter)
                if e.source:
                    font = row.font(0)
                    font.setBold(True)
                    row.setFont(0, font)
                    row.setText(2, os.path.basename(e.source.path))
                    row.setToolTip(2, e.source.path)
                if e.items is not None:
                    fill(row, e, own)
                    row.setExpanded(own in opened)

        for n in range(self.tree.topLevelItemCount()):
            remember(self.tree.topLevelItem(n))
        self.tree.clear()
        if self.disk:
            fill(self.tree, self.disk.root, ())
            free = self.disk.free()
            self.bar.setRange(0, self.disk.blocks)
            self.bar.setValue(self.disk.blocks - free // amiga_hard.BLOCK)
            self.state.setText(f"{free / 1048576:.1f} of {self.disk.blocks * amiga_hard.BLOCK >> 20} MB free.")
        self.stack.setCurrentIndex(1 if self.disk else 0)
        for b in self.need_disk:
            b.setEnabled(bool(self.disk))
        self.undo_button.setEnabled(bool(self.steps))
        self.save_button.setEnabled(bool(self.steps))
        self.setWindowTitle(TITLE if not self.path else f"{os.path.basename(self.path)}{' (not saved)' if self.steps else ''}")
        self.selected()

    @staticmethod
    def folder_of(row):
        """The folder that a row stands for, or that its file is in"""
        if not row:
            return ()
        path = row.data(0, PATH)
        return path if row.data(0, ENTRY).items is not None else path[:-1]

    def chosen_folder(self):
        rows = self.tree.selectedItems()
        return self.folder_of(rows[0]) if len(rows) == 1 else ()

    def selected(self):
        to = "/".join(map(amiga_hard.text, self.chosen_folder()))
        self.target.setText(f"New files go to DH0:{to}" if self.disk else "")

    # ---- Files

    def folder(self, key):
        return self.settings.value(key) or QStandardPaths.writableLocation(QStandardPaths.StandardLocation.HomeLocation)

    def pick(self, title, kinds=""):
        paths, _ = QFileDialog.getOpenFileNames(self, title, self.folder("from"), kinds)
        if paths:
            self.settings.setValue("from", os.path.dirname(paths[0]))
        return paths

    def pick_disk(self):
        if self.may_leave():
            path, _ = QFileDialog.getOpenFileName(self, "Open hard disk", self.folder("disk"), IMAGES)
            if path:
                self.open(path)

    def pick_new(self):
        if not self.may_leave():
            return
        path, _ = QFileDialog.getSaveFileName(
            self, "New hard disk", os.path.join(self.folder("disk"), "Hard disk.hdf"), IMAGES
        )
        if path:
            self.make(path if path.lower().endswith(".hdf") else path + ".hdf")

    def make(self, path):
        if os.path.exists(path):  # never lose a full one for an empty one
            return self.failed(f"{path} exists already. Choose another name, or move it away first.")
        try:
            amiga_hard.write(amiga_hard.HardDisk.new(), path)
        except (DiskError, OSError) as e:
            return self.failed(f"Not made: {e}")
        self.open(path)

    def explain(self, title, text):
        box = QMessageBox(QMessageBox.Icon.Information, title, text, Buttons.Open | Buttons.Cancel, self)
        box.setTextFormat(Qt.TextFormat.RichText)
        return box.exec() == Buttons.Open

    def pick_workbench(self):
        if self.explain("Workbench", WORKBENCH):
            paths = self.pick("Workbench disks", "Amiga disks (*.adf *.adz *.zip)")
            disks = self.read(amiga_hard.floppies, paths)
            if disks:
                self.do(lambda disk: amiga_hard.add_workbench(disk, disks))

    def pick_whdload(self):
        if self.explain("WHDLoad", WHDLOAD):
            paths = self.pick("WHDLoad")
            files = self.read(lambda path: amiga_hard.read_whdload([path]), paths)
            if files:
                self.do(lambda disk: amiga_hard.add_whdload(disk, files))

    def new_folder(self):
        to = self.chosen_folder()
        name, ok = QInputDialog.getText(self, TITLE, "Name of the new folder, for example Games:")
        if ok and name.strip():
            self.do(lambda disk: amiga_hard.add_files(disk, [], (*to, amiga_hard.amiga_name(name.strip()))))

    def pick_files(self):
        to = self.chosen_folder()
        paths = self.pick("Add files")
        if paths:
            self.add(paths, to)

    def pick_folder(self):
        to = self.chosen_folder()
        path = QFileDialog.getExistingDirectory(self, "Add folder", self.folder("from"))
        if path:
            self.settings.setValue("from", os.path.dirname(path))
            self.add([path], to)

    def row_at(self, event):
        return self.tree.itemAt(self.tree.viewport().mapFrom(self, event.position().toPoint())) if self.disk else None

    def dragEnterEvent(self, event):
        if any(u.isLocalFile() for u in event.mimeData().urls()):
            event.acceptProposedAction()

    def dragMoveEvent(self, event):  # shows where the files would go
        self.tree.clearSelection()
        row = self.row_at(event)
        if row:
            row.setSelected(True)
        event.acceptProposedAction()

    def dropEvent(self, event):
        paths = [u.toLocalFile() for u in event.mimeData().urls() if u.isLocalFile()]
        event.acceptProposedAction()
        if self.disk:
            self.add(paths, self.folder_of(self.row_at(event)))
        elif len(paths) == 1:
            self.open(paths[0])
        else:
            self.failed("Open the hard disk first.")

    def closeEvent(self, event):
        event.accept() if self.may_leave() else event.ignore()


def main():
    app = QApplication(sys.argv)
    app.setApplicationDisplayName(TITLE)
    window = Window()
    window.show()
    if app.arguments()[1:]:
        window.open(os.path.abspath(app.arguments()[1]))
    return app.exec()


if __name__ == "__main__":
    sys.exit(main())
