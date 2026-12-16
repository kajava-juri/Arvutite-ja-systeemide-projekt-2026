"""
Modbus RTU UI Server.

Based on the RTU slave example from Modbus TestKit (modbus_tk):
 (C)2009 - Luc Jean - luc.jean@gmail.com
 (C)2009 - Apidev - http://www.apidev.fr
Distributed under the GNU LGPL, see LICENSE-LGPL.txt

Modified 2026 by Jüri Kajava: restructured into the ModbusRtuUIServer class,
added request logging hooks and register decoding via REGISTER_MAP.
"""

from collections.abc import Callable
from dataclasses import dataclass

import modbus_tk
import modbus_tk.defines as cst
from modbus_tk import modbus_rtu
from modbus_tk.hooks import install_hook
from modbus_tk.modbus import Databank, ModbusBlock
import serial
from .registers import (
    CONFIG_BLOCK, CONFIG_NUM_REGS, CONFIG_REGISTER_MAP, CONFIG_START_ADDR,
    CONTROL_MODES, DATA_BLOCK, DATA_NUM_REGS, DATA_START_ADDR, REGISTER_MAP,
    Register,
)
import struct
import threading

@dataclass
class RegisterUpdate:
    name: str
    value: int | float | None
    unit: str

UpdateCallback = Callable[[RegisterUpdate], None]
# (connected, human-readable message)
StatusCallback = Callable[[bool, str], None]

def to_int16(raw: int) -> int:
    return raw - 0x10000 if raw & 0x8000 else raw

class ModbusRtuUIServer:
    def __init__(self, port, slave_id, block=DATA_BLOCK, start_addr=DATA_START_ADDR, num_regs=DATA_NUM_REGS,
                 baudrate=9600, parity=serial.PARITY_NONE, stopbits=2,
                 initial_config: dict[str, int | float] | None = None):
        self.port = port
        self.baudrate = baudrate
        self.parity = parity
        self.stopbits = stopbits
        self.slave_id = slave_id
        self.block = block
        self.start_addr = start_addr
        self.num_regs = num_regs
        self._initial_config = dict(initial_config or {})

        self._slave = None
        # id(ModbusBlock) -> (register map, {offset: name}), filled in start()
        self._maps_by_block: dict[int, tuple[dict[str, Register], dict[int, str]]] = {}
        self._stop_lock = threading.Lock()
        self._stopped = False
        # Set by stop() to end the port retry loop early
        self._stop_event = threading.Event()
        self._connect_thread: threading.Thread | None = None

        self._callbacks = []
        self._status_callbacks: list[StatusCallback] = []
        self._status_lock = threading.Lock()
        self._status: tuple[bool, str] = (False, f"Waiting for {self.port}...")

        # install_hook("modbus_rtu.RtuServer.after_read", self.handle_raw_request);
        # install_hook("modbus.Slave.handle_write_single_register_request", self.handle_write_single_register)
        install_hook("modbus.ModbusBlock.setitem", self.handle_set_item)

        self.logger = modbus_tk.utils.create_logger(name="console", record_format="%(message)s")
        # Registers live in the databank, so they can be read and written before the
        # serial port exists. The RtuServer is created around it once the port opens.
        self._databank = Databank(error_on_missing_slave=False)
        self.server: modbus_rtu.RtuServer | None = None

    def open_serial_with_retry(self, delay=1) -> serial.Serial | None:
        """Keep trying to open the port. Returns None if stop() was called first."""
        ser = serial.Serial()
        ser.port = self.port
        ser.baudrate = self.baudrate
        ser.parity = self.parity
        ser.bytesize = 8
        ser.stopbits = self.stopbits
        while not self._stop_event.is_set():
            try:
                ser.open()
                return ser
            except serial.SerialException as e:
                self.logger.error(f"Failed to open serial port {self.port}: {e}. Retrying in {delay} seconds...")
            self._stop_event.wait(delay)
        return None

    def _connect(self):
        """Background thread: wait for the port, then start serving on it."""
        self._set_status(False, f"Waiting for {self.port}...")
        ser = self.open_serial_with_retry()
        if ser is None:
            return
        # Under the stop lock, so stop() either sees the server and stops it,
        # or has already run and the port is closed here instead
        with self._stop_lock:
            if self._stopped:
                ser.close()
                return
            try:
                self.server = modbus_rtu.RtuServer(ser, databank=self._databank)
                self.server.start()
            except Exception as e:
                self.logger.error(f"Failed to start Modbus server on {self.port}: {e}")
                ser.close()
                self._set_status(False, f"Error on {self.port}: {e}")
                return
        self.logger.info(f"Serial port {self.port} opened")
        self._set_status(True, f"Connected to {self.port}")

    def _set_status(self, connected: bool, message: str) -> None:
        with self._status_lock:
            self._status = (connected, message)
            callbacks = list(self._status_callbacks)
        for callback in callbacks:
            try:
                callback(connected, message)
            except Exception as e:
                self.logger.error(f"Error in status callback {callback}: {e}")

    @property
    def connected(self) -> bool:
        return self._status[0]

    def subscribe_status(self, callback: StatusCallback):
        """Get (connected, message) on every connection change. Called once right away
        with the current status, so no change is missed. May be called from any thread."""
        with self._status_lock:
            self._status_callbacks.append(callback)
            connected, message = self._status
        callback(connected, message)

        def unsubscribe():
            with self._status_lock:
                if callback in self._status_callbacks:
                    self._status_callbacks.remove(callback)

        return unsubscribe

    def handle_raw_request(self, args):
        """Full frame from the wire: [addr][PDU...][CRC lo][CRC hi]"""
        server, adu = args
        if len(adu) < 4:
            return  # partial/garbage frame
        addr = adu[0]
        pdu = adu[1:-2]
        self.logger.info(f"RX addr=0x{addr:02X} pdu={pdu.hex(' ')} crc={adu[-2:].hex(' ')}")

    def handle_write_single_register(self, args):
        slave, request_pdu = args
        func, reg_addr, value = struct.unpack(">BHH", request_pdu[:5])
        self.logger.info(
            f"FC06 slave={slave._id} (0x{slave._id:02X}) "
            f"pdu={request_pdu.hex(' ')} -> reg 0x{reg_addr:04X} = 0x{value:04X} ({value})"
        )

    def handle_set_item(self, fct: tuple[ModbusBlock, any, any]) -> None:
        """Hook called on every block write: by the client (FC06/FC16) or locally via set_config()."""
        (block, item, value) = fct
        maps = self._maps_by_block.get(id(block))
        if maps is None:
            return
        reg_map, name_by_offset = maps

        # set_values() / FC16 write a slice, FC06 writes a single index
        if isinstance(item, slice):
            pairs = zip(range(*item.indices(block.size)), value)
        else:
            pairs = [(item, value)]

        updates = []
        for offset, raw in pairs:
            name = name_by_offset.get(offset)
            if name is not None:
                reg_info = reg_map[name]
                updates.append(RegisterUpdate(name=name, value=self._decode_value(raw, reg_info), unit=reg_info.unit))
        if updates:
            self._notify_callbacks(updates)

    def get_registers(self, start_addr: int, num_regs: int) -> dict[str, tuple[int | float | None, str]]:
        """Get the current values of the registers in the specified range."""
        raw_values = self._slave.get_values(self.block, start_addr, num_regs)
        return self.decode(raw_values)

    def get_config(self) -> dict[str, tuple[int | float | None, str]]:
        """Get the current values of the config (input) registers."""
        raw_values = self._slave.get_values(CONFIG_BLOCK, CONFIG_START_ADDR, CONFIG_NUM_REGS)
        return self.decode(raw_values, CONFIG_REGISTER_MAP)

    def set_config(self, name: str, value: int | float) -> None:
        """Set a config register. The client can only read these (FC04)."""
        reg_info = CONFIG_REGISTER_MAP[name]
        raw = int(round(value / reg_info.scale))
        low, high = (-0x8000, 0x7FFF) if reg_info.signed else (0, 0xFFFF)
        if not low <= raw <= high:
            raise ValueError(f"{name}={value} does not fit in a {'signed' if reg_info.signed else 'unsigned'} 16-bit register")
        if name == "mode" and raw not in CONTROL_MODES:
            raise ValueError(f"Invalid mode {raw}, expected one of {sorted(CONTROL_MODES)}")
        self._slave.set_values(CONFIG_BLOCK, CONFIG_START_ADDR + reg_info.offset_addr, raw & 0xFFFF)

    def start(self):
        try:
            self.logger.info("running...")

            slave = self._databank.add_slave(self.slave_id)
            slave.add_block(self.block, cst.HOLDING_REGISTERS, self.start_addr, self.num_regs)
            slave.add_block(CONFIG_BLOCK, cst.ANALOG_INPUTS, CONFIG_START_ADDR, CONFIG_NUM_REGS)
            self._slave = slave

            for block_name, reg_map in ((self.block, REGISTER_MAP), (CONFIG_BLOCK, CONFIG_REGISTER_MAP)):
                block = slave._get_block(block_name)  # modbus_tk has no public lookup for the block object         
                name_by_offset = {reg.offset_addr: name for name, reg in reg_map.items()}
                self._maps_by_block[id(block)] = (reg_map, name_by_offset)

            for name, value in self._initial_config.items():
                self.set_config(name, value)

            # Start serving only once the blocks exist, so early requests aren't rejected.
            # The port is opened in the background so callers (the GUI) don't block on it.
            self._connect_thread = threading.Thread(target=self._connect, name="serial-connect", daemon=True)
            self._connect_thread.start()

        except Exception as e:
            self.logger.error(e)

    def stop(self):
        """Stop the server. Safe to call more than once (signal handler + atexit/aboutToQuit)."""
        with self._stop_lock:
            if self._stopped:
                return
            self._stopped = True
            self._stop_event.set()
            server = self.server
        self.logger.info("stopping...")
        if server is not None:
            server.stop()
        if self._connect_thread is not None:
            self._connect_thread.join(timeout=2)

    @staticmethod
    def _decode_value(raw_value: int, register: Register) -> int | float:
        if register.signed:
            raw_value = to_int16(raw_value)
        return raw_value * register.scale

    def decode(self, raw_values, reg_map: dict[str, Register] = REGISTER_MAP):
        """Decode raw values from a block into a dictionary of register names and their corresponding values."""
        decoded_values = {}
        for name, register in reg_map.items():
            if register.offset_addr < len(raw_values):
                decoded_values[name] = (self._decode_value(raw_values[register.offset_addr], register), register.unit)
            else:
                decoded_values[name] = (None, register.unit)  # Handle out-of-bounds access
        return decoded_values

    def _notify_callbacks(self, updates: list[RegisterUpdate]):
        """Notify all subscribed callbacks with the provided updates."""
        for callback in self._callbacks:
            for update in updates:
                try:
                    callback(update)
                except Exception as e:
                    self.logger.error(f"Error in callback {callback}: {e}")

    def subscribe(self, callback: UpdateCallback):
        """Subscribe to register updates."""

        def unsubscribe():
            if callback in self._callbacks:
                self._callbacks.remove(callback)

        self._callbacks.append(callback)
        return unsubscribe