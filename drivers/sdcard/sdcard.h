/**
 * @file sdcard.h
 * @brief Biblioteca de abstração para cartão SD no ESP32-S3 usando ESP-IDF 5.5.3.
 *
 * Esta biblioteca encapsula:
 * - Montagem via SDSPI
 * - Montagem via SDMMC
 * - Operações básicas com arquivos
 * - Operações com diretórios
 * - Consulta de espaço total/livre
 * - Proteção por mutex para acesso concorrente
 *
 * A biblioteca foi pensada para uso com FatFs + VFS do ESP-IDF.
 */

#ifndef SDCARD_H
#define SDCARD_H

#ifdef __cplusplus
extern "C" {
#endif

/*==========================================================================*/
/* INCLUDES                                                                 */
/*==========================================================================*/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>

#include "esp_err.h"
#include "sdmmc_cmd.h"
#include "driver/spi_common.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

/*==========================================================================*/
/* DEFINES                                                                  */
/*==========================================================================*/

/**
 * @brief Tamanho máximo de caminho interno manipulado pela biblioteca.
 */
#define SDCARD_PATH_MAX_LEN        (320U)

/**
 * @brief Tempo padrão de espera pelo mutex, em milissegundos.
 */
#define SDCARD_MUTEX_TIMEOUT_MS    (3000U)

/*==========================================================================*/
/* ENUMS                                                                    */
/*==========================================================================*/

/**
 * @brief Modo físico usado para acesso ao cartão SD.
 */
typedef enum
{
    SDCARD_MODE_NONE = 0,   /**< Não inicializado / não montado */
    SDCARD_MODE_SDSPI,      /**< Cartão SD acessado via SPI */
    SDCARD_MODE_SDMMC       /**< Cartão SD acessado via SDMMC */
} sdcard_mode_t;

/*==========================================================================*/
/* STRUCTS                                                                  */
/*==========================================================================*/

/**
 * @brief Configuração de montagem do sistema de arquivos.
 */
typedef struct
{
    const char *mount_point;        /**< Ponto de montagem, por exemplo "/sdcard" */
    bool format_if_mount_failed;    /**< Formatar se a montagem falhar */
    size_t max_files;               /**< Máximo de arquivos simultâneos */
    size_t allocation_unit_size;    /**< Tamanho da unidade de alocação */
} sdcard_mount_config_t;

/**
 * @brief Configuração para uso em modo SDSPI.
 */
typedef struct
{
    spi_host_device_t host; /**< Host SPI, ex.: SPI2_HOST ou SPI3_HOST */

    int pin_miso;           /**< GPIO do MISO */
    int pin_mosi;           /**< GPIO do MOSI */
    int pin_sck;            /**< GPIO do SCK */
    int pin_cs;             /**< GPIO do CS */

    int pin_cd;             /**< GPIO de card detect, ou -1 se não usado */
    int pin_wp;             /**< GPIO de write protect, ou -1 se não usado */

    int dma_channel;        /**< Canal DMA, ex.: SPI_DMA_CH_AUTO */
    int max_freq_khz;       /**< Frequência máxima em kHz */
} sdcard_sdspi_config_t;

/**
 * @brief Configuração para uso em modo SDMMC.
 */
typedef struct
{
    int slot;               /**< Slot SDMMC, ex.: SDMMC_HOST_SLOT_1 */
    int width;              /**< Largura do barramento: 1 ou 4 */

    int pin_clk;            /**< GPIO CLK */
    int pin_cmd;            /**< GPIO CMD */
    int pin_d0;             /**< GPIO D0 */
    int pin_d1;             /**< GPIO D1 */
    int pin_d2;             /**< GPIO D2 */
    int pin_d3;             /**< GPIO D3 */

    int pin_cd;             /**< GPIO card detect, ou -1 se não usado */
    int pin_wp;             /**< GPIO write protect, ou -1 se não usado */

    int max_freq_khz;       /**< Frequência máxima em kHz */
} sdcard_sdmmc_config_t;

/**
 * @brief Informações de espaço do cartão.
 */
typedef struct
{
    uint64_t total_bytes;   /**< Espaço total */
    uint64_t free_bytes;    /**< Espaço livre */
} sdcard_space_info_t;

/**
 * @brief Estrutura principal de controle da biblioteca.
 */
typedef struct
{
    sdcard_mode_t mode;                 /**< Modo atual */
    bool mounted;                       /**< Indica se está montado */

    char mount_point[SDCARD_PATH_MAX_LEN]; /**< Cópia do ponto de montagem */
    sdmmc_card_t *card;                 /**< Estrutura do cartão retornada pelo IDF */

    SemaphoreHandle_t mutex;            /**< Mutex para acesso concorrente */

    /* Informações específicas do modo SDSPI */
    bool spi_bus_initialized;           /**< SPI foi inicializada pela biblioteca */
    bool auto_free_spi_bus;             /**< Deve liberar a SPI automaticamente */
    spi_host_device_t spi_host;         /**< Host SPI usado em SDSPI */
} sdcard_handle_t;

/*==========================================================================*/
/* API                                                                      */
/*==========================================================================*/

/**
 * @brief Inicializa a estrutura da biblioteca.
 *
 * @param handle Ponteiro para o handle.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - ESP_ERR_INVALID_ARG se parâmetro inválido
 * - ESP_ERR_NO_MEM se não conseguir criar mutex
 */
esp_err_t sdcard_init(sdcard_handle_t *handle);

/**
 * @brief Finaliza a biblioteca.
 *
 * Se o cartão estiver montado, esta função tentará desmontá-lo antes.
 *
 * @param handle Ponteiro para o handle.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - ESP_ERR_INVALID_ARG se parâmetro inválido
 * - Outros erros caso o unmount falhe
 */
esp_err_t sdcard_deinit(sdcard_handle_t *handle);

/**
 * @brief Monta um cartão SD em modo SDSPI.
 *
 * @param handle Ponteiro para o handle.
 * @param bus_cfg Configuração do barramento SDSPI.
 * @param mount_cfg Configuração de montagem do sistema de arquivos.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - Código de erro do ESP-IDF em caso de falha
 */
esp_err_t sdcard_mount_sdspi(sdcard_handle_t *handle,
                             const sdcard_sdspi_config_t *bus_cfg,
                             const sdcard_mount_config_t *mount_cfg);

/**
 * @brief Monta um cartão SD em modo SDMMC.
 *
 * @param handle Ponteiro para o handle.
 * @param bus_cfg Configuração do barramento SDMMC.
 * @param mount_cfg Configuração de montagem do sistema de arquivos.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - Código de erro do ESP-IDF em caso de falha
 */
esp_err_t sdcard_mount_sdmmc(sdcard_handle_t *handle,
                             const sdcard_sdmmc_config_t *bus_cfg,
                             const sdcard_mount_config_t *mount_cfg);

/**
 * @brief Desmonta o cartão SD.
 *
 * @param handle Ponteiro para o handle.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - ESP_ERR_INVALID_ARG se parâmetro inválido
 * - ESP_ERR_INVALID_STATE se não estiver montado
 * - Outros erros do ESP-IDF em caso de falha
 */
esp_err_t sdcard_unmount(sdcard_handle_t *handle);

/**
 * @brief Verifica se o cartão está montado.
 *
 * @param handle Ponteiro para o handle.
 *
 * @return true se montado, false caso contrário.
 */
bool sdcard_is_mounted(const sdcard_handle_t *handle);

/**
 * @brief Retorna o ponto de montagem atual.
 *
 * @param handle Ponteiro para o handle.
 *
 * @return String interna com o mount point, ou NULL em caso de erro.
 */
const char *sdcard_get_mount_point(const sdcard_handle_t *handle);

/**
 * @brief Imprime informações do cartão no terminal/log padrão.
 *
 * @param handle Ponteiro para o handle.
 */
void sdcard_print_info(const sdcard_handle_t *handle);

/**
 * @brief Obtém informações de espaço total e livre do cartão.
 *
 * @param handle Ponteiro para o handle.
 * @param info Estrutura de saída.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - ESP_ERR_INVALID_ARG se parâmetros inválidos
 * - ESP_ERR_INVALID_STATE se não estiver montado
 * - ESP_FAIL em caso de erro no FatFs
 */
esp_err_t sdcard_get_space_info(sdcard_handle_t *handle,
                                sdcard_space_info_t *info);

/**
 * @brief Verifica se um arquivo existe.
 *
 * @param handle Ponteiro para o handle.
 * @param path Caminho relativo ao ponto de montagem.
 *
 * @return true se existir, false caso contrário.
 */
bool sdcard_file_exists(sdcard_handle_t *handle, const char *path);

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
esp_err_t sdcard_mkdir(sdcard_handle_t *handle, const char *path);

/**
 * @brief Cria diretórios recursivamente.
 *
 * Exemplo:
 * "logs/2026/marco"
 *
 * @param handle Ponteiro para o handle.
 * @param path Caminho relativo ao ponto de montagem.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - Código de erro em caso de falha
 */
esp_err_t sdcard_mkdir_recursive(sdcard_handle_t *handle, const char *path);

/**
 * @brief Remove um arquivo.
 *
 * @param handle Ponteiro para o handle.
 * @param path Caminho relativo ao ponto de montagem.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - Código de erro em caso de falha
 */
esp_err_t sdcard_remove_file(sdcard_handle_t *handle, const char *path);

/**
 * @brief Renomeia ou move um arquivo.
 *
 * @param handle Ponteiro para o handle.
 * @param old_path Caminho relativo atual.
 * @param new_path Novo caminho relativo.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - Código de erro em caso de falha
 */
esp_err_t sdcard_rename_file(sdcard_handle_t *handle,
                             const char *old_path,
                             const char *new_path);

/**
 * @brief Escreve dados binários em arquivo.
 *
 * @param handle Ponteiro para o handle.
 * @param path Caminho relativo ao ponto de montagem.
 * @param data Ponteiro para os dados.
 * @param len Quantidade de bytes.
 * @param append Se true, adiciona ao final; se false, sobrescreve.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - Código de erro em caso de falha
 */
esp_err_t sdcard_write_file(sdcard_handle_t *handle,
                            const char *path,
                            const uint8_t *data,
                            size_t len,
                            bool append);

/**
 * @brief Escreve texto em arquivo.
 *
 * @param handle Ponteiro para o handle.
 * @param path Caminho relativo ao ponto de montagem.
 * @param text Texto a escrever.
 * @param append Se true, adiciona ao final; se false, sobrescreve.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - Código de erro em caso de falha
 */
esp_err_t sdcard_write_text_file(sdcard_handle_t *handle,
                                 const char *path,
                                 const char *text,
                                 bool append);

/**
 * @brief Escreve texto formatado no final do arquivo.
 *
 * Função útil para logs.
 *
 * @param handle Ponteiro para o handle.
 * @param path Caminho relativo ao ponto de montagem.
 * @param fmt String de formatação estilo printf.
 * @param ... Argumentos variáveis.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - Código de erro em caso de falha
 */
esp_err_t sdcard_appendf(sdcard_handle_t *handle,
                         const char *path,
                         const char *fmt, ...);

/**
 * @brief Lê um arquivo binário inteiro para buffer do usuário.
 *
 * @param handle Ponteiro para o handle.
 * @param path Caminho relativo ao ponto de montagem.
 * @param buffer Buffer de destino.
 * @param buffer_size Tamanho do buffer.
 * @param out_len Quantidade efetivamente lida.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - ESP_ERR_NO_MEM se o buffer for pequeno
 * - Código de erro em caso de falha
 */
esp_err_t sdcard_read_file(sdcard_handle_t *handle,
                           const char *path,
                           uint8_t *buffer,
                           size_t buffer_size,
                           size_t *out_len);

/**
 * @brief Lê um arquivo texto inteiro para um buffer e adiciona terminador '\0'.
 *
 * @param handle Ponteiro para o handle.
 * @param path Caminho relativo ao ponto de montagem.
 * @param buffer Buffer de destino.
 * @param buffer_size Tamanho total do buffer.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - Código de erro em caso de falha
 */
esp_err_t sdcard_read_text_file(sdcard_handle_t *handle,
                                const char *path,
                                char *buffer,
                                size_t buffer_size);

/**
 * @brief Lista um diretório no log.
 *
 * @param handle Ponteiro para o handle.
 * @param path Caminho relativo ao ponto de montagem. Use "" para raiz.
 *
 * @return
 * - ESP_OK em caso de sucesso
 * - Código de erro em caso de falha
 */
esp_err_t sdcard_list_dir(sdcard_handle_t *handle, const char *path);

#ifdef __cplusplus
}
#endif

#endif /* SDCARD_H */