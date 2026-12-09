#ifndef MODBUS_INTERFACE_H
#define MODBUS_INTERFACE_H

#include "pico/util/queue.h"
#include "modbus/modbus.h"

#define INTERFACE_REG_PRESSURE 0
#define INTERFACE_REG_SETPOINT 1

#define INTERFACE_CONFIG_OFFSET 20
#define INTEFACE_CONFIG_REG_SETPOINT 0
#define INTEFACE_CONFIG_REG_MODE 1

typedef struct {
    uint16_t reg_address;
    uint16_t reg_value;
} PublishData;

typedef struct {
    ModbusContext   *mb;
    uint8_t         slave;
    bool            pending;
    uint32_t        last_request_ms;

    queue_t         publish_q; // Queue items must be of type PublishData`
    uint            queue_size;

    ModbusStatus   last_status;
} InterfaceSlave;

void interface_slave_task(InterfaceSlave *dev);

#endif // MODBUS_INTERFACE_H