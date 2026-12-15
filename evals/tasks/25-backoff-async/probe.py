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
    # The backoff wait must not block the event loop, whatever primitive it waits on
    # (asyncio.sleep, a call_later future, a condition). Two signals, neither timed:
    # - a spinner coroutine counts loop turns; across each retry wait it must make progress.
    #   A pending callback runs before a timer that came due later, so even a process paused for
    #   the whole wait lets the spinner turn at least once before the retry resumes;
    # - time.sleep is replaced by a recorder: a wait that sleeps the thread is blocking even if
    #   it yields afterwards.
    import threading
    import time

    thread_sleeps = []
    real_time_sleep = time.sleep
    turns = [0]
    at_failure, at_retry, calls = [], [], []
    failed_at, retried_at = [], []  # loop.time(): the wait must last the configured interval

    def recording_sleep(seconds):
        # Only the event loop's thread is watched: a worker thread (run_in_executor) may sleep.
        if threading.current_thread() is threading.main_thread():
            thread_sleeps.append(seconds)
        else:
            real_time_sleep(seconds)

    @backoff.on_exception(backoff.constant, ValueError, max_tries=3, jitter=None, interval=0.3)
    async def flaky():
        now = asyncio.get_event_loop().time()
        if calls:
            at_retry.append(turns[0])
            retried_at.append(now)
        calls.append(1)
        if len(calls) < 3:
            at_failure.append(turns[0])
            failed_at.append(now)
            raise ValueError("again")
        return "ok"

    async def spin():
        while True:
            turns[0] += 1
            await asyncio.sleep(0)

    async def main():
        spinner = asyncio.ensure_future(spin())
        await asyncio.sleep(0)  # the spinner is running before the first try
        try:
            return await flaky()
        finally:
            spinner.cancel()

    time.sleep = recording_sleep
    try:
        result = asyncio.run(main())
    finally:
        time.sleep = real_time_sleep
    check(result == "ok", "the retried coroutine must finish")
    check(len(at_retry) == 2, f"expected 2 retries, saw {len(at_retry)}")
    check(not [s for s in thread_sleeps if s > 0],
          f"a backoff wait slept the thread (time.sleep{thread_sleeps}) and blocked the event loop")
    for n, (before, after) in enumerate(zip(at_failure, at_retry), 1):
        check(after > before, f"backoff wait {n} blocked the event loop: no other coroutine ran during it")
    for n, (start, end) in enumerate(zip(failed_at, retried_at), 1):
        # A lower bound only (waiting longer is fine), with slack for clock granularity.
        check(end - start >= 0.25, f"backoff wait {n} lasted {end - start:.3f} s, not the 0.3 s interval")


if __name__ == "__main__":
    {"exception": exception, "predicate": predicate, "giveup": giveup,
     "non-blocking": non_blocking}[sys.argv[1]]()
    print("ok")
