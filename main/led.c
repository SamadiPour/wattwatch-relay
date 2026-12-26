// The status LED, to find a good place for the board without a computer. Every two seconds:
//   1 blink    all well: linked to the inverter, wattwatch answers
//   2 blinks   linked to the inverter, but wattwatch does not answer (readings are queued)
//   3 blinks   wattwatch answers, but the inverter is out of Bluetooth reach (or its Bluetooth is taken)
//   flicker    neither
#include "driver/gpio.h"
#include "esp_timer.h"
#include "relay.h"

#if CONFIG_RELAY_LED_GPIO >= 0
static void tick(void *arg) {
    (void)arg;
    static int step;
    bool inverter = inverter_status().linked, server = atomic_load(&uplink_ok);
    int blinks = inverter && server ? 1 : inverter ? 2 : server ? 3 : 8;
    step = (step + 1) % 16;
    gpio_set_level(CONFIG_RELAY_LED_GPIO, step % 2 == 0 && step / 2 < blinks);
}
#endif

void led_start(void) {
#if CONFIG_RELAY_LED_GPIO >= 0
    gpio_reset_pin(CONFIG_RELAY_LED_GPIO);
    gpio_set_direction(CONFIG_RELAY_LED_GPIO, GPIO_MODE_OUTPUT);
    static esp_timer_handle_t timer;
    const esp_timer_create_args_t t = {.callback = tick, .name = "led"};
    ESP_ERROR_CHECK(esp_timer_create(&t, &timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(timer, 125000));
#endif
}
