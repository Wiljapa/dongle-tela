# dongle-tela

Módulo ZMK com a tela do dongle (ST7789, Pro Micro nRF52840). Baseado no YADS
([janpfischer/zmk-dongle-screen](https://github.com/janpfischer/zmk-dongle-screen), MIT, ver `NOTICE.md`),
com a tela reescrita: paisagem 280x240, cor por camada, equalizador, ondas por tecla, baterias.

## Fiação (tela de 1,69" 240x280)
| Pino da tela | Pro Micro | GPIO |
|---|---|---|
| SCL | `017` | P0.17 |
| SDA | `020` | P0.20 |
| CS | `106` | P1.06 |
| DC | `104` | P1.04 |
| RES | `011` | P0.11 |
| BLK | `010` | P0.10 (PWM) |
| VCC / GND | `VCC` / `GND` | 3,3 V |

SCL/SDA do SPI ficam em pinos sem a restrição "só baixa frequência" da Nordic. A tela só recebe
dados (sem MISO). O I2C0 e o SPI1 da placa ficam desligados.

## Atalho de estilo
`F21` (`CONFIG_DONGLE_SCREEN_ANIM_KEYCODE=112`) troca: equalizador, ondas, os dois, nenhuma.

## Limites conhecidos
- O bootloader UF2 das nice!nano/Pro Micro só completa a gravação se o firmware terminar abaixo de
  `0xAD000` (~540 KB de código). Conferir o endereço final do `.uf2` antes de gravar.
- Sem botão de reset: bootloader = encostar `RST` no `GND` duas vezes.
- SPI da tela a 32 MHz (`mipi-max-frequency = 32000000`), testado e estável com fios curtos. O driver Zephyr usa a maior frequência suportada que não ultrapasse a pedida; 30 MHz virava 16 MHz.
