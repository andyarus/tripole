"""Независимая арифметическая проверка восьми примеров из cases.json."""
import json
from pathlib import Path


def require(ok, message):
    if not ok:
        raise ValueError(message)


def verify(case):
    window = case["window_us"]
    require(type(window) is int and window > 0, "неверная длина окна")
    require(case["transfer"] in ("complete", "interrupted"), "неизвестный статус передачи")
    times = {pole: [] for pole in "ABC"}
    previous = -1
    for t, pole, state in case["edges"]:
        require(type(t) is int and 0 <= t <= window and t >= previous, "время вне окна или нарушен порядок")
        previous = t
        require(pole in times, "неизвестный полюс")
        channel = times[pole]
        require(not channel or t > channel[-1], "две записи полюса в один момент")
        require(type(state) is int and state == 1 - len(channel) % 2, "ошибка чередования фронтов")
        channel.append(t)

    result = dict(observation="unavailable", poles=None, pairs_us=None, spread_us=None, own_us=None)
    if case["transfer"] == "complete":
        poles = {}
        for pole, channel in times.items():
            if len(channel) % 2:
                poles[pole] = dict(status="closed", first_us=channel[0], bounce_us=channel[-1] - channel[0])
            else:
                reason = "unstable" if channel else "not_observed"
                poles[pole] = dict(status=reason, first_us=None, bounce_us=None)
        result["poles"] = poles
        statuses = {values["status"] for values in poles.values()}
        if statuses == {"closed"}:
            a, b, c = (times[p][0] for p in "ABC")
            result.update(observation="complete", pairs_us=dict(AB=abs(a - b), BC=abs(b - c), AC=abs(a - c)),
                          spread_us=max(a, b, c) - min(a, b, c), own_us=max(a, b, c))
        else:
            result["observation"] = "unstable" if "unstable" in statuses else "not_observed"

    # Сравнение в JSON позволяет отличить нули от false и дробных значений.
    require(json.dumps(result, sort_keys=True) == json.dumps(case["expected"], sort_keys=True),
            f"полученные результаты расходятся с ожидаемыми. Пересчёт {result}")


def main():
    data = json.loads(Path(__file__).with_name("cases.json").read_text(encoding="utf-8"))
    require(data["schema_version"] == 1, "неизвестная версия схемы")
    cases = data["cases"]
    require([c["id"] for c in cases] == [f"G{i:02}" for i in range(1, 9)], "нарушен набор G01–G08")
    for case in cases:
        try:
            verify(case)
        except (KeyError, TypeError, ValueError) as exc:
            raise SystemExit(f'{case["id"]} — {exc}') from exc
        print(f'{case["id"]}  OK  {case["title"]}')
    print(f"Проверены данные и расчёты для {len(cases)} примеров.")


if __name__ == "__main__":
    main()
