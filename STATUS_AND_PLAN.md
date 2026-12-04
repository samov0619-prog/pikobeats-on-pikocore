# Состояние и план работ

> Обновление 2026-12-04: начат переход к чистому аудиотракту Core.
> Актуальное состояние этого направления — в [`CORE_AUDIO.md`](CORE_AUDIO.md).
> Текст ниже сохраняет исторические состояния; его описания v2/v3 и FX
> не следует считать единой актуальной спецификацией.

Дата снимка: 2026-08-21.

## Текущее состояние

Проект — прошивка `PikoBeats-on-pikocore` для RP2040: 8-голосный драм-секвенсор
на базе pikocore. В ней сохранена базовая логика PikoBeats и добавлены возможности
pikocore: USB-банк сэмплов, Sync IN/OUT, MIDI, фильтр, distortion, мастер-громкость
и сохранение настроек во flash.

В рабочем дереве пока не закоммичены следующие изменения:

- у каждого трека появился `groove shift` с разрешением 64 фаз на 16 шагов;
  кратные четырём фазы соответствуют прежнему повороту паттерна;
- формат сессии обновлён до версии 2; сессии версии 1 загружаются с переносом
  прежнего 16-шагового поворота в новую фазу;
- при нулевой мастер-громкости и при обходе LPF состояние фильтра сбрасывается
  или обновляется, чтобы уменьшить щелчки;
- `INTEGRATION.md` описывает новую ручку B и текущее ограничение: одна
  автоматически загружаемая сессия во flash;
- собранный артефакт находится в `build/pikocore.uf2`; прежняя версия сохранена
  в `backups/pikocore-before-pikobeats.uf2`.

## Что проверить перед релизом

- Собрать прошивку в чистом окружении через CMake и Ninja.
- Прошить UF2 на плату и проверить 64 положения shift для нескольких паттернов.
- Проверить, что Sync OUT выдаёт один импульс на шестнадцатую, а Sync IN и
  MIDI-clock не нарушают темп и ресинхронизацию.
- Проверить загрузку ранее сохранённой сессии версии 1 и сохранение/загрузку
  новой сессии версии 2.
- Прослушать переключение LPF, master volume и distortion на громком материале,
  отдельно проверив отсутствие заметных щелчков.
- Проверить запись банка сэмплов и сохранение сессии: операции не должны
  пересекаться по flash.

## Ближайший план

1. Заменить одиночную session v2 на format v3 со слотами, без кода загрузки или
   миграции v1/v2.
2. Проверить на устройстве save/load/reset каждого слота и старт после
   перезагрузки.
3. Зафиксировать проверенную версию исходников, документации и UF2 отдельным
   commit.
4. После стабилизации слотов пройти оставшийся release checklist: groove shift,
   Sync IN/OUT, MIDI clock, LPF/master/distortion/FAT и одновременную работу
   банка сэмплов с session flash.

## План Session Slots

### Формат и flash

- Session format v3 будет единственным поддерживаемым форматом. Проверка magic
  и version принимает только v3; все ветки v1/v2, legacy FX поля и миграция
  удаляются.
- В каждом slot сохраняются track sample/pattern/phase/level/pitch, per-track
  reverb send, per-track delay send, global tone/clock параметры и global FAT.
- Нужна компактная metadata area: mask занятых slots и checksum. Persistent
  active slot не нужен: при каждом старте всегда применяются defaults.
- Изменение одного slot не должно уничтожать остальные. Flash sector нужно
  читать, изменять в RAM и переписывать целиком только после подготовки
  валидного нового image.
- Save, clear и sample-bank upload никогда не выполняются одновременно. Пока
  `piko_audio_bank_mutating()` true, операция с session остаётся pending.

### Runtime State

- `working state` — текущая звучащая session.
- `return draft` — RAM-копия working state до первого load picker. Она
  сохраняется, пока пользователь слушает другие slots, и возвращается командой
  return-to-draft.
- Load всегда работает с копией slot, никогда не меняя его flash image. Правки
  загруженной копии остаются в working state и могут быть сохранены в любой slot.
- `save source` — RAM-копия working state при входе в save picker. Короткие
  preview slots не меняют save source; hold-save всегда записывает именно его.
- Return draft и save source очищаются после успешного save, clear или reboot.
  После reboot `working state` всегда создаётся из defaults.

### Управление и LEDs

- **Save picker:** короткий SHIFT, затем второй удерживаемый SHIFT + `button7`.
  LEDs показывают slots; короткое нажатие track-кнопки временно загружает её
  slot для прослушивания. Удержание track-кнопки `0..7` около секунды сохраняет
  save source туда. Это одинаково записывает пустой slot и перезаписывает
  занятый.
- **Load picker:** удержать `SHIFT + button7` около секунды; после входа нажать
  track-кнопку `0..7`, чтобы временно загрузить этот slot.
- В save picker normal `SHIFT + button7` около секунды отменяет pending save,
  восстанавливает save source как working state и открывает load picker.
- При выборе пустого slot в load picker текущий working state сохраняется как
  return draft, а в working state применяются defaults. Flash при этом не
  меняется.
- В обоих picker LEDs показывают занятость slots: занятый slot горит, пустой не
  горит. Удерживаемый для save slot мигает до записи; других persistent slot
  состояний индицировать не нужно.
- **Return to draft:** `SHIFT + button6`, удержание около секунды, восстанавливает
  return draft. Если его нет, команда ничего не меняет.
- **Clear current session:** double-SHIFT + `button6`, удержание около секунды,
  удаляет только slot, из которого был загружен текущий preview, либо сбрасывает
  текущий working draft к defaults. В обоих случаях return draft уничтожается.

### Defaults и проверки

- Defaults: BPM `120`, master `1024`, LPF bypass, distortion/FAT `0`, internal
  clock, FX sends `0`; sample `v % sample_count`, level `250`, pitch `4096`,
  track 0 pattern `15`, остальные pattern `0`, phase `0`, все voices stopped.
- Проверить double-SHIFT + `button6`: runtime defaults, очистку только
  выбранного slot, неизменность остальных LEDs/slots, неизменность sample bank
  и корректный boot после reboot.
- Проверить reboot -> defaults, preview-load -> return draft, preview edit ->
  working draft, save в пустой/занятый slot, load пустого slot и переход из save
  picker в load picker.

### Открытые Вопросы

1. При выборе пустого slot в load picker нужно ли показывать defaults сразу,
   или требовать отдельное подтверждение, чтобы случайное нажатие не заменяло
   working state?
2. Нужна ли краткая LED-индикация успешного load/save/clear, и какая именно
   (все LEDs, выбранный LED или другой паттерн)?

### Непроверенный Bug Picker

Текущая v3 slots-ветка не готова к commit. Воспроизводится: изменить defaults
draft, войти в load picker, audition/load slot и выполнить `SHIFT + button6`
hold. Вместо исходного draft иногда применяются defaults. Похожая путаница
наблюдалась при переходе save -> load и при использовании slot 6/7.

Исходный код нужно считать baseline только для explicit slot action: short
press + release audition, hold + release load/save; slot action отменяется
дополнительной кнопкой или SHIFT. Не добавлять новые state-priority rules до
инструментальной проверки того, какая RAM snapshot pack/unpack применяется на
каждом переходе.

## Текущий FX State

Reverb и delay теперь используют индивидуальные sends каждого `track_t` в
один общий FX-bus. Target track выбирается обычной track-кнопкой; reverb и
delay редактируются через короткий SHIFT, затем второй удерживаемый SHIFT с
`button4` или `button5`. Это устраняет конфликт page-кнопок с выбором track.
Значения send `0..8` нормализуются в ноль.

На реальном устройстве проверены выбор target track, reverb, delay и затухание
хвостов. Fixed-point residual в low-cut и feedback buffers устраняется
dead-zone `±9` и `±8` соответственно. Full reset (`SHIFT + button6`, удержание
~1 с) очищает settings, FX state и сохранённую session, не трогая банк сэмплов.
Wet-return теперь проходит через глобальные distortion и LPF вместе с dry mix;
эта часть прошла только короткое слуховое тестирование.
Global FAT (`double-SHIFT + button0 + B`) добавляет drive к включённому
distortion по мягкой curve и лёгкий post-FX makeup. FAT проверен на устройстве,
но пока не сохраняется.

Per-track sends пока не сохраняются: session format остаётся v2 и после
загрузки переносит старый общий FX amount на все track runtime states. Следующая
задача:

1. Добавить в session format v3 отдельную область per-track reverb/delay sends
   и global FAT без миграции старых session.
2. Проверить на реальной плате save, restart и load всех sends.
3. После проверки сохранить UF2 и создать отдельный commit до изменения
   характера reverb или distortion.

## Ограничения и риски

- На плате без кнопки USR на GPIO 24 недоступны SHIFT-функции.
- Банк сэмплов записывается во flash целиком; прерывание Upload может сделать
  текущий банк недействительным до повторной полной загрузки.
- Сохранение параметров выполняется в один слот; до реализации нескольких
  слотов нет встроенного отката к предыдущей сессии.
- Изменения аудио и синхронизации требуют проверки на реальном устройстве:
  сборка не заменяет измерение тайминга и прослушивание.
