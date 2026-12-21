# xreal-boosteroid

Сверхлёгкий нативный C-клиент **Boosteroid** для очков **XREAL One Pro** (Artosyn AR9411, 4× Cortex-A53, Linux 4.9.38 aarch64, 244 МБ RAM).

Собирается в **один статический AArch64 musl-бинарник** (~1 МБ против 128 МБ официального x86-64 Qt-клиента), работает прямо на очках без X11/Wayland/WebRTC и отдаёт аппаратный **H.264 1080p60** напрямую в `xreal_miniplay --game`.

## Как устроен

* **Транспорт (без WebRTC):** нативный протокол Boosteroid — HTTPS/WSS сигналинг (через `mbedTLS` со встроенными корневыми сертификатами) + два UDP-канала:
  * **Видео:** 1420-байтные UDP-пакеты → восстановление потерь Reed-Solomon FEC над GF(2⁸) → расшифровка AES-CBC → сборка H.264 Annex B + завершающий AUD → `socketpair` → `xreal_miniplay --game` (аппаратный VDEC 1080p60, пауза/возврат DP, сброс P-кадров при перегрузке сокета и автоперезапуск при смене SPS).
  * **Звук:** RTP (PT=97) Opus 48 кГц стерео → статический fixed-point `libopus` → s32le PCM прямо в `/tmp/xreal-audiod.sock` (можно отключить ключом `--no-audio`).
  * **Геймпад:** поддерживает как локальный `/dev/input/js0` (USB-OTG), так и лёгкий UDP-мост с телефона/ПК на порт `27195` (21-байтный пакет `XPAD`).
* **Сеть:** работает через `xreal-xbulk` («Internet via Tunnel» / `xtun0`) или USB-сеть очков.

## Установка на очки

Скачайте `xreal-boosteroid` и `app.conf` из артефакта GitHub Actions / Releases:

```sh
install -m 755 xreal-boosteroid /usrdata/opt/bin/xreal-boosteroid
mkdir -p /usrdata/opt/packages/boosteroid
cp app.conf /usrdata/opt/packages/boosteroid/app.conf
```

## Использование

```sh
# 1. Вход через браузер / QR-ссылку (откройте ссылку на телефоне или ПК)
xreal-boosteroid login

# Или вход по email и паролю
xreal-boosteroid login-pass EMAIL PASSWORD

# 2. Список ваших игр (выводит APP_ID и название)
xreal-boosteroid games
xreal-boosteroid search "Cyberpunk"

# 3. Запуск игры на очках (1080p 60 fps H.264)
xreal-boosteroid play APP_ID 1080p 60

# Повторный запуск последней игры (используется в device/app.conf лаунчера)
xreal-boosteroid last 1080p

# Проверка тракта вывода без сети
xreal-boosteroid replay < video.h264
```

### UDP-мост геймпада (`XPAD`, порт `27195`)

Любой хост/телефон с Bluetooth-геймпадом может слать состояние на очки по UDP (little-endian, 21 байт):

| Смещение | Тип | Поле |
|---:|---|---|
| 0..3 | `char[4]` | `"XPAD"` |
| 4..7 | `u32` | битовая маска кнопок (`0=A, 1=B, 2=X, 3=Y, 4=L1, 5=R1, 6=Select, 7=Start, 8=L3, 9=R3, 10=L2, 11=R2, 16=Guide`) |
| 8..19 | `6 × i16` | `lx, ly, rx, ry` (`-32767..32767`), `l2, r2` (`-32767..32767`) |
| 20 | `u8` | D-pad hat (`1=Up, 2=Right, 4=Down, 8=Left`) |

## Сборка

```sh
./fetch-deps.sh   # Alpine 3.22 aarch64 mbedTLS (с проверкой SHA-256)
./build.sh        # dist/xreal-boosteroid (static aarch64-linux-musl)
```

В GitHub Actions (`.github/workflows/build.yml`) дополнительно собирается статический fixed-point `libopus 1.5.2` под `cortex-a53` и прогоняются модульные тесты (`tests/test_core.c`).
