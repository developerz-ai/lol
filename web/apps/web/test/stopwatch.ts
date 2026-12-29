/**
 * How long something took from here on, in milliseconds, without what other programs took of the
 * machine meanwhile: a limit on the clock alone is red when compilers run beside the test.
 * The clock or this process's own time, whichever is less: the second one counts all its threads.
 */
export function stopwatch(): () => number {
  const began = performance.now();
  const used = process.cpuUsage();
  return () => {
    const { user, system } = process.cpuUsage(used);
    return Math.min(performance.now() - began, (user + system) / 1000);
  };
}
