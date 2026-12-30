#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Retro_Metro contributors
#
# SPDX-License-Identifier: MIT

"""st_disk.py with a window: drop files and folders on it, and save them as an
Atari ST floppy disk image (.st) for /roms/atarist on the card.

    st_disk_gui.py [FILE_OR_FOLDER ...]

Needs Qt for Python (PySide6), in an environment of its own, for example:

    python3 -m venv ~/st_disk_env
    ~/st_disk_env/bin/pip install PySide6-Essentials
    ~/st_disk_env/bin/python extras/tools/st_disk_gui.py
"""

import os
import sys

import st_disk

try:
    from PySide6.QtCore import QSettings, QStandardPaths, Qt
    from PySide6.QtWidgets import (
        QApplication,
        QComboBox,
        QFileDialog,
        QHBoxLayout,
        QHeaderView,
        QLabel,
        QLineEdit,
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
    sys.exit("st_disk_gui: Qt for Python is missing.\n" + __doc__[__doc__.index("Needs") :].rstrip())

HINT = "<h3>Drop files and folders here</h3>or choose them with the buttons above"


def size_text(size):
    return f"{size} bytes" if size < 1024 else f"{(size + 512) // 1024} KB"


def total(item):
    return item.size if item.items is None else sum(total(i) for i in item.items)


class Tree(QTreeWidget):
    def __init__(self, remove):
        super().__init__()
        self.remove = remove

    def keyPressEvent(self, event):
        if event.key() in (Qt.Key.Key_Delete, Qt.Key.Key_Backspace):
            self.remove()
        else:
            super().keyPressEvent(event)


class Window(QWidget):
    def __init__(self):
        super().__init__()
        self.items, self.settings = [], QSettings("Retro_Metro", "st_disk")
        self.setWindowTitle("Atari ST disk")
        self.setAcceptDrops(True)
        self.resize(640, 520)

        self.remove_button = self.button("Remove", self.remove)
        self.clear_button = self.button("Clear", self.clear)
        top = QHBoxLayout()
        top.addWidget(self.button("Add files…", self.pick_files))
        top.addWidget(self.button("Add folder…", self.pick_folder))
        top.addStretch()
        top.addWidget(self.remove_button)
        top.addWidget(self.clear_button)

        hint = QLabel(HINT)
        hint.setAlignment(Qt.AlignmentFlag.AlignCenter)
        self.tree = Tree(self.remove)
        self.tree.setHeaderLabels(["File", "Name on the disk", "Size"])
        self.tree.setSelectionMode(QTreeWidget.SelectionMode.ExtendedSelection)
        self.tree.header().setStretchLastSection(False)
        self.tree.header().setSectionResizeMode(0, QHeaderView.ResizeMode.Stretch)
        self.tree.setColumnWidth(1, 150)
        self.tree.itemSelectionChanged.connect(self.selected)
        self.stack = QStackedWidget()
        self.stack.addWidget(hint)
        self.stack.addWidget(self.tree)

        self.label = QLineEdit(maxLength=11, placeholderText="none")
        self.label.textChanged.connect(self.check)
        self.size = QComboBox()
        self.size.addItem("as needed", None)
        for size in sorted(st_disk.TRACK_SECTORS):
            self.size.addItem(f"{size} KB", size)
        self.size.currentIndexChanged.connect(self.check)
        self.save_button = self.button("Save disk…", self.save)
        self.save_button.setDefault(True)
        bottom = QHBoxLayout()
        bottom.addWidget(QLabel("Disk name"))
        bottom.addWidget(self.label)
        bottom.addWidget(QLabel("Size"))
        bottom.addWidget(self.size)
        bottom.addStretch()
        bottom.addWidget(self.save_button)

        self.bar = QProgressBar(textVisible=False)
        self.state = QLabel(wordWrap=True)
        layout = QVBoxLayout(self)
        layout.addLayout(top)
        layout.addWidget(self.stack, 1)
        layout.addWidget(self.bar)
        layout.addWidget(self.state)
        layout.addLayout(bottom)
        self.show_items()

    def button(self, text, action):
        b = QPushButton(text)
        b.clicked.connect(lambda: action())
        return b

    # ---- What is on the disk

    def add(self, paths):
        wrong = []
        for path in map(os.path.abspath, paths):
            try:
                item = st_disk.scan(path)
            except (st_disk.DiskError, OSError) as e:
                wrong.append(str(e))
                continue
            self.items = [i for i in self.items if i.path != path] + [item]  # again: as it is now
        self.items.sort(key=lambda i: os.path.basename(i.path).upper())
        self.show_items()
        if wrong:
            QMessageBox.warning(self, "Atari ST disk", "Not added:\n" + "\n".join(wrong))

    def remove(self):
        gone = {id(row.data(0, Qt.ItemDataRole.UserRole)) for row in self.tree.selectedItems()}

        def rest(items):
            items = [i for i in items if id(i) not in gone]
            for i in items:
                if i.items is not None:
                    i.items = rest(i.items)
            return items

        self.items = rest(self.items)
        self.show_items()

    def clear(self):
        self.items = []
        self.show_items()

    def show_items(self):
        st_disk.name_items(self.items)
        opened = set()

        def remember(row):
            if row.isExpanded():
                opened.add(id(row.data(0, Qt.ItemDataRole.UserRole)))
            for n in range(row.childCount()):
                remember(row.child(n))

        def fill(parent, items):
            for i in items:
                row = QTreeWidgetItem(parent, [os.path.basename(i.path), st_disk.readable(i.name), size_text(total(i))])
                row.setData(0, Qt.ItemDataRole.UserRole, i)
                row.setTextAlignment(2, Qt.AlignmentFlag.AlignRight | Qt.AlignmentFlag.AlignVCenter)
                row.setToolTip(0, i.path)
                if st_disk.readable(i.name) != os.path.basename(i.path).upper():
                    font = row.font(1)
                    font.setBold(True)
                    row.setFont(1, font)
                    row.setToolTip(1, "Shortened: a program that looks for the file by its name won't find it")
                if i.items is not None:
                    fill(row, i.items)
                    row.setExpanded(id(i) in opened)

        for n in range(self.tree.topLevelItemCount()):
            remember(self.tree.topLevelItem(n))
        self.tree.clear()
        fill(self.tree, self.items)
        self.stack.setCurrentIndex(1 if self.items else 0)
        self.clear_button.setEnabled(bool(self.items))
        self.selected()
        self.check()

    def selected(self):
        self.remove_button.setEnabled(bool(self.tree.selectedItems()))

    def check(self):
        size, error = self.size.currentData() or max(st_disk.TRACK_SECTORS), ""
        try:
            size, _ = st_disk.fit(self.items, self.size.currentData(), self.label.text())
        except st_disk.DiskError as e:
            error = str(e)[0].upper() + str(e)[1:] + "."
        need, room = sum(i.clusters() for i in self.items), st_disk.room(size)
        self.bar.setRange(0, room)
        self.bar.setValue(min(need, room))
        text = error or f"{need} of {room} KB used on a disk of {size} KB."
        if size > 720 and not error:
            text += " Retro_Metro reads it, but other emulators and real drives may not."
        self.state.setText(text if self.items else "")
        self.state.setStyleSheet("color: #d33a2c" if error else "")
        self.save_button.setEnabled(bool(self.items) and not error)

    # ---- Files

    def folder(self, key):
        return self.settings.value(key) or QStandardPaths.writableLocation(QStandardPaths.StandardLocation.HomeLocation)

    def pick_files(self):
        paths, _ = QFileDialog.getOpenFileNames(self, "Add files", self.folder("from"))
        if paths:
            self.settings.setValue("from", os.path.dirname(paths[0]))
            self.add(paths)

    def pick_folder(self):
        path = QFileDialog.getExistingDirectory(self, "Add folder", self.folder("from"))
        if path:
            self.settings.setValue("from", os.path.dirname(path))
            self.add([path])

    def save(self):
        first = self.items[0]
        name = os.path.basename(first.path)
        name = (name if first.items is not None else os.path.splitext(name)[0]) + ".st"
        path, _ = QFileDialog.getSaveFileName(
            self, "Save disk", os.path.join(self.folder("to"), name), "Atari ST disk (*.st)"
        )
        if path:
            self.write(path if path.lower().endswith(".st") else path + ".st")

    def write(self, path):
        try:
            image, size, _ = st_disk.make(self.items, self.size.currentData(), self.label.text())
            with open(path, "wb") as f:
                f.write(image)
        except (st_disk.DiskError, OSError) as e:
            QMessageBox.critical(self, "Atari ST disk", f"The disk wasn't saved: {e}")
            return self.check()
        self.settings.setValue("to", os.path.dirname(path))
        self.state.setText(f"Saved {os.path.basename(path)}, {size} KB. Copy it to /roms/atarist on the card.")

    def dragEnterEvent(self, event):
        if any(u.isLocalFile() for u in event.mimeData().urls()):
            event.acceptProposedAction()

    def dropEvent(self, event):
        paths = [u.toLocalFile() for u in event.mimeData().urls() if u.isLocalFile()]
        event.acceptProposedAction()
        self.add(paths)


def main():
    app = QApplication(sys.argv)
    app.setApplicationDisplayName("Atari ST disk")
    window = Window()
    window.show()
    if app.arguments()[1:]:
        window.add(app.arguments()[1:])
    return app.exec()


if __name__ == "__main__":
    sys.exit(main())
