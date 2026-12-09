#ifndef COMMON_H
#define COMMON_H

#include "pico/stdlib.h"

#ifdef CYW43_WL_GPIO_LED_PIN
#include "pico/cyw43_arch.h"
#endif

#include "hardware/uart.h"
#include "hardware/gpio.h"

// UART defines
// By default the stdout UART is `uart0`, so we will use the second one
#define UART_ID uart0
#define UART_ID_MAX485 uart1
#define BAUD_RATE 115200 // 115200
#define BAUD_RATE_MAX485 9600

// Use pins 0 and 1 for UART0
// Pins can be changed, see the GPIO function select table in the datasheet for information on GPIO assignments
#define UART_TX_PIN 0
#define UART_RX_PIN 1

#define UART_TX_PIN_MAX485 20
#define UART_RX_PIN_MAX485 21

#define RE_DE_PIN 18

#define CLK_PIN  13
#define DT_PIN   12
#define SW_PIN   11
#define DEBOUNCE_US 100

#define MOTOR_MIN_PWM 0
#define MOTOR_MAX_PWM 100

#define GET_PWM_NORMALIZED(val) (MOTOR_MIN_PWM) + ((val) * ((MOTOR_MAX_PWM) - (MOTOR_MIN_PWM)))

#define MACRO(num, str) {\
			printf("%d", num);\
			printf(" is");\
			printf(" %s number", str);\
			printf("\n");\
		   }


#ifdef CYW43_WL_GPIO_LED_PIN
    #define BOARD_LED_SET(on) (cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, on))
#else
    #define BOARD_LED_SET(on) (gpio_put(PICO_DEFAULT_LED_PIN, on))
#endif

#endif // COMMON_H