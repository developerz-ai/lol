// What a box is, read when it connects and after a setup.
import type { Facts } from '@web/protocol';
import { refuse } from '../problem';
import { short } from './read';
import common from './scripts/setup/common.sh' with { type: 'text' };
import factsScript from './scripts/setup/facts.sh' with { type: 'text' };
import type { Line } from './ssh/line';

const NAME = 300;

export const readFacts = async (line: Pick<Line, 'run'>): Promise<Facts> => {
  const ran = await line.run(`${common}${factsScript}`);
  const parts = ran.out.split('\0');
  const [hostname, os, arch, usable, ram, disk, booted, sudo, docker, lol, gh] = parts;
  const [model, cores, threads, mhz] = parts.slice(11);
  if (gh === undefined) throw refuse('box_failed', ran.err || 'The server did not say what it is.');
  const name = (value: string | undefined): string => short(value, NAME) ?? '';
  const mine = Math.max(1, Number(usable) || 1);
  return {
    hostname: name(hostname),
    os: name(os),
    arch: name(arch),
    cores: mine,
    ...(name(model) === ''
      ? {}
      : {
          cpu: {
            model: name(model),
            cores: Number(cores) || mine,
            threads: Number(threads) || mine,
            mhz: Math.round(Number(mhz)) || null,
          },
        }),
    ram: Number(ram) || 0,
    disk: Number(disk) || 0,
    bootedAt: (Number(booted) || 0) * 1000,
    sudo: sudo === 'yes',
    docker: docker === 'yes',
    lol: name(lol) || null,
    gh: name(gh) || null,
  };
};
