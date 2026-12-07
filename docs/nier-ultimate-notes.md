# NieR на ultimate base: заметки

## Ключи последней сборки `main` и их форма на базе

Файл игрока — `sdmc:/switch/nier-nx/nier.toml` (из `app/nier_switch.toml` старого проекта) и `nier_menu.txt` рядом.
Имя файла и папка остаются. Ключ, которого база не знает, сборка пропускает со строкой в журнале.

| Ключ старого порта | Значение в релизе | На базе | Что делает сборка со старой строкой |
|---|---|---|---|
| `log_file` | `sdmc:/switch/nier-nx/nier.log` | `log_file` | читает |
| `log_level` | `info` | `log_level` | читает |
| `gpu_plugin` | `xenos` | — (рендерер Renut) | пропускает |
| `nier_renderer` | `native` | — | пропускает |
| `nier_resolution_level` | 1 | `banjo_renut_render_height_handheld` / `_docked`; игра держится на уровне 0 | шаг 5: читает и переводит в высоту (0 → 720, 1 → по `nier_level1_scale`, 2 → по `nier_level2_scale`) или пропускает — решение на шаге 5 |
| `nier_level1_scale`, `nier_level2_scale` | 0.5, 0.4 | см. строку выше | то же |
| `nier_dynamic_resolution` | false | `banjo_renut_dynamic_resolution` + `banjo_renut_dynamic_handheld_low` / `_high`, `_steps`, `_gpu_ms`, `_up_s` | шаг 5: читает как `banjo_renut_dynamic_resolution` |
| `guest_memory_large_pages` | 1 | блоки 2 МБ базы | пропускает |
| `switch_guest_audio_threads` | `82115FA0,824B2A50` | `switch_thread_cores` / `switch_thread_priorities` с `@<адрес>` (порт 374) | шаг 5: переводит в записи `@` или пропускает, по профилю звука |
| `vulkan_robust_buffer_access` | false | — | пропускает |
| `nier_pipeline_cache_file`, `nier_shader_cache_file` | `sdmc:/switch/nier-nx/pipelines.bin`, `shaders.bin` | DKSH-кэш базы | пропускает; старые файлы на карте не нужны |
| `readback_resolve`, `readback_resolve_max_kb` | `fast`, 256 | `sasrt_renut_resolve_readback`, если игра читает результат GPU (экспозиция) | шаг 5: по картинке |
| `execute_unclipped_draw_vs_on_cpu`, `…_with_scissor` | true | — | пропускает |
| `dlc_enable`, `content_marketplace_root` | true, `sdmc:/switch/nier-nx/marketplace` | DLC базы (порт 265) или пересадка (опись, список c) | шаг 3 |
| `nier_npc_update_scale` | 0.8 | слой игры | читает |
| `nier_language_dir` | пусто / папка пакета | слой игры | читает |
| `user_language` | 1 | `user_language` | читает |
| `nier_switch_prompts` | true | слой игры | читает |
| `nier_native_audio_mix` | true | слой игры, если микшер переносится (шаг 7) | шаг 7 |
| `nier_late_frame_threshold`, `nier_max_present_interval` | 100, 2 | `frame_cap = "Game"` базы | пропускает, если `frame_cap` даёт тот же темп |
| `[log.levels] gpu = "debug"` | | уровни журнала базы | читает |

Строки `nier_menu.txt`: язык, разрешение сцены, FSR, динамическое разрешение, дистанция персонажей. На базе — меню
`game_menu.cpp` (A+B+X+Y+L+R) со строками разрешения и динамики базы; язык и дистанция — строки игры (порт 227).
Старое сочетание ZL + ZR + Minus — решение на шаге 5.

## Разрешение

- Игра считает размеры трёх уровней (1, 0.8, 0.6 от 1280×720) один раз при запуске и выбирает уровень каждый кадр
  (поле +68 в `sub_8210A3B0`). На старом порте уровень 1 = 0.5 (640×360) + FSR до 720p; динамика была выключена:
  первое переключение собирало ~13 пайплайнов (пропуск отрисовок на секунду), а в способностях цена — накладные
  расходы на отрисовку (~5 мкс GPU), не пиксели (`docs/performance.md` старого проекта, pack12).
- На базе гость всегда рисует 1280×720, Renut масштабирует цели до своей высоты. Варианты шейдеров на каждую высоту
  360–1080 предсказатель кладёт в DKSH-кэш заранее (`--res-copies`; у sasrt без копий не хватало 132 и 190
  вариантов, с копиями 0), поэтому смена высоты не собирает шейдеры на ходу.
- План: фиксированная высота по умолчанию (замер 540 и 480), потом динамика базы в портативе (`_handheld_low` 480,
  `_high` 720, ступени, порог по видеочипу под 30 к/с). Цена на отрисовку в способностях проверяется отдельно: от
  высоты она не зависит.

## Журнал хода

- 07.12: ветка `ultimate` от дерева базы 5b725ac4 (69fda36), игра распакована из ISO, опись (`ultimate-rebase-plan.md`).
- 07.12: Mac-инструменты из GTA (20 коммитов), генерация кода NieR на базе без ошибок. Раскладка устройства — XDK
  2.0.9328 по ssasr-nx (та же сборка XDK: устройство 0x5F00, `Direct3D_CreateDevice` NieR `8257A250`). Списки горячих
  функций Katamari очищены.
- 07.12: хуки рендера на адресах NieR — 302 включены, 30 выключены. Как найдены:
  - 222 хука состояний по таблицам NieR: render `0x8277ED60` (101 строка), sampler `0x8277F220` (20); их же нашёл
    столбец значений по умолчанию из GTA;
  - 61 по парам GTA V → NieR (`d3d_propagate` ssasr с GTA как эталоном: 1682 пары по форме и вызовам);
  - 19 руками, по коду: Swap `8257AB38` (смещения 16768/16776/21740 как у ssasr), DrawVertices `82571508`,
    DrawIndexedVertices `825718F8`, BeginVertices `82571070`, CBlocker_Check `82579D50`,
    SynchronizeToPresentationInterval `8257A4B0` (у KijenP ошибочно `8257A708`; это та же функция, что хук темпа
    кадров в `main`), ClearF `82587940` (форма GTA), Resolve `82585888` (962 инструкции, как у ssasr), LockResource
    `82572BF8`, LockSurface `8256EEC8`, Lock2DSurface `8256EFA0` (формы `_unused` ssasr), D3DDevice_BlockOnFence
    `82573828`, Acquire/ReleaseThreadOwnership `82579ED0`/`82579F10`, Release `82579E78`, Uninitialize `8257DBE8`,
    AllocateInlineData `82573670`, GetRenderTarget `8256C890`, GetDepthStencilSurface `8256C8D8`, VB_Unlock `82572180`.
  - Выключены (в NieR их нет): AddRef, GetDeviceCaps, Present, Clear (игра зовёт ClearF), тайлинг
    (BeginTiling/EndTiling: полей тайлинга не трогает ни одна функция), DrawIndexedTessellatedVertices,
    DrawVerticesUP, IndexBuffer (Create/Lock), ConstantBuffer_Unlock, Surface_LockRect/UnlockRect, Volume_LockBox,
    Lock3DSurface, GetSurfaceLevel/GetCubeMapSurface/GetVolumeLevel, SetTexture_Inline, SetVS/PSConstantB.
    XenonGpu_Initialize и SetScreenExtentQueryMode оставлены оригиналу, как в GTA.
  - Ловушки: точное совпадение кода у коротких функций не доказательство. «LineTexture_LockRect» `8255BA50`
    оказался обёрткой ядра, «BeginRingManual» `8252DCE0` — геттером игры с 16 вызовами. KijenP: из 288 хуков на
    функции NieR попадают 27, его `state.cpp` от другой игры.
- 07.12: данные NieR: XDK qword `0x8277F368`, VdGlobalDevice `0x82000594` (0x598 — Xam), полный вьюпорт
  `0x82096B6C`, таблица форматов `0x82096BE0`, no-large-pages `0x85F4B77C` (XPhysicalAlloc `82562E88`), HiZ owner
  `0x85F4B7D4`, GetCurrentThreadId `8255D138`, XMemFree `8255D118`. Переключатели memexport оставлены 0.
- 07.12: убраны видеодекодер Katamari и хук тайлинга N&B (`sub_821F99C0` — начало функции NieR). Прочие хуки
  Katamari вне рендера указывают не на функции NieR (`hook_collisions.py`: 161 «нет функции»).
- 07.12: аргументы 297 хуков D3D совпали с GTA V (`arg_regs_compare.py` с деревом GTA вместо Katamari: на Маке
  дерева Katamari нет). Отличается только Resolve: у NieR он читает все аргументы r3–r10 и f1, как ждёт хук.
- 07.12: шейдеры NieR. Свои шейдеры игра хранит в пакетах `HEAP` внутри `.MDV`/`.EFV` (модели и эффекты, 724
  файла): записи по 32 байта, типы `PXSH`/`VXSH`; объект шейдера с заголовком контейнера (+0x28 / +0x368) в
  виртуальной части, микрокод в физической (`.MDP` — сжатый «lzo»: блоки LZO1X по 0x20000, `.EFP` — KPKy по
  куску на HEAP). Загрузчик `8258AFE0` регистрирует их через XGRegisterPixelShader `82570530` (прежде не
  перехвачен: ни у Katamari, ни у GTA его нет) и XGRegisterVertexShader `82570E28`.
  `tools/nier_shader_extract.py` вынимает их заранее: 10582 шейдера, 1654 разных, 0 ошибок; с прежней переписью
  контейнеров (exe, CPK, память пролога) не пересекаются. Против 98 шейдеров меню и пролога (Xenia, 18.11): 84
  найдено (вершинные — с точностью до инструкций выборки, которые D3D патчит при привязке). Остальные 14 —
  голый микрокод в exe: 11 игра копирует в свою память (`0x1D5F1040…`) и регистрирует сама, их ловит
  `shader_capture` в первом прогоне через меню; 3 — служебные шейдеры D3D (рядом с её таблицами, `0x82096CA8`,
  `0x82099104`), Renut делает очистку и Resolve сам.
