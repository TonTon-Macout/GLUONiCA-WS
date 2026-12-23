#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
ESP32 Crash Analyzer
Простая утилита для расшифровки Guru Meditation Error из Serial Monitor.
Положи рядом с platformio.ini и запускай.
"""

import os
import re
import sys
import subprocess
from pathlib import Path

from qtpy.QtWidgets import (
    QApplication, QMainWindow, QWidget, QVBoxLayout, QHBoxLayout,
    QLabel, QComboBox, QPushButton, QTextEdit, QFileDialog,
    QMessageBox, QGroupBox, QFormLayout, QLineEdit, QCheckBox,
    QSplitter, QStatusBar
)
from qtpy.QtCore import Qt, QSettings
from qtpy.QtGui import QFont


class CrashAnalyzer(QMainWindow):
    def __init__(self):
        super().__init__()
        self.setWindowTitle("ESP32 Crash Analyzer")
        self.resize(1400, 800)

        self.project_dir = Path(__file__).resolve().parent
        self.addr2line = None
        self.elf_path = None

        self.settings = QSettings("ESP32CrashAnalyzer", "Settings")

        self._build_ui()
        self._find_addr2line()
        self._load_environments()
        self._restore_settings()

    # ------------------------------------------------------------------
    # UI
    # ------------------------------------------------------------------
    def _build_ui(self):
        central = QWidget()
        self.setCentralWidget(central)
        main_layout = QVBoxLayout(central)

        # --- Верхняя панель: окружение и пути ---
        top_group = QGroupBox("Проект и окружение")
        top_layout = QFormLayout(top_group)

        # Путь к проекту
        path_layout = QHBoxLayout()
        self.project_edit = QLineEdit(str(self.project_dir))
        self.project_edit.setReadOnly(True)
        btn_browse = QPushButton("Выбрать папку…")
        btn_browse.clicked.connect(self._browse_project)
        path_layout.addWidget(self.project_edit)
        path_layout.addWidget(btn_browse)
        top_layout.addRow("Папка проекта:", path_layout)

        # Окружение
        env_layout = QHBoxLayout()
        self.env_combo = QComboBox()
        self.env_combo.currentTextChanged.connect(self._on_env_changed)
        btn_refresh = QPushButton("Обновить")
        btn_refresh.clicked.connect(self._load_environments)
        env_layout.addWidget(self.env_combo, 1)
        env_layout.addWidget(btn_refresh)
        top_layout.addRow("Окружение [env:]:", env_layout)

        # ELF
        elf_layout = QHBoxLayout()
        self.elf_edit = QLineEdit()
        self.elf_edit.setPlaceholderText("firmware.elf будет найден автоматически")
        btn_elf = QPushButton("Выбрать ELF…")
        btn_elf.clicked.connect(self._browse_elf)
        elf_layout.addWidget(self.elf_edit, 1)
        elf_layout.addWidget(btn_elf)
        top_layout.addRow("ELF-файл:", elf_layout)

        # addr2line
        addr_layout = QHBoxLayout()
        self.addr2line_edit = QLineEdit()
        self.addr2line_edit.setPlaceholderText("Ищется автоматически…")
        btn_addr = QPushButton("Выбрать…")
        btn_addr.clicked.connect(self._browse_addr2line)
        addr_layout.addWidget(self.addr2line_edit, 1)
        addr_layout.addWidget(btn_addr)
        top_layout.addRow("addr2line:", addr_layout)

        main_layout.addWidget(top_group)

        # --- Основная часть: лог и результат ---
        splitter = QSplitter(Qt.Vertical)

        # Ввод лога
        log_group = QGroupBox("Вставь сюда полный вывод из Serial Monitor")
        log_layout = QVBoxLayout(log_group)
        self.log_edit = QTextEdit()
        self.log_edit.setPlaceholderText(
            "Guru Meditation Error: Core 1 panic'ed (IllegalInstruction).\n"
            "PC      : 0x400d988f\n"
            "Backtrace:\n"
            "0x400d988f:0x3ffb1c40\n"
            "0x400fed1c:0x3ffb1c60\n"
            "..."
        )
        self.log_edit.setFont(QFont("Consolas", 10))
        log_layout.addWidget(self.log_edit)

        btn_layout = QHBoxLayout()
        self.btn_analyze = QPushButton("🔍 Расшифровать")
        self.btn_analyze.setStyleSheet("font-weight: bold; padding: 8px;")
        self.btn_analyze.clicked.connect(self._analyze)
        btn_clear = QPushButton("Очистить")
        btn_clear.clicked.connect(self._clear_all)
        btn_layout.addWidget(self.btn_analyze)
        btn_layout.addWidget(btn_clear)
        btn_layout.addStretch()
        log_layout.addLayout(btn_layout)

        splitter.addWidget(log_group)

        # Результат: расшифровка слева, цепочка вызовов справа
        result_group = QGroupBox("Результат расшифровки")
        result_layout = QVBoxLayout(result_group)

        result_splitter = QSplitter(Qt.Horizontal)

        # Полный вывод addr2line
        result_text_widget = QWidget()
        result_text_layout = QVBoxLayout(result_text_widget)
        result_text_layout.setContentsMargins(0, 0, 0, 0)

        self.result_edit = QTextEdit()
        self.result_edit.setReadOnly(True)
        self.result_edit.setFont(QFont("Consolas", 10))
        result_text_layout.addWidget(self.result_edit)

        # Краткая цепочка вызовов
        callstack_group = QGroupBox("Цепочка вызовов")
        callstack_layout = QVBoxLayout(callstack_group)

        self.callstack_edit = QTextEdit()
        self.callstack_edit.setReadOnly(True)
        self.callstack_edit.setFont(QFont("Consolas", 10))
        self.callstack_edit.setAcceptRichText(True)
        self.callstack_edit.setPlaceholderText(
            "После расшифровки здесь появится цепочка функций, "
            "которые привели к месту сбоя."
        )
        callstack_layout.addWidget(self.callstack_edit)

        result_splitter.addWidget(result_text_widget)
        result_splitter.addWidget(callstack_group)
        result_splitter.setSizes([700, 400])

        result_layout.addWidget(result_splitter)

        btn_copy = QPushButton("📋 Копировать результат")
        btn_copy.clicked.connect(self._copy_result)
        result_layout.addWidget(btn_copy)

        splitter.addWidget(result_group)
        splitter.setSizes([400, 350])

        main_layout.addWidget(splitter)

        # Статусбар
        self.status = QStatusBar()
        self.setStatusBar(self.status)
        self.status.showMessage("Готов")

        # Опции
        options = QHBoxLayout()
        self.chk_inline = QCheckBox("Показывать inline-функции (-i)")
        self.chk_inline.setChecked(True)
        options.addWidget(self.chk_inline)
        options.addStretch()
        main_layout.addLayout(options)

    # ------------------------------------------------------------------
    # Поиск инструментов
    # ------------------------------------------------------------------
    def _find_addr2line(self):
        """Ищем xtensa-esp32-elf-addr2line.exe в пакетах PlatformIO"""
        home = Path.home()
        candidates = [
            home / ".platformio" / "packages" / "toolchain-xtensa-esp32" / "bin" / "xtensa-esp32-elf-addr2line.exe",
            home / ".platformio" / "packages" / "toolchain-xtensa-esp32s2" / "bin" / "xtensa-esp32s2-elf-addr2line.exe",
            home / ".platformio" / "packages" / "toolchain-xtensa-esp32s3" / "bin" / "xtensa-esp32s3-elf-addr2line.exe",
            home / ".platformio" / "packages" / "toolchain-riscv32-esp" / "bin" / "riscv32-esp-elf-addr2line.exe",
        ]

        packages = home / ".platformio" / "packages"
        if packages.exists():
            for p in packages.rglob("xtensa-esp*-elf-addr2line.exe"):
                candidates.insert(0, p)
            for p in packages.rglob("riscv32-esp-elf-addr2line.exe"):
                candidates.insert(0, p)

        for path in candidates:
            if path.exists():
                self.addr2line = str(path)
                self.addr2line_edit.setText(self.addr2line)
                self.status.showMessage(f"addr2line найден: {path.name}")
                return

        self.addr2line_edit.setText("")
        self.status.showMessage("⚠ addr2line не найден автоматически")

    def _load_environments(self):
        self.env_combo.clear()
        ini_path = self.project_dir / "platformio.ini"
        if not ini_path.exists():
            self.status.showMessage("platformio.ini не найден")
            return

        text = ini_path.read_text(encoding="utf-8", errors="ignore")
        envs = re.findall(r"^\[env:([^\]]+)\]", text, re.MULTILINE)

        if not envs:
            self.status.showMessage("Окружения [env:...] не найдены")
            return

        self.env_combo.addItems(envs)

        last = self.settings.value("last_env", "")
        if last in envs:
            self.env_combo.setCurrentText(last)
        else:
            self.env_combo.setCurrentIndex(0)

        self._on_env_changed(self.env_combo.currentText())

    def _on_env_changed(self, env_name: str):
        if not env_name:
            return
        build_dir = self.project_dir / ".pio" / "build" / env_name
        elf = build_dir / "firmware.elf"
        if elf.exists():
            self.elf_path = str(elf)
            self.elf_edit.setText(self.elf_path)
            self.status.showMessage(f"ELF найден: {elf.name}")
        else:
            self.elf_path = None
            self.elf_edit.setText("")
            self.status.showMessage(f"firmware.elf для [{env_name}] не найден (собери проект)")

        self.settings.setValue("last_env", env_name)

    # ------------------------------------------------------------------
    # Диалоги выбора
    # ------------------------------------------------------------------
    def _browse_project(self):
        path = QFileDialog.getExistingDirectory(self, "Выбери папку проекта (где platformio.ini)")
        if path:
            self.project_dir = Path(path)
            self.project_edit.setText(str(self.project_dir))
            self._load_environments()

    def _browse_elf(self):
        path, _ = QFileDialog.getOpenFileName(
            self, "Выбери firmware.elf",
            str(self.project_dir / ".pio" / "build"),
            "ELF files (*.elf);;All files (*)"
        )
        if path:
            self.elf_path = path
            self.elf_edit.setText(path)

    def _browse_addr2line(self):
        path, _ = QFileDialog.getOpenFileName(
            self, "Выбери xtensa-esp32-elf-addr2line.exe",
            str(Path.home() / ".platformio" / "packages"),
            "Executable (*.exe);;All files (*)"
        )
        if path:
            self.addr2line = path
            self.addr2line_edit.setText(path)

    # ------------------------------------------------------------------
    # Основная логика
    # ------------------------------------------------------------------
    def _extract_addresses(self, text: str) -> list:
        """
        Извлекает адреса ТОЛЬКО из секции Backtrace.
        Не берёт адреса из регистров (PC/A0/A1...), LBEG, LEND и т.п.
        """
        addresses = []

        # Ищем секцию Backtrace
        bt_match = re.search(
            r"Backtrace\s*:?\s*(.*?)(?=\n\s*\n|\n[A-Z][a-z].*:|\Z)",
            text,
            re.DOTALL | re.IGNORECASE,
        )

        if bt_match:
            bt_block = bt_match.group(1)
        else:
            bt_block = text

        # Берём только адрес кода (левая часть до двоеточия)
        for m in re.finditer(r"(0x[0-9a-fA-F]{8,})(?::0x[0-9a-fA-F]+)?", bt_block):
            addr = m.group(1).lower()
            if addr not in addresses:
                addresses.append(addr)

        # Если Backtrace пустой — берём только PC
        if not addresses:
            pc_match = re.search(r"PC\s*:\s*(0x[0-9a-fA-F]+)", text, re.IGNORECASE)
            if pc_match:
                addresses.append(pc_match.group(1).lower())

        return addresses

    def _build_call_stack(self, addr2line_output: str) -> str:
        """
        Строит цветную HTML-цепочку вызовов.

        Порядок в Backtrace ESP32:
          первый адрес  → место сбоя
          последующие   → вызывающие функции

        Разворачиваем для удобства:
          сверху — внешняя функция (setup/loop/...)
          снизу  — функция, в которой произошёл сбой
        """
        frames = []

        for raw_line in addr2line_output.splitlines():
            line = raw_line.strip()
            if not line:
                continue

            # Убираем префикс адреса: "0x400d988f: "
            line = re.sub(r"^0x[0-9a-fA-F]+\s*:\s*", "", line)

            # Убираем "(inlined by) "
            is_inline = False
            if line.lower().startswith("(inlined by)"):
                is_inline = True
                line = re.sub(r"^\(inlined by\)\s*", "", line, flags=re.IGNORECASE)

            # Формат: function_name at file:line
            if " at " in line:
                func_part, loc_part = line.rsplit(" at ", 1)
                func_part = func_part.strip()
                loc_part = loc_part.strip()
            else:
                func_part = line.strip()
                loc_part = ""

            if not func_part or func_part.startswith("??"):
                continue

            # Цвета:
            #   название функции — яркий синий
            #   файл:строка     — приглушённый серый
            #   inline          — фиолетовый
            func_html = f'<span style="color:#1565c0; font-weight:600;">{func_part}</span>'
            if loc_part:
                loc_html = f'  <span style="color:#9e9e9e;">→  {loc_part}</span>'
            else:
                loc_html = ""

            if is_inline:
                display = (
                    f'<span style="color:#7b1fa2;">    ↳ (inline)</span> '
                    f'{func_html}{loc_html}'
                )
            else:
                display = f'{func_html}{loc_html}'

            if not frames or frames[-1] != display:
                frames.append(display)

        if not frames:
            return (
                '<span style="color:#c62828;">Не удалось построить цепочку вызовов.<br>'
                "Проверь, что выбран ELF именно от этой прошивки<br>"
                "и в выводе addr2line есть имена функций.</span>"
            )

        # Разворачиваем: от внешней функции → к месту сбоя
        frames.reverse()

        arrow = '<div style="color:#bdbdbd; margin:3px 0 3px 16px;">↓</div>'
        return arrow.join(frames)

    def _analyze(self):
        log = self.log_edit.toPlainText().strip()
        if not log:
            QMessageBox.warning(self, "Нет данных", "Вставь лог из Serial Monitor")
            return

        addr2line = self.addr2line_edit.text().strip() or self.addr2line
        elf = self.elf_edit.text().strip() or self.elf_path

        if not addr2line or not Path(addr2line).exists():
            QMessageBox.critical(self, "Ошибка", "addr2line не найден.\nУкажи путь вручную.")
            return
        if not elf or not Path(elf).exists():
            QMessageBox.critical(self, "Ошибка", "firmware.elf не найден.\nСобери проект или укажи путь вручную.")
            return

        addresses = self._extract_addresses(log)
        if not addresses:
            QMessageBox.warning(self, "Адреса не найдены", "Не удалось извлечь адреса из лога.")
            return

        cmd = [addr2line, "-pfiaC"]
        if self.chk_inline.isChecked():
            cmd.append("-i")
        cmd += ["-e", elf] + addresses

        self.status.showMessage("Расшифровываю…")
        QApplication.processEvents()

        try:
            result = subprocess.run(
                cmd,
                capture_output=True,
                text=True,
                encoding="utf-8",
                errors="replace",
                timeout=15
            )
            output = result.stdout.strip()
            if result.returncode != 0 and result.stderr:
                output += "\n\n--- stderr ---\n" + result.stderr

            if not output:
                output = "addr2line ничего не вернул. Проверь, что ELF соответствует прошивке."

            header = (
                f"Окружение: {self.env_combo.currentText()}\n"
                f"ELF: {Path(elf).name}\n"
                f"Адреса из Backtrace: {', '.join(addresses)}\n"
                f"{'─' * 60}\n\n"
            )
            self.result_edit.setPlainText(header + output)

            # Цветная цепочка
            self.callstack_edit.setHtml(self._build_call_stack(output))

            self.status.showMessage(f"Готово. Адресов из Backtrace: {len(addresses)}")

        except subprocess.TimeoutExpired:
            QMessageBox.critical(self, "Ошибка", "addr2line завис (timeout)")
        except Exception as e:
            QMessageBox.critical(self, "Ошибка", str(e))

    def _clear_all(self):
        self.log_edit.clear()
        self.result_edit.clear()
        self.callstack_edit.clear()
        self.status.showMessage("Очищено")

    def _copy_result(self):
        # Копируем и обычный текст, и цепочку
        text = self.result_edit.toPlainText()
        callstack_plain = self.callstack_edit.toPlainText()
        if callstack_plain:
            text += "\n\n=== Цепочка вызовов ===\n" + callstack_plain
        if text:
            QApplication.clipboard().setText(text)
            self.status.showMessage("Результат скопирован в буфер обмена")

    def _restore_settings(self):
        geom = self.settings.value("geometry")
        if geom:
            self.restoreGeometry(geom)

    def closeEvent(self, event):
        self.settings.setValue("geometry", self.saveGeometry())
        super().closeEvent(event)


def main():
    app = QApplication(sys.argv)
    app.setStyle("Fusion")

    window = CrashAnalyzer()
    window.show()

    sys.exit(app.exec())


if __name__ == "__main__":
    main()
