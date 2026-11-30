idf_component_register(
  SRCS "main.cpp" "display.cpp" "net.cpp"
  INCLUDE_DIRS "."
  REQUIRES switch2_pro nvs esp_driver_gpio esp_driver_spi esp_driver_usb_serial_jtag
           esp_wifi esp_netif esp_event esp_http_server nvs_flash esp_timer mqtt)
