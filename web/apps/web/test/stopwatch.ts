// Tests and time. No test is red because the machine is busy with something else:
// - A test has 60 s under `bun run verify` (`BUN_OPTIONS` in package.json). Bun's own 5 s are too few
//   on a CI runner that does four things at once, and its config file takes no limit.
//   One with processes, a tmux or a count of what is left in memory sets its own: 120 s.
// - What a test says of speed it measures with `stopwatch()`, never with the clock alone.
// - What asks for the parts of a file gets `new Lane(() => 0)`: how many it asks for goes by the clock.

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
