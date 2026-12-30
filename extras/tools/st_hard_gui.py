#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Retro_Metro contributors
#
# SPDX-License-Identifier: MIT

"""st_hard.py with a window: open the Atari ST's hard disk ("Hard disk.img" in
/retro_metro/saves/atarist on the card), drop files and folders on it, and save.

    st_hard_gui.py [IMAGE]

Leave the game on the Atari first. Needs Qt for Python (PySide6), in an
environment of its own, for example:

    python3 -m venv ~/st_disk_env
    ~/st_disk_env/bin/pip install PySide6-Essentials
    ~/st_disk_env/bin/python extras/tools/st_hard_gui.py
"""

import os
import sys

import st_hard
from st_disk import DiskError, scan

try:
    from PySide6.QtCore import QSettings, QStandardPaths, Qt
    from PySide6.QtWidgets import (
        QApplication,
        QFileDialog,
        QHBoxLayout,
        QHeaderView,
        QLabel,
        QMessageBox,
        QProgressBar,
        QPushButton,
        QStackedWidget,
        QTreeWidget,
        QTreeWidgetItem,
        QVBoxLayout,
        QWidget,
    )
except ImportError:
    sys.exit("st_hard_gui: Qt for Python is missing.\n" + __doc__[__doc__.index("Needs") :].rstrip())

from st_disk_gui import Tree, size_text

TITLE = "Atari ST hard disk"
HINT = "<h3>Open the hard disk, or drop its file here</h3>It is “Hard disk.img” in /retro_metro/saves/atarist on the card"
IMAGES = "Atari ST hard disk (*.img)"
PATH, ENTRY = Qt.ItemDataRole.UserRole, Qt.ItemDataRole.UserRole + 1
Buttons = QMessageBox.StandardButton


class Window(QWidget):
    def __init__(self):
        super().__init__()
        self.path, self.stamp, self.original = None, None, None  # the file, as it was opened
        self.disk = None  # with what was added
        self.added = []  # (path of the folder on the disk, st_disk.Item, replace)
        self.settings = QSettings("Retro_Metro", "st_hard")
        self.setAcceptDrops(True)
        self.resize(640, 560)

        self.files_button = self.button("Add files…", self.pick_files)
        self.folder_button = self.button("Add folder…", self.pick_folder)
        self.remove_button = self.button("Remove", self.remove)
        self.remove_button.setToolTip("Takes back what you have added since the disk was opened or saved")
        top = QHBoxLayout()
        top.addWidget(self.button("Open…", self.pick_disk))
        top.addWidget(self.button("New…", self.pick_new))
        top.addStretch()
        for b in (self.files_button, self.folder_button, self.remove_button):
            top.addWidget(b)

        hint = QLabel(HINT)
        hint.setAlignment(Qt.AlignmentFlag.AlignCenter)
        self.tree = Tree(self.remove)
        self.tree.setHeaderLabels(["On drive C", "Size", "Added from"])
        self.tree.setSelectionMode(QTreeWidget.SelectionMode.ExtendedSelection)
        self.tree.header().setSectionResizeMode(0, QHeaderView.ResizeMode.Interactive)
        self.tree.setColumnWidth(0, 260)
        self.tree.setColumnWidth(1, 80)
        self.tree.itemSelectionChanged.connect(self.selected)
        self.stack = QStackedWidget()
        self.stack.addWidget(hint)
        self.stack.addWidget(self.tree)

        self.bar = QProgressBar(textVisible=False)
        self.bar.setRange(0, st_hard.CLUSTERS)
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
            disk, stamp = st_hard.read(path)
        except (DiskError, OSError) as e:
            return self.failed(f"Not opened: {e}")
        self.path, self.stamp, self.original, self.added = path, stamp, bytes(disk.data), []
        self.disk = disk
        self.settings.setValue("disk", os.path.dirname(path))
        self.tree.clear()  # nothing of the last one stays open
        self.show_disk()

    def build(self, added):
        """The disk as it was opened, with these additions"""
        disk = st_hard.HardDisk(self.original)
        for to, item, replace in added:
            disk.add([item], disk.find(to), replace)
        return disk

    def add(self, paths, to):
        wrong = []
        for path in map(os.path.abspath, paths):
            try:
                item, replace = scan(path), False
                try:
                    disk = self.build(self.added + [(to, item, False)])
                except st_hard.Exists as e:
                    others = "" if item.items is None else f", and any other files of {os.path.basename(path)} that are there"
                    question = f"{e}. Replace it{others}?"
                    if QMessageBox.question(self, TITLE, question) != Buttons.Yes:
                        continue
                    replace = True
                    disk = self.build(self.added + [(to, item, True)])
            except (DiskError, OSError) as e:
                wrong.append(f"{os.path.basename(path)}: {e}")
                continue
            self.added.append((to, item, replace))
            self.disk = disk
        self.show_disk()
        if wrong:
            self.failed("Not added:\n" + "\n".join(wrong))

    def remove(self):
        """Only what was added: files on the Atari's disk are the Atari's business"""
        gone, folders = set(), []
        for row in self.tree.selectedItems():
            e = row.data(0, ENTRY)
            if e.source:
                gone.add(id(e.source))
                if e.items is not None:
                    folders.append(row.data(0, PATH))
        if not gone:
            return

        def rest(items):
            items = [i for i in items if id(i) not in gone]
            for i in items:
                if i.items is not None:
                    i.items = rest(i.items)
            return items

        # What was added to such a folder later goes with it
        added = [a for a in self.added if not any(a[0][: len(f)] == f for f in folders)]
        self.added = [(to, item, replace) for to, item, replace in added if rest([item])]
        self.disk = self.build(self.added)
        self.show_disk()

    def save(self):
        try:
            self.stamp = st_hard.write(self.disk, self.path, self.stamp)
        except (DiskError, OSError) as e:
            QMessageBox.critical(self, TITLE, f"The hard disk wasn't saved, and its file is as it was: {e}")
            return False
        self.original, self.added = bytes(self.disk.data), []
        self.disk = st_hard.HardDisk(self.original)
        self.show_disk()
        self.state.setText(f"Saved {os.path.basename(self.path)}. " + self.state.text())
        return True

    def may_leave(self):
        """Asks about what isn't saved yet"""
        if not self.added:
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
            """Whether anything in there is new"""
            any_new = False
            for e in sorted(folder.items, key=lambda e: (e.items is None, e.name)):
                own = path + (e.name,)
                row = QTreeWidgetItem(parent, [st_hard.shown(e.name), size_text(e.total())])
                row.setData(0, PATH, own)
                row.setData(0, ENTRY, e)
                row.setTextAlignment(1, Qt.AlignmentFlag.AlignRight | Qt.AlignmentFlag.AlignVCenter)
                if e.source:
                    font = row.font(0)
                    font.setBold(True)
                    row.setFont(0, font)
                    name = os.path.basename(e.source.path)
                    row.setText(2, name + (" (shortened)" if name.upper() != st_hard.shown(e.name) else ""))
                    row.setToolTip(2, e.source.path)
                    if name.upper() != st_hard.shown(e.name):
                        row.setToolTip(0, "Shortened: a program that looks for the file by its name won't find it")
                new = e.items is not None and fill(row, e, own)
                row.setExpanded(own in opened or (new and not e.source))
                any_new = any_new or new or bool(e.source)
            return any_new

        for n in range(self.tree.topLevelItemCount()):
            remember(self.tree.topLevelItem(n))
        self.tree.clear()
        if self.disk:
            fill(self.tree, self.disk.root, ())
            used = st_hard.CLUSTERS - len(self.disk.free)
            self.bar.setValue(used)
            self.state.setText(f"{self.disk.free_kb() / 1024:.1f} of {st_hard.CLUSTERS * st_hard.CLUSTER >> 20} MB free.")
        self.stack.setCurrentIndex(1 if self.disk else 0)
        for b in (self.files_button, self.folder_button):
            b.setEnabled(bool(self.disk))
        self.save_button.setEnabled(bool(self.added))
        self.setWindowTitle(TITLE if not self.path else f"{os.path.basename(self.path)}{' (not saved)' if self.added else ''}")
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
        self.remove_button.setEnabled(any(r.data(0, ENTRY).source for r in self.tree.selectedItems()))
        to = "\\".join(map(st_hard.shown, self.chosen_folder()))
        self.target.setText(f"New files go to C:\\{to}" if self.disk else "")

    # ---- Files

    def folder(self, key):
        return self.settings.value(key) or QStandardPaths.writableLocation(QStandardPaths.StandardLocation.HomeLocation)

    def pick_disk(self):
        if self.may_leave():
            path, _ = QFileDialog.getOpenFileName(self, "Open hard disk", self.folder("disk"), IMAGES)
            if path:
                self.open(path)

    def pick_new(self):
        if not self.may_leave():
            return
        path, _ = QFileDialog.getSaveFileName(
            self, "New hard disk", os.path.join(self.folder("disk"), "Hard disk.img"), IMAGES
        )
        if path:
            self.make(path if path.lower().endswith(".img") else path + ".img")

    def make(self, path):
        if os.path.exists(path):  # never lose a full one for an empty one
            return self.failed(f"{path} exists already. Choose another name, or move it away first.")
        try:
            st_hard.write(st_hard.HardDisk.new(), path)
        except (DiskError, OSError) as e:
            return self.failed(f"Not made: {e}")
        self.open(path)

    def pick_files(self):
        to = self.chosen_folder()
        paths, _ = QFileDialog.getOpenFileNames(self, "Add files", self.folder("from"))
        if paths:
            self.settings.setValue("from", os.path.dirname(paths[0]))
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
