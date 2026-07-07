# Navidrome Player for M5Cardputer-Adv

Firmware para M5Cardputer-Adv com display ILI9341 externo, baseado na mesma fundacao de hardware do projeto `M5-SSH-Wireguard`, mas focado em tocar musica do Navidrome via API Subsonic.

## O que faz

- Conecta no Wi-Fi e salva credenciais no SD
- Conecta no Navidrome usando URL base, usuario e senha
- Navega por artistas, albuns, playlists, favoritos e busca
- Monta fila de reproducao
- Toca streaming MP3 no speaker do Cardputer
- Suporta proxima, anterior, repetir, aleatorio, favoritar e volume
- Mantem painel de status no display interno e UI principal no ILI9341 externo

## Estrutura no SD

Na primeira inicializacao o firmware cria:

```text
/Navidrome/
  config.cfg
```

## Configuracao inicial

No menu:

1. `WiFi` para salvar SSID e senha
2. `Servidor` para salvar:
   - URL base do Navidrome, por exemplo `http://raspberry-more/music`
   - usuario
   - senha
   - bitrate MP3
   - volume

## Navegacao

- `;` sobe
- `.` desce
- `,` volta
- `/` confirma
- `Enter` confirma

Na tela `Tocando`:

- `;` faixa anterior
- `.` proxima faixa
- `/` reinicia ou retoma a faixa atual
- `,` volta ao menu
- `[` faixa anterior global
- `]` proxima faixa global
- `-` abaixa volume
- `=` aumenta volume
- `r` alterna repeticao
- `s` alterna shuffle
- `f` favorita/desfavorita a faixa atual

Atalhos globais:

- `[` faixa anterior
- `]` proxima faixa
- `-` abaixa volume
- `=` aumenta volume
- `0` apaga ou reacende as telas

## Dependencias

O projeto usa `ESP8266Audio` para decode MP3. O stream eh pedido ao Navidrome como `format=mp3`, entao o servidor faz transcoding quando necessario.

## Limitacoes atuais

- `pause` real nao esta implementado; ao retomar a faixa atual ela reinicia do comeco
- capa do album nao eh exibida ainda
- audio Bluetooth para fones nao eh suportado neste hardware, porque o ESP32-S3 do Cardputer-Adv nao oferece A2DP Classic utilizavel para esse caso
- o firmware prioriza navegacao e reproducao; edicao avancada de playlists nao foi implementada
