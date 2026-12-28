# CI

`.github/workflows/ci.yml` запускается на каждый PR и на каждое слияние в
основную ветку.

**`build`** собирает агент стенда, драйвер и тестовые программы. Затем
`ci/checkdrv.py` проверяет файлы драйвера: форматы NE, LE и PE, версию
Windows 4.0, общие секции и импорт `atim1dd.dll` (только `KERNEL32` и `DDRAW`), импорт и функции `atim1gl.dll`, список файлов
и карт в INF. Собранный драйвер лежит в артефакте `atim1`.

Перед сборкой драйвера `make -C driver check-palettes` запускает на хосте
`ci/paltest.c`. Тест проверяет таблицу палитр Direct3D при одинаковых номерах
в разных процессах и объектах DirectDraw, закрытии объекта, заполнении всех
8192 записей и замене палитры, общей для двух текстур. Для него достаточно
компилятора C и make.

**`emulator`** ставит драйвер из INF на win98rw в 86Box (Pentium MMX 200, Rage
Pro PCI, 8 МБ) и запускает каждый тест на своей копии диска:

| Тест | Что проверяет |
|---|---|
| `ddtest16` | `DDTEST /B 16 /N 8000`: заливки, копии, цветовой ключ против программной модели, переключение страниц |
| `ddtest8` | то же в 8 бит, 3000 операций |
| `ddtest32` | то же в 32 бита |
| `gditest8`, `gditest16`, `gditest32` | `GDITEST`: рисование окон чипом против рисования в памяти |
| `gdibitmap8`, `gdibitmap16` | то же на картинке окна (`CreateCompatibleBitmap`), которая лежит в видеопамяти |
| `d3dtest` | `D3DTEST`: 95 проверок Direct3D против программного устройства win98rw, включая `p8_crowd` с 1500 палитрами |
| `d3dold` | `D3DOLD`: 14 сцен через вызовы DirectX 5 и те же 14 через DirectX 3 |
| `d3bench` | `D3BENCH /E /F 10`: картинки в DirectX 6, 7 и 8 те же, что у штатного драйвера |
| `gltest16`, `gltest32` | `GLTEST`: 890 проверок точек OpenGL через `atim1gl.dll` |
| `overlay16`, `overlay32` | `OVTEST` на Rage XL: на снимках экрана видео там и такое, как должно быть. У этой карты оверлей как у Mobility, с `YV12` |
| `dosvga` | `DOSVGA` в окне DOS: BIOS карты ставит текстовый режим, рабочий стол не должен потерять свой; затем `DOSVGA /F` на полном экране, снова в окне и `DDTEST` |
| `haltest` | `HALTEST /T` из win98rw |

Журналы, а при зависании и снимок экрана лежат в артефакте `logs`.

Пока в ветке нет `driver/`, проверяется только загрузка win98rw до рабочего
стола.

## Чего CI не показывает

- Работу на настоящей Windows 98 и на ноутбуках с M1.
- Текстуры в памяти AGP: карта в CI на шине PCI.
- Скорость. Цифры `HALTEST` и `D3BENCH` зависят от машины GitHub, CI их не сравнивает.

## Версии

Open Watcom, 86Box, ROM и образ win98rw закреплены в `ci/versions.env`. Чтобы
проверять драйвер на более новой win98rw, замените там ссылку и SHA-256.
Первый запуск после смены версий дольше: 86Box собирается заново.

## Запуск у себя

Ubuntu 24.04:

    bash ci/86box-deps.sh build && bash ci/86box-deps.sh run
    bash ci/86box.sh /tmp/box
    i686-w64-mingw32-gcc -O2 -mwindows -o /tmp/RUNNER.EXE ci/runner.c
    python3 ci/emutest.py --box /tmp/box --image win98rw.img --runner /tmp/RUNNER.EXE \
        --out /tmp/logs --driver driver/build --bench bench
