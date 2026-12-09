#include "modbus_interface.h"
#include "modbus/modbus.h"

static RequestData last_request_data = {0};
extern queue_t setpoint_data_q;

static void on_write_register(ModbusResult *res, void *user)
{
    InterfaceSlave *dev = user;
    dev->pending     = false;
    dev->last_status = res->status;
    if (res->status != MB_STATUS_OK) return;

    DEBUG_PUTS("Register write successful\n");
}

static void on_read_config_register(ModbusResult *res, void *user)
{
    InterfaceSlave *dev = user;
    dev->pending     = false;
    dev->last_status = res->status;
    if (res->status != MB_STATUS_OK || res->reg_count != INTERFACE_CONFIG_REG_COUNT) return;

    dev->setpoint = (uint16_t)res->regs[INTERFACE_CONFIG_REG_SETPOINT];
    dev->mode = (uint16_t)res->regs[INTERFACE_CONFIG_REG_MODE];

    if(dev->mode < CONTROL_MODE_MAX) {
        SetpointData configData = {
            .mode = dev->mode,
            .setpoint = dev->setpoint
        };
        queue_try_add(&setpoint_data_q, &configData);
    }
}

void interface_slave_task(InterfaceSlave *dev)
{
    if(dev->pending) return;
    bool fresh = queue_try_remove(&dev->request_q, &last_request_data);
    if(fresh) {
        switch (last_request_data.type)
        {
        case 0: // WRITE SINGLE
            if(modbus_write_single_register(dev->mb, last_request_data.reg_address, last_request_data.reg_value, dev->slave,
                                        on_write_register, dev) == MB_STATUS_OK)
            {
                dev->pending = true;
                dev->last_request_ms = to_ms_since_boot(get_absolute_time());
            }
            break;
        case 1: // READ CONFIG REGISTERS
            if(modbus_read_from_input_registers(dev->mb, INTERFACE_CONFIG_OFFSET, INTERFACE_CONFIG_REG_COUNT, dev->slave,
                                        on_read_config_register, dev) == MB_STATUS_OK) 
            {
                dev->pending = true;
                dev->last_request_ms = to_ms_since_boot(get_absolute_time());
            }
            break;
        default:
            DEBUG_PUTS("invalid interface request type\n");
            break;
        }
    }
}
