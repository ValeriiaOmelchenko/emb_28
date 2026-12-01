idf_component_register(SRCS "main.c"
                       PRIV_REQUIRES esp_driver_gpio esp_adc esp_timer)

# Суворіші попередження для нашого коду (ESP-IDF уже додає -Wall, стандарт C - gnu17).
target_compile_options(${COMPONENT_LIB} PRIVATE -Wextra -Wshadow)
