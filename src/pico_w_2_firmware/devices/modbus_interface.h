#ifndef MODBUS_INTERFACE_H
#define MODBUS_INTERFACE_H

#include "pico/util/queue.h"
#include "modbus/modbus.h"

#define INTERFACE_REG_PRESSURE 0
#define INTERFACE_REG_SETPOINT 1

#define INTERFACE_CONFIG_OFFSET 20
#define INTERFACE_CONFIG_REG_SETPOINT 0
#define INTERFACE_CONFIG_REG_MODE 1
#define INTERFACE_CONFIG_REG_COUNT 2

typedef struct {
    uint16_t reg_address;
    int type; // write single = 0, read config = 1
    union {
        uint16_t reg_value; // type = 0
    };
} RequestData;

typedef struct {
    ModbusContext   *mb;
    uint8_t         slave;
    bool            pending;
    uint32_t        last_request_ms;

    queue_t         request_q; // Queue items must be of type RequestData`
    uint            queue_size;

    uint16_t        setpoint;
    uint16_t        mode;

    ModbusStatus   last_status;
} InterfaceSlave;

void interface_slave_task(InterfaceSlave *dev);

#endif // MODBUS_INTERFACE_H