file(GLOB_RECURSE MAIN_SOURCES_C    "*.c")

#drivers
file( GLOB_RECURSE SDCARD "${CMAKE_SOURCE_DIR}/drivers/sdcard/*.c" )

idf_component_register(
                    SRCS    ${MAIN_SOURCES_C}
                            ${SDCARD}

                    INCLUDE_DIRS    "."
                                    "${CMAKE_SOURCE_DIR}/drivers/sdcard"

                    REQUIRES    spi_flash 
                                fatfs 
                                esp_driver_sdmmc 
                                esp_driver_sdspi 
                                esp_driver_spi 
                                freertos
                    
)
