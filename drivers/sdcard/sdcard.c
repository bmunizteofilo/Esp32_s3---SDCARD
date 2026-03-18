/**
 * @file sdcard.c
 * @brief Implementação da biblioteca de abstração para cartão SD no ESP32-S3.
 *
 * Esta implementação usa as APIs de alto nível do ESP-IDF para montar
 * o cartão SD com FatFs + VFS.
 */

/*==========================================================================*/
/* INCLUDES                                                                 */
/*==========================================================================*/

#include "sdcard.h"

#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/unistd.h>
#include <dirent.h>

#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "esp_intr_types.h"
#include "driver/sdmmc_host.h"
#include "driver/sdspi_host.h"
#include "driver/spi_master.h"
#include "ff.h"

/*==========================================================================*/
/* DEFINES                                                                  */
/*==========================================================================*/

static const char *TAG = "SDCARD";

/*==========================================================================*/
/* FUNÇÕES INTERNAS                                                         */
/*==========================================================================*/

/**
 * @brief Converte milissegundos para ticks do FreeRTOS.
 *
 * @param timeout_ms Tempo em milissegundos.
 *
 * @return Quantidade correspondente em ticks.
 */
static TickType_t sdcard_ms_to_ticks(uint32_t timeout_ms)
{
    return pdMS_TO_TICKS(timeout_ms);
}

/**
 * @brief Tenta obter o mutex da biblioteca.
 *
 * @param handle Ponteiro para o handle.
 *
 * @return
 * - ESP_OK se conseguiu travar o mutex
 * - ESP_ERR_INVALID_ARG se handle inválido
 * - ESP_ERR_TIMEOUT se não conseguiu dentro do tempo limite
 */
static esp_err_t sdcard_lock(sdcard_handle_t *handle)
{
    if ((handle == NULL) || (handle->mutex == NULL))
    {
        return ESP_ERR_INVALID_ARG;
    }

    if (xSemaphoreTake(handle->mutex, sdcard_ms_to_ticks(SDCARD_MUTEX_TIMEOUT_MS)) != pdTRUE)
    {
        return ESP_ERR_TIMEOUT;
    }

    return ESP_OK;
}

/**
 * @brief Libera o mutex da biblioteca.
 *
 * @param handle Ponteiro para o handle.
 */
static void sdcard_unlock(sdcard_handle_t *handle)
{
    if ((handle != NULL) && (handle->mutex != NULL))
    {
        (void)xSemaphoreGive(handle->mutex);
    }
}

/**
 * @brief Valida se o handle é válido e se o cartão está montado.
 *
 * @param handle Ponteiro para o handle.
 *
 * @return
 * - ESP_OK se estiver pronto para uso
 * - ESP_ERR_INVALID_ARG se handle inválido
 * - ESP_ERR_INVALID_STATE se não estiver montado
 */
static esp_err_t sdcard_validate_mounted(const sdcard_handle_t *handle)
{
    if (handle == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }

    if (!handle->mounted)
    {
        return ESP_ERR_INVALID_STATE;
    }

    return ESP_OK;
}

/**
 * @brief Salva o ponto de montagem internamente no handle.
 *
 * @param handle Ponteiro para o handle.
 * @param mount_point String do ponto de montagem.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - ESP_ERR_INVALID_ARG em caso de erro
 */
static esp_err_t sdcard_store_mount_point(sdcard_handle_t *handle, const char *mount_point)
{
    size_t len;

    if ((handle == NULL) || (mount_point == NULL))
    {
        return ESP_ERR_INVALID_ARG;
    }

    len = strlen(mount_point);
    if ((len == 0U) || (len >= sizeof(handle->mount_point)))
    {
        return ESP_ERR_INVALID_ARG;
    }

    memset(handle->mount_point, 0, sizeof(handle->mount_point));
    memcpy(handle->mount_point, mount_point, len);

    return ESP_OK;
}

/**
 * @brief Emite um log mais claro para falhas de montagem FAT.
 *
 * @param api_name Nome da API de montagem usada.
 * @param ret Código de retorno da API do ESP-IDF.
 * @param format_if_mount_failed Indica se a formatação automática está habilitada.
 */
static void sdcard_log_mount_failure(const char *api_name,
                                     esp_err_t ret,
                                     bool format_if_mount_failed)
{
    if (api_name == NULL)
    {
        api_name = "sdcard_mount";
    }

    ESP_LOGE(TAG, "%s falhou: %s", api_name, esp_err_to_name(ret));

    if ((ret == ESP_FAIL) && !format_if_mount_failed)
    {
        ESP_LOGW(TAG,
                 "Cartao SD respondeu, mas nao foi possivel montar um volume FAT valido.");
        ESP_LOGW(TAG,
                 "Isso normalmente indica cartao sem FAT/FAT32, formatado em exFAT ou sistema de arquivos corrompido.");
        ESP_LOGW(TAG,
                 "A formatacao automatica esta desabilitada (format_if_mount_failed=false), entao nada sera apagado.");
    }
}

/**
 * @brief Monta caminho absoluto com base no mount point e caminho relativo.
 *
 * Exemplos:
 * - mount_point = "/sdcard"
 * - rel_path    = "logs/app.txt"
 * - resultado   = "/sdcard/logs/app.txt"
 *
 * @param handle Ponteiro para o handle.
 * @param rel_path Caminho relativo.
 * @param out_path Buffer de saída.
 * @param out_size Tamanho do buffer.
 *
 * @return true em caso de sucesso, false em caso de erro.
 */
static bool sdcard_build_full_path(const sdcard_handle_t *handle,
                                   const char *rel_path,
                                   char *out_path,
                                   size_t out_size)
{
    int written;

    if ((handle == NULL) || (rel_path == NULL) || (out_path == NULL))
    {
        return false;
    }

    if (!handle->mounted)
    {
        return false;
    }

    if (rel_path[0] == '\0')
    {
        written = snprintf(out_path, out_size, "%s", handle->mount_point);
        return ((written > 0) && ((size_t)written < out_size));
    }

    while (*rel_path == '/')
    {
        rel_path++;
    }

    written = snprintf(out_path, out_size, "%s/%s", handle->mount_point, rel_path);
    return ((written > 0) && ((size_t)written < out_size));
}

/**
 * @brief Cria um diretório simples sem reler/travar o mutex.
 *
 * Esta rotina assume que o chamador já validou o handle e, quando
 * necessário, já adquiriu o mutex da biblioteca.
 *
 * @param handle Ponteiro para o handle.
 * @param path Caminho relativo ao ponto de montagem.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - Código de erro em caso de falha
 */
static esp_err_t sdcard_mkdir_locked(sdcard_handle_t *handle, const char *path)
{
    char full_path[SDCARD_PATH_MAX_LEN];

    if ((handle == NULL) || (path == NULL))
    {
        return ESP_ERR_INVALID_ARG;
    }

    if (!sdcard_build_full_path(handle, path, full_path, sizeof(full_path)))
    {
        return ESP_ERR_INVALID_ARG;
    }

    if (mkdir(full_path, 0775) != 0)
    {
        if (errno == EEXIST)
        {
            return ESP_OK;
        }

        ESP_LOGE(TAG, "Falha ao criar diretório '%s', errno=%d", full_path, errno);
        return ESP_FAIL;
    }

    return ESP_OK;
}

/**
 * @brief Cria diretórios recursivamente sem reler/travar o mutex.
 *
 * Esta rotina assume que o chamador já validou o handle e, quando
 * necessário, já adquiriu o mutex da biblioteca.
 *
 * @param handle Ponteiro para o handle.
 * @param path Caminho relativo.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - Código de erro em caso de falha
 */
static esp_err_t sdcard_mkdir_recursive_locked(sdcard_handle_t *handle, const char *path)
{
    esp_err_t ret;
    char temp[SDCARD_PATH_MAX_LEN];
    size_t i;
    size_t len;

    if ((handle == NULL) || (path == NULL))
    {
        return ESP_ERR_INVALID_ARG;
    }

    len = strlen(path);
    if ((len == 0U) || (len >= sizeof(temp)))
    {
        return ESP_ERR_INVALID_ARG;
    }

    memset(temp, 0, sizeof(temp));
    strcpy(temp, path);

    /**
     * A lógica abaixo percorre a string do caminho e vai temporariamente
     * substituindo cada '/' por '\0' para criar cada nível de diretório.
     */
    for (i = 1; i < len; i++)
    {
        if (temp[i] == '/')
        {
            temp[i] = '\0';
            ret = sdcard_mkdir_locked(handle, temp);
            if (ret != ESP_OK)
            {
                return ret;
            }
            temp[i] = '/';
        }
    }

    return sdcard_mkdir_locked(handle, temp);
}

/**
 * @brief Garante que o diretório pai de um arquivo exista.
 *
 * Esta função é útil antes de criar arquivos em caminhos como:
 * "logs/2026/marco/app.txt"
 *
 * @param handle Ponteiro para o handle.
 * @param file_path Caminho relativo do arquivo.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - Código de erro em caso de falha
 */
static esp_err_t sdcard_ensure_parent_dir(sdcard_handle_t *handle, const char *file_path)
{
    char temp[SDCARD_PATH_MAX_LEN];
    char *last_slash;

    if ((handle == NULL) || (file_path == NULL))
    {
        return ESP_ERR_INVALID_ARG;
    }

    if (strlen(file_path) >= sizeof(temp))
    {
        return ESP_ERR_INVALID_ARG;
    }

    memset(temp, 0, sizeof(temp));
    strcpy(temp, file_path);

    last_slash = strrchr(temp, '/');
    if (last_slash == NULL)
    {
        return ESP_OK;
    }

    *last_slash = '\0';

    if (temp[0] == '\0')
    {
        return ESP_OK;
    }

    return sdcard_mkdir_recursive_locked(handle, temp);
}

/**
 * @brief Implementação interna de escrita formatada usando va_list.
 *
 * @param handle Ponteiro para o handle.
 * @param path Caminho relativo do arquivo.
 * @param fmt String de formatação.
 * @param args Lista de argumentos variáveis.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - Código de erro em caso de falha
 */
static esp_err_t sdcard_vappendf(sdcard_handle_t *handle,
                                 const char *path,
                                 const char *fmt,
                                 va_list args)
{
    esp_err_t ret;
    char full_path[SDCARD_PATH_MAX_LEN];
    FILE *fp;
    va_list args_copy;

    ret = sdcard_validate_mounted(handle);
    if (ret != ESP_OK)
    {
        return ret;
    }

    if ((path == NULL) || (fmt == NULL))
    {
        return ESP_ERR_INVALID_ARG;
    }

    ret = sdcard_ensure_parent_dir(handle, path);
    if (ret != ESP_OK)
    {
        return ret;
    }

    if (!sdcard_build_full_path(handle, path, full_path, sizeof(full_path)))
    {
        return ESP_ERR_INVALID_ARG;
    }

    fp = fopen(full_path, "a");
    if (fp == NULL)
    {
        ESP_LOGE(TAG, "Falha ao abrir arquivo para append: %s", full_path);
        return ESP_FAIL;
    }

    /**
     * Copiamos a lista de argumentos porque algumas implementações de C
     * podem invalidar o va_list original após o uso.
     */
    va_copy(args_copy, args);
    if (vfprintf(fp, fmt, args_copy) < 0)
    {
        va_end(args_copy);
        fclose(fp);
        ESP_LOGE(TAG, "Falha em vfprintf() para: %s", full_path);
        return ESP_FAIL;
    }
    va_end(args_copy);

    fflush(fp);
    fclose(fp);

    return ESP_OK;
}

/*==========================================================================*/
/* API                                                                      */
/*==========================================================================*/

/**
 * @brief Inicializa a estrutura de controle da biblioteca.
 *
 * @param handle Ponteiro para o handle.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - ESP_ERR_INVALID_ARG se handle inválido
 * - ESP_ERR_NO_MEM se falhar ao criar o mutex
 */
esp_err_t sdcard_init(sdcard_handle_t *handle)
{
    if (handle == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }

    memset(handle, 0, sizeof(*handle));

    handle->mode = SDCARD_MODE_NONE;
    handle->mounted = false;
    handle->card = NULL;
    handle->spi_bus_initialized = false;
    handle->auto_free_spi_bus = false;
    handle->spi_host = SPI2_HOST;

    handle->mutex = xSemaphoreCreateMutex();
    if (handle->mutex == NULL)
    {
        return ESP_ERR_NO_MEM;
    }

    return ESP_OK;
}

/**
 * @brief Finaliza a biblioteca, desmontando o cartão se necessário.
 *
 * @param handle Ponteiro para o handle.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - ESP_ERR_INVALID_ARG se handle inválido
 * - Outros erros se o unmount falhar
 */
esp_err_t sdcard_deinit(sdcard_handle_t *handle)
{
    esp_err_t ret;

    if (handle == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }

    if (handle->mounted)
    {
        ret = sdcard_unmount(handle);
        if (ret != ESP_OK)
        {
            return ret;
        }
    }

    if (handle->mutex != NULL)
    {
        vSemaphoreDelete(handle->mutex);
        handle->mutex = NULL;
    }

    memset(handle->mount_point, 0, sizeof(handle->mount_point));
    handle->mode = SDCARD_MODE_NONE;
    handle->card = NULL;
    handle->mounted = false;

    return ESP_OK;
}

/**
 * @brief Monta o cartão SD em modo SDSPI.
 *
 * @param handle Ponteiro para o handle.
 * @param bus_cfg Configuração do barramento SPI.
 * @param mount_cfg Configuração de montagem.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - Código de erro do ESP-IDF em caso de falha
 */
esp_err_t sdcard_mount_sdspi(sdcard_handle_t *handle,
                             const sdcard_sdspi_config_t *bus_cfg,
                             const sdcard_mount_config_t *mount_cfg)
{
    esp_err_t ret;
    spi_bus_config_t spi_bus_cfg;
    sdspi_device_config_t slot_config;
    sdmmc_host_t host;
    esp_vfs_fat_mount_config_t vfs_mount_cfg;

    if ((handle == NULL) || (bus_cfg == NULL) || (mount_cfg == NULL) || (mount_cfg->mount_point == NULL))
    {
        return ESP_ERR_INVALID_ARG;
    }

    ret = sdcard_lock(handle);
    if (ret != ESP_OK)
    {
        return ret;
    }

    if (handle->mounted)
    {
        sdcard_unlock(handle);
        return ESP_ERR_INVALID_STATE;
    }

    ret = sdcard_store_mount_point(handle, mount_cfg->mount_point);
    if (ret != ESP_OK)
    {
        sdcard_unlock(handle);
        return ret;
    }

    memset(&vfs_mount_cfg, 0, sizeof(vfs_mount_cfg));
    vfs_mount_cfg.format_if_mount_failed = mount_cfg->format_if_mount_failed;
    vfs_mount_cfg.max_files = mount_cfg->max_files;
    vfs_mount_cfg.allocation_unit_size = mount_cfg->allocation_unit_size;
    vfs_mount_cfg.disk_status_check_enable = false;
    vfs_mount_cfg.use_one_fat = false;

    memset(&spi_bus_cfg, 0, sizeof(spi_bus_cfg));
    spi_bus_cfg.mosi_io_num = bus_cfg->pin_mosi;
    spi_bus_cfg.miso_io_num = bus_cfg->pin_miso;
    spi_bus_cfg.sclk_io_num = bus_cfg->pin_sck;
    spi_bus_cfg.quadwp_io_num = -1;
    spi_bus_cfg.quadhd_io_num = -1;
    spi_bus_cfg.data4_io_num = -1;
    spi_bus_cfg.data5_io_num = -1;
    spi_bus_cfg.data6_io_num = -1;
    spi_bus_cfg.data7_io_num = -1;
    spi_bus_cfg.max_transfer_sz = 4096;
    spi_bus_cfg.flags = SPICOMMON_BUSFLAG_MASTER;
    spi_bus_cfg.isr_cpu_id = ESP_INTR_CPU_AFFINITY_AUTO;
    spi_bus_cfg.intr_flags = 0;

    ret = spi_bus_initialize(bus_cfg->host, &spi_bus_cfg, bus_cfg->dma_channel);
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "spi_bus_initialize() falhou: %s", esp_err_to_name(ret));
        sdcard_unlock(handle);
        return ret;
    }

    handle->spi_bus_initialized = true;
    handle->auto_free_spi_bus = true;
    handle->spi_host = bus_cfg->host;

    slot_config = (sdspi_device_config_t)SDSPI_DEVICE_CONFIG_DEFAULT();
    slot_config.host_id = bus_cfg->host;
    slot_config.gpio_cs = bus_cfg->pin_cs;
    slot_config.gpio_cd = bus_cfg->pin_cd;
    slot_config.gpio_wp = bus_cfg->pin_wp;

    host = (sdmmc_host_t)SDSPI_HOST_DEFAULT();

    /**
     * No SDSPI o campo max_freq_khz pode ser ajustado para reduzir problemas
     * de integridade de sinal em placas, protoboards ou cabos longos.
     */
    if (bus_cfg->max_freq_khz > 0)
    {
        host.max_freq_khz = bus_cfg->max_freq_khz;
    }

    ret = esp_vfs_fat_sdspi_mount(handle->mount_point,
                                  &host,
                                  &slot_config,
                                  &vfs_mount_cfg,
                                  &handle->card);
    if (ret != ESP_OK)
    {
        sdcard_log_mount_failure("esp_vfs_fat_sdspi_mount()",
                                 ret,
                                 mount_cfg->format_if_mount_failed);

        if (handle->spi_bus_initialized)
        {
            (void)spi_bus_free(handle->spi_host);
            handle->spi_bus_initialized = false;
            handle->auto_free_spi_bus = false;
        }

        sdcard_unlock(handle);
        return ret;
    }

    handle->mode = SDCARD_MODE_SDSPI;
    handle->mounted = true;

    sdcard_unlock(handle);

    ESP_LOGI(TAG, "Cartão SD montado via SDSPI em %s", handle->mount_point);
    sdcard_print_info(handle);

    return ESP_OK;
}

/**
 * @brief Monta o cartão SD em modo SDMMC.
 *
 * @param handle Ponteiro para o handle.
 * @param bus_cfg Configuração do barramento SDMMC.
 * @param mount_cfg Configuração de montagem.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - Código de erro do ESP-IDF em caso de falha
 */
esp_err_t sdcard_mount_sdmmc(sdcard_handle_t *handle,
                             const sdcard_sdmmc_config_t *bus_cfg,
                             const sdcard_mount_config_t *mount_cfg)
{
    esp_err_t ret;
    sdmmc_host_t host;
    sdmmc_slot_config_t slot_config;
    esp_vfs_fat_mount_config_t vfs_mount_cfg;

    if ((handle == NULL) || (bus_cfg == NULL) || (mount_cfg == NULL) || (mount_cfg->mount_point == NULL))
    {
        return ESP_ERR_INVALID_ARG;
    }

    if ((bus_cfg->width != 1) && (bus_cfg->width != 4))
    {
        return ESP_ERR_INVALID_ARG;
    }

    ret = sdcard_lock(handle);
    if (ret != ESP_OK)
    {
        return ret;
    }

    if (handle->mounted)
    {
        sdcard_unlock(handle);
        return ESP_ERR_INVALID_STATE;
    }

    ret = sdcard_store_mount_point(handle, mount_cfg->mount_point);
    if (ret != ESP_OK)
    {
        sdcard_unlock(handle);
        return ret;
    }

    memset(&vfs_mount_cfg, 0, sizeof(vfs_mount_cfg));
    vfs_mount_cfg.format_if_mount_failed = mount_cfg->format_if_mount_failed;
    vfs_mount_cfg.max_files = mount_cfg->max_files;
    vfs_mount_cfg.allocation_unit_size = mount_cfg->allocation_unit_size;
    vfs_mount_cfg.disk_status_check_enable = false;
    vfs_mount_cfg.use_one_fat = false;

    host = (sdmmc_host_t)SDMMC_HOST_DEFAULT();
    host.slot = bus_cfg->slot;

    if (bus_cfg->max_freq_khz > 0)
    {
        host.max_freq_khz = bus_cfg->max_freq_khz;
    }

    slot_config = (sdmmc_slot_config_t)SDMMC_SLOT_CONFIG_DEFAULT();
    slot_config.width = bus_cfg->width;
    slot_config.clk = bus_cfg->pin_clk;
    slot_config.cmd = bus_cfg->pin_cmd;
    slot_config.d0 = bus_cfg->pin_d0;
    slot_config.d1 = bus_cfg->pin_d1;
    slot_config.d2 = bus_cfg->pin_d2;
    slot_config.d3 = bus_cfg->pin_d3;
    slot_config.cd = bus_cfg->pin_cd;
    slot_config.wp = bus_cfg->pin_wp;

    /**
     * No ESP32-S3 o host SDMMC usa GPIO matrix, então os sinais podem ser
     * roteados para GPIOs arbitrários, desde que o hardware esteja correto.
     */
    ret = esp_vfs_fat_sdmmc_mount(handle->mount_point,
                                  &host,
                                  &slot_config,
                                  &vfs_mount_cfg,
                                  &handle->card);
    if (ret != ESP_OK)
    {
        sdcard_log_mount_failure("esp_vfs_fat_sdmmc_mount()",
                                 ret,
                                 mount_cfg->format_if_mount_failed);
        sdcard_unlock(handle);
        return ret;
    }

    handle->mode = SDCARD_MODE_SDMMC;
    handle->mounted = true;
    handle->spi_bus_initialized = false;
    handle->auto_free_spi_bus = false;

    sdcard_unlock(handle);

    ESP_LOGI(TAG, "Cartão SD montado via SDMMC em %s", handle->mount_point);
    sdcard_print_info(handle);

    return ESP_OK;
}

/**
 * @brief Desmonta o cartão SD e libera recursos associados.
 *
 * @param handle Ponteiro para o handle.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - ESP_ERR_INVALID_ARG se handle inválido
 * - ESP_ERR_INVALID_STATE se não estiver montado
 * - Outros erros do ESP-IDF em caso de falha
 */
esp_err_t sdcard_unmount(sdcard_handle_t *handle)
{
    esp_err_t ret;

    if (handle == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }

    ret = sdcard_lock(handle);
    if (ret != ESP_OK)
    {
        return ret;
    }

    if (!handle->mounted)
    {
        sdcard_unlock(handle);
        return ESP_ERR_INVALID_STATE;
    }

    ret = esp_vfs_fat_sdcard_unmount(handle->mount_point, handle->card);
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "esp_vfs_fat_sdcard_unmount() falhou: %s", esp_err_to_name(ret));
        sdcard_unlock(handle);
        return ret;
    }

    /**
     * Se a biblioteca inicializou o barramento SPI, ela também pode liberá-lo
     * automaticamente no unmount.
     */
    if ((handle->mode == SDCARD_MODE_SDSPI) &&
        handle->spi_bus_initialized &&
        handle->auto_free_spi_bus)
    {
        ret = spi_bus_free(handle->spi_host);
        if (ret != ESP_OK)
        {
            ESP_LOGW(TAG, "spi_bus_free() retornou: %s", esp_err_to_name(ret));
        }

        handle->spi_bus_initialized = false;
        handle->auto_free_spi_bus = false;
    }

    handle->mounted = false;
    handle->mode = SDCARD_MODE_NONE;
    handle->card = NULL;
    memset(handle->mount_point, 0, sizeof(handle->mount_point));

    sdcard_unlock(handle);

    ESP_LOGI(TAG, "Cartão SD desmontado com sucesso");
    return ESP_OK;
}

/**
 * @brief Verifica se o cartão está montado.
 *
 * @param handle Ponteiro para o handle.
 *
 * @return true se montado, false caso contrário.
 */
bool sdcard_is_mounted(const sdcard_handle_t *handle)
{
    if (handle == NULL)
    {
        return false;
    }

    return handle->mounted;
}

/**
 * @brief Retorna o ponto de montagem atual.
 *
 * @param handle Ponteiro para o handle.
 *
 * @return String interna com o mount point, ou NULL em caso de erro.
 */
const char *sdcard_get_mount_point(const sdcard_handle_t *handle)
{
    if (handle == NULL)
    {
        return NULL;
    }

    return handle->mount_point;
}

/**
 * @brief Imprime informações do cartão.
 *
 * @param handle Ponteiro para o handle.
 */
void sdcard_print_info(const sdcard_handle_t *handle)
{
    if ((handle == NULL) || (handle->card == NULL))
    {
        ESP_LOGW(TAG, "Informações do cartão indisponíveis");
        return;
    }

    sdmmc_card_print_info(stdout, handle->card);
}

/**
 * @brief Obtém espaço total e livre do cartão.
 *
 * @param handle Ponteiro para o handle.
 * @param info Estrutura de saída.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - Código de erro em caso de falha
 */
esp_err_t sdcard_get_space_info(sdcard_handle_t *handle,
                                sdcard_space_info_t *info)
{
    esp_err_t ret;
    FATFS *fs;
    DWORD free_clusters;
    DWORD total_clusters;
    DWORD sectors_per_cluster;
    FRESULT fr;

    if ((handle == NULL) || (info == NULL))
    {
        return ESP_ERR_INVALID_ARG;
    }

    ret = sdcard_lock(handle);
    if (ret != ESP_OK)
    {
        return ret;
    }

    ret = sdcard_validate_mounted(handle);
    if (ret != ESP_OK)
    {
        sdcard_unlock(handle);
        return ret;
    }

    /**
     * Quando usamos os helpers do ESP-IDF para VFS + FatFs, o volume associado
     * ao cartão geralmente fica no drive lógico "0:".
     */
    fr = f_getfree("0:", &free_clusters, &fs);
    if (fr != FR_OK)
    {
        sdcard_unlock(handle);
        ESP_LOGE(TAG, "f_getfree() falhou: %d", fr);
        return ESP_FAIL;
    }

    total_clusters = (fs->n_fatent - 2U);
    sectors_per_cluster = fs->csize;

    info->total_bytes = ((uint64_t)total_clusters * (uint64_t)sectors_per_cluster * 512ULL);
    info->free_bytes  = ((uint64_t)free_clusters  * (uint64_t)sectors_per_cluster * 512ULL);

    sdcard_unlock(handle);
    return ESP_OK;
}

/**
 * @brief Verifica se um arquivo existe.
 *
 * @param handle Ponteiro para o handle.
 * @param path Caminho relativo ao ponto de montagem.
 *
 * @return true se existir, false caso contrário.
 */
bool sdcard_file_exists(sdcard_handle_t *handle, const char *path)
{
    esp_err_t ret;
    char full_path[SDCARD_PATH_MAX_LEN];
    struct stat st;
    bool exists = false;

    if ((handle == NULL) || (path == NULL))
    {
        return false;
    }

    ret = sdcard_lock(handle);
    if (ret != ESP_OK)
    {
        return false;
    }

    if (!sdcard_build_full_path(handle, path, full_path, sizeof(full_path)))
    {
        sdcard_unlock(handle);
        return false;
    }

    exists = (stat(full_path, &st) == 0);

    sdcard_unlock(handle);
    return exists;
}

/**
 * @brief Cria um diretório simples.
 *
 * @param handle Ponteiro para o handle.
 * @param path Caminho relativo ao ponto de montagem.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - Código de erro em caso de falha
 */
esp_err_t sdcard_mkdir(sdcard_handle_t *handle, const char *path)
{
    esp_err_t ret;

    if ((handle == NULL) || (path == NULL))
    {
        return ESP_ERR_INVALID_ARG;
    }

    ret = sdcard_lock(handle);
    if (ret != ESP_OK)
    {
        return ret;
    }

    ret = sdcard_validate_mounted(handle);
    if (ret != ESP_OK)
    {
        sdcard_unlock(handle);
        return ret;
    }

    ret = sdcard_mkdir_locked(handle, path);

    sdcard_unlock(handle);
    return ret;
}

/**
 * @brief Cria diretórios recursivamente.
 *
 * @param handle Ponteiro para o handle.
 * @param path Caminho relativo.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - Código de erro em caso de falha
 */
esp_err_t sdcard_mkdir_recursive(sdcard_handle_t *handle, const char *path)
{
    esp_err_t ret;

    if ((handle == NULL) || (path == NULL))
    {
        return ESP_ERR_INVALID_ARG;
    }

    ret = sdcard_lock(handle);
    if (ret != ESP_OK)
    {
        return ret;
    }

    ret = sdcard_validate_mounted(handle);
    if (ret != ESP_OK)
    {
        sdcard_unlock(handle);
        return ret;
    }

    ret = sdcard_mkdir_recursive_locked(handle, path);
    sdcard_unlock(handle);
    return ret;
}

/**
 * @brief Remove um arquivo.
 *
 * @param handle Ponteiro para o handle.
 * @param path Caminho relativo.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - Código de erro em caso de falha
 */
esp_err_t sdcard_remove_file(sdcard_handle_t *handle, const char *path)
{
    esp_err_t ret;
    char full_path[SDCARD_PATH_MAX_LEN];

    if ((handle == NULL) || (path == NULL))
    {
        return ESP_ERR_INVALID_ARG;
    }

    ret = sdcard_lock(handle);
    if (ret != ESP_OK)
    {
        return ret;
    }

    ret = sdcard_validate_mounted(handle);
    if (ret != ESP_OK)
    {
        sdcard_unlock(handle);
        return ret;
    }

    if (!sdcard_build_full_path(handle, path, full_path, sizeof(full_path)))
    {
        sdcard_unlock(handle);
        return ESP_ERR_INVALID_ARG;
    }

    if (unlink(full_path) != 0)
    {
        sdcard_unlock(handle);
        ESP_LOGE(TAG, "Falha ao remover arquivo '%s', errno=%d", full_path, errno);
        return ESP_FAIL;
    }

    sdcard_unlock(handle);
    return ESP_OK;
}

/**
 * @brief Renomeia ou move um arquivo.
 *
 * @param handle Ponteiro para o handle.
 * @param old_path Caminho antigo relativo.
 * @param new_path Caminho novo relativo.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - Código de erro em caso de falha
 */
esp_err_t sdcard_rename_file(sdcard_handle_t *handle,
                             const char *old_path,
                             const char *new_path)
{
    esp_err_t ret;
    char old_full[SDCARD_PATH_MAX_LEN];
    char new_full[SDCARD_PATH_MAX_LEN];

    if ((handle == NULL) || (old_path == NULL) || (new_path == NULL))
    {
        return ESP_ERR_INVALID_ARG;
    }

    ret = sdcard_lock(handle);
    if (ret != ESP_OK)
    {
        return ret;
    }

    ret = sdcard_validate_mounted(handle);
    if (ret != ESP_OK)
    {
        sdcard_unlock(handle);
        return ret;
    }

    if (!sdcard_build_full_path(handle, old_path, old_full, sizeof(old_full)))
    {
        sdcard_unlock(handle);
        return ESP_ERR_INVALID_ARG;
    }

    if (!sdcard_build_full_path(handle, new_path, new_full, sizeof(new_full)))
    {
        sdcard_unlock(handle);
        return ESP_ERR_INVALID_ARG;
    }

    ret = sdcard_ensure_parent_dir(handle, new_path);
    if (ret != ESP_OK)
    {
        sdcard_unlock(handle);
        return ret;
    }

    if (rename(old_full, new_full) != 0)
    {
        sdcard_unlock(handle);
        ESP_LOGE(TAG, "Falha ao renomear '%s' -> '%s', errno=%d", old_full, new_full, errno);
        return ESP_FAIL;
    }

    sdcard_unlock(handle);
    return ESP_OK;
}

/**
 * @brief Escreve dados binários em um arquivo.
 *
 * @param handle Ponteiro para o handle.
 * @param path Caminho relativo.
 * @param data Ponteiro para dados.
 * @param len Quantidade de bytes.
 * @param append Se true, escreve ao final; se false, sobrescreve.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - Código de erro em caso de falha
 */
esp_err_t sdcard_write_file(sdcard_handle_t *handle,
                            const char *path,
                            const uint8_t *data,
                            size_t len,
                            bool append)
{
    esp_err_t ret;
    char full_path[SDCARD_PATH_MAX_LEN];
    FILE *fp;
    const char *mode;
    size_t written;

    if ((handle == NULL) || (path == NULL) || (data == NULL))
    {
        return ESP_ERR_INVALID_ARG;
    }

    ret = sdcard_lock(handle);
    if (ret != ESP_OK)
    {
        return ret;
    }

    ret = sdcard_validate_mounted(handle);
    if (ret != ESP_OK)
    {
        sdcard_unlock(handle);
        return ret;
    }

    ret = sdcard_ensure_parent_dir(handle, path);
    if (ret != ESP_OK)
    {
        sdcard_unlock(handle);
        return ret;
    }

    if (!sdcard_build_full_path(handle, path, full_path, sizeof(full_path)))
    {
        sdcard_unlock(handle);
        return ESP_ERR_INVALID_ARG;
    }

    mode = append ? "ab" : "wb";

    fp = fopen(full_path, mode);
    if (fp == NULL)
    {
        sdcard_unlock(handle);
        ESP_LOGE(TAG, "Falha ao abrir arquivo para escrita: %s", full_path);
        return ESP_FAIL;
    }

    written = fwrite(data, 1U, len, fp);
    fflush(fp);
    fclose(fp);

    if (written != len)
    {
        sdcard_unlock(handle);
        ESP_LOGE(TAG, "Escrita incompleta em '%s': %u/%u bytes",
                 full_path,
                 (unsigned)written,
                 (unsigned)len);
        return ESP_FAIL;
    }

    sdcard_unlock(handle);
    return ESP_OK;
}

/**
 * @brief Escreve texto em arquivo.
 *
 * @param handle Ponteiro para o handle.
 * @param path Caminho relativo.
 * @param text Texto a escrever.
 * @param append Se true, adiciona; se false, sobrescreve.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - Código de erro em caso de falha
 */
esp_err_t sdcard_write_text_file(sdcard_handle_t *handle,
                                 const char *path,
                                 const char *text,
                                 bool append)
{
    if (text == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }

    return sdcard_write_file(handle, path, (const uint8_t *)text, strlen(text), append);
}

/**
 * @brief Escreve texto formatado ao final de um arquivo.
 *
 * @param handle Ponteiro para o handle.
 * @param path Caminho relativo.
 * @param fmt String de formatação.
 * @param ... Argumentos variáveis.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - Código de erro em caso de falha
 */
esp_err_t sdcard_appendf(sdcard_handle_t *handle,
                         const char *path,
                         const char *fmt, ...)
{
    esp_err_t ret;
    va_list args;

    if ((handle == NULL) || (path == NULL) || (fmt == NULL))
    {
        return ESP_ERR_INVALID_ARG;
    }

    ret = sdcard_lock(handle);
    if (ret != ESP_OK)
    {
        return ret;
    }

    va_start(args, fmt);
    ret = sdcard_vappendf(handle, path, fmt, args);
    va_end(args);

    sdcard_unlock(handle);
    return ret;
}

/**
 * @brief Lê um arquivo binário inteiro para o buffer do usuário.
 *
 * @param handle Ponteiro para o handle.
 * @param path Caminho relativo.
 * @param buffer Buffer de destino.
 * @param buffer_size Tamanho do buffer.
 * @param out_len Quantidade lida.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - ESP_ERR_NO_MEM se o buffer for insuficiente
 * - Código de erro em caso de falha
 */
esp_err_t sdcard_read_file(sdcard_handle_t *handle,
                           const char *path,
                           uint8_t *buffer,
                           size_t buffer_size,
                           size_t *out_len)
{
    esp_err_t ret;
    char full_path[SDCARD_PATH_MAX_LEN];
    FILE *fp;
    long file_size;
    size_t read_len;

    if ((handle == NULL) || (path == NULL) || (buffer == NULL))
    {
        return ESP_ERR_INVALID_ARG;
    }

    if (out_len != NULL)
    {
        *out_len = 0U;
    }

    ret = sdcard_lock(handle);
    if (ret != ESP_OK)
    {
        return ret;
    }

    ret = sdcard_validate_mounted(handle);
    if (ret != ESP_OK)
    {
        sdcard_unlock(handle);
        return ret;
    }

    if (!sdcard_build_full_path(handle, path, full_path, sizeof(full_path)))
    {
        sdcard_unlock(handle);
        return ESP_ERR_INVALID_ARG;
    }

    fp = fopen(full_path, "rb");
    if (fp == NULL)
    {
        sdcard_unlock(handle);
        ESP_LOGE(TAG, "Falha ao abrir arquivo para leitura: %s", full_path);
        return ESP_FAIL;
    }

    if (fseek(fp, 0L, SEEK_END) != 0)
    {
        fclose(fp);
        sdcard_unlock(handle);
        return ESP_FAIL;
    }

    file_size = ftell(fp);
    if (file_size < 0)
    {
        fclose(fp);
        sdcard_unlock(handle);
        return ESP_FAIL;
    }

    if (fseek(fp, 0L, SEEK_SET) != 0)
    {
        fclose(fp);
        sdcard_unlock(handle);
        return ESP_FAIL;
    }

    /**
     * Esta função foi propositalmente feita para ler o arquivo inteiro
     * em uma única chamada. Por isso validamos se o buffer do usuário cabe.
     */
    if ((size_t)file_size > buffer_size)
    {
        fclose(fp);
        sdcard_unlock(handle);
        return ESP_ERR_NO_MEM;
    }

    read_len = fread(buffer, 1U, (size_t)file_size, fp);
    fclose(fp);

    if (read_len != (size_t)file_size)
    {
        sdcard_unlock(handle);
        ESP_LOGE(TAG, "Leitura incompleta em '%s'", full_path);
        return ESP_FAIL;
    }

    if (out_len != NULL)
    {
        *out_len = read_len;
    }

    sdcard_unlock(handle);
    return ESP_OK;
}

/**
 * @brief Lê um arquivo texto inteiro e garante terminador '\0'.
 *
 * @param handle Ponteiro para o handle.
 * @param path Caminho relativo.
 * @param buffer Buffer de destino.
 * @param buffer_size Tamanho do buffer.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - Código de erro em caso de falha
 */
esp_err_t sdcard_read_text_file(sdcard_handle_t *handle,
                                const char *path,
                                char *buffer,
                                size_t buffer_size)
{
    esp_err_t ret;
    size_t len = 0U;

    if ((buffer == NULL) || (buffer_size == 0U))
    {
        return ESP_ERR_INVALID_ARG;
    }

    /**
     * Reservamos 1 byte para o '\0', pois este helper trabalha com texto.
     */
    ret = sdcard_read_file(handle,
                           path,
                           (uint8_t *)buffer,
                           (buffer_size - 1U),
                           &len);
    if (ret != ESP_OK)
    {
        return ret;
    }

    buffer[len] = '\0';
    return ESP_OK;
}

/**
 * @brief Lista o conteúdo de um diretório no log.
 *
 * @param handle Ponteiro para o handle.
 * @param path Caminho relativo. Use "" para a raiz.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - Código de erro em caso de falha
 */
esp_err_t sdcard_list_dir(sdcard_handle_t *handle, const char *path)
{
    esp_err_t ret;
    char full_path[SDCARD_PATH_MAX_LEN];
    DIR *dir;
    struct dirent *entry;

    if ((handle == NULL) || (path == NULL))
    {
        return ESP_ERR_INVALID_ARG;
    }

    ret = sdcard_lock(handle);
    if (ret != ESP_OK)
    {
        return ret;
    }

    ret = sdcard_validate_mounted(handle);
    if (ret != ESP_OK)
    {
        sdcard_unlock(handle);
        return ret;
    }

    if (!sdcard_build_full_path(handle, path, full_path, sizeof(full_path)))
    {
        sdcard_unlock(handle);
        return ESP_ERR_INVALID_ARG;
    }

    dir = opendir(full_path);
    if (dir == NULL)
    {
        sdcard_unlock(handle);
        ESP_LOGE(TAG, "Falha ao abrir diretório: %s", full_path);
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Listando diretório: %s", full_path);

    while ((entry = readdir(dir)) != NULL)
    {
        ESP_LOGI(TAG, " - %s", entry->d_name);
    }

    closedir(dir);
    sdcard_unlock(handle);
    return ESP_OK;
}
