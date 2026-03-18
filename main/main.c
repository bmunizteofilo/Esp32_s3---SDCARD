/*
 * SPDX-FileCopyrightText: 2010-2022 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: CC0-1.0
 */

#include <stdio.h>
#include <inttypes.h>
#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_chip_info.h"
#include "esp_err.h"
#include "esp_flash.h"
#include "esp_log.h"
#include "esp_system.h"
#include "sdcard.h"

static const char *TAG = "MAIN";

void app_main(void)
{

    sdcard_handle_t sd;
    sdcard_space_info_t info;
    esp_err_t ret;

    ret = sdcard_init(&sd);
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "sdcard_init falhou");
        return;
    }

    sdcard_sdspi_config_t spi_cfg =
        {
            .host = SPI2_HOST,
            .pin_miso = 38,
            .pin_mosi = 40,
            .pin_sck = 39,
            .pin_cs = 41,
            .pin_cd = -1,
            .pin_wp = -1,
            .dma_channel = SPI_DMA_CH_AUTO,
            .max_freq_khz = 5000000};

    sdcard_mount_config_t mount_cfg =
        {
            .mount_point = "/sdcard",
            .format_if_mount_failed = false,
            .max_files = 8,
            .allocation_unit_size = 16 * 1024};

    ret = sdcard_mount_sdspi(&sd, &spi_cfg, &mount_cfg);
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "Erro ao montar SD: %s", esp_err_to_name(ret));
        sdcard_deinit(&sd);
        return;
    }

    ret = sdcard_mkdir_recursive(&sd, "logs_gerais/2026/marco_2026");
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "Falha ao criar pasta: %s", esp_err_to_name(ret));
    }

    ret = sdcard_write_text_file(&sd, "logs_gerais/2026/marco_2026/teste_log_01.txt", "Primeira linha\n", false);
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "Falha ao criar arquivo texto: %s", esp_err_to_name(ret));
    }

    ret = sdcard_appendf(&sd, "logs_gerais/2026/marco_2026/teste_log_01.txt", "Valor=%d\n", 1234);
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "Falha ao append no arquivo texto: %s", esp_err_to_name(ret));
    }

    if (sdcard_get_space_info(&sd, &info) == ESP_OK)
    {
        ESP_LOGI(TAG, "Total: %llu bytes", (unsigned long long)info.total_bytes);
        ESP_LOGI(TAG, "Livre: %llu bytes", (unsigned long long)info.free_bytes);
    }

    sdcard_list_dir(&sd, "logs_gerais");

    sdcard_unmount(&sd);
    sdcard_deinit(&sd);

    while (1)
    {
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}
