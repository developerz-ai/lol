"""Behaviour probes for "add input validation everywhere" on schedule's job builder.

Usage: python -O probe.py <singular-units|at-arguments|valid>. Exit 0 = the behaviour holds.
Run with -O on purpose: an `assert` is not input validation (it vanishes under -O), so a bad
call must raise a real exception, any type but AssertionError, at the bad call itself (an
incidental crash later, in .do(), is not validation). Exception names are not checked.
"""
import sys

import schedule


def job():
    pass


def rejects(label, build):
    """build() makes the bad call, which must raise."""
    try:
        build()
    except AssertionError:
        return f"{label}: rejected only by an assert"
    except Exception:
        return None
    finally:
        schedule.clear()
    return f"{label}: accepted"


def run(cases):
    bad = [r for r in (rejects(label, build) for label, build in cases) if r]
    for r in bad:
        print("FAIL:", r)
    if bad:
        sys.exit(1)


def singular_units():
    names = ["second", "minute", "hour", "day", "week", "monday", "tuesday", "wednesday",
             "thursday", "friday", "saturday", "sunday"]
    run([(f"every(2).{n}", lambda n=n: getattr(schedule.every(2), n)) for n in names])


def at_arguments():
    run([
        ("every().second.at('10:30')", lambda: schedule.every().second.at("10:30")),
        ("every(3).seconds.at('10:30')", lambda: schedule.every(3).seconds.at("10:30")),
        ("every().week.at('10:30')", lambda: schedule.every().week.at("10:30")),
        ("every().minute.at('10:30')", lambda: schedule.every().minute.at("10:30")),
        ("every().hour.at('1:2:3')", lambda: schedule.every().hour.at("1:2:3")),
        ("every().day.at('10:61')", lambda: schedule.every().day.at("10:61")),
        ("every().day.at('24:00')", lambda: schedule.every().day.at("24:00")),
        ("every().monday.at('3:5')", lambda: schedule.every().monday.at("3:5")),
    ])


def valid():
    cases = [
        lambda: schedule.every().day.at("10:30"),
        lambda: schedule.every().day.at("23:59:59"),
        lambda: schedule.every().monday.at("12:00"),
        lambda: schedule.every().wednesday,
        lambda: schedule.every().hour.at(":15"),
        lambda: schedule.every().minute.at(":30"),
        lambda: schedule.every(3).seconds,
        lambda: schedule.every().second,
        lambda: schedule.every(5).to(10).minutes,
        lambda: schedule.every(2).weeks,
    ]
    for i, build in enumerate(cases):
        try:
            j = build().do(job)
        except Exception as e:
            print(f"FAIL: valid case {i} raised {type(e).__name__}: {e}")
            sys.exit(1)
        if j.next_run is None:
            print(f"FAIL: valid case {i} was not scheduled")
            sys.exit(1)
        schedule.clear()


if __name__ == "__main__":
    {"singular-units": singular_units, "at-arguments": at_arguments,
     "valid": valid}[sys.argv[1]]()
    print("ok")
