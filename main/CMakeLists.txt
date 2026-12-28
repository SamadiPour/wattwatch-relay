set(srcs main.c frame.c store.c plan.c aes_port.c queue.c net.c uplink.c ask.c update.c led.c settings.c)
if(CONFIG_RELAY_SIMULATE)
    list(APPEND srcs inverter_sim.c)
else()
    list(APPEND srcs inverter_ble.c)
endif()
idf_component_register(SRCS ${srcs} INCLUDE_DIRS "."
    PRIV_REQUIRES bt esp_wifi esp_http_client nvs_flash app_update esp_partition json mbedtls esp_driver_gpio
                  esp_timer esp_app_format esp_coex)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
