# T09. Одинаковый расчёт на Linux x86-64 и AArch64

[Проверка](../scripts/check_arm.py) запускает два исполняемых файла на одних и тех же [14 входах](../vectors/README.md). Программа проверяет тип и архитектуру ELF, затем побайтово сравнивает стандартный вывод команды `replay` и коды завершения. Для G01–G08 используются [контрольные значения](../tests/cases.json), для E01–E04 проверяются причины отказов. Для O01 и O02 отдельно проверяются направление операции, номера записей, последовательность переходов и показатели отключения. При несовпадении команда завершится с ошибкой.

В испытании в среде разработки x86-64 запускался непосредственно, AArch64 — в Qiling 1.4.6 с Unicorn 2.1.4. Сравнивались результаты работы C11 и C++14. Проверка касается файлового входа, декодера и расчёта. Работа TCP, записи на диск, Qt и временные характеристики на физической плате требуют отдельных испытаний.

## Базовая сборка x86-64

Команды запускаются из корня проекта на Linux x86-64. Нужны CMake 3.22 или новее, C/C++ и Python 3.10 или новее. Если готова общая сборка сервиса, её исполняемый файл тоже подходит для `--native`.

```sh
cmake -S . -B build-host -DCMAKE_BUILD_TYPE=Release \
    -DTRIPOLE_SERVICE=OFF -DBUILD_TESTING=OFF
cmake --build build-host --parallel 3
python3 vectors/make_vectors.py --check
python3 vectors/make_opening.py --check
```

## Два статических исполняемых файла и Qiling

[Скрипт сборки](../scripts/build_static.sh) собирает обе версии с поддержкой TCP и дискового архива. Используются Zig 0.13.0 с Clang 18.1.6, musl, libc++ и заголовки Boost 1.83. Отдельная корневая файловая система ARM для такого запуска не требуется. Сетевой сервис на целевой плате предстоит проверить отдельно.

```sh
python3 -m venv .venv
.venv/bin/python -m pip install ziglang==0.13.0 cmeel-boost==1.83.0 qiling==1.4.6 unicorn==2.1.4
export ZIG=$(.venv/bin/python -c 'from pathlib import Path; import ziglang; print(Path(ziglang.__file__).with_name("zig"))')
export TRP_BOOST=$(.venv/bin/python -c 'from pathlib import Path; import sysconfig; print(Path(sysconfig.get_path("purelib")) / "cmeel.prefix" / "include")')
scripts/build_static.sh build-static
.venv/bin/python scripts/check_arm.py --native build-host/tripole \
    --arm build-static/aarch64-static --emulator qiling \
    --output build-static/arm.json
.venv/bin/python scripts/check_arm.py --native build-static/x86_64-static \
    --arm build-static/aarch64-static --emulator qiling \
    --output build-static/arm-static.json
```

Можно указать путь к уже установленному Zig через `ZIG`, а к каталогу с `boost/asio.hpp` через `TRP_BOOST`. По умолчанию сборка использует три параллельных задания. Параметр `JOBS` позволяет изменить их количество. Скрипт удаляет отладочные секции и таблицы символов только в итоговых копиях `x86_64-static` и `aarch64-static`. Обе команды сравнения используют режим `replay`. В первом отчёте AArch64 сравнивается с обычной сборкой на компьютере разработчика, во втором — со статической сборкой x86-64.

**Особенность эмуляции.** В Qiling 1.4.6 штатная реализация `readv` возвращала сумму запрошенных длин при достижении конца файла. Например, для файла G01 объёмом 42 байта она сообщала о 5119 прочитанных байтах. При этом приложение обнаруживало лишний байт. В режиме `--emulator qiling` скрипт использует для обычного файла адаптер `readv_regular_file`. Он переносит в буферы гостя только прочитанные байты, суммирует их фактическое число и завершает чтение при коротком результате. Адаптер не разбирает TRP1 или TRO1. Декодирование и формирование отчёта выполняет ARM-программа. В отчёт сравнения добавляется поле `readv_adapter`.

## GNU и QEMU

Альтернативный способ для Linux с пакетами `gcc-aarch64-linux-gnu`, `g++-aarch64-linux-gnu` и `qemu-user`. Для динамической сборки укажите каталог библиотек целевой системы. Этот вариант не использует адаптер Qiling.

```sh
cmake -S . -B build-aarch64-gnu -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=aarch64 \
    -DCMAKE_C_COMPILER=aarch64-linux-gnu-gcc \
    -DCMAKE_CXX_COMPILER=aarch64-linux-gnu-g++ \
    -DTRIPOLE_SERVICE=OFF -DBUILD_TESTING=OFF
cmake --build build-aarch64-gnu --parallel 3
python3 scripts/check_arm.py --native build-host/tripole \
    --arm build-aarch64-gnu/tripole --emulator qemu-aarch64 \
    --sysroot /usr/aarch64-linux-gnu --output build-aarch64-gnu/parity.json
```

## Как проверить отчёт

Поле `e_machine` должно содержать 62 для x86-64 и 183 для AArch64. В `cases` сохраняется порядок G01–G08, E01–E04, O01, O02. Ожидаются девять ответов с кодом 0, один обрыв G04 с кодом 2 и четыре отклонённых кадра E01–E04 с кодом 3. G03 и G06 при корректной передаче не имеют общего результата. У G05 разновременность действительно равна нулю. В записи отключения O01 она равна 2,40 мс, в O02 — 6,40 мс. Повторное размыкание C через 0,70 мс учитывается отдельно как дребезг. В файле остаются контрольные суммы обеих программ и каждого совпавшего ответа, а также версия эмулятора. Сохраняйте отчёт с идентификатором проверенного коммита и журналом сборки.
