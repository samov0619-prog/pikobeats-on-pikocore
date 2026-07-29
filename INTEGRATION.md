# Pikobeats-on-pikocore — что править, как собрать, как грузить киты

## Какие файлы трогать (всего два)

В дереве официального pikocore (`github.com/schollz/pikocore`):

1. **`src/main.cpp`** — ЗАМЕНИТЬ на наш `main.cpp`.
2. **`doth/drumpatterns.h`** — ДОБАВИТЬ наш `drumpatterns.h` (рядом с `button.h`, `filter.h`).

Больше ничего не меняется. Корень репо уже в include-путях CMake, поэтому
`#include "doth/drumpatterns.h"` подхватывается без правок CMakeLists.
`doth/easing.h` и `doth/filter.h` уже лежат готовыми в репо — Python для сборки не нужен.

## Что это и что сохранено

8-голосный one-shot драм-секвенсор Рича Хеслипа (PikoBeats) на официальной базе
pikocore. Сохранено всё из PikoBeats:
- 8 голосов, 8 секвенсоров по 16 шагов, оригинальная таблица из 54 паттернов;
- порядок бит MSB-first (гру́вы играют в исходной ориентации);
- РЕАЛЬНАЯ кнопка SHIFT (USR, GPIO 24) с оригинальной раскладкой потов;
- level 0..1000, питч ±1 октава, BPM 50..305 с двоичным отсчётом на LED;
- громкость/микс как в оригинале, клок-аут на GPIO 21.

Из официального pikocore оставлено: **Sync IN** (внешний клок + MIDI-clock),
**Sync OUT** (как в стоке), банк сэмплов по USB, LPF + distortion, мастер-громкость,
сохранение во flash, MIDI-out на каждый удар.

---

## NixOS

В репозитории есть `devenv.nix`: он сам ставит CMake, Ninja, `picotool` и
ARM-тулчейн, а
`PICO_SDK_PATH` направляет на Pico SDK **2.1.1** с submodules — ту же версию,
что использует CI проекта. Nix-пакет `pico-sdk` не используется намеренно:
его версия может отличаться от проверенной 2.1.1.

### 1. Войти в окружение и собрать прошивку

```bash
devenv shell

# необязательно: убедиться, что окружение подхватилось
arm-none-eabi-gcc --version
cmake --version
ninja --version
printf '%s\n' "$PICO_SDK_PATH"

# первый запуск либо смена генератора: rm -rf build
cmake -S . -B build -G Ninja
cmake --build build
# -> build/pikocore.uf2
```

`devenv shell` можно заменить на одноразовую команду из обычного терминала:

```bash
devenv shell -- cmake -S . -B build -G Ninja
devenv shell -- cmake --build build
```

### 2. Прошить плату

1. Зажать **BOOTSEL**, подключить Pico по USB: он появится как USB-диск
   **RPI-RP2**.
2. Скопировать на него `build/pikocore.uf2` через файловый менеджер или из
   терминала в фактическую точку монтирования диска.
3. Pico автоматически перезагрузится с новой прошивкой.

`picotool` для этого пути не нужен. Если нужен именно он, его можно запустить
разово через `nix shell nixpkgs#picotool`; доступ к USB при этом зависит от
правил udev конкретной NixOS-системы.

---

## Windows 10

### 1. Предупреждение по граблям

- **НЕ** используйте `pico-setup-windows`: репозиторий заархивирован в 2024, и это
  сборщик *инсталлятора*, а не SDK. Половина боли была борьбой с мёртвым инструментом
  (PowerShell 5.1, embedded Python 3.9, ParserError в build.ps1 и т.д.).
- **НЕ** тяните ARM-тулчейн с `developer.arm.com` — он под РКН. Берём всё из **MSYS2**
  через `pacman`; его мирроры доступны.

Путь ниже даёт обычный bash-терминал (mintty) с пакетным менеджером — фактически
тот же Git Bash, но с `pacman`. WSL не нужен.

### 2. MSYS2 + инструменты

1. Поставьте MSYS2: `https://www.msys2.org`. Запустите ярлык
   **«MSYS2 MinGW UCRT 64-bit»** (важно именно UCRT64).
2. Обновите систему и поставьте тулчейн:
   ```bash
   pacman -Syu
   # терминал может закрыться после первого обновления — откройте снова и повторите:
   pacman -Syu
   pacman --needed -S $MINGW_PACKAGE_PREFIX-{toolchain,cmake,ninja,libusb,arm-none-eabi-toolchain} git make
   ```
   `$MINGW_PACKAGE_PREFIX` в UCRT64 = `mingw-w64-ucrt-x86_64`. Пакет
   `...-arm-none-eabi-toolchain` — это и есть ARM-компилятор с мирроров MSYS2
   (developer.arm.com не требуется).
3. Проверка:
   ```bash
   arm-none-eabi-gcc --version && cmake --version && ninja --version && gcc --version
   ```

### 3. SDK 2.1.1 + picotool

```bash
git clone https://github.com/raspberrypi/pico-sdk
cd pico-sdk && git checkout 2.1.1 && git submodule update --init && cd ..
export PICO_SDK_PATH="$PWD/pico-sdk"          # на новый терминал повторять

# picotool нужен SDK 2.x для pioasm и .uf2. Собираем один раз и кладём в PATH:
git clone https://github.com/raspberrypi/picotool
cd picotool && mkdir build && cd build
cmake -G Ninja .. && ninja && ninja install   # ставится в /ucrt64/bin
cd ../..
# если ninja install не сработал: cp picotool.exe /ucrt64/bin/
```

### 4. Сборка прошивки

```bash
git clone https://github.com/schollz/pikocore
cd pikocore
cp /путь/к/main.cpp        src/main.cpp          # наш файл (замена)
cp /путь/к/drumpatterns.h  doth/drumpatterns.h   # наш файл (добавить)

mkdir build && cd build
cmake -G Ninja -DPICO_SDK_PATH="$PICO_SDK_PATH" ..
ninja            # -> pikocore.uf2
```

Makefile из репо НЕ используем (он под Linux/apt). Только `cmake -G Ninja` + `ninja`.

### 5. Прошивка платы

1. Зажать **BOOTSEL**, воткнуть USB → плата появится как диск **RPI-RP2**.
2. Перетащить `pikocore.uf2` на этот диск (или `picotool load -x pikocore.uf2`).

---

## Драм-кит из WAV (без написания хедеров)

Наша прошивка читает сэмплы из флеш-банка pikocore (PikoAudioBank), а не из
C-хедеров. Поэтому кит грузится по USB и пересборка прошивки НЕ нужна:

1. Подготовьте короткие one-shot WAV, по одному на голос: kick, snare, hat, …
   (моно, желательно нормализованные). Банк держит до 32 сэмплов.
2. Откройте веб-загрузчик pikocore (страница Зака Шолла, Chrome / WebSerial) и
   залейте WAV в банк по порядку — инструмент сам сконвертит в формат банка
   (8-бит, ~24 кГц). Порядок загрузки = номера слотов.
3. На плате голос `v` по умолчанию играет сэмпл `v`. Переназначить:
   удержать трек-кнопку и крутить левый пот (knob0 = sample).

Важно: на пустом банке звука нет — сначала залейте кит.

Что НЕ нужно:
- `wave2header22khz.exe` Рича — только для его Arduino-прошивки (C-хедеры). Здесь не нужен.
- `audio2h` из pikocore — он «запекает» один брейк в стоковую брейкбит-прошивку,
  к банковой схеме отношения не имеет.

---

## Управление (как в PikoBeats)

Удержать трек-кнопку (0..7) — выбрать трек; пока держите:

| Пот        | Функция                       |
|------------|-------------------------------|
| knob0 (лев)| сэмпл (барабан) трека         |
| knob1      | паттерн (таблица 54 гру́вов)   |
| knob2      | поворот паттерна              |

Удержать SHIFT (USR / GPIO 24):

| Пот        | Функция                       |
|------------|-------------------------------|
| knob0      | BPM (двоичный отсчёт на LED)   |
| knob1      | питч текущего трека (±1 окт)   |
| knob2      | громкость текущего трека      |

Плюшки pikocore (на SHIFT-страницах, чтобы не мешать основному UX):
- **SHIFT + кнопка0**: knob0 = мастер-громкость, knob1 = LPF cutoff, knob2 = distortion.
- **SHIFT + кнопка1**: knob0 = источник клока (внутренний / MIDI-in).
- **SHIFT + кнопка7** (удержать ~1 с): сохранить всё во flash. Загрузка — автоматом при старте.

LED `i` горит, когда трек `i` срабатывает на текущем шаге.

Замечание по железу: SHIFT задействует кнопку USR на GPIO 24 (как в оригинальном
PikoBeats — его README прямо требует плату с USR-кнопкой). На «голом» Raspberry Pi
Pico без неё SHIFT-функции недоступны.

---

## Sync, отличия, CPU

- **Sync IN** (CLOCK_PIN=22): аналоговый клок (формула BPM, RunningAverage,
  soft_sync/is_syncing/do_sync_play — как в стоке) + MIDI-clock. Один импульс = один шаг.
- **Sync OUT** (TRIGO_PIN=21): TriggerOut — тот же Init/Trigger()/Update(), что в стоке.
- Выкинуты брейкбит-only FX стока (timestretch, retrig, jump/tunnel/gate probability) —
  для one-shot-полифонии они бессмысленны.
- Аудио считается раз в 41-й PWM-IRQ (~24 кГц), отвязано от BPM. Тяжёлый случай —
  8 голосов сразу + включённый LPF; прошивка грузится в RAM (copy_to_ram), XIP-кэш
  сглаживает чтения. По умолчанию LPF байпас, distortion=0 — самый дешёвый путь.
