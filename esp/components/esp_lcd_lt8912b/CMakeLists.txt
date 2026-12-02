# The LT8912B bridge needs MIPI-DSI, which only the ESP32-P4 has.
if(IDF_TARGET STREQUAL "esp32p4")
    set(lt8912b_srcs "esp_lcd_lt8912b.c")
else()
    set(lt8912b_srcs "")
endif()

idf_component_register(SRCS ${lt8912b_srcs}
                       INCLUDE_DIRS "include"
                       REQUIRES "esp_lcd"
                       PRIV_REQUIRES "esp_driver_gpio")
