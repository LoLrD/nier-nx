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
