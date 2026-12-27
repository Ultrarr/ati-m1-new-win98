Драйвер ATI Rage Mobility M1 для Windows 98 (atim1)

ЭТО ПРОБНАЯ ВЕРСИЯ. Она проверена в эмуляторе 86Box, в том числе на настоящей
Windows 98 SE. На настоящем ноутбуке её ещё никто не запускал. Возможно, что
Windows с ней не загрузится. Как вернуться назад, написано ниже: прочтите до
установки.

Для каких карт: 1002:4C4D (Mobility M1, AGP), 1002:4C52 (Mobility M1, PCI),
настольные Rage Pro 1002:4750 и 1002:4742.

ПЕРЕД УСТАНОВКОЙ

1. Сохраните важные файлы с ноутбука.
2. В режиме MS-DOS сделайте копию реестра и настроек:
     md C:\COPY
     attrib -r -h -s C:\WINDOWS\SYSTEM.DAT
     attrib -r -h -s C:\WINDOWS\USER.DAT
     copy C:\WINDOWS\SYSTEM.DAT C:\COPY
     copy C:\WINDOWS\USER.DAT C:\COPY
     copy C:\WINDOWS\SYSTEM.INI C:\COPY
     copy C:\WINDOWS\WIN.INI C:\COPY
3. На старом драйвере запустите TESTS\D3BENCH.EXE и TESTS\GDITEST.EXE и
   сохраните журналы C:\D3BENCH.LOG и C:\GDITEST.LOG: с ними будем сравнивать.

УСТАНОВКА

1. Скопируйте папку DRIVER на жёсткий диск, например в C:\ATIM1.
2. Экран -> Свойства -> Настройка -> Дополнительно -> Адаптер -> Изменить.
3. Выберите показ списка всех драйверов, затем "Установить с диска" и папку
   C:\ATIM1.
4. Выберите "ATI Rage Mobility M1 (atim1)". Windows может предупредить, что нынешний
   драйвер подходит лучше, и предложить кнопку "Нет" (No). Нажмите "Да" (Yes),
   иначе новый драйвер не встанет.
5. Перезагрузите ноутбук.

ЕСЛИ ЧТО-ТО ПОШЛО НЕ ТАК

Экран портится, но Windows работает: верните прежний драйвер тем же путём.

Windows не загружается: включите ноутбук, держите F8 (или Ctrl) и выберите
"Safe mode" (защита от сбоев). Там верните прежний драйвер.

Не помогло: в том же меню выберите "Command prompt only" и верните копии:
     attrib -r -h -s C:\WINDOWS\SYSTEM.DAT
     attrib -r -h -s C:\WINDOWS\USER.DAT
     copy C:\COPY\SYSTEM.DAT C:\WINDOWS
     copy C:\COPY\USER.DAT C:\WINDOWS
     copy C:\COPY\SYSTEM.INI C:\WINDOWS
     copy C:\COPY\WIN.INI C:\WINDOWS

Пропал или портится указатель мыши: в C:\WINDOWS\SYSTEM.INI в раздел
[display] добавьте строку HwCursor=0 и перезагрузите ноутбук.

ПРОВЕРКА

Программы из папки TESTS пишут журналы в корень C:\. Полный список того, что
проверить, в файле docs/LAPTOP.md в репозитории. Для начала:
     GDITEST.EXE             окна: верно ли рисует и как быстро
     GDITEST.EXE /M          картинки в видеопамяти
     DDTEST.EXE /B 16        DirectDraw
     DOSVGA.COM              запустить из окна DOS: не портит ли BIOS карты рабочий
                             стол; затем DOSVGA.COM /F, полный экран
     D3DTEST.EXE             Direct3D, 91 проверка
     D3DOLD.EXE              Direct3D для игр времён DirectX 3 и 5
     D3BENCH.EXE             скорость Direct3D
     GLTEST.EXE              OpenGL, 890 проверок
     GLBENCH.EXE             скорость OpenGL
     OVTEST.EXE              видео поверх экрана: 10 картинок из красной, зелёной,
                             синей и белой (или жёлтой) четвертей

На Windows 98 SE программы пишут FAIL в нескольких сценах, даже когда чип рисует
верно: сравнение идёт с программным рисованием Microsoft, оно в них другое.

ЧТО ИЗВЕСТНО

Быстрее штатного драйвера ATI (Windows 98 SE в 86Box): 3DMark 99 около 1890
против 1660, 3DMark 2000 около 720 против 676, вывод текста и прямоугольников.
Процессорный тест 3DMark 99 (CPU 3DMarks) такой же, около 1780.
OpenGL (win98rw и Windows 98 SE в 86Box): быстрее во всех 20 общих тестах GLBENCH, от 1,02 до 9
раз, Unreal Gold с OpenGL в 4-8 раз (только win98rw).
Game 1 вровень со штатным (17,3 и 17,1 кадра в секунду). Рельеф в три прохода
ускорен в этой версии и на Windows 98 SE ещё не измерен.

ЛИЦЕНЗИЯ

Драйвер основан на vmdisp9x, лицензия MIT: файл LICENSE.TXT.
