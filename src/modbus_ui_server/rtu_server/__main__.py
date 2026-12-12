#!/usr/bin/env python
# -*- coding: utf_8 -*-

# for simulating and testing: replace <user> with your username that has permission to access the port
# sudo socat -d -d PTY,rawer,link=/dev/ttyS10,user=<user> PTY,rawer,link=/dev/ttyS11

import signal
import sys
import threading

from rtu_server.server import ModbusRtuUIServer, RegisterUpdate, UpdateCallback
from rtu_server.registers import CONTROL_MODES
import serial
import argparse

PORT = '/dev/ttyUSB0' # 'COMXXX' on Windows
# PORT = None
BAUDRATE = 9600
PARITY = serial.PARITY_NONE
STOPBITS = 2

SLAVE_ID = 10
BLOCK = 'ui'
START_ADDR = 0
NUM_REGS = 20

MODE_BY_NAME = {name.lower(): value for value, name in CONTROL_MODES.items()}

def parity_from_string(parity_str):
    if parity_str == 'none':
        return serial.PARITY_NONE
    elif parity_str == 'even':
        return serial.PARITY_EVEN
    elif parity_str == 'odd':
        return serial.PARITY_ODD
    else:
        raise ValueError(f"Invalid parity value: {parity_str}")

def test_callback(update):
    print(f"TTT Register '{update.name}' updated to {update.value} {update.unit}")

def add_config_args(parser: argparse.ArgumentParser) -> None:
    """Initial values for the config (input) registers the client reads."""
    parser.add_argument("--mode", help="Initial control mode (default: pid)", choices=list(MODE_BY_NAME), default="pid")
    parser.add_argument("--config-setpoint", help="Initial config setpoint: Pa in PID mode, %% in manual (default: 0)",
                        type=int, default=0)

def install_stop_handlers(callback) -> None:
    """Call `callback` on SIGINT (Ctrl+C) and SIGTERM instead of raising KeyboardInterrupt."""
    def handler(signum, frame):
        print(f"\nReceived {signal.Signals(signum).name}, shutting down...")
        callback()
    signal.signal(signal.SIGINT, handler)
    signal.signal(signal.SIGTERM, handler)

def main():
    parser = argparse.ArgumentParser()

    parser.add_argument("-p", "--port", help="Serial port to use (default: /dev/ttyUSB0)", default=PORT)
    parser.add_argument("-b", "--baudrate", help="Baud rate (default: 9600)", type=int, default=BAUDRATE)
    parser.add_argument("--parity", help="Parity (default: none)", choices=['none', 'even', 'odd'], default='none')
    parser.add_argument("--stopbits", help="Stop bits (default: 2)", type=int, choices=[1, 2], default=STOPBITS)
    parser.add_argument("--slave-id", help="Slave ID (default: 10)", type=int, default=SLAVE_ID)
    add_config_args(parser)

    args = parser.parse_args()

    try:
        # Opening the port retries forever, so Ctrl+C here still uses the default KeyboardInterrupt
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
    except KeyboardInterrupt:
        print("Exiting...")
        return

    # rtu_server.subscribe(test_callback)

    stop_event = threading.Event()
    install_stop_handlers(stop_event.set)

    rtu_server.start()
    try:
        while not stop_event.is_set():
            decoded = rtu_server.get_registers(START_ADDR, NUM_REGS)
            config = rtu_server.get_config()
            sys.stdout.write('done: values read: %s config: %s\r\n' % (str(decoded), str(config)))
            stop_event.wait(1)
    finally:
        rtu_server.stop()
        print("Exited.")

if __name__ == "__main__":
    main()
