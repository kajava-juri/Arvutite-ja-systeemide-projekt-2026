/* 
 * Modbus Application layer implementation
 *
 * 
*/
#include "modbus.h"
#include "modbus_function_codes.h"
#include <string.h>

static ModbusStatus map_rtu_error_to_modbus_status(ModbusRtuError error)
{
    switch (error) {
        case MODBUS_RTU_ERROR_NONE: return MB_STATUS_OK;
        case MODBUS_RTU_ERROR_TIMEOUT: return MB_TIMEOUT;
        case MODBUS_RTU_ERROR_MAX_RETRIES_EXCEEDED: return MB_RETRIES_EXCEEDED;
        case MODBUS_RTU_TRANSPORT_ERROR: return MB_TRANSPORT_ERROR;
        default: return MB_ERROR;
    }
}

static char *modbus_status_to_string(ModbusStatus status)
{
    switch (status) {
        case MB_STATUS_OK: return "OK";
        case MB_BUSY: return "BUSY";
        case MB_TIMEOUT: return "TIMEOUT";
        case MB_ERROR: return "ERROR";
        case MB_TRANSPORT_ERROR: return "TRANSPORT_ERROR";
        case MB_RETRIES_EXCEEDED: return "RETRIES_EXCEEDED";
        case MB_SLAVE_EXCEPTION: return "SLAVE_EXCEPTION";
        case MB_INVALID_FUNCTION_CODE: return "INVALID_FUNCTION_CODE";
        default: return "UNKNOWN_STATUS";
    }
}

static ModbusStatus parse_read_registers(ModbusContext *ctx, const uint8_t *pdu, size_t len, ModbusResult *res)
{
    uint8_t byte_count = pdu[1];

    // char debug_msg[128];
    // snprintf(debug_msg, sizeof(debug_msg), "Parsing read registers: byte_count=%u, len=%zu, expected_count=%u\n", byte_count, len, 2 * ctx->expected_count);
    // DEBUG_PUTS(debug_msg);
    
    if (byte_count != 2 * ctx->expected_count) return MB_ERROR;

    for (uint16_t i = 0; i < ctx->expected_count; i++) {
        ctx->regs[i] = ((uint16_t)pdu[2 + 2*i] << 8) | pdu[3 + 2*i];
        // ctx->regs[i] = ((uint16_t)(uint8_t)pdu[2*i] << 8) | (uint8_t)pdu[2*i + 1];
    }

    res->regs = ctx->regs;
    res->reg_count = ctx->expected_count;
    return MB_STATUS_OK;
}

static ModbusStatus parse_write_single_register(ModbusContext *ctx, const uint8_t *pdu, size_t len, ModbusResult *res)
{
    if (len < 5) return MB_ERROR;

    uint16_t register_address = ((uint16_t)pdu[1] << 8) | pdu[2];
    uint16_t register_value = ((uint16_t)pdu[3] << 8) | pdu[4];

    res->regs = ctx->regs;
    res->reg_count = 1;
    ctx->regs[0] = register_value; // store the written value in the context's regs array

    return MB_STATUS_OK;
}

static ModbusStatus parse_reply(ModbusContext *ctx, uint8_t *pdu, size_t len, ModbusResult *res)
{
    if (len < 2) return MB_ERROR;

    uint8_t function_code = pdu[0];
    uint8_t request_function_code = ctx->rtu.request.function_code;

    if (function_code == (request_function_code | 0x80)) {
        res->exception_code = pdu[1];
        return MB_SLAVE_EXCEPTION;
    }
    if (function_code != request_function_code) return MB_INVALID_FUNCTION_CODE;

    switch (function_code) {
        case MODBUS_FC_READ_HOLDING_REGISTERS:
        case MODBUS_FC_READ_INPUT_REGISTERS:
            return parse_read_registers(ctx, pdu, len, res);
        case MODBUS_FC_WRITE_MULTIPLE_REGISTERS:
        case MODBUS_FC_WRITE_SINGLE_REGISTER:
            return parse_write_single_register(ctx, pdu, len, res);
        default:
            return MB_UNSUPPORTED_FUNCTION;
    }
}

static ModbusStatus start_request(ModbusContext *ctx, ModbusRequest *req)
{
    uint8_t data[253];
    uint8_t *data_ptr = &data[0];
    *(data_ptr++) = (req->register_address >> 8) & 0xFF;
    *(data_ptr++) = req->register_address & 0xFF;
    if(req->function_code == MODBUS_FC_READ_HOLDING_REGISTERS
    || req->function_code == MODBUS_FC_READ_INPUT_REGISTERS) {
        *(data_ptr++) = (req->read.count >> 8) & 0xFF;
        *(data_ptr++) = req->read.count & 0xFF;
        ctx->expected_count = req->read.count;
    } else if(req->function_code == MODBUS_FC_WRITE_SINGLE_REGISTER) {
        *(data_ptr++) = (req->write_single.value >> 8) & 0xFF;
        *(data_ptr++) = req->write_single.value & 0xFF;
        ctx->expected_count = 1; // expecting one register in the reply
    } else if(req->function_code == MODBUS_FC_WRITE_MULTIPLE_REGISTERS) {
        // quantity of registers [2 bytes]
        *(data_ptr++) = (req->write_multiple.count >> 8) & 0xFF;
        *(data_ptr++) = req->write_multiple.count & 0xFF;
        // byte count [1 byte]
        *(data_ptr++) = req->write_multiple.count * 2;
        // register value [N x 2 bytes]
        for (size_t i = 0; i < req->write_multiple.count; i++)
        {
            *(data_ptr++) = ((req->write_multiple.values[i]) >> 8) & 0xFF;
            *(data_ptr++) = req->write_multiple.values[i] & 0xFF;
        }
    } else {
        return MB_UNSUPPORTED_FUNCTION;
    }

    modbus_rtu_set_slave_address(&ctx->rtu, req->slave_address);
    modbus_rtu_build_request(&ctx->rtu, req->function_code, data, data_ptr - &data[0]);
    if(modbus_rtu_send_request(&ctx->rtu) < 0) {
        // this function forwards the return of the transport.write
        return MB_TRANSPORT_ERROR;
    }
    
    ctx->callback = req->callback;
    ctx->user_data = req->user_data;

    return MB_STATUS_OK;
}

ModbusStatus modbus_read_from_holding_registers(ModbusContext *ctx, uint16_t register_address, uint16_t register_count, uint8_t slave_address,
    ModbusCallback callback, void *user_data)
{

    ModbusRequest req = {
        .function_code = MODBUS_FC_READ_HOLDING_REGISTERS,
        .register_address = register_address,
        .slave_address = slave_address,
        .read.count = register_count,
        .callback = callback,
        .user_data = user_data
    };

    // TODO: add new status for MB_QUEUE and handle it on the caller side
    return queue_try_add(ctx->request_queue, &req) ? MB_STATUS_OK : MB_BUSY;
}

ModbusStatus modbus_read_from_input_registers(ModbusContext *ctx, uint16_t register_address, uint16_t register_count, uint8_t slave_address, ModbusCallback callback, void *user_data)
{
    ModbusRequest req = {
        .function_code = MODBUS_FC_READ_INPUT_REGISTERS,
        .register_address = register_address,
        .slave_address = slave_address,
        .read.count = register_count,
        .callback = callback,
        .user_data = user_data
    };

    return queue_try_add(ctx->request_queue, &req) ? MB_STATUS_OK : MB_BUSY;
}

ModbusStatus modbus_write_single_register(ModbusContext *ctx, uint16_t register_address, uint16_t value, uint8_t slave_address,
    ModbusCallback callback, void *user_data)
{

    ModbusRequest req = {
        .function_code = MODBUS_FC_WRITE_SINGLE_REGISTER,
        .register_address = register_address,
        .slave_address = slave_address,
        .write_single.value = value,
        .callback = callback,
        .user_data = user_data
    };

    // TODO: add new status for MB_QUEUE and handle it on the caller side
    return queue_try_add(ctx->request_queue, &req) ? MB_STATUS_OK : MB_BUSY;
}

ModbusStatus modbus_write_multiple_registers(ModbusContext *ctx, uint16_t starting_address, uint16_t num_of_registers, uint8_t slave_address, uint16_t *value, ModbusCallback callback, void *user_data)
{
    if(num_of_registers > 5) return MB_TOO_BIG_REG_COUNT;
    ModbusRequest req = {
        .slave_address = slave_address,
        .function_code = MODBUS_FC_WRITE_MULTIPLE_REGISTERS,
        .register_address = starting_address,
        .write_multiple.count = num_of_registers,
        .user_data = user_data,
        .callback = callback
    };
    memcpy(req.write_multiple.values, value, num_of_registers*2);

    return queue_try_add(ctx->request_queue, &req) ? MB_STATUS_OK : MB_BUSY;
}

ModbusStatus modbus_task(ModbusContext *ctx)
{
    ModbusRtuError error = modbus_rtu_state_machine(&ctx->rtu);
    ModbusStatus status = map_rtu_error_to_modbus_status(error);

    // handle current request if present 
    ModbusRtuError err;
    if(modbus_rtu_take_result(&ctx->rtu, &err)) {
        ModbusResult res = { .status = map_rtu_error_to_modbus_status(err) };
    
        if (err == MODBUS_RTU_ERROR_NONE) {
            res.status = parse_reply(ctx, (uint8_t *)ctx->rtu.reply.data, ctx->rtu.reply.data_length, &res);
            if( res.status != MB_STATUS_OK) {
                DEBUG_PUTS("Error parsing reply PDU: ");
                DEBUG_PUTS(modbus_status_to_string(res.status));
                DEBUG_PUTS("\n");
            }
        } else if (err >= MB_STATUS_ERROR_START)
        {
            DEBUG_PUTS("Modbus error occurred: ");
            DEBUG_PUTS(modbus_status_to_string(map_rtu_error_to_modbus_status(err)));
            DEBUG_PUTS("\n");
        }
        
    
        ModbusCallback cb = ctx->callback;
        void *user = ctx->user_data;
        ctx->callback = NULL;              // cleared first, so the callback may start a new request
        if (cb) cb(&res, user);
    }

    // bus is free and request queue not empty, start next request
    ModbusRequest req;
    if (ctx->rtu.state == MODBUS_RTU_IDLE && queue_try_remove(ctx->request_queue, &req)) {
        ModbusStatus s = start_request(ctx, &req);
        if(s != MB_STATUS_OK) {
            ModbusResult res = { .status = s };
            if (req.callback) req.callback(&res, req.user_data);
        }
    }
    

    return status;
}

int modbus_is_busy(ModbusContext *context)
{
    return context->rtu.state != MODBUS_RTU_IDLE;
}
