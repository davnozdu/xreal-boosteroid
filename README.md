# xreal-boosteroid

Сверхлёгкий нативный C-клиент **Boosteroid** для очков **XREAL One Pro** (Artosyn AR9411, 4× Cortex-A53, Linux 4.9.38 aarch64, 244 МБ RAM) + лёгкий Android-компаньон для авторизации, выбора игры и проброса Bluetooth/USB-геймпада через туннель `xreal-xbulk`.

Собирается в **один статический AArch64 musl-бинарник** (~1 МБ против 128 МБ официального x86-64 Qt-клиента) и **APK без Gradle** (~45 КБ). Всё видео 1080p60 декодируется аппаратно на самих очках через `xreal_miniplay --game`; телефон видео не трогает и почти не расходует батарею.

## Как устроен

* **На очках (`xreal-boosteroid`):**
  * **Сигналинг (без WebRTC):** нативный протокол Boosteroid HTTPS/WSS через `mbedTLS` со встроенными корневыми сертификатами.
  * **Видео 1080p60 H.264:** 1420-байтные UDP-пакеты → восстановление потерь Reed-Solomon FEC над GF(2⁸) → расшифровка AES-CBC (аппаратный ARMv8 AES) → H.264 Annex B + завершающий AUD → `socketpair` → `xreal_miniplay --game` (аппаратный VDEC, пауза/возврат DP, сброс P-кадров при перегрузке и автоперезапуск при смене SPS).
  * **Звук:** RTP (PT=97) Opus 48 кГц стерео → статический fixed-point `libopus` → s32le PCM в `/tmp/xreal-audiod.sock` (отключается ключом `--no-audio`).
  * **Синхронизация и геймпад:** при запуске в режиме `companion` очки сами забирают токены, выбранную игру и настройки с телефона (`TCP :27196` по `xbulk`, IP телефона определяется автоматически из `/tmp/xbulk.lan`) и отправляют UDP-приветствие `"XPADHELLO"` на `:27195`, чтобы телефон слал 21-байтные пакеты `XPAD` с Bluetooth/USB-геймпада. Также поддерживается локальный `/dev/input/js0`.
* **На телефоне (`android/` → `xreal-boosteroid-phone.apk`):**
  * Вход в аккаунт Boosteroid в 1 клик через браузер (QR-ссылка) или Email/пароль.
  * Библиотека и поиск игр, настройки (1080p/720p, 60/30 fps, звук Opus, битрейт), режим приглушённого экрана.
  * Локальный мост `TCP :27196` (`/sync`, `/launch`) и `UDP :27195` (`XPAD`) для очков.

## Установка

Скачайте `xreal-boosteroid`, `app.conf` и `xreal-boosteroid-phone.apk` из GitHub Actions / Releases:

```sh
# На телефон (Android):
adb install -r xreal-boosteroid-phone.apk

# На очки (XREAL One Pro, через SSH без scp):
cat xreal-boosteroid | ssh root@glasses 'cat > /usrdata/opt/bin/xreal-boosteroid.tmp && chmod 755 /usrdata/opt/bin/xreal-boosteroid.tmp && mv /usrdata/opt/bin/xreal-boosteroid.tmp /usrdata/opt/bin/xreal-boosteroid'
cat app.conf | ssh root@glasses 'mkdir -p /usrdata/opt/packages/boosteroid && cat > /usrdata/opt/packages/boosteroid/app.conf'
```

## Использование

1. На телефоне убедитесь, что включён туннель `xreal-xbulk` («Internet via Tunnel»).
2. Откройте приложение **XREAL Boosteroid** на телефоне → войдите в аккаунт Boosteroid (1 клик через браузер или Email/пароль) → выберите игру и настройки (1080p / 60 fps).
3. В лаунчере очков откройте **Boosteroid** — очки автоматически заберут токены и выбранную игру с телефона, запустят сессию Boosteroid 1080p60 на очках и подключат геймпад с телефона.

### CLI на очках (для отладки и автономного запуска)

```sh
xreal-boosteroid companion [PHONE_IP]   # синхронизация с телефоном + запуск выбранной игры (используется в app.conf)
xreal-boosteroid sync [PHONE_IP]        # только забрать токены с телефона
xreal-boosteroid login                  # вход через QR-ссылку прямо из консоли
xreal-boosteroid games                  # список игр в библиотеке
xreal-boosteroid search "Cyberpunk"     # поиск по каталогу
xreal-boosteroid play APP_ID 1080p 60   # запуск конкретной игры
xreal-boosteroid replay < video.h264    # локальный тест вывода видео без сети
```

## Сборка

```sh
./fetch-deps.sh       # Alpine 3.22 aarch64 mbedTLS (с проверкой SHA-256)
./build.sh            # dist/xreal-boosteroid (static aarch64-linux-musl)
./android/build-apk.sh # dist/xreal-boosteroid-phone.apk (нужен Android SDK 35 + JDK 17)
```

В GitHub Actions (`.github/workflows/build.yml`) параллельно собираются оба артефакта: статический `xreal-boosteroid` с fixed-point `libopus 1.5.2` (плюс модульные тесты `tests/test_core.c`) и `xreal-boosteroid-phone.apk`.
