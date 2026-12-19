# T09. Одинаковый расчёт на Linux x86-64 и AArch64

[Проверка](../scripts/check_arm.py) запускает два исполняемых файла на одних и тех же [12 входах](../vectors/README.md). Программа проверяет тип и архитектуру ELF, затем побайтово сравнивает стандартный вывод команды `replay` и коды завершения. Дополнительно сверяются [ожидаемые результаты](../tests/cases.json) и причины отказов. При несовпадении команда завершится с ошибкой.

В испытании в среде разработки x86-64 запускался непосредственно, AArch64 — в Qiling 1.4.6 с Unicorn 2.1.4. Сравнивались результаты работы C11 и C++14. Проверка касается файлового входа, декодера и расчёта. Работа TCP, записи на диск, Qt и временные характеристики на физической плате требуют отдельных испытаний.

## Базовая сборка x86-64

Команды запускаются из корня проекта на Linux x86-64. Нужны CMake 3.22 или новее, C/C++ и Python 3.10 или новее. Если готова общая сборка сервиса, её исполняемый файл тоже подходит для `--native`.

```sh
cmake -S . -B build-host -DCMAKE_BUILD_TYPE=Release \
    -DTRIPOLE_SERVICE=OFF -DBUILD_TESTING=OFF
cmake --build build-host --parallel 3
python3 vectors/make_vectors.py --check
```

## Статический ELF и Qiling

В этом варианте используются Zig 0.13.0 с Clang 18.1.6, musl и libc++. Внешняя корневая файловая система ARM не требуется.

```sh
python3 -m venv .venv
.venv/bin/python -m pip install ziglang==0.13.0 qiling==1.4.6 unicorn==2.1.4
zig=$(.venv/bin/python -c 'from pathlib import Path; import ziglang; print(Path(ziglang.__file__).with_name("zig"))')

cmake -S . -B build-aarch64-static -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=aarch64 \
    "-DCMAKE_C_COMPILER=$zig;cc;-target;aarch64-linux-musl;-static" \
    "-DCMAKE_CXX_COMPILER=$zig;c++;-target;aarch64-linux-musl;-static" \
    -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY \
    -DCMAKE_EXE_LINKER_FLAGS=-s -DTRIPOLE_SERVICE=OFF -DBUILD_TESTING=OFF
cmake --build build-aarch64-static --parallel 3
.venv/bin/python scripts/check_arm.py --native build-host/tripole \
    --arm build-aarch64-static/tripole --emulator qiling \
    --output build-aarch64-static/parity.json
```

Для сборки сервиса на ARM замените `-DTRIPOLE_SERVICE=OFF` в команде статической сборки на `-DTRIPOLE_SERVICE=ON` и добавьте `-DASIO_DIR=/путь/к/include`. Каталог должен содержать `boost/asio.hpp`. Код сервиса проверен на этапе кросс-компиляции с заголовками Boost 1.83. Дальнейший запуск проверки по-прежнему вызывает только `replay`.

**Особенность эмуляции.** В Qiling 1.4.6 штатная реализация `readv` возвращала сумму запрошенных длин при достижении конца файла. Например, для файла G01 объёмом 42 байта она сообщала о 5119 прочитанных байтах. При этом приложение обнаруживало лишний байт. В режиме `--emulator qiling` скрипт использует для обычного файла адаптер `readv_regular_file`. Он переносит в буферы гостя только прочитанные байты, суммирует их фактическое число и завершает чтение при коротком результате. Адаптер не разбирает TRP1. Декодирование и формирование отчёта выполняет ARM-программа. В отчёт сравнения добавляется поле `readv_adapter`.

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

Поле `e_machine` должно содержать 62 для x86-64 и 183 для AArch64. В `cases` ожидаются семь обычных ответов с кодом 0, один обрыв G04 с кодом 2 и четыре отклонённых кадра E01–E04 с кодом 3. G03 и G06 при корректной передаче не имеют общего результата. У G05 разновременность действительно равна нулю. В файле остаются контрольные суммы обеих программ и каждого совпавшего ответа, а также версия эмулятора. Сохраняйте отчёт с идентификатором проверенного коммита и журналом сборки.
