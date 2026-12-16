import argparse
import signal

from PyQt6.QtWidgets import (
    QApplication, QButtonGroup, QHBoxLayout, QMainWindow, QPushButton, QSpinBox,
    QVBoxLayout, QWidget, QLabel,
)
from PyQt6.QtGui import QKeySequence, QShortcut
from PyQt6.QtCore import Qt, QTimer, pyqtSignal
import sys

import serial

from rtu_server.server import ModbusRtuUIServer, RegisterUpdate, UpdateCallback
from rtu_server.registers import (
    CONFIG_REGISTER_MAP, CONTROL_MODE_MANUAL, CONTROL_MODES, REGISTER_MAP, Register,
    config_setpoint_unit, title_of,
)
from rtu_server.__main__ import MODE_BY_NAME, add_config_args
from rtu_server.data_logger import CsvDataLogger, default_log_path

PORT = '/dev/ttyUSB0' # 'COMXXX' on Windows
# PORT = None
BAUDRATE = 9600
PARITY = serial.PARITY_NONE
STOPBITS = 2

SLAVE_ID = 10
BLOCK = 'ui'
START_ADDR = 0
NUM_REGS = 20

LOG_DIR = 'logs'
LOG_FIELDS = ('setpoint', 'pressure')

VALUE_FONT_PT = 48
STATUS_FONT_PT = 24
STATUS_COLOR_CONNECTED = "#2e7d32"
STATUS_COLOR_WAITING = "#e65100"
CONTROL_FONT_PT = 32
SETPOINT_STEPS = (1, 10)            # -/+ button step sizes
SETPOINT_MAX_PA = 0xFFFF            # config setpoint is an unsigned 16-bit register
SETPOINT_MAX_PWM = 100


def parity_from_string(parity_str):
    if parity_str == 'none':
        return serial.PARITY_NONE
    elif parity_str == 'even':
        return serial.PARITY_EVEN
    elif parity_str == 'odd':
        return serial.PARITY_ODD
    else:
        raise ValueError(f"Invalid parity value: {parity_str}")

class Header(QWidget):
    def __init__(self, parent=None):
        super().__init__(parent)
        # root_layout.addWidget(header_bar)
        self.setObjectName("header_bar")
        header_layout = QHBoxLayout(self)

        self.setAttribute(Qt.WidgetAttribute.WA_StyledBackground, True)
        self.setFixedHeight(128)

        # Serial connection status, updated through show_status()
        self.status_label = QLabel()
        set_font_size(self.status_label, STATUS_FONT_PT)
        header_layout.addWidget(self.status_label)
        header_layout.addStretch(1)

        exit_button = QPushButton("Exit")
        exit_button.clicked.connect(QApplication.quit)

        header_layout.addWidget(exit_button)

    def show_status(self, connected: bool, message: str) -> None:
        color = STATUS_COLOR_CONNECTED if connected else STATUS_COLOR_WAITING
        self.status_label.setText(f"\u25cf {message}")
        self.status_label.setStyleSheet(f"color: {color};")

class ContentArea(QWidget):
    def __init__(self, parent=None):
        super().__init__(parent)
        self.setObjectName("content_area")

        container_layout = QHBoxLayout(self)

        self.labels = {}    # register name -> QLabel
        self.titles = {}    # register name -> text before the value

        # for name, title in [("pressure", "Pressure"), ("setpoint", "Setpoint"), ("pwm", "PWM")]:
        for name, register in REGISTER_MAP.items():
            title = title_of(name, register)
            label = QLabel(f"{title}: -")
            font = label.font()
            font.setPointSize(VALUE_FONT_PT)
            label.setFont(font)
            label.setAlignment(Qt.AlignmentFlag.AlignCenter | Qt.AlignmentFlag.AlignLeft)
            container_layout.addWidget(label)
            self.labels[name] = label
            self.titles[name] = title

        # # === pressure label ===
        # pressure_label = QLabel("Pressure:")
        # font = pressure_label.font()
        # font.setPointSize(48)
        # pressure_label.setFont(font)
        # pressure_label.setAlignment(Qt.AlignmentFlag.AlignCenter |
        #                             Qt.AlignmentFlag.AlignLeft)
        # container_layout.addWidget(pressure_label)


        # # === setpoint label ===

        # setpoint_label = QLabel("Setpoint:")
        # font = setpoint_label.font()
        # font.setPointSize(48)
        # setpoint_label.setFont(font)
        # setpoint_label.setAlignment(Qt.AlignmentFlag.AlignCenter |
        #                             Qt.AlignmentFlag.AlignLeft)
        # container_layout.addWidget(setpoint_label)


        # # === pwm label ===
        # pwm_label = QLabel("PWM:")
        # font = pwm_label.font()
        # font.setPointSize(48)
        # pwm_label.setFont(font)
        # pwm_label.setAlignment(Qt.AlignmentFlag.AlignCenter |
        #                             Qt.AlignmentFlag.AlignLeft)
        # container_layout.addWidget(pwm_label)
        

def set_font_size(widget: QWidget, size: int) -> None:
    font = widget.font()
    font.setPointSize(size)
    widget.setFont(font)


class ConfigPanel(QWidget):
    """Controls for the config (input) registers. The client can only read them."""

    def __init__(self, rtu_server: ModbusRtuUIServer, parent=None):
        super().__init__(parent)
        self.setObjectName("config_panel")
        self.rtu_server = rtu_server

        layout = QHBoxLayout(self)

        # === mode selector: one checkable button per mode ===
        mode_title = QLabel(f"{title_of('mode', CONFIG_REGISTER_MAP['mode'])}:")
        set_font_size(mode_title, CONTROL_FONT_PT)
        layout.addWidget(mode_title)

        self.mode_group = QButtonGroup(self)
        self.mode_group.setExclusive(True)
        for value, name in CONTROL_MODES.items():
            button = QPushButton(name)
            button.setCheckable(True)
            button.setMinimumHeight(96)
            set_font_size(button, CONTROL_FONT_PT)
            self.mode_group.addButton(button, value)
            layout.addWidget(button)
        self.mode_group.idClicked.connect(self._on_mode_clicked)

        layout.addSpacing(48)

        # === config setpoint: big -/+ buttons for touch, spinbox for typing ===
        # sp_title = QLabel(f"{title_of('config_setpoint', CONFIG_REGISTER_MAP['config_setpoint'])}:")
        # set_font_size(sp_title, CONTROL_FONT_PT)
        # layout.addWidget(sp_title)

        # for step in reversed(SETPOINT_STEPS):
        #     layout.addWidget(self._step_button(-step))

        # self.setpoint_box = QSpinBox()
        # self.setpoint_box.setMinimumHeight(96)
        # self.setpoint_box.setMinimumWidth(260)
        # self.setpoint_box.setAlignment(Qt.AlignmentFlag.AlignCenter)
        # self.setpoint_box.setButtonSymbols(QSpinBox.ButtonSymbols.NoButtons)
        # # Only commit on Enter / focus loss, so typing "250" doesn't publish 2 and 25 first
        # self.setpoint_box.setKeyboardTracking(False)
        # set_font_size(self.setpoint_box, CONTROL_FONT_PT)
        # self.setpoint_box.valueChanged.connect(self._on_setpoint_changed)
        # layout.addWidget(self.setpoint_box)

        # for step in SETPOINT_STEPS:
        #     layout.addWidget(self._step_button(step))

        # layout.addStretch(1)

        # Show the values the server starts with (from --mode / --config-setpoint)
        config = rtu_server.get_config()
        self.show_mode(int(config["mode"][0]))
        # self.show_setpoint(int(config["config_setpoint"][0]))

    def _step_button(self, step: int) -> QPushButton:
        button = QPushButton(f"{step:+d}")
        button.setMinimumSize(96, 96)
        set_font_size(button, CONTROL_FONT_PT)
        # button.clicked.connect(lambda: self.setpoint_box.setValue(self.setpoint_box.value() + step))
        return button

    def _on_mode_clicked(self, mode: int) -> None:
        self.rtu_server.set_config("mode", mode)

    def _on_setpoint_changed(self, value: int) -> None:
        self.rtu_server.set_config("config_setpoint", value)

    def show_mode(self, mode: int) -> None:
        """Reflect the mode in the widgets, without writing it back to the server."""
        button = self.mode_group.button(mode)
        if button is not None:
            button.setChecked(True)
        manual = mode == CONTROL_MODE_MANUAL
        # self.setpoint_box.blockSignals(True)
        # self.setpoint_box.setRange(0, SETPOINT_MAX_PWM if manual else SETPOINT_MAX_PA)
        # self.setpoint_box.setSuffix(f" {config_setpoint_unit(mode)}")
        # self.setpoint_box.blockSignals(False)
        # The range change may have clamped the value; publish the clamped value
        self._sync_setpoint_to_server()

    def show_setpoint(self, value: int) -> None:
        # self.setpoint_box.blockSignals(True)
        # self.setpoint_box.setValue(value)
        # self.setpoint_box.blockSignals(False)
        self._sync_setpoint_to_server()

    def _sync_setpoint_to_server(self) -> None:
        current = self.rtu_server.get_config()["config_setpoint"][0]
        # if current != self.setpoint_box.value():
        #     self.rtu_server.set_config("config_setpoint", self.setpoint_box.value())

    def on_register_update(self, update: RegisterUpdate) -> None:
        if update.name == "mode":
            self.show_mode(int(update.value))
        # elif update.name == "config_setpoint" and update.value != self.setpoint_box.value():
        #     self.show_setpoint(int(update.value))


class MainWindow(QMainWindow):
    # Server callbacks run on the Modbus thread; Qt widgets may only be touched
    # on the GUI thread, so updates are passed through a queued signal.
    register_updated = pyqtSignal(object)
    status_changed = pyqtSignal(bool, str)

    def __init__(self, rtu_server: ModbusRtuUIServer):
        super().__init__()
        # root window setup
        self.setWindowTitle("PyQt6 Demo")
        self.showMaximized()
        # self.showFullScreen()

        root_widget = QWidget()
        root_layout = QVBoxLayout()
        root_widget.setLayout(root_layout)

        self.setCentralWidget(root_widget)

        # header bar layout

        header_bar = Header(root_widget)
        self.header_bar = header_bar
        root_layout.addWidget(header_bar)


        # content area layout

        content_area = ContentArea(root_widget)
        self.content_area = content_area
        root_layout.addWidget(content_area)

        # config panel layout

        config_panel = ConfigPanel(rtu_server, root_widget)
        self.config_panel = config_panel
        root_layout.addWidget(config_panel)


        QShortcut(Qt.Key.Key_Escape, self, member=lambda: self.close())
        # Ctrl+C in the window quits like Ctrl+C in the terminal does
        QShortcut(QKeySequence("Ctrl+C"), self, member=QApplication.quit)

        self.register_updated.connect(self._apply_register_update, Qt.ConnectionType.QueuedConnection)
        self.status_changed.connect(self.header_bar.show_status, Qt.ConnectionType.QueuedConnection)

    def on_status_change(self, connected: bool, message: str):
        """Server connection callback, may be called from any thread."""
        self.status_changed.emit(connected, message)

    def on_register_update(self, update: RegisterUpdate):
        """Server callback, may be called from any thread."""
        self.register_updated.emit(update)

    def _apply_register_update(self, update: RegisterUpdate):
        if update.name in CONFIG_REGISTER_MAP:
            self.config_panel.on_register_update(update)
            return
        label = self.content_area.labels.get(update.name)
        if label:
            title = self.content_area.titles.get(update.name, update.name)
            label.setText(f"{title}: {update.value} {update.unit}")


def install_quit_on_signals(app: QApplication) -> QTimer:
    """Quit cleanly on SIGINT (Ctrl+C in the terminal) and SIGTERM.

    Python runs signal handlers only between bytecodes, and while app.exec() is
    inside Qt's C++ event loop no Python runs at all. A no-op timer hands control
    back to the interpreter periodically so the handler gets a chance to run.
    The returned timer must be kept alive.
    """
    def handler(signum, frame):
        print(f"\nReceived {signal.Signals(signum).name}, shutting down...")
        app.quit()
    signal.signal(signal.SIGINT, handler)
    signal.signal(signal.SIGTERM, handler)

    timer = QTimer()
    timer.timeout.connect(lambda: None)
    timer.start(200)
    return timer


def main():
    parser = argparse.ArgumentParser()

    parser.add_argument("-p", "--port", help="Serial port to use (default: /dev/ttyUSB0)", default=PORT)
    parser.add_argument("-b", "--baudrate", help="Baud rate (default: 9600)", type=int, default=BAUDRATE)
    parser.add_argument("--parity", help="Parity (default: none)", choices=['none', 'even', 'odd'], default='none')
    parser.add_argument("--stopbits", help="Stop bits (default: 2)", type=int, choices=[1, 2], default=STOPBITS)
    parser.add_argument("--slave-id", help="Slave ID (default: 10)", type=int, default=SLAVE_ID)
    parser.add_argument("--log-dir", help=f"Directory for CSV logs (default: {LOG_DIR})", default=LOG_DIR)
    parser.add_argument("--log-file", help="Explicit CSV path (overrides --log-dir)", default=None)
    parser.add_argument("--no-log", help="Disable CSV data logging", action="store_true")
    add_config_args(parser)


    args = parser.parse_args()

    rtu_server = ModbusRtuUIServer(
        port=args.port,
        slave_id=args.slave_id,
        block=BLOCK,
        start_addr=START_ADDR,
        num_regs=NUM_REGS,
        baudrate=args.baudrate,
        parity=parity_from_string(args.parity),
        stopbits=args.stopbits,
        initial_config={"mode": MODE_BY_NAME[args.mode], "config_setpoint": args.config_setpoint},
    )

    data_logger = None
    if not args.no_log:
        log_path = args.log_file or default_log_path(args.log_dir)
        data_logger = CsvDataLogger(log_path, fields=LOG_FIELDS)
        rtu_server.subscribe(data_logger)
        print(f"Logging {', '.join(LOG_FIELDS)} to {data_logger.path}")


    rtu_server.start()

    app = QApplication(sys.argv)
    signal_timer = install_quit_on_signals(app)
    window = MainWindow(rtu_server)

    rtu_server.subscribe(window.on_register_update)
    rtu_server.subscribe_status(window.on_status_change)

    app.aboutToQuit.connect(rtu_server.stop)
    if data_logger is not None:
        # Connected after stop, so the server finishes before the file closes
        app.aboutToQuit.connect(data_logger.close)


    window.show()
    sys.exit(app.exec())


if __name__ == "__main__":
    main()
