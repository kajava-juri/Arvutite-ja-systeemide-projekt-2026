"""Register layout shared with the Pico firmware (devices/modbus_interface.h).

Two blocks:

* DATA block (holding registers, addresses 0..19): written by the Modbus
  client (the Pico) with FC06/FC16, displayed by the UI.
* CONFIG block (input registers, addresses 20..21): set locally by the UI /
  CLI and read-only for the client, which polls them with FC04.
"""

from dataclasses import dataclass

@dataclass
class Register:
    offset_addr: int    # offset from the start of the register's block
    scale: float
    signed: bool
    unit: str
    title: str = ""     # human-readable label, defaults to the capitalised name

# --- DATA block: holding registers written by the client ---------------------
DATA_BLOCK = "ui"
DATA_START_ADDR = 0
DATA_NUM_REGS = 20

REGISTER_MAP: dict[str, Register] = {
    "pressure": Register(offset_addr=0, scale=1, signed=True, unit="Pa"),   # INTERFACE_REG_PRESSURE
    "setpoint": Register(offset_addr=1, scale=1, signed=True, unit="Pa"),   # INTERFACE_REG_SETPOINT
    "pwm": Register(offset_addr=2, scale=1, signed=False, unit="%", title="PWM"),
}

# --- CONFIG block: input registers, read-only for the client -----------------
CONFIG_BLOCK = "config"
CONFIG_START_ADDR = 20      # INTERFACE_CONFIG_OFFSET
CONFIG_NUM_REGS = 2         # INTERFACE_CONFIG_REG_COUNT

CONFIG_REGISTER_MAP: dict[str, Register] = {
    # INTERFACE_CONFIG_REG_SETPOINT: Pa in PID mode, PWM % in manual mode
    "config_setpoint": Register(offset_addr=0, scale=1, signed=False, unit="", title="Target"),
    # INTERFACE_CONFIG_REG_MODE: see CONTROL_MODES
    "mode": Register(offset_addr=1, scale=1, signed=False, unit="", title="Mode"),
}

# ControlMode enum in the firmware's common.h
CONTROL_MODE_PID = 0
CONTROL_MODE_MANUAL = 1
CONTROL_MODES: dict[int, str] = {
    CONTROL_MODE_PID: "PID",
    CONTROL_MODE_MANUAL: "Manual",
}

def config_setpoint_unit(mode: int) -> str:
    """The config setpoint means pressure in PID mode and PWM duty in manual mode."""
    return "%" if mode == CONTROL_MODE_MANUAL else "Pa"

def title_of(name: str, register: Register) -> str:
    return register.title or name.capitalize()
