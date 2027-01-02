// The TSan runtime knows the address ranges a program may be loaded into. Kernels spread programs wider
// now (vm.mmap_rnd_bits is 32), and the runtime of Ubuntu 24.04's GCC 14 ends such a program at its
// start, "unexpected memory mapping": 49 of 60 starts of an empty one, so no test ran. GCC 16's and
// Clang's start themselves again at fixed addresses; GCC 14's is given them here, which needs no root.

let allowed: boolean | undefined;

/** Whether this machine has a way to do it and lets us: not a Mac, nor a container that forbids it. */
export const canFixAddresses = (): boolean => {
  allowed ??=
    Bun.which('setarch', { PATH: process.env['PATH'] ?? '' }) !== null &&
    Bun.spawnSync(['setarch', '-R', 'true']).exitCode === 0;
  return allowed;
};

/** `argv`, and all it starts, at the same addresses every time; as it is where that cannot be made. */
export const fixedAddresses = (argv: readonly string[]): string[] => [
  ...(canFixAddresses() ? ['setarch', '-R'] : []),
  ...argv,
];
