# CI

`.github/workflows/ci.yml` запускается на каждый PR и на каждое слияние в
основную ветку.

**`build`** собирает агент стенда, драйвер и тестовые программы. Затем
`ci/checkdrv.py` проверяет файлы драйвера: форматы NE, LE и PE, версию
Windows 4.0, общие секции и импорт `atim1dd.dll` (только `KERNEL32` и `DDRAW`), импорт и функции `atim1gl.dll`, список файлов
и карт в INF. Собранный драйвер лежит в артефакте `atim1`.

Перед сборкой драйвера `make check` запускает на хосте тесты выбора сценариев
и `ci/paltest.c`. Тест проверяет таблицу палитр Direct3D при одинаковых номерах
в разных процессах и объектах DirectDraw, закрытии объекта, заполнении всех
8192 записей и замене палитры, общей для двух текстур. Отдельно его можно запустить
командой `make -C driver check-palettes` без Python.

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
| `gltest16`, `gltest32` | `GLTEST`: 1384 проверки точек OpenGL через `atim1gl.dll` |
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

Все команды выполняются из корня. Для `make check` достаточно GNU Make,
GCC и Python 3.9+. Команда `make list` выводит имена сценариев и команды
гостя без загрузки 86Box. Для сборки сначала получи закреплённые подмодули.

    git submodule update --init --recursive reference/vmdisp9x

### Windows, PowerShell 7

Укажи каталог Open Watcom 2 в `WATCOM`, добавь `bin` **32-битного**
w64devkit в `PATH`. В нём должны быть GNU Make, sed, GCC и
`i686-w64-mingw32-dlltool`. Если набор уже лежит в каталогах
`w64devkit/bin` и `ci/watcom` под общим корнем, достаточно указать этот
корень через `-Tools` или `M1_TOOLS`.

    $env:M1_TOOLS = '../nfs2-86box/tools'  # только при таком расположении
    ./tools/dev.ps1 doctor
    ./tools/dev.ps1 check
    ./tools/dev.ps1 package

`tools/dev.ps1` запускает тот же Makefile, что и CI, и восстанавливает
окружение после выхода. Для явного выбора Python передай `-Python C:\Path\python.exe`.
Open Watcom нужен путь без пробелов и кириллицы. Скрипт использует короткий
путь Windows. Если короткие имена выключены, установи Watcom, например, в
`C:\WATCOM`. В Windows для выборочного прогона 86Box используй GitHub Actions.

### Linux, Ubuntu 24.04

    sudo apt-get update
    sudo apt-get install -y build-essential gcc-mingw-w64-i686 python3 curl xz-utils
    bash ci/watcom.sh out/watcom
    export WATCOM="$PWD/out/watcom"
    export PATH="$WATCOM/binl64:$PATH"
    make doctor
    make check package

Для эмулятора нужны ещё 86Box, ROM и образ win98rw. Версии те же, что в CI.

    bash ci/86box-deps.sh build && bash ci/86box-deps.sh run
    bash ci/86box.sh out/box
    . ci/versions.env
    curl -fsSL --retry 3 -o out/win98rw.img "$W98RW_URL"
    echo "$W98RW_SHA256  out/win98rw.img" | sha256sum -c -

### Выбор сценариев

На подготовленном Linux-стенде `make test` собирает драйвер, тестовые
программы и `RUNNER.EXE`, затем запускает все сценарии. Примеры для одной
области или медленного хоста приведены ниже.

    make test TESTS="d3dtest d3bench" JOBS=1
    make test TESTS=overlay16
    make test BOX=/tmp/box IMAGE=/tmp/win98rw.img LOGS=out/run2

`TESTS` передаёт имена в `ci/emutest.py --only`, `JOBS` ограничивает число
одновременно запущенных виртуальных машин. По умолчанию оно равно числу
процессоров. Драйвер ставится только для нужных карт. Тесты работают с копиями
образа. В `out/logs/<сценарий>/e9.log` ищи первую строку с `FAIL` или `PANIC`.
При повторном запуске пересоздаются только каталоги с меткой `.atim1-emutest`.
Для старых журналов без метки и параллельных прогонов указывай другой `LOGS`.

На GitHub выбери **Actions → CI → Run workflow**, затем ветку. В поле
`tests` введи имена через пробел, например `d3dtest d3bench`. Пустое поле
запускает весь набор. Для PR и отправки в основную ветку всегда выполняется
полный прогон.
