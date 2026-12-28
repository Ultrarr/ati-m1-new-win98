# ATI Rage Mobility M1 для Windows 98

Цель — корректный и быстрый Direct3D на ноутбуках с M1 и 8 МБ видеопамяти.
Для приоритетов см. [план](docs/PLAN.md), для текущей реализации —
[драйвер](docs/DRIVER.md). Сначала открой затронутую функцию и её тест.
Поиск по `driver/` и `bench/` обычно полезнее поиска по всему дереву.

## Как начать

- Из корня проверь `git status -sb` и `git branch -r`. Основную ветку
  определяй по `origin/HEAD`. Для параллельных задач используй отдельные
  рабочие деревья, у каждого свои `driver/build/`, `bench/` и `out/`.
- `make help` показывает команды. `make check` запускает тест палитр и
  проверяет выбор сценариев без эмулятора и подмодулей.
- Для сборки нужен только `git submodule update --init --recursive reference/vmdisp9x`.
  Затем `make doctor`, `make driver` или `make package` для `out/atim1.zip`.
- В Windows с PowerShell 7 используй `./tools/dev.ps1 check` и те же цели
  сборки. Для местного набора инструментов задай
  `$env:M1_TOOLS = '../nfs2-86box/tools'`, если он есть.
- `make list` выводит имена тестов, карты и команды гостя.
  В Linux на готовом стенде запусти, например, `make test TESTS="d3dtest d3bench" JOBS=1`.
  Подготовка среды и ручной запуск GitHub Actions описаны в [CI](docs/CI.md).

## Где менять и чем проверять

| Задача | Начни здесь | Сценарии 86Box |
|---|---|---|
| Direct3D, команды DP2, текстуры, палитры | `driver/hal/atim1d3d.c`, `m1pal.h`, `bench/d3dtest.c` | `d3dtest d3dold d3bench` |
| DirectDraw, общая очередь DMA | `driver/hal/atim1dd.c`, `atim1bm.c`, `m1hal.h` | `ddtest8 ddtest16 ddtest32 haltest d3dtest` |
| OpenGL ICD | `driver/gl/`, `driver/m1glhal.h` | `gltest16 gltest32` |
| Видеооверлей | `driver/hal/atim1ov.c`, `bench/ovtest.c` | `overlay16 overlay32` на Rage XL |
| GDI, режимы, указатель | `driver/drv/`, `bench/gditest.c` | `gditest8 gditest16 gditest32 gdibitmap8 gdibitmap16` |
| Mini-VDD, DOS, PCI, установка | `driver/vxd/`, `driver/atim1.inf` | `dosvga haltest` и установка из INF |

## Что сохранить

- В `driver/m1info.h` лежит общая структура DRV, VxD и HAL. При изменении
  раскладки проверь все три части и версию. Сохраняй соглашения о вызовах,
  разрядность, базовые адреса и ограничения импорта из `ci/checkdrv.py`.
- Для Pentium MMX собирай программы через `bench/Makefile` с `bench/start.c`.
  При правках DMA проверь и прямую запись в регистры. Для регистров и
  ограничений чипа см. [CHIP.md](docs/CHIP.md).
- Учитывай [лицензии](reference/README.md). `linux-atyfb` только для чтения.
  Не добавляй закрытые исходники, DDK, образы дисков, ROM и игровые файлы.
- Регрессию воспроизведи тестом. При расхождении CRC разбери сцену до
  изменения эталонов или допусков. Укажи, что проверено на хосте, в 86Box
  и на железе. Rage Pro PCI не проверяет AGP, LCD и скорость настоящего M1.
- Для замеров укажи сборку, машину, режим, сцену и базу сравнения в
  [BENCH.md](docs/BENCH.md). Для ноутбука сначала прочти
  [STAND.md](docs/STAND.md) и [LAPTOP.md](docs/LAPTOP.md).
- Документацию проекта веди по-русски, комментарии к коду — по-английски.
  Перед передачей проверь `git diff --check` и `git status -sb`.
