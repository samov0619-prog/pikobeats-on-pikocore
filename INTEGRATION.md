# Pikobeats-on-pikocore — что править, как собрать, как грузить киты

## Файлы прошивки

Проще всего использовать этот репозиторий целиком. При ручном переносе в чистый
официальный `github.com/schollz/pikocore` нужны следующие файлы:

1. **`src/main.cpp`** — ЗАМЕНИТЬ на наш `main.cpp`.
2. **`doth/drumpatterns.h`** — ДОБАВИТЬ наш `drumpatterns.h` (рядом с `button.h`, `filter.h`).
3. **`src/PikoAudioBank.h`**, **`src/PikoAudioBank.cpp`** и
   **`src/PikoSampleManager.cpp`** — ЗАМЕНИТЬ: защита flash при записи банка и настроек.
4. **`cmake/check_firmware_reserve.cmake`** — ЗАМЕНИТЬ: защита сектора настроек
   от слишком большой прошивки.

Корень репо уже в include-путях CMake, поэтому
`#include "doth/drumpatterns.h"` подхватывается без правок `CMakeLists.txt`.
`doth/easing.h` и `doth/filter.h` уже лежат готовыми в репо — Python для сборки не нужен.
Для NixOS также нужны `devenv.nix` и `devenv.lock` из этого репозитория.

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

Точная карта оригинального PikoBeats и подтверждённые различия собраны в
[`PIKOBEATS_REFERENCE.md`](PIKOBEATS_REFERENCE.md).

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
cmake -S . -B build -G Ninja -DCMAKE_CXX_FLAGS="$CXXFLAGS"
cmake --build build
# -> build/pikocore.uf2
```

`devenv shell` можно заменить на одноразовую команду из обычного терминала:

```bash
devenv shell -- bash -lc 'cmake -S . -B build -G Ninja -DCMAKE_CXX_FLAGS="$CXXFLAGS"'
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

## Драм-кит из WAV

### Чем это отличается от оригинального PikoBeats

У Рича каждый кит — папка, например `PikoBeats/Pikobeats/testkit`. В ней лежат
исходные WAV и `wav2header22khz.exe`. Утилита проходит по WAV в папке, создаёт
для каждого C-хедер, затем общий `samples.h` и таблицу `sampledefs.h`.
Прошивка подключает **один** такой `samples.h`, например:

```cpp
#include "Angular_Jungle_Set/samples.h"
```

Поэтому в оригинале смена кита требует пересборки и прошивки UF2. Порядок
сэмплов задаёт сгенерированный `sampledefs.h` (на примере `testkit`: China01,
Cl, Clap01, Clhat01, Kick01, ...); обычно это порядок имён файлов после
преобразования утилитой.

Здесь C-хедеры не используются. Банк pikocore хранится во flash и меняется по
USB, без пересборки UF2.

### Один файл или весь кит?

- В окне **Add** можно выделить или перетащить **сразу несколько** WAV, FLAC,
  AIFF, MP3 либо OGG. Они добавляются в список банка по порядку выбора.
- Кнопка **Upload** всегда записывает **один полный банк**: все сэмплы из этого
  списка одним пакетом. Она не дописывает один файл к банку на плате.
- Чтобы добавить файл к уже записанному киту: подключить плату, нажать **Read**,
  затем **Add**, при необходимости переставить элементы стрелками вверх/вниз и
  нажать **Upload**. Так в новый полный банк попадут и старые, и новые сэмплы.

### Пример кита PikoBeats

Для аналога `PikoBeats/Pikobeats/testkit` выберите его WAV: `China01.wav`,
`CL.WAV`, `Clap01.WAV`, `ClHat01.wav`, `Kick01.wav`, `OH50.WAV`,
`PdHat-01.wav`, `PdHat02.wav`, `Ride13.wav`, `Rim-03.wav`, `SD1025.WAV`,
`SD5010.WAV`, `SnrOff-08.wav`, `Tom01.wav`. Проверьте порядок в списке перед
Upload: именно он станет номерами сэмплов в банке.

Для обычной раскладки первых восьми голосов разумно поставить в слоты 0..7:
kick, snare, closed hat, open hat, clap, tom, percussion, crash. После загрузки
голос `v` по умолчанию использует слот `v`; если сэмплов меньше восьми, голоса
повторно используют имеющиеся слоты. Любому треку можно назначить другой слот:
удерживать кнопку трека и крутить левый потенциометр (`knob0`). Сохраните новую
раскладку через `SHIFT + кнопка7`, удерживая её около секунды.

Ограничения:
- до 128 сэмплов; фактическая суммарная длительность зависит от объёма flash;
- загрузчик сам переводит материал в формат банка: 8 бит, около 24 кГц;
- на пустом банке звука не будет;
- используется одна большая область flash: если оборвать Upload, прежний кит
  может стать недействительным. Повторите Upload полного кита.

Откройте официальный веб-загрузчик `https://pikocore.com` в Chrome или Chromium,
нажмите **Connect** и выберите USB-устройство pikocore. WebSerial в Firefox не
поддерживается.

Что не нужно:
- `wav2header22khz.exe` Рича: он нужен только для его Arduino-варианта с
  C-хедерами;
- `audio2h` из pikocore: он встраивает один брейк в стоковую прошивку, а не
  создаёт USB-банк.

---

## Управление (как в PikoBeats)

Удержать трек-кнопку (0..7) — выбрать трек; пока держите:

| Пот        | Функция                       |
|------------|-------------------------------|
| PRG        | сэмпл трека                   |
| A          | паттерн (таблица 54 гру́вов)  |
| B          | 64-фазовый groove shift трека |

Удержать SHIFT (USR / GPIO 24):

| Пот        | Функция                       |
|------------|-------------------------------|
| PRG        | BPM (двоичный отсчёт на LED)  |
| A          | питч выбранного трека (±1 окт)|
| B          | громкость выбранного трека    |

Плюшки pikocore (на SHIFT-страницах, чтобы не мешать основному UX):
- **SHIFT + кнопка0**: PRG = мастер-громкость, A = LPF cutoff, B = distortion.
- **SHIFT + кнопка1**: PRG = источник клока (внутренний / MIDI-in).
- **SHIFT + кнопка4**: A = reverb от малой комнаты (dry) до стадиона (100% wet).
- **SHIFT + кнопка7** (удержать ~1 с): сохранить всё во flash. Загрузка — автоматом при старте.

LED `i` горит, когда трек `i` срабатывает на текущем шаге.

B задаёт фазу трека `0..63`: `0` оставляет исходную сетку, а значения `4`,
`8`, `12` и далее соответствуют прежнему повороту на одну, две, три и более
шестнадцатых. Промежуточные значения дают micro-shift между долями. Фаза
сохраняется после отпускания кнопки трека; новый паттерн через A сбрасывает её
в ноль. Ручка LTR не используется этой прошивкой.

Сейчас во flash хранится одна автоматически загружаемая сессия. Возможное
будущее расширение: несколько пользовательских слотов с выбором через UI и
защитой от лишних flash-записей.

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
# перенесите все файлы из раздела «Файлы прошивки» поверх этого дерева

mkdir build && cd build
cmake -G Ninja -DPICO_SDK_PATH="$PICO_SDK_PATH" ..
ninja            # -> pikocore.uf2
```

Makefile из репо НЕ используем (он под Linux/apt). Только `cmake -G Ninja` + `ninja`.

### 5. Прошивка платы

1. Зажать **BOOTSEL**, воткнуть USB → плата появится как диск **RPI-RP2**.
2. Перетащить `pikocore.uf2` на этот диск (или `picotool load -x pikocore.uf2`).
