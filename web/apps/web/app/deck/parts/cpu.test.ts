import { expect, test } from 'bun:test';
import { cpuName } from './cpu';

test('a processor is called what people call it, and never nothing', () => {
  const names = {
    'AMD EPYC Processor (with IBPB)': 'AMD EPYC',
    'AMD Ryzen 7 5700U with Radeon Graphics': 'AMD Ryzen 7 5700U',
    'AMD EPYC 7763 64-Core Processor': 'AMD EPYC 7763',
    'Intel(R) Xeon(R) CPU E5-2680 v4 @ 2.40GHz': 'Intel Xeon E5-2680 v4',
    '11th Gen Intel(R) Core(TM) i7-1185G7 @ 3.00GHz': 'Intel Core i7-1185G7',
    'Neoverse-N1': 'Neoverse-N1',
    CPU: 'CPU',
  };
  expect(Object.keys(names).map(cpuName)).toEqual(Object.values(names));
});
