# lib_sd_card

Biblioteca em C para acesso a cartão SD no ESP32-S3 com ESP-IDF 5.5.3, oferecendo uma camada de abstração simples para montagem, criação de diretórios, leitura e escrita de arquivos, consulta de espaço e listagem de conteúdo.

O projeto inclui:

- uma biblioteca reutilizável para operações com SD card
- suporte a montagem via `SDSPI`
- estrutura preparada para `SDMMC`
- exemplo de uso em `main/main.c`
- integração com `FatFs` e `VFS` do ESP-IDF

## Visão Geral

Trabalhar diretamente com `esp_vfs_fat_sdspi_mount()`, `esp_vfs_fat_sdmmc_mount()` e operações POSIX pode funcionar bem em exemplos pequenos, mas rapidamente se torna repetitivo em aplicações reais. Este projeto organiza esse fluxo em uma API única, com tratamento básico de erro, proteção por mutex e helpers para tarefas comuns, como:

- criar diretórios recursivamente
- escrever e anexar texto em arquivos
- verificar se um arquivo existe
- renomear ou remover arquivos
- consultar espaço total e livre do cartão
- listar diretórios no log

O objetivo é servir tanto como base para projetos embarcados quanto como referência de implementação para quem quer encapsular o acesso ao SD em uma biblioteca própria.

## Principais Recursos

- Montagem e desmontagem de cartão SD
- Suporte a `SDSPI` e interface preparada para `SDMMC`
- Operações com arquivos binários e texto
- Criação automática de diretório pai antes da gravação
- API simples baseada em `esp_err_t`
- Controle de concorrência via mutex
- Consulta de espaço livre e total
- Listagem de diretórios via log serial
- Exemplo prático pronto para teste no firmware

## Estrutura do Projeto

```text
lib_sd_card/
|-- CMakeLists.txt
|-- README.md
|-- sdkconfig
|-- drivers/
|   `-- sdcard/
|       |-- sdcard.c
|       `-- sdcard.h
`-- main/
    |-- CMakeLists.txt
    `-- main.c
```

## Arquitetura

A biblioteca está concentrada em dois arquivos:

- [drivers/sdcard/sdcard.h](/c:/esp/Projects_553/lib_sd_card/drivers/sdcard/sdcard.h): API pública, tipos, structs e contratos de uso
- [drivers/sdcard/sdcard.c](/c:/esp/Projects_553/lib_sd_card/drivers/sdcard/sdcard.c): implementação da montagem, operações de arquivo e controle interno

O exemplo de integração fica em:

- [main/main.c](/c:/esp/Projects_553/lib_sd_card/main/main.c)

## API Disponível

As funções principais da biblioteca incluem:

- `sdcard_init()`
- `sdcard_deinit()`
- `sdcard_mount_sdspi()`
- `sdcard_mount_sdmmc()`
- `sdcard_unmount()`
- `sdcard_is_mounted()`
- `sdcard_get_mount_point()`
- `sdcard_print_info()`
- `sdcard_get_space_info()`
- `sdcard_file_exists()`
- `sdcard_mkdir()`
- `sdcard_mkdir_recursive()`
- `sdcard_remove_file()`
- `sdcard_rename_file()`
- `sdcard_write_file()`
- `sdcard_write_text_file()`
- `sdcard_appendf()`
- `sdcard_read_file()`
- `sdcard_read_text_file()`
- `sdcard_list_dir()`

## Exemplo de Uso

O exemplo atual monta o cartão em `/sdcard`, cria um caminho de diretórios, grava um arquivo texto e lista o conteúdo:

```c
sdcard_handle_t sd;
sdcard_space_info_t info;
esp_err_t ret;

ret = sdcard_init(&sd);
ret = sdcard_mount_sdspi(&sd, &spi_cfg, &mount_cfg);

ret = sdcard_mkdir_recursive(&sd, "logs_gerais/2026/marco_2026");
ret = sdcard_write_text_file(&sd,
                             "logs_gerais/2026/marco_2026/teste_log_01.txt",
                             "Primeira linha\n",
                             false);
ret = sdcard_appendf(&sd,
                     "logs_gerais/2026/marco_2026/teste_log_01.txt",
                     "Valor=%d\n",
                     1234);

ret = sdcard_get_space_info(&sd, &info);
ret = sdcard_list_dir(&sd, "logs_gerais");

sdcard_unmount(&sd);
sdcard_deinit(&sd);
```

## Hardware e Configuração Atual

O exemplo em [main/main.c](/c:/esp/Projects_553/lib_sd_card/main/main.c) está configurado para `ESP32-S3` usando `SDSPI` com os seguintes pinos:

- `MISO`: GPIO 38
- `MOSI`: GPIO 40
- `SCK`: GPIO 39
- `CS`: GPIO 41

Parâmetros atuais de montagem:

- ponto de montagem: `/sdcard`
- `max_files = 8`
- `allocation_unit_size = 16 * 1024`
- `format_if_mount_failed = false`
- frequência SPI: `10 MHz`

Se sua placa usar outro mapeamento de pinos ou outro host SPI, basta ajustar a estrutura `sdcard_sdspi_config_t`.

## Requisitos

- ESP-IDF `5.5.3`
- Toolchain configurada corretamente
- placa compatível com `ESP32-S3`
- cartão SD formatado em FAT/FAT32

## Como Compilar

No diretório do projeto:

```bash
idf.py build
```

## Como Gravar no Dispositivo

```bash
idf.py -p PORT flash monitor
```

Substitua `PORT` pela porta serial da sua placa.

## Configuração de Long File Name

O projeto já foi ajustado para usar `LFN` no FatFs. Isso é importante quando você deseja preservar nomes longos, como `logs_gerais` e `teste_log_01.txt`.

Observação importante:

- no sistema FAT, nomes compatíveis com o formato curto `8.3` ainda podem aparecer em maiúsculo
- para validar `LFN`, prefira nomes que realmente excedam o formato curto

## Tratamento de Erros

A biblioteca usa `esp_err_t` como retorno e registra falhas relevantes via `ESP_LOGE()`. O exemplo em `main` também valida as etapas principais:

- inicialização
- montagem
- criação de diretório
- escrita do arquivo
- append no arquivo

Isso facilita o diagnóstico durante testes em bancada via monitor serial.

## Casos de Uso

Este projeto pode ser usado como base para:

- dataloggers
- registro de eventos em cartão SD
- armazenamento local de arquivos de configuração
- exportação de medições e telemetria
- protótipos com histórico persistente em FAT

## Próximos Passos Sugeridos

- adicionar remoção recursiva de diretórios
- incluir leitura recursiva de árvore de arquivos
- criar testes automatizados para a biblioteca
- separar o exemplo da biblioteca em componentes independentes
- adicionar exemplo alternativo com `SDMMC`

## Licença

Defina aqui a licença que pretende usar no repositório, por exemplo `MIT`, `Apache-2.0` ou outra de sua preferência.

## Autor

Se quiser publicar no GitHub, vale incluir aqui seu nome, contato profissional ou link para seu perfil.
