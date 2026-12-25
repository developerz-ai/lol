// A server as one types it after `ssh`.
import type { Box } from '@web/protocol';

const PORT = 22;

/** `root@203.0.113.7`, with the port where it is another one. */
export const addressOf = ({ host, port, user }: Pick<Box, 'user' | 'host' | 'port'>): string => {
  const place = host.includes(':') && port !== PORT ? `[${host}]` : host;
  return `${user}@${place}${port === PORT ? '' : `:${port}`}`;
};
