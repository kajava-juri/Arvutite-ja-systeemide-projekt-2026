#include "common.h"
#include <string.h>
#include <stdio.h>
#include "main.h"
#include <pico/multicore.h>
#include "pico/stdlib.h"
#include "hardware/pwm.h"
#include "pico/util/queue.h"
#include "pid_control.h"
#include "devices/modbus_interface.h"
#include <inttypes.h>
#include "hardware/clocks.h"
#include "hardware/flash.h"
#include "pico/flash.h"
#include <inttypes.h>

typedef struct {
    uint32_t magic_header; 
    uint32_t encoder_value; 
} encoder_storage_t;

static const volatile encoder_storage_t *saved_data =
    (const volatile encoder_storage_t *)(XIP_BASE + DATA_FLASH_OFFSET);

// Pin definitions
#define ENA_PIN 6   // PWM speed control
#define IN1_PIN 7   // Direction A
#define IN2_PIN 8   // Direction B

#define PWM_FREQUENCY_HZ 25000
#define ENCODER_MAX 100
#define ENCODER_MIN 0

static int previous_value = 1;
static uint16_t rotary_value, pwm = 0;
static bool save_pending_f = false;
static bool rotary_changed_f = false;
static absolute_time_t save_deadline;
static uint32_t pwm_wrap;

static ControlMode mode = CONTROL_MODE_PID;

// Function prototypes
void motor_init(void);
void set_motor_speed(uint32_t percent);

static float min_max_scale(float value, float min, float max) {
    return (value - min) / (max - min);
}


static void mark_rotary_changed(void) {
    save_pending_f = true;
    rotary_changed_f = true;
    save_deadline = make_timeout_time_ms(ENCODER_SAVE_DELAY_MS);
}

static void rotary_changed(void) {
    int clk = gpio_get(CLK_PIN);   // read once so all checks see the same state

    if (previous_value != clk) {
        if (clk == 0) {
            if (gpio_get(DT_PIN) == 0) {
                DEBUG_PUTS("Rotary encoder: decrement\n");
                if (rotary_value > ENCODER_MIN) rotary_value--;
                mark_rotary_changed();
            } else {
                DEBUG_PUTS("Rotary encoder: increment\n");
                if (rotary_value < ENCODER_MAX) rotary_value++;
                mark_rotary_changed();
            }
        }
        previous_value = clk;
    }

    if (gpio_get(SW_PIN) == 0) {
        // printf("Button pressed\n");
        sleep_ms(1000);
    }
}

// Worker function for flash_safe_execute
static void flash_program_worker(void *param) {
    // Erase 4KB sector and program 256-byte page
    // byte count must be a multiple of 256 as per pico sdk documentation
    uint8_t page_buffer[FLASH_PAGE_SIZE];
    // programming flash can only change bits from 1 to 0
    // to not waste programming unused space, set all bits in buffer to 1 before copyng the data
    memset(page_buffer, 0xFF, sizeof(page_buffer));
    memcpy(page_buffer, param, sizeof(encoder_storage_t));

    flash_range_erase(DATA_FLASH_OFFSET, FLASH_SECTOR_SIZE);
    flash_range_program(DATA_FLASH_OFFSET, page_buffer, FLASH_PAGE_SIZE);
}

// Write to flash via SDK safe wrapper
bool save_encoder_value(uint32_t value) {
    if (saved_data->magic_header == STORAGE_MAGIC &&
        saved_data->encoder_value == value) {
        save_pending_f = false;
        return true;
    }
    INFO_PUTS("saving...\n");
    encoder_storage_t data_to_save;
    data_to_save.magic_header = STORAGE_MAGIC;
    data_to_save.encoder_value = value;

    int status = flash_safe_execute(flash_program_worker, &data_to_save, 100);
    char buff[32];
    snprintf(buff, sizeof(buff), "flash result: %d", status);
    INFO_PUTS(buff);
    return (status == PICO_OK);
}

static void process_flash_save() {
    if (save_pending_f && time_reached(save_deadline)) {
        save_pending_f = false;
        save_encoder_value(rotary_value);
    }
}

uint32_t load_encoder_value(uint32_t default_value) {
    char buffer[100];
    if (saved_data->magic_header == STORAGE_MAGIC) {
        snprintf(buffer, sizeof(buffer), "Restored encoder value: %" PRIu32 "\n", saved_data->encoder_value);
        DEBUG_PUTS(buffer);
        return (uint32_t)saved_data->encoder_value;
    } else {
        snprintf(buffer, sizeof(buffer), "No valid flash data (magic 0x%08" PRIX32"). Using default: %" PRIu32 "\n", saved_data->magic_header, default_value);
        DEBUG_PUTS(buffer);
        return default_value;
    }
}

extern queue_t sensor_data_q;
extern queue_t rotary_data_q;
extern queue_t setpoint_data_q;

static bool publish_setpoint_to_core0(uint16_t setpoint) {
    SetpointData data = {
        .setpoint = setpoint,
        .mode = mode,
        .pwm = pwm,
        .save_pending_f = save_pending_f,
        .save_deadline = save_deadline
    };
    return queue_try_add(&rotary_data_q, &data);
}

static void reset_pid(pid_ctrl_t* pid_ctrl) {
    pid_init(pid_ctrl, 0.2f, 0.4f, 0.05f, 0, 100);
}

void core1_entry() {
    motor_init();

    SensorData last_sensor_data = {0};
    SetpointData last_setpoint_data = {0};

    // sleep_ms(5000);
    char buffer[100];
    bool fresh = false;

    pid_ctrl_t pid = {0};
    reset_pid(&pid); // Initialize PID controller with gains and output limits

    absolute_time_t next_print = make_timeout_time_ms(100);
    // absolute_time_t next_motor_update = make_timeout_time_ms(100);
    absolute_time_t queue_poll_time = make_timeout_time_ms(200);

    if(mode == CONTROL_MODE_MANUAL) {
        INFO_PUTS("starting in MANUAL mode\n");
    } else if (mode == CONTROL_MODE_PID)
    {
        INFO_PUTS("starting in PID mode\n");
    }

    rotary_value = load_encoder_value(0);
    snprintf(buffer, sizeof(buffer), "setpoint data loaded: %" PRIu16 "\n", rotary_value);
    INFO_PUTS(buffer);
    
    publish_setpoint_to_core0(rotary_value);

    while (1) {
        
        rotary_changed();
        
        if (time_reached(queue_poll_time)) {
            queue_poll_time = make_timeout_time_ms(200);
            fresh = queue_try_remove(&sensor_data_q, &last_sensor_data);
            if(fresh) {
                snprintf(buffer, sizeof(buffer), "Core 1: Received sensor data: %.2f at %u ms\n", last_sensor_data.data, last_sensor_data.updated_ms);
                DEBUG_PUTS(buffer);
            }
            fresh = queue_try_remove(&setpoint_data_q, &last_setpoint_data);
            if(fresh && mode != last_setpoint_data.mode) {
                mode = last_setpoint_data.mode;
                snprintf(buffer, sizeof(buffer), "mode changed to %d", (int)mode);
                INFO_PUTS(buffer);
                // if mode switched to PID (from another mode) reset PID to clean old accumulated values
                if (mode == CONTROL_MODE_PID) reset_pid(&pid);
            }

            if (last_sensor_data.updated_ms > 0 && mode == CONTROL_MODE_PID) {
                float output = pid_controller((float)rotary_value, last_sensor_data.data, &pid, 0.2f);
            }

            if(mode == CONTROL_MODE_MANUAL) pwm = rotary_value;
            else if(mode == CONTROL_MODE_PID) pwm = pid.output;
            

            if(publish_setpoint_to_core0(rotary_value)) rotary_changed_f = false;
            

            set_motor_speed(pwm);
        }
        
        if (time_reached(next_print)) {
            char buffer[100];
            snprintf(buffer, sizeof(buffer), "Rotary encoder value: %d\n", rotary_value);
            DEBUG_PUTS(buffer);
            next_print = make_timeout_time_ms(100);
        }

        // set_motor_speed((uint32_t)GET_PWM_NORMALIZED(min_max_scale(rotary_value, pid.output_min, pid.output_max)));

        process_flash_save();

        sleep_us(500);
    }
}

static void init_input(uint pin) {
    gpio_init(pin);
    gpio_set_dir(pin, GPIO_IN);
    gpio_pull_up(pin);
}

// Initialize GPIOs and Hardware PWM
void motor_init(void) {
    // Set up direction pins
    gpio_init(IN1_PIN);
    gpio_set_dir(IN1_PIN, GPIO_OUT);
    gpio_init(IN2_PIN);
    gpio_set_dir(IN2_PIN, GPIO_OUT);

    // Hardcode to forward direction
    gpio_put(IN1_PIN, 0);
    gpio_put(IN2_PIN, 1);

    init_input(CLK_PIN);
    init_input(DT_PIN);
    init_input(SW_PIN);

    // Set up PWM
    gpio_set_function(ENA_PIN, GPIO_FUNC_PWM);
    uint slice_num = pwm_gpio_to_slice_num(ENA_PIN);
    pwm_wrap = (clock_get_hz(clk_sys) / PWM_FREQUENCY_HZ) - 1;

    pwm_config config = pwm_get_default_config();
    pwm_config_set_clkdiv(&config, 1.0f);
    pwm_config_set_wrap(&config, pwm_wrap);

    pwm_init(slice_num, &config, true);
    
    // Start with the motor off
    pwm_set_gpio_level(ENA_PIN, 0);

    DEBUG_PUTS("core 1 pins initialized\n");
}

// Set speed (0-100) 
void set_motor_speed(uint32_t percent) {
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    
    uint16_t level = (uint16_t)((percent * pwm_wrap) / 100);
    pwm_set_gpio_level(ENA_PIN, level);
}
