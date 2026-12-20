"""Автоматическая сессия GDB. Команды h/r подаются через UART, а не записью памяти."""

import argparse
import hashlib
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from rig import HOST, Stream, check, connect, free_port, qemu


COMMANDS = r"""
set pagination off
set confirm off
set remotetimeout 5
target remote 127.0.0.1:PORT
info registers pc sp
tbreak xPortStartScheduler
continue
printf "RTOS tasks=%u running=%d\n", uxCurrentNumberOfTasks, xSchedulerRunning
tbreak monitor_tasks
continue
printf "LIVE tick=%u task=%s runs=%u,%u,%u,%u,%u\n", xTickCount, pxCurrentTCB->pcTaskName, progress[0].runs, progress[1].runs, progress[2].runs, progress[3].runs, progress[4].runs
printf "SYSTICK reload=%u\n", *(unsigned int *)0xe000e014
printf "SAMPLE period=%u\n", ((struct tmrTimerControl *)&timer_storage)->xTimerPeriodInTicks
info registers pc sp xpsr
tbreak *fw_rx_isr
continue
printf "RX exception=%u byte=0x%x\n", $xpsr & 0x1ff, (unsigned int)$r0 & 0xff
bt 3
tbreak monitor_tasks if faults == 2
continue
printf "STALLED tick=%u mask=%u watchdogs=%u hold=%u last_filter=%u filter_runs=%u\n", xTickCount, faults, watchdogs, hold_filter, progress[1].last, progress[1].runs
tbreak monitor_tasks if faults == 0 && watchdogs > 0
continue
printf "RESTORED tick=%u mask=%u watchdogs=%u hold=%u last_filter=%u filter_runs=%u\n", xTickCount, faults, watchdogs, hold_filter, progress[1].last, progress[1].runs
detach
"""


def validate(log):
    check("RTOS tasks=7 running=1" in log, "five workers + Idle + timer daemon")
    check(re.search(r"LIVE tick=\d+ task=diagnostics runs=[1-9]\d*(?:,[1-9]\d*){4}", log),
          "not all five workers made progress")
    check("SYSTICK reload=12499" in log, "unexpected SysTick reload for 12.5 MHz / 1 kHz")
    check("SAMPLE period=250" in log, "unexpected sample period in ticks")
    check("RX exception=21 byte=0x68" in log, "IRQ5 did not deliver h")
    fields = (r" tick=(\d+) mask=(\d+) watchdogs=(\d+) hold=(\d+) last_filter=(\d+) filter_runs=(\d+)")
    before = re.search("STALLED" + fields, log)
    after = re.search("RESTORED" + fields, log)
    check(before and after, "breakpoint was not reached")
    paused, active = (tuple(map(int, row.groups())) for row in (before, after))
    check(paused[1:4] == (2, 1, 1) and paused[0] - paused[4] >= 1300, paused)
    check(active[1:4] == (0, 1, 0) and active[0] - active[4] < 1300
          and active[0] > paused[0] and active[5] > paused[5], active)


def run(image, output):
    uart, port = free_port(), free_port()
    while uart == port:
        port = free_port()
    args = ["gdb-multiarch", "-nx", "-q", "--batch", "-iex", "set auto-load off", str(image)]
    for line in COMMANDS.strip().replace(f"{HOST}:PORT", f"{HOST}:{port}").splitlines():
        args.extend(["-ex", line])
    output.parent.mkdir(parents=True, exist_ok=True)
    with qemu(image, uart, port) as machine, connect(uart, machine) as sock, tempfile.TemporaryFile() as log:
        with subprocess.Popen(args, stdout=log, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL,
                              env=dict(os.environ, DEBUGINFOD_URLS="", LC_ALL="C")) as gdb:
            try:
                stream = Stream(sock)
                stream.until("report")
                sock.sendall(b"h")
                stream.until("report", lambda d: d["faults"] == 2)
                # Оставляем фильтр на паузе до следующей остановки в monitor_tasks.
                stream.until("report", lambda d: d["faults"] == 2)
                sock.sendall(b"r")
                stream.until("report", lambda d: d["faults"] == 0)
                code = gdb.wait(timeout=6)
            finally:
                if gdb.poll() is None:
                    gdb.kill()
                    gdb.wait()
                log.seek(0)
                text = log.read().decode("utf-8", errors="replace")
                text = f"{image.name} sha256={hashlib.sha256(image.read_bytes()).hexdigest()}\n" + text
                output.write_text(text, encoding="utf-8")
                print(text, flush=True)
            check(code == 0, "GDB failed")
            validate(text)
            stream.until("O02")  # Прошивка работает и после detach.


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path)
    parser.add_argument("--out", type=Path, required=True)
    cli = parser.parse_args()
    run(cli.image.resolve(), cli.out)
