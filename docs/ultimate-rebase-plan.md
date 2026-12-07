# NieR: ребейз на ultimate base — опись (шаг 1 rebasing-a-port-prompt.md)

Исходный проект: `~/work/nier-nx`, ветка `main`, коммит 1ac50a5 (05.12), репозиторий github.com/LoLrD/nier-nx.
Тегов и релизов на GitHub нет; эталон для сравнений — сборка `main` на Маке и NRO на консоли
(`sdmc:/switch/nier-nx/nier-nx.nro`, сборка 1ac50a5). Ребейз идёт в рабочей папке `~/work/nier-nx-ultimate`,
ветка `ultimate` того же репозитория (`git worktree add -b ultimate`); `main` не меняется и не пушится. Первый
коммит 69fda36 — дерево базы целиком (5b725ac4, порт 590): хэш дерева совпадает с деревом базы
(d98bf122…), `git ls-files` совпадает. В этой рабочей папке `core.autocrlf = false` (`--worktree`), чтобы файлы
базы с CRLF не менялись и порты базы потом ложились синхронизатором. Синхронизация — `docs/ultimate-sync.md`.

Игра: NieR (USA, Europe), title 535107E8, версия 0.0.0.1, D3D9 / D3DX9 / XGRAPHC 2.0.9328.0, XAUDIO2 2.0.9328.4.
Распакована заново из ISO в `~/work/nier-nx-data/game_root` (`tools/game/extract_iso.py` старого проекта), DLC
«15 Nightmares» — `~/work/nier-nx-data/marketplace`.

## Происхождение

Общих коммитов с базой нет. SDK старого порта взят из masseffect-nx (650e14e, 09.10: ReXGlue v0.10.0 + слой Horizon
StevensND + правки masseffect-nx), рендерер свой (`app/src/native`: чтение потока команд GPU, Vulkan, на Switch —
Mesa NVK). База masseffect-nx тоже упоминает (README, благодарности), но от NieR ничего не брала: в
`ultimate-fixes.md` NieR и Cavia не встречаются. Поэтому каждый кусок старого порта сверяется с базой по содержанию.

Родственники в базе и рядом:

| Порт | Что даёт NieR |
|---|---|
| ssasr-nx (Sonic & SEGA All-Stars Racing, XDK 2.0.9328, GPL-3.0; `~/work/refs/ssasr-nx` f96b8fa1) | та же сборка XDK: раскладка устройства (`docs/ssasr-notes.md` «The device layout», `app/src/renut_engine/gpu/d3d/d3d.h`), все хуки базы на адресах 9328 по трём маршрутам (`tools/renut_hook_remap_ssasr.py`); его работа в базе — порты 372–389 |
| KijenP/nier-gestalt-port (NieR на ПК/Android, GPL-3.0; `~/work/refs/nier-gestalt-port` 8158334) | хуки Renut прямо на адресах NieR (более старая ветка Renut, от sa2-nx): 281 место, 52 имени, из них 38 — те же имена, что у базы; тот же exe (его `sub_82579D50` = наш хук ожидания CBlocker) |
| rehatched-nx (XDK 2.0.9407, `docs/xdk-notes.md`) | ближайшая описанная версия: формы с Flags (порт 173), внутренний Resolve, GetDeclaration |

## Где мы отступаем от промпта (Мак вместо ПК)

Как у GTA V (`~/work/gtav-nx-ultimate/docs/ultimate-rebase-plan.md`):

| В промпте | У нас |
|---|---|
| ПК-сборка (Windows) — посредник и машина переписей | сборка на Маке (Vulkan через MoltenVK); скрипты базы `.ps1` повторены в `tools/mac/*.sh` (берём у GTA V) |
| RenderDoc на каждое отличие картинки | журнал отрисовок базы (`banjo_renut_diag_draw_log`), показ текстуры, константы шейдера; снимок кадра Metal в Xcode |
| Ryujinx перед консолью | нет (нужны ключи консоли): сборка Switch проверяется только на консоли, с «да» на каждую заливку |
| коммиты с адреса GitHub noreply | так же: LoLrD, noreply |

## Список a — слой игры: пересаживаем

| Кусок | Где в старом | Как и когда |
|---|---|---|
| Конфиг кодогенерации: функции, границы, setjmp/longjmp, CRT, переопределения | `app/nier_manifest.toml`, `app/overrides.toml`, `app/args_in_registers_exclude.txt` | шаг 3: в `app/renut_config.toml` / `app/config/renut_funcs.toml` базы; сверка с манифестом KijenP (его `tail_*`, `vcall_*`, setjmp 0x825D5DE0 / longjmp 0x825D5AC0) |
| Хуки D3D на адресах NieR и раскладка устройства 9328 | старый порт их не имел (свой рендерер) | шаг 3: 103 имени / 323 места базы; маршруты — KijenP (точные адреса NieR), `xdk_sigmatch.py find` по таблицам 5632 и 6534 (подсказки), ssasr-nx (формы и раскладка 9328), руками по `fn_info.py` / `ppc_dis.py`; потом `hook_bypass_check.py` = 0 и строка «delta layout guard … retired». Раскладка — только в `d3d.h`. Смещения устройства, которые знает старый порт: VblankCount 16756, LastTarget 16764, Flips 16776 (`nier_frame_pacing_hook.cpp`) |
| Данные Katamari в `resource.cpp` (`kGameNoLargePagesVa`, `kHiZOwnerVa`) | — | шаг 3: убрать или заменить адресами NieR (как порты 575–578) |
| Ошибки скриптов Lua через setjmp/longjmp | `nier_guest_jmp.cpp` | шаг 3: в форме базы (setjmp / longjmp в конфиге кодогенерации); своё сообщение «[lua] script error» — если база его не даёт |
| Уровни разрешения сцены игры | `nier_resolution.cpp` (`sub_8210A3B0` +68, `sub_825928B8`, `sub_82592958`, таблица масштабов 0x8209E894) | шаг 5: игра остаётся на уровне 0 (1280×720 для гостя), разрешение задаёт Renut (`banjo_renut_render_height_*`, динамическое — `banjo_renut_dynamic_*`); хук нужен, только чтобы держать уровень 0 |
| Перевод: подмена текста в CPK по таблице, языковой пакет | `cpk_toc.cpp`, `language_patches.cpp`, `nier_language.cpp`, `read_patches.cpp`, `nier_archive_patches.cpp`, `lang/` | шаг 5, вместе с фильтром чтения SDK (список c) |
| Значки и надписи кнопок Switch | `nier_switch_prompts*.cpp/.h` | шаг 5, через тот же фильтр чтения |
| Меню порта (язык, разрешение, FSR, динамика, дистанция персонажей) | `nier_menu.cpp` | после шага 5, строками в `game_menu.cpp` базы (порт 227: игра меняет свои строки); FSR — апскейлер базы |
| Дистанция обновления персонажей | `nier_npc_lod*.cpp` (`sub_82102370`) | шаг 5: ключ `nier_npc_update_scale` |
| Микшер звука на NEON | `nier_audio_mix*.cpp` (`sub_824F3F30`) | шаг 7: только если машинные копии базы его не покрывают, с замером |
| Ожидание CBlocker по прогрессу GPU | `nier_d3d_wait.cpp` (`sub_82579C58`, `sub_82579D50`) | не нужен: у базы `CBlocker_Check_hook` (у KijenP тот же адрес) |
| Темп показа: поздний кадр сразу, не 20 к/с | `nier_frame_pacing*.cpp` (`sub_8257A4B0`) | шаг 5: сначала `frame_cap = "Game"` базы (порты 276, 512); переносить, только если на консоли вернётся 20 к/с после медленного кадра |
| Сценарий нажатий, файл управления, A/B внутри прогона, PGO-дамп | `nier_input_script.cpp`, `nier_input_driver.cpp`, `main.cpp` | не переносим: у базы `input_script`, A/B-цели, `banjo_pgo` |
| Сборка NSP (форвардер, 4 ядра, иконка с диска, языковой пакет) | `tools/build_nsp.py`, `nier_packaged.cpp` | шаг 10: NSP с данными внутри + форвардер базы (`banjo_forwarder_program_id`, NPDM пишет NRO); 4 ядра — режим базы (стадия команд на ядре 3) |
| Ачивки: ID 0 принимается | `sdk/src/system/achievement_manager.cpp` (d106816) | список c; `names.toml` (1ac50a5) не переносим — в базе порт 553 |
| Папка игрока: `/switch/nier-nx`, `nier-nx.nro`, `nier.toml`, `nier_menu.txt`, сохранения, `marketplace/` | — | шаг 5/10: те же имена; старые ключи — таблица в `docs/nier-ultimate-notes.md` |
| Иконка, `app/game.lock` (хэши диска), `tools/game/*` (распаковка, проверка) | — | шаг 3 |
| Звук: потоки игры по ядрам | ключ `switch_guest_audio_threads = "82115FA0,824B2A50"` | шаг 5: `switch_thread_cores` / `_priorities` с записями `@<адрес>` (порт 374) |

## Список b — у базы есть своя форма: оставляем

| Кусок старого | Форма базы |
|---|---|
| Рендерер (`app/src/native/*`: PM4, Vulkan/NVK, FSR, резолвы, мип-цепочка экспозиции, кэш пайплайнов, тени вдвое) | Renut на deko3d, DKSH-кэш, предсказатель вариантов, свои апскейлеры; мип-цепочку экспозиции проверить на шаге 5 по картинке |
| Mesa NVK (`mesa/`) | deko3d |
| Кэш шейдеров и пайплайнов на SD | DKSH-кэш (порты 510, 525, 274) |
| Правки SDK под Vulkan-рендерер (снимки EDRAM, IMUL на Maxwell, readback, implicit LOD, robust access, upload pool, A/B-круг GPU и т. п.) | не нужны: рендерер другой |
| Клавиатура: `keyboard_ui_auto_text`, swkbd на Switch | `headless_keyboard_text` (порт 210), `xam_ui_switch.cpp` |
| `ListContent`: X_RESULT вместо NTSTATUS | уже в базе (`content_manager.cpp`) |
| Счётчик кадров гостя (`GuestSwapCount`) | счётчики кадров базы (порт 156) |
| `REX_PPC_FIXED_FLUSH_MODE` | CG-13 (`BLUR_FPCR_ONE_MODE`, порт 133) — по переписи шага 6a |
| Карты записей (`REX_STORE_CARDS`) | карты базы |
| Простая гостевая память и барьеры циклов | `REX_LOOP_BARRIER`, свободные барьеры ssasr (порт 380, по переписи) |
| `vrefp` / `vrsqrtefp` через оценку ARM + шаг Ньютона | порты 72, 144 |
| `memcpy` / `memset` как сырые хуки с картами | хуки rexcrt базы |
| Оверлей SaltyNX без `inf` | уже в базе (`switch_saltynx.cpp`) |
| Большие страницы гостя (`guest_memory_large_pages`) | блоки 2 МБ базы (`banjo_window_blocks`, `banjo_code_blocks`, `ssasr_code_blocks_data`) |
| PGO старого порта (`pgo/`) | профиль не подходит к новому коду: шаг 9 заново |

## Список c — общего у базы нет

| Кусок | Решение |
|---|---|
| Фильтр чтения файлов (`rex/filesystem/read_filter.h`, вызов в `XFile::ReadInternal`) | пересадить: на нём перевод и значки кнопок; передача для базы (шаг 11) |
| Ачивка с ID 0 (база на 5b725ac4 её отбрасывает, `achievement_manager.cpp:35, :62`) | пересадить; передача для базы |
| DLC из распакованной папки `marketplace/` (`dlc_enable`, `content_marketplace_root`) | шаг 3: сначала форма базы (DLC из пакетов, порт 265, `dlc/`); если она не берёт распакованную папку игрока — пересадить ключи, чтобы установка игрока работала |

## Слой Katamari: убрать

`app/src/katamari_keys.cpp` и его хуки, `katamari_builtin_config.h.in`, `katamari_stage_diag.cpp`, списки и нативы
Katamari (`banjo_hand_natives.h`), `pgo/` и `pgo-inplace/`, `app/katamari_switch*.toml`,
`tools/make_katamari_tomls.py`, `dist/switch/katamari-nx`, список паков DLC, записи файлов шейдеров. Ключи из
`katamari_keys.cpp`, которые читают оставшиеся файлы базы, остаются под своими именами.

## Риски, которые проверяются по ходу

- Шейдеры: `renut_shader_dump.py` берёт контейнеры из `default.xex`, часть шейдеров NieR лежит в архивах игры. Без
  шейдера Renut пропускает отрисовку (объект не виден). Нужен свой поиск по архивам (у KijenP есть
  `tools/shader_extract`) или сбор во время игры.
- Порядок CAS: у GTA V на базе зависала очередь без `lwsync` (relaxed-форма для игры без `isync`); у NieR проверить,
  есть ли `isync`, и смотреть на зависания в ожиданиях.
- Цена видеочипа на базе до настройки (RR6: +4 мс до портов 44/45); кэш DKSH перед замером.
- Зависание при загрузке сохранения выше 640×360 на старом порте (подозрение NVK/ZCULL): на deko3d этого класса нет,
  проверка — загрузка сохранения в 960×540 на консоли.

## Точка остановки пилота

После шага 5 — замер на консоли в 960×540 (деревня и тяжёлый бой, после прогрева кэша):
- видеочип ≤ ~28 мс в деревне и ≤ ~33 мс в бою при 30 к/с — идём дальше (шаги 6+, PGO, пакет);
- выигрыш по видеочипу против старого порта меньше 20 % — остаёмся на `main`, из базы берём отдельные приёмы.
