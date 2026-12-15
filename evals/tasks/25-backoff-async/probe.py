"""Behaviour probes for "make it support async": backoff's decorators on `async def`.

Usage: python probe.py <exception|predicate|giveup|non-blocking>. Exit 0 = the behaviour holds.
Only the public decorator API (on_exception, on_predicate, constant) is used, so any
implementation of async support passes.
"""
import asyncio
import sys

import backoff


def check(cond, msg):
    if not cond:
        print("FAIL:", msg)
        sys.exit(1)


def exception():
    calls = []

    @backoff.on_exception(backoff.constant, ValueError, max_tries=5, jitter=None, interval=0.01)
    async def flaky(x):
        calls.append(x)
        await asyncio.sleep(0)
        if len(calls) < 3:
            raise ValueError("not yet")
        return x * 2

    check(asyncio.run(flaky(21)) == 42, "the awaited result must be the function's return value")
    check(calls == [21, 21, 21], f"expected 3 calls with the same args, got {calls}")


def predicate():
    calls = []

    @backoff.on_predicate(backoff.constant, max_tries=5, jitter=None, interval=0.01)
    async def poll():
        calls.append(1)
        await asyncio.sleep(0)
        return "ready" if len(calls) >= 3 else None

    check(asyncio.run(poll()) == "ready", "a falsy result must be retried until truthy")
    check(len(calls) == 3, f"expected 3 calls, got {len(calls)}")


def giveup():
    calls, backoffs = [], []

    @backoff.on_exception(backoff.constant, KeyError, max_tries=3, jitter=None, interval=0.01,
                          on_backoff=lambda details: backoffs.append(details))
    async def always_fails():
        calls.append(1)
        raise KeyError("boom")

    try:
        asyncio.run(always_fails())
    except KeyError:
        pass
    else:
        check(False, "after max_tries the last exception must propagate")
    check(len(calls) == 3, f"expected exactly max_tries=3 calls, got {len(calls)}")
    check(len(backoffs) == 2, f"a sync on_backoff handler must run per retry, got {len(backoffs)}")

    @backoff.on_exception(backoff.constant, KeyError, max_tries=3, jitter=None, interval=0.01)
    async def other_error():
        raise TypeError("not retried")

    try:
        asyncio.run(other_error())
    except TypeError:
        pass
    else:
        check(False, "an exception outside the retried types must propagate at once")


def non_blocking():
    # The backoff wait must go through the event loop. Deterministic, no clock: the probe swaps
    # in a recording time.sleep and a recording asyncio.sleep (which still yields, at once),
    # then asserts that each of the two retry waits was an awaited asyncio.sleep of the
    # interval and that nothing slept the thread. Descheduling the process cannot change what
    # was called.
    import time

    thread_sleeps, loop_sleeps = [], []
    real_asyncio_sleep, real_time_sleep = asyncio.sleep, time.sleep

    def thread_sleep(seconds):
        thread_sleeps.append(seconds)

    async def loop_sleep(delay, result=None, **_):  # **_: the loop= argument of older Pythons
        loop_sleeps.append(delay)
        return await real_asyncio_sleep(0, result)

    calls = []

    @backoff.on_exception(backoff.constant, ValueError, max_tries=3, jitter=None, interval=0.3)
    async def flaky():
        calls.append(1)
        if len(calls) < 3:
            raise ValueError("again")
        return "ok"

    time.sleep, asyncio.sleep = thread_sleep, loop_sleep
    try:
        result = asyncio.run(flaky())
    finally:
        time.sleep, asyncio.sleep = real_time_sleep, real_asyncio_sleep
    check(result == "ok", "the retried coroutine must finish")
    check(len(calls) == 3, f"expected 3 tries, got {len(calls)}")
    check(not [s for s in thread_sleeps if s > 0],
          f"a backoff wait slept the thread (time.sleep{thread_sleeps}) and blocked the event loop")
    waits = [d for d in loop_sleeps if d and abs(d - 0.3) < 1e-6]
    check(len(waits) == 2, f"each of the 2 retry waits must await asyncio.sleep(0.3); saw {loop_sleeps}")


if __name__ == "__main__":
    {"exception": exception, "predicate": predicate, "giveup": giveup,
     "non-blocking": non_blocking}[sys.argv[1]]()
    print("ok")
