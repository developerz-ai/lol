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
    # Before each retried failure the coroutine starts a marker task that needs several turns of
    # the event loop (bare yields, no timer) before it sets an Event. The next try records
    # whether it was set. A non-blocking backoff wait lets the loop spin, so the marker always
    # finishes first; a blocking wait (time.sleep, even followed by a yield or two) resumes the
    # retry before the marker had its turns. No timers and no wall clock: descheduling the
    # process cannot change the order of ready callbacks.
    markers, seen, calls = [], [], []

    async def mark(event):
        for _ in range(8):
            await asyncio.sleep(0)  # one loop turn each, no timer
        event.set()

    @backoff.on_exception(backoff.constant, ValueError, max_tries=3, jitter=None, interval=0.3)
    async def flaky():
        if markers:
            seen.append(markers[-1][0].is_set())
        calls.append(1)
        if len(calls) < 3:
            event = asyncio.Event()
            markers.append((event, asyncio.ensure_future(mark(event))))
            raise ValueError("again")
        return "ok"

    async def main():
        result = await flaky()
        for _, task in markers:
            task.cancel()
        return result

    check(asyncio.run(main()) == "ok", "the retried coroutine must finish")
    check(len(seen) == 2, f"expected 2 retries after 2 waits, saw {len(seen)}")
    for n, ran in enumerate(seen, 1):
        check(ran, f"backoff wait {n} blocked the event loop (a timer due during it never fired)")


if __name__ == "__main__":
    {"exception": exception, "predicate": predicate, "giveup": giveup,
     "non-blocking": non_blocking}[sys.argv[1]]()
    print("ok")
