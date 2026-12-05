idf_component_register(SRCS "main.c" "airlock.c" "inputs.c" "journal.c" "logger.c" "heart.c"
                       PRIV_REQUIRES esp_driver_gpio esp_timer esp_rom esp_hw_support)

# Суворіші попередження для нашого коду (ESP-IDF уже додає -Wall, стандарт C - gnu17).
target_compile_options(${COMPONENT_LIB} PRIVATE -Wextra -Wshadow)
