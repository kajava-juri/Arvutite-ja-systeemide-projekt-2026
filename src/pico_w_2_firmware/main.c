#include "main.h"

#include "drivers/max485.h"
#include <stdio.h>
#include "modbus/modbus_rtu.h"
#include "modbus/modbus.h"
#include <pico/multicore.h>
#include "pico/util/queue.h"
#include "devices/qbm68.h"
#include "devices/modbus_interface.h"
#include "pico/flash.h"

static void board_led_init()
{
    // Initialise the Wi-Fi chip
    #ifdef CYW43_WL_GPIO_LED_PIN
    if (cyw43_arch_init()) {
        DEBUG_PUTS("Wi-Fi init failed\n");
    }
    #else
    gpio_init(PICO_DEFAULT_LED_PIN);
    gpio_set_dir(PICO_DEFAULT_LED_PIN, GPIO_OUT);
    #endif
}

static int rtu_read(void *dev, uint8_t *buffer, size_t max_length)
{
    return max485_receive_data((Max485State *)dev, buffer, MODBUS_RTU_FRAME_START_END_DELAY_MS * 1000, max_length);
}

static int rtu_write(void *dev, uint8_t *data, size_t length)
{
    return max485_send_data((Max485State *)dev, data, length);
}

queue_t sensor_data_q;
queue_t rotary_data_q;
queue_t setpoint_data_q;
static bool save_pending_f;
static SetpointData rotary_data = {0}; // Pa

static void publish_sensor_data(SensorData *sensor_data)
{
    SensorData discard = {0};
    queue_try_remove(&sensor_data_q, &discard);
    queue_try_add(&sensor_data_q, sensor_data);
}

int main()
{
    stdio_init_all();

    board_led_init();

    queue_t qbm68_publish_q;
    queue_t modbus_request_q;
    queue_init(&qbm68_publish_q, sizeof(RequestData), 5);
    queue_init(&rotary_data_q, sizeof(SetpointData), 1);
    queue_init(&setpoint_data_q, sizeof(SetpointData), 1);
    queue_init(&sensor_data_q, sizeof(SensorData), 1);
    queue_init(&modbus_request_q, sizeof(ModbusRequest), 5);
    
    #ifdef CYW43_WL_GPIO_LED_PIN
    BOARD_LED_SET(1);
    #endif

    Max485State max485_state = {0};

    init_gpio_pins();

    max485_init(&max485_state, UART_ID_MAX485, RE_DE_PIN);
    max485_set_transmit_mode(&max485_state, RECEIVE);

    ModbusRtuContext ctx = {0};
    ModbusRtuTransport transport = {
        .write = rtu_write,
        .read = rtu_read,
        .dev = &max485_state
    };
    ctx.transport = transport;
    modbus_rtu_init(&ctx);

    ModbusContext mb = {
        .rtu = ctx,
        .regs = {0},
        .callback = NULL,
        .user_data = NULL,
        .request_queue = &modbus_request_q
    };

    bool error_active = false;
    bool led_on = true;
    absolute_time_t next_toggle = make_timeout_time_ms(ERROR_BLINK_MS);
    // absolute_time_t next_interface_config_poll = make_timeout_time_ms(INTERFACE_CONFIG_POLL_MS);
    // absolute_time_t next_interface_publish = make_timeout_time_ms(INTERFACE_PUBLISH_PERIOD_MS);

    InterfaceSlave interface_slave = {
        .mb = &mb,
        .slave = 10,
        .pending = false,
        .last_publish_ms = 0,
        .last_config_ms = 0,
        .request_q = qbm68_publish_q,
        .queue_size = 5,
        .last_status = MB_STATUS_OK
    };

    Qbm68 qbm68_device = {
        .mb = &mb,
        .slave = 41,
        .pending = false,
        .last_request_ms = 0,
        .pressure_raw = 0,
        .pressure = 0.0f,
        .updated_ms = 0,
        .last_status = MB_STATUS_OK,
        .interface_slave = &interface_slave
    };

    bool fresh = false;
    char buffer[100];

    flash_safe_execute_core_init();
    multicore_launch_core1(core1_entry);

    uint32_t last_pressure_update_ms = 0;
    while (true) {
        ModbusStatus modbus_res = modbus_task(&mb);
        qbm68_task(&qbm68_device);
        interface_slave_task(&interface_slave);

        if (last_pressure_update_ms != qbm68_device.updated_ms) {
            last_pressure_update_ms = qbm68_device.updated_ms;
            if(get_pressure_data(&qbm68_device) >= 0.0f) {
                SensorData sensor_data = {
                    .data = get_pressure_data(&qbm68_device),
                    .updated_ms = qbm68_device.updated_ms
                };
                publish_sensor_data(&sensor_data);
            }
        }

        if (modbus_res == MB_RETRIES_EXCEEDED || modbus_res == MB_TIMEOUT || modbus_res == MB_TRANSPORT_ERROR) {
            error_active = true;
        } else if (modbus_res >= 0) {   // your "valid reply received" code
            error_active = false;
            led_on = true;                          // back to solid on
            BOARD_LED_SET(led_on);
        }

        if (error_active && time_reached(next_toggle)) {
            led_on = !led_on;
            BOARD_LED_SET(led_on);
            next_toggle = make_timeout_time_ms(ERROR_BLINK_MS);
        }

        // if(time_reached(next_interface_config_poll)) {
        //     RequestData data = {
        //         .type = 1
        //     };
        //     queue_try_add(&interface_slave.request_q, &data);
        //     next_interface_config_poll = make_timeout_time_ms(INTERFACE_CONFIG_POLL_MS);
        // }

        // setpoint data from core 1
        fresh = queue_try_remove(&rotary_data_q, &rotary_data);
        if(fresh) {
            save_pending_f = rotary_data.save_pending_f;
            interface_slave.user_setpoint = rotary_data.setpoint;
            interface_slave.pwm = rotary_data.pwm;
        }

        // if(time_reached(next_interface_publish)) {
        //     // RequestData data = {
        //     //     .reg_address = INTERFACE_REG_SETPOINT,
        //     //     .reg_value   = rotary_data.setpoint
        //     // };
        //     // RequestData data = {
        //     //     .reg_address = INTERFACE_REG_PRESSURE,
        //     //     .reg_value   = (uint16_t)dev->pressure_raw
        //     // };
            
        //     // snprintf(buffer, sizeof(buffer), "Publishing setpoint to interface slave: %u\n", setpoint);
        //     // DEBUG_PUTS(buffer);
        //     // queue_try_add(&interface_slave.request_q, &data);
        // }

        sleep_ms(MODBUS_RTU_FRAME_START_END_DELAY_MS);
    }
}

void init_gpio_pins()
{
    // set up UART
    uart_init(UART_ID, BAUD_RATE);
    // set the TX and RX pins by using the function select on the GPIO
    // set datasheet for more information on function select
    gpio_set_function(UART_TX_PIN, GPIO_FUNC_UART);
    gpio_set_function(UART_RX_PIN, GPIO_FUNC_UART);
    
    // UART for MAX485
    uart_init(UART_ID_MAX485, BAUD_RATE_MAX485);
    uart_set_format(UART_ID_MAX485, 8, 1, UART_PARITY_NONE);
    uart_set_hw_flow(UART_ID_MAX485, false, false);
    gpio_set_function(UART_TX_PIN_MAX485, GPIO_FUNC_UART);
    gpio_set_function(UART_RX_PIN_MAX485, GPIO_FUNC_UART);

    DEBUG_PUTS("pins initialized\n");
}
