# ati-m1-new-win98

Новый драйвер ATI Rage Mobility M1 (8 МБ) для Windows 98: Direct3D быстрее штатного, в первую очередь в GTA3.

[Как устроен драйвер ATIM1](docs/ARCHITECTURE.md) объясняет путь одного кадра от вызова игры до экрана на примере двух треугольников из D3BENCH.

## Разработка

[AGENTS.md](AGENTS.md) связывает модули драйвера с тестами.
[Подготовка среды](docs/CI.md#запуск-у-себя) нужна для полной сборки и 86Box.

| Задача | GNU Make | Windows, PowerShell 7 |
|---|---|---|
| Быстрая проверка без эмулятора | `make check` | `./tools/dev.ps1 check` |
| Проверка инструментов и подмодулей | `make doctor` | `./tools/dev.ps1 doctor` |
| Сборка и проверка файлов драйвера | `make driver` | `./tools/dev.ps1 driver` |
| Архив `out/atim1.zip` | `make package` | `./tools/dev.ps1 package` |
| Список сценариев 86Box | `make list` | `./tools/dev.ps1 list` |

## Документация

- План: [docs/PLAN.md](docs/PLAN.md)
- Драйвер, сборка и проверки: [docs/DRIVER.md](docs/DRIVER.md)
- Возможности чипа, DirectX 8.1 и OpenGL: [docs/CHIP.md](docs/CHIP.md)
- Замеры и сравнение со штатным драйвером: [docs/BENCH.md](docs/BENCH.md)
- Что проверить на ноутбуке: [docs/LAPTOP.md](docs/LAPTOP.md)
- CI: [docs/CI.md](docs/CI.md)
- Справочные исходники: [reference/README.md](reference/README.md)
